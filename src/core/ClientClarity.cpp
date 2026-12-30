#include "core/ClientClarity.h"

#include "core/LogManager.h"
#include "core/dsp/ClarityEngine.h"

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

ClarityEngine* ClientClarity::buildEngine(std::shared_ptr<const ClarityModel> model)
{
    if (!model) {
        return nullptr;
    }
    auto engine = std::make_unique<ClarityEngine>(std::move(model));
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
    setActive(m_prepared ? buildEngine(m_model) : nullptr);
    m_appliedVersion = 0;
    m_running = false;
    m_streamStart = true;
    m_fill = 0;
    m_wet = 0;
    m_resetRequested.store(false, std::memory_order_relaxed);
}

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
    if (m_prepared) {
        ClarityEngine* engine = buildEngine(model);
        if (!engine) {
            return false;
        }
        if (!m_hasWeights.load(std::memory_order_relaxed)) {
            m_latencyFrames.store(engine->latencyFrames(), std::memory_order_relaxed);
        }
        destroyEngine(m_pending.exchange(engine, std::memory_order_acq_rel));
    }
    m_model = std::move(model);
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
    m_amount.store(std::clamp(finiteOr(amount, kDefaultAmount), 0.0f, 1.0f),
                   std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
}

float ClientClarity::amount() const noexcept
{
    return m_amount.load(std::memory_order_relaxed);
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

void ClientClarity::applyParameters(ClarityEngine* engine) noexcept
{
    if (engine) {
        const float amount = m_amount.load(std::memory_order_relaxed);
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
}

}  // namespace AetherSDR
