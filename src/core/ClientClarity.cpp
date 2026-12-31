#include "core/ClientClarity.h"

#include "core/LogManager.h"

#include <QFile>

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {

std::atomic<int> g_liveEngines{0};

// 18 dB over full scale: beyond any level the chain produces on purpose.
constexpr float kMaxInput = 8.0f;
constexpr qint64 kMaxWeightFileBytes = 32 * 1024 * 1024;

float finiteOr(float v, float fallback) noexcept
{
    return std::isfinite(v) ? v : fallback;
}

}  // namespace

ClientClarity::ClientClarity() = default;

ClientClarity::~ClientClarity()
{
    destroyEngine(m_active);
    destroyEngine(m_next);
    destroyEngine(m_pending.exchange(nullptr));
    collectRetiredEngines();
}

float ClientClarity::driveFraction(float amount) noexcept
{
    const float a = std::clamp(finiteOr(amount, kDefaultAmount), 0.0f, 1.0f);
    for (std::size_t i = 1; i < kDriveCurve.size(); ++i) {
        const DrivePoint& lo = kDriveCurve[i - 1];
        const DrivePoint& hi = kDriveCurve[i];
        if (a <= hi.amount) {
            return lo.driveFraction
                + (hi.driveFraction - lo.driveFraction) * (a - lo.amount) / (hi.amount - lo.amount);
        }
    }
    return kDriveCurve.back().driveFraction;
}

ClarityEngine* ClientClarity::buildEngine(const std::shared_ptr<const ClarityModel>& model,
                                          const ClarityPassband& passband)
{
    if (!model) {
        return nullptr;
    }
    auto engine = std::make_unique<ClarityEngine>(model, passband);
    if (!engine->isValid()) {
        qCWarning(lcDsp) << "TX clarity: FFT planning failed, stage bypassed";
        return nullptr;
    }
    g_liveEngines.fetch_add(1, std::memory_order_relaxed);
    return engine.release();
}

void ClientClarity::destroyEngine(ClarityEngine* engine)
{
    if (std::unique_ptr<ClarityEngine>(engine)) {
        g_liveEngines.fetch_sub(1, std::memory_order_relaxed);
    }
}

int ClientClarity::liveEngineCount() noexcept
{
    return g_liveEngines.load(std::memory_order_relaxed);
}

void ClientClarity::collectRetiredEngines()
{
    for (auto& slot : m_retired) {
        destroyEngine(slot.exchange(nullptr, std::memory_order_acq_rel));
    }
}

bool ClientClarity::retire(ClarityEngine* engine) noexcept
{
    for (auto& slot : m_retired) {
        ClarityEngine* expected = nullptr;
        if (slot.compare_exchange_strong(expected, engine, std::memory_order_acq_rel)) {
            return true;
        }
    }
    return false;
}

bool ClientClarity::hasRetireSlot() const noexcept
{
    return std::any_of(m_retired.begin(), m_retired.end(), [](const auto& slot) {
        return slot.load(std::memory_order_acquire) == nullptr;
    });
}

void ClientClarity::prepare(double sampleRate)
{
    const std::lock_guard<std::mutex> lock(m_ownerMutex);
    destroyEngine(std::exchange(m_active, nullptr));
    destroyEngine(std::exchange(m_next, nullptr));
    destroyEngine(m_pending.exchange(nullptr));
    collectRetiredEngines();
    m_prepared = sampleRate == kSampleRate;
    if (!m_prepared) {
        qCWarning(lcDsp) << "TX clarity: only 48000 Hz is supported, not" << sampleRate
                         << "- stage bypassed";
    }
    setActive(m_prepared ? buildEngine(m_model, m_design) : nullptr);
    m_appliedVersion = 0;
    m_running = false;
    m_streamStart = true;
    m_fill = 0;
    m_wet = 0;
    m_resetRequested.store(false, std::memory_order_relaxed);
}

namespace {

std::uint64_t packBand(int lowHz, int highHz)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(lowHz)) << 32)
        | static_cast<std::uint32_t>(highHz);
}

ClientClarity::Band unpackBand(std::uint64_t packed)
{
    return {static_cast<int>(static_cast<std::uint32_t>(packed >> 32)),
            static_cast<int>(static_cast<std::uint32_t>(packed))};
}

}  // namespace

bool ClientClarity::loadWeights(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcDsp) << "TX clarity: cannot open weights" << path << file.errorString();
        return false;
    }
    if (file.size() > kMaxWeightFileBytes) {
        qCWarning(lcDsp) << "TX clarity: weights" << path << "are too large";
        return false;
    }
    return loadWeights(file.readAll(), path);
}

bool ClientClarity::loadWeights(const QByteArray& bytes, const QString& name)
{
    QString error;
    auto model = ClarityModel::parse(bytes, &error);
    if (!model) {
        qCWarning(lcDsp) << "TX clarity: weights" << name << "rejected:" << error;
        return false;
    }
    const std::lock_guard<std::mutex> lock(m_ownerMutex);
    collectRetiredEngines();
    std::swap(m_model, model);
    const ClarityPassband before = std::exchange(m_design, {});
    designPassband();
    if (m_prepared) {
        ClarityEngine* engine = buildEngine(m_model, m_design);
        if (!engine) {
            m_model = std::move(model);
            m_design = before;
            return false;
        }
        if (!m_hasWeights.load(std::memory_order_relaxed)) {
            m_latencyFrames.store(engine->latencyFrames(), std::memory_order_relaxed);
        }
        destroyEngine(m_pending.exchange(engine, std::memory_order_acq_rel));
    }
    m_outputBand.store(packBand(m_design.lowHz, m_design.highHz), std::memory_order_relaxed);
    m_maxHighHz.store(static_cast<int>(m_model->rule.maxHighHz), std::memory_order_relaxed);
    m_hasWeights.store(true, std::memory_order_release);
    return true;
}

bool ClientClarity::hasWeights() const noexcept
{
    return m_hasWeights.load(std::memory_order_acquire);
}

void ClientClarity::setEnabled(bool on) noexcept
{
    if (!m_enabled.exchange(on, std::memory_order_acq_rel) && on) {
        m_restartRequested.store(true, std::memory_order_release);
    }
}

bool ClientClarity::isEnabled() const noexcept
{
    return m_enabled.load(std::memory_order_acquire);
}

void ClientClarity::setAmount(float amount) noexcept
{
    setAmount(mode(), amount);
}

void ClientClarity::setAmount(Mode mode, float amount) noexcept
{
    const auto i = static_cast<std::size_t>(mode);
    m_amounts[i].store(std::clamp(finiteOr(amount, kModeAmounts[i]), 0.0f, 1.0f),
                       std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
}

float ClientClarity::amount() const noexcept
{
    return amount(mode());
}

float ClientClarity::amount(Mode mode) const noexcept
{
    return m_amounts[static_cast<std::size_t>(mode)].load(std::memory_order_relaxed);
}

void ClientClarity::setOutputDb(float db) noexcept
{
    m_outputDb.store(std::clamp(finiteOr(db, kDefaultOutputDb), kMinOutputDb, kMaxOutputDb),
                     std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
}

float ClientClarity::outputDb() const noexcept
{
    return m_outputDb.load(std::memory_order_relaxed);
}

ClientClarity::Band ClientClarity::bandInside(Band filter, Band reference, int maxHighHz,
                                              Mode mode) noexcept
{
    const bool known = filter.highHz > filter.lowHz;
    int lowHz = known ? std::min(filter.lowHz + kFilterLowMarginHz, reference.lowHz)
                      : reference.lowHz;
    if (mode != Mode::Contest) {
        lowHz = mode == Mode::Dx ? kDxLowHz : kRagChewLowHz;
    }
    return {lowHz, known ? std::clamp(filter.highHz - kFilterHighMarginHz, reference.highHz,
                                      std::max(reference.highHz, maxHighHz))
                         : reference.highHz};
}

ClientClarity::Band ClientClarity::wantedBand() const noexcept
{
    if (m_direct.highHz > 0) {
        return m_direct;
    }
    const ClarityPassband& reference = m_model->reference;
    return bandInside(radioFilter(), {reference.lowHz, reference.highHz},
                      static_cast<int>(m_model->rule.maxHighHz), mode());
}

void ClientClarity::designPassband()
{
    const Band band = wantedBand();
    m_design = m_model->passbandFor(band.lowHz, band.highHz);
    m_design.serial = ++m_designs;
}

// Under m_ownerMutex. Hands a changed passband to the audio thread.
void ClientClarity::updatePassband()
{
    if (!m_model || wantedBand() == Band{m_design.lowHz, m_design.highHz}) {
        return;
    }
    designPassband();
    m_outputBand.store(packBand(m_design.lowHz, m_design.highHz), std::memory_order_relaxed);
    PassbandSlot& slot = m_slots[static_cast<std::size_t>(m_ownerSlot)];
    slot.model = m_model.get();
    slot.passband = m_design;
    m_ownerSlot = m_middleSlot.exchange(m_ownerSlot | kFreshSlot, std::memory_order_acq_rel)
        & ~kFreshSlot;
}

// The slot stays after its use: an engine adopted later may have been built
// before it was designed.
void ClientClarity::takePassband() noexcept
{
    if ((m_middleSlot.load(std::memory_order_relaxed) & kFreshSlot) != 0) {
        m_audioSlot = m_middleSlot.exchange(m_audioSlot, std::memory_order_acq_rel) & ~kFreshSlot;
    }
    const PassbandSlot& slot = m_slots[static_cast<std::size_t>(m_audioSlot)];
    for (ClarityEngine* engine : {m_active, m_next}) {
        if (engine && slot.model == &engine->model()
            && slot.passband.serial > engine->passbandSerial()) {
            engine->setPassband(slot.passband);
        }
    }
}

void ClientClarity::setRadioFilter(int lowHz, int highHz)
{
    const std::lock_guard<std::mutex> lock(m_ownerMutex);
    m_radioFilter.store(highHz > lowHz ? packBand(std::max(lowHz, 0), highHz) : 0,
                        std::memory_order_relaxed);
    m_direct = {};
    updatePassband();
}

void ClientClarity::setMode(Mode mode)
{
    const std::lock_guard<std::mutex> lock(m_ownerMutex);
    m_mode.store(mode, std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
    updatePassband();
}

void ClientClarity::setPassband(int lowHz, int highHz)
{
    const std::lock_guard<std::mutex> lock(m_ownerMutex);
    m_direct = {lowHz, highHz};
    updatePassband();
}

ClientClarity::Band ClientClarity::radioFilter() const noexcept
{
    return unpackBand(m_radioFilter.load(std::memory_order_relaxed));
}

ClientClarity::Band ClientClarity::outputBand() const noexcept
{
    return unpackBand(m_outputBand.load(std::memory_order_relaxed));
}

bool ClientClarity::coversRadioFilter() const noexcept
{
    return radioFilter().highHz <= m_maxHighHz.load(std::memory_order_relaxed) + kPassbandMarginHz;
}

void ClientClarity::reset() noexcept
{
    m_resetRequested.store(true, std::memory_order_release);
}

int ClientClarity::latencyFrames() const noexcept
{
    return m_latencyFrames.load(std::memory_order_relaxed);
}

float ClientClarity::takeEnvelopePeakDb() noexcept
{
    const float peak = m_envelopePeak.exchange(0.0f, std::memory_order_relaxed);
    return peak > 1e-6f ? 20.0f * std::log10(peak) : -120.0f;
}

// Every word is stored with release and loaded with acquire, so a reader that
// saw one word of a newer hop also sees the sequence count that belongs to it.
void ClientClarity::publishLive() noexcept
{
    m_active->readLive(m_liveScratch);
    const ClarityLive& l = m_liveScratch;
    const std::uint32_t sequence = m_live.sequence.load(std::memory_order_relaxed);
    m_live.sequence.store(sequence + 1, std::memory_order_relaxed);
    m_live.hops.store(l.hops, std::memory_order_release);
    m_live.bands.store(l.bands, std::memory_order_release);
    m_live.speech.store(l.speech, std::memory_order_release);
    m_live.lowHz.store(l.lowHz, std::memory_order_release);
    m_live.highHz.store(l.highHz, std::memory_order_release);
    for (std::size_t b = 0; b < static_cast<std::size_t>(l.bands); ++b) {
        m_live.band[b][0].store(l.hz[b], std::memory_order_release);
        m_live.band[b][1].store(l.gainDb[b], std::memory_order_release);
        m_live.band[b][2].store(l.levelDb[b], std::memory_order_release);
    }
    m_live.sequence.store(sequence + 2, std::memory_order_release);
}

bool ClientClarity::readLive(ClarityLive& live) const noexcept
{
    for (int attempt = 0; attempt < 4; ++attempt) {
        const std::uint32_t before = m_live.sequence.load(std::memory_order_acquire);
        if (before % 2 != 0) {
            continue;
        }
        ClarityLive l;
        l.hops = m_live.hops.load(std::memory_order_acquire);
        l.bands = m_live.bands.load(std::memory_order_acquire);
        l.speech = m_live.speech.load(std::memory_order_acquire);
        l.lowHz = m_live.lowHz.load(std::memory_order_acquire);
        l.highHz = m_live.highHz.load(std::memory_order_acquire);
        for (std::size_t b = 0; b < static_cast<std::size_t>(l.bands); ++b) {
            l.hz[b] = m_live.band[b][0].load(std::memory_order_acquire);
            l.gainDb[b] = m_live.band[b][1].load(std::memory_order_acquire);
            l.levelDb[b] = m_live.band[b][2].load(std::memory_order_acquire);
        }
        if (m_live.sequence.load(std::memory_order_relaxed) == before) {
            live = l;
            return true;
        }
    }
    return false;
}

void ClientClarity::applyParameters(ClarityEngine* engine) noexcept
{
    if (engine) {
        const float amount = this->amount();
        engine->setAmount(static_cast<double>(amount));
        engine->setDriveDb(static_cast<double>(driveFraction(amount)) * engine->model().driveDb);
    }
}

void ClientClarity::setActive(ClarityEngine* engine) noexcept
{
    m_active = engine;
    m_latencyFrames.store(engine ? engine->latencyFrames() : 0, std::memory_order_relaxed);
}

// Takes new weights only while a slot is free to hand back the engine they
// replace: nothing is freed here.
void ClientClarity::adoptPending() noexcept
{
    if (m_pending.load(std::memory_order_acquire) == nullptr || m_next || !hasRetireSlot()) {
        return;
    }
    ClarityEngine* engine = m_pending.exchange(nullptr, std::memory_order_acq_rel);
    if (!engine) {
        return;
    }
    applyParameters(engine);
    if (m_active && m_wet > 0) {
        m_next = engine;
        m_nextFill = engine->latencyFrames();
        m_nextMix = 0;
        return;
    }
    if (m_active) {
        retire(m_active);
    }
    setActive(engine);
    m_running = false;
}

void ClientClarity::process(float* interleaved, int frames, int channels, bool bypass) noexcept
{
    m_contentDelay = 0;
    if (!interleaved || frames <= 0 || channels < 1 || channels > 2) {
        return;
    }
    if (m_resetRequested.exchange(false, std::memory_order_acq_rel)) {
        if (m_next && retire(m_active)) {
            setActive(std::exchange(m_next, nullptr));
        } else if (m_next) {
            m_next->reset();
            m_nextFill = m_next->latencyFrames();
            m_nextMix = 0;
        }
        m_running = false;
        m_streamStart = true;
        m_wet = 0;
    }
    adoptPending();
    takePassband();
    if (!m_active) {
        m_streamStart = false;
        return;
    }
    const std::uint64_t version = m_version.load(std::memory_order_acquire);
    if (version != m_appliedVersion) {
        m_appliedVersion = version;
        applyParameters(m_active);
        applyParameters(m_next);
        m_gainTarget = std::pow(10.0, static_cast<double>(outputDb()) / 20.0);
    }

    const bool enabled = isEnabled() && !bypass;
    // Still running at a new enable: the caller skipped the blocks between, so
    // what the engine holds is stale and the dry audio is what was playing.
    if (m_restartRequested.exchange(false, std::memory_order_acq_rel) && m_running) {
        m_wet = 0;
        m_running = false;
    }
    if (enabled && !m_running && m_wet == 0) {
        m_active->reset();
        applyParameters(m_active);
        m_gain = m_gainTarget;
        m_fill = m_streamStart ? 0 : m_active->latencyFrames();
        m_wet = m_streamStart ? kCrossfadeSamples : 0;
    }
    m_running = enabled;
    m_streamStart = false;
    if (!enabled && m_wet == 0) {
        return;
    }

    // A changed output level ramps in over at most 5 ms.
    const double gainStep = 1.0 / kCrossfadeSamples;
    double peak = static_cast<double>(m_envelopePeak.load(std::memory_order_relaxed));
    for (int f = 0; f < frames; ++f) {
        const double x = static_cast<double>(
            std::clamp(finiteOr(interleaved[f * channels], 0.0f), -kMaxInput, kMaxInput));
        ClarityEngine::Sample z = m_active->tick(x);
        if (m_next) {
            const ClarityEngine::Sample next = m_next->tick(x);
            if (m_nextFill > 0) {
                --m_nextFill;
            } else {
                m_nextMix = std::min(m_nextMix + 1, kCrossfadeSamples);
                const double w = static_cast<double>(m_nextMix) / kCrossfadeSamples;
                z.re += w * (next.re - z.re);
                z.im += w * (next.im - z.im);
            }
            if (m_nextMix == kCrossfadeSamples && retire(m_active)) {
                setActive(std::exchange(m_next, nullptr));
            }
        }
        m_gain += std::clamp(m_gainTarget - m_gain, -gainStep, gainStep);
        double y = m_gain * z.re;
        if (m_fill > 0) {
            --m_fill;
        } else {
            m_wet = std::clamp(m_wet + (enabled ? 1 : -1), 0, kCrossfadeSamples);
        }
        if (m_wet > 0) {
            m_contentDelay = std::max({m_contentDelay, m_active->latencyFrames(),
                                       m_nextMix > 0 && m_next ? m_next->latencyFrames() : 0});
        }
        if (m_wet == kCrossfadeSamples) {
            peak = std::max(peak, m_gain * std::sqrt(z.re * z.re + z.im * z.im));
        } else {
            // Coming in, the unprocessed audio obeys the ceiling too.
            const double w = static_cast<double>(m_wet) / kCrossfadeSamples;
            const double dry = enabled ? std::clamp(x, -m_gain, m_gain) : x;
            y = w * y + (1.0 - w) * dry;
        }
        const auto out = static_cast<float>(y);
        interleaved[f * channels] = out;
        if (channels == 2) {
            interleaved[f * channels + 1] = out;
        }
    }
    m_envelopePeak.store(static_cast<float>(peak), std::memory_order_relaxed);
    publishLive();
}

}  // namespace AetherSDR
