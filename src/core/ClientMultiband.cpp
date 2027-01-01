#include "core/ClientMultiband.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr double kButterworthQ = 0.70710678118654752;
constexpr double kDetectorMs = 8.0;
constexpr double kSettingMs = 20.0;  // how a moved control reaches the audio
constexpr double kSoloMs = 5.0;

float finiteOr(float v, float fallback) noexcept
{
    return std::isfinite(v) ? v : fallback;
}

bool validBand(int band) noexcept
{
    return band >= 0 && band < ClientMultiband::kBands;
}

float peakDb(float peak) noexcept
{
    return peak > 1e-6f ? 20.0f * std::log10(peak) : -120.0f;
}

}  // namespace

ClientMultiband::Band ClientMultiband::defaultBand(int band) noexcept
{
    // Tuned on speech: 3:1 from under its ordinary level in each band, slow
    // enough that single syllables keep their shape. The low bands move slowest.
    // The makeup returns what the compression takes from average speech, so
    // Amount changes the evenness and not the loudness.
    static constexpr std::array<Band, kBands> kDefaults{{
        {-38.0f, 3.0f, 30.0f, 300.0f, 5.5f, false},
        {-32.0f, 3.0f, 20.0f, 220.0f, 5.5f, false},
        {-40.0f, 3.0f, 12.0f, 180.0f, 6.0f, false},
        {-46.0f, 3.0f, 8.0f, 140.0f, 7.0f, false},
    }};
    return kDefaults[static_cast<std::size_t>(std::clamp(band, 0, kBands - 1))];
}

ClientMultiband::ClientMultiband()
{
    for (std::size_t i = 0; i < kCrossovers; ++i) {
        m_crossoverHz[i].store(kDefaultCrossoverHz[i]);
    }
    for (int b = 0; b < kBands; ++b) {
        setBand(b, defaultBand(b));
    }
}

void ClientMultiband::prepare(double sampleRate)
{
    m_sampleRate = sampleRate > 0.0 ? sampleRate : 48000.0;
    const auto perHop = [this](double ms) {
        return static_cast<float>(1.0 - std::exp(-kHopFrames / (ms / 1000.0 * m_sampleRate)));
    };
    m_detectorCoeff = perHop(kDetectorMs);
    m_settingCoeff = perHop(kSettingMs);
    m_soloCoeff = perHop(kSoloMs);
    m_liveHopFrames =
        std::max(1, static_cast<int>(m_sampleRate * MultibandLive::kHopMs / 1000.0));
    m_appliedVersion = m_version.load(std::memory_order_acquire);
    applyParameters();
    clearState();
    m_flushRequested.store(false, std::memory_order_relaxed);
}

void ClientMultiband::setEnabled(bool on) noexcept
{
    if (on && !m_enabled.load(std::memory_order_acquire)) {
        // The filters still hold the last run.
        m_flushRequested.store(true, std::memory_order_release);
    }
    m_enabled.store(on, std::memory_order_release);
}

bool ClientMultiband::isEnabled() const noexcept
{
    return m_enabled.load(std::memory_order_acquire);
}

void ClientMultiband::setAmountPercent(float percent) noexcept
{
    m_amountPercent.store(std::clamp(finiteOr(percent, kDefaultAmountPercent), 0.0f, 100.0f),
                          std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
}

float ClientMultiband::amountPercent() const noexcept
{
    return m_amountPercent.load(std::memory_order_relaxed);
}

void ClientMultiband::setOutputDb(float db) noexcept
{
    m_outputDb.store(std::clamp(finiteOr(db, 0.0f), -kMaxOutputDb, kMaxOutputDb),
                     std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
}

float ClientMultiband::outputDb() const noexcept
{
    return m_outputDb.load(std::memory_order_relaxed);
}

float ClientMultiband::clampCrossover(int index, float hz, float below, float above) noexcept
{
    const auto i = static_cast<std::size_t>(index);
    float lo = kMinCrossoverHz[i];
    float hi = kMaxCrossoverHz[i];
    if (below > 0.0f) {
        lo = std::max(lo, below * kMinCrossoverRatio);
    }
    if (above > 0.0f) {
        hi = std::min(hi, above / kMinCrossoverRatio);
    }
    return std::clamp(finiteOr(hz, kDefaultCrossoverHz[i]), lo, std::max(lo, hi));
}

void ClientMultiband::setCrossoverHz(int index, float hz) noexcept
{
    if (index < 0 || index >= kCrossovers) {
        return;
    }
    const float below = index > 0 ? crossoverHz(index - 1) : 0.0f;
    const float above = index + 1 < kCrossovers ? crossoverHz(index + 1) : 0.0f;
    m_crossoverHz[static_cast<std::size_t>(index)].store(clampCrossover(index, hz, below, above),
                                                         std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
}

void ClientMultiband::setCrossoversHz(const std::array<float, kCrossovers>& hz) noexcept
{
    const float mid = clampCrossover(1, hz[1], 0.0f, 0.0f);
    m_crossoverHz[0].store(clampCrossover(0, hz[0], 0.0f, mid), std::memory_order_relaxed);
    m_crossoverHz[1].store(mid, std::memory_order_relaxed);
    m_crossoverHz[2].store(clampCrossover(2, hz[2], mid, 0.0f), std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
}

float ClientMultiband::crossoverHz(int index) const noexcept
{
    return index >= 0 && index < kCrossovers
        ? m_crossoverHz[static_cast<std::size_t>(index)].load(std::memory_order_relaxed)
        : 0.0f;
}

void ClientMultiband::setBand(int band, const Band& settings) noexcept
{
    if (!validBand(band)) {
        return;
    }
    const Band fallback = defaultBand(band);
    BandAtomics& p = m_bandParams[static_cast<std::size_t>(band)];
    const auto store = [](std::atomic<float>& to, float v, float otherwise, float lo, float hi) {
        to.store(std::clamp(finiteOr(v, otherwise), lo, hi), std::memory_order_relaxed);
    };
    store(p.thresholdDb, settings.thresholdDb, fallback.thresholdDb, kMinThresholdDb, kMaxThresholdDb);
    store(p.ratio, settings.ratio, fallback.ratio, kMinRatio, kMaxRatio);
    store(p.attackMs, settings.attackMs, fallback.attackMs, kMinAttackMs, kMaxAttackMs);
    store(p.releaseMs, settings.releaseMs, fallback.releaseMs, kMinReleaseMs, kMaxReleaseMs);
    store(p.makeupDb, settings.makeupDb, fallback.makeupDb, -kMaxMakeupDb, kMaxMakeupDb);
    p.bypass.store(settings.bypass, std::memory_order_relaxed);
    m_version.fetch_add(1, std::memory_order_release);
}

ClientMultiband::Band ClientMultiband::band(int band) const noexcept
{
    if (!validBand(band)) {
        return {};
    }
    const BandAtomics& p = m_bandParams[static_cast<std::size_t>(band)];
    return {p.thresholdDb.load(std::memory_order_relaxed), p.ratio.load(std::memory_order_relaxed),
            p.attackMs.load(std::memory_order_relaxed), p.releaseMs.load(std::memory_order_relaxed),
            p.makeupDb.load(std::memory_order_relaxed), p.bypass.load(std::memory_order_relaxed)};
}

void ClientMultiband::setSolo(int band, bool on) noexcept
{
    if (!validBand(band)) {
        return;
    }
    const std::uint32_t bit = 1u << band;
    if (on) {
        m_solo.fetch_or(bit, std::memory_order_relaxed);
    } else {
        m_solo.fetch_and(~bit, std::memory_order_relaxed);
    }
}

bool ClientMultiband::solo(int band) const noexcept
{
    return validBand(band) && (m_solo.load(std::memory_order_relaxed) >> band & 1u) != 0;
}

void ClientMultiband::clearSolo() noexcept
{
    m_solo.store(0, std::memory_order_relaxed);
}

void ClientMultiband::setOnAir(bool onAir) noexcept
{
    m_onAir.store(onAir, std::memory_order_release);
}

void ClientMultiband::reset() noexcept
{
    m_flushRequested.store(true, std::memory_order_release);
}

float ClientMultiband::curveGainDb(float levelDb, float thresholdDb, float ratio) noexcept
{
    const float slope = 1.0f / ratio - 1.0f;
    const float over = levelDb - thresholdDb;
    if (over <= -kKneeDb / 2.0f) {
        return 0.0f;
    }
    if (over >= kKneeDb / 2.0f) {
        return slope * over;
    }
    const float into = over + kKneeDb / 2.0f;
    return slope * into * into / (2.0f * kKneeDb);
}

void ClientMultiband::applyParameters() noexcept
{
    for (std::size_t i = 0; i < kCrossovers; ++i) {
        m_crossoverTarget[i] = m_crossoverHz[i].load(std::memory_order_relaxed);
    }
    const auto perHop = [this](float ms) {
        return static_cast<float>(1.0 - std::exp(-kHopFrames / (ms / 1000.0 * m_sampleRate)));
    };
    for (int b = 0; b < kBands; ++b) {
        const Band p = band(b);
        BandState& s = m_bands[static_cast<std::size_t>(b)];
        s.thresholdDb = p.thresholdDb;
        s.ratio = p.ratio;
        s.attack = perHop(p.attackMs);
        s.release = perHop(p.releaseMs);
        s.makeupDb = p.makeupDb;
        s.bypass = p.bypass;
    }
    m_amountTarget = m_amountPercent.load(std::memory_order_relaxed) / 100.0f;
    m_outputTargetDb = m_outputDb.load(std::memory_order_relaxed);
}

void ClientMultiband::updateFilters() noexcept
{
    const auto [x1, x2, x3] = m_crossoverLive;
    for (std::size_t i = 0; i < 2; ++i) {
        m_lp1[i].setCoefficients(Biquad::Type::LowPass, m_sampleRate, x1, kButterworthQ);
        m_hp1[i].setCoefficients(Biquad::Type::HighPass, m_sampleRate, x1, kButterworthQ);
        m_lp2[i].setCoefficients(Biquad::Type::LowPass, m_sampleRate, x2, kButterworthQ);
        m_hp2[i].setCoefficients(Biquad::Type::HighPass, m_sampleRate, x2, kButterworthQ);
        m_lp3[i].setCoefficients(Biquad::Type::LowPass, m_sampleRate, x3, kButterworthQ);
        m_hp3[i].setCoefficients(Biquad::Type::HighPass, m_sampleRate, x3, kButterworthQ);
    }
    // A Linkwitz-Riley pair adds up to this all-pass, so each half of the
    // middle split gets the phase of the split that the other half goes through.
    m_ap3Low.setCoefficients(Biquad::Type::AllPass, m_sampleRate, x3, kButterworthQ);
    m_ap1High.setCoefficients(Biquad::Type::AllPass, m_sampleRate, x1, kButterworthQ);
}

void ClientMultiband::clearState() noexcept
{
    for (auto* pair : {&m_lp1, &m_hp1, &m_lp2, &m_hp2, &m_lp3, &m_hp3}) {
        for (Biquad& s : *pair) {
            s.reset();
        }
    }
    m_ap3Low.reset();
    m_ap1High.reset();
    m_crossoverLive = m_crossoverTarget;
    updateFilters();

    // Settled on the settings, with no voice yet.
    m_amount = m_amountTarget;
    m_outputNowDb = m_outputTargetDb;
    m_outputGain = std::pow(10.0f, m_outputNowDb / 20.0f);
    m_outputStep = 0.0f;
    const std::uint32_t solo =
        m_onAir.load(std::memory_order_acquire) ? 0u : m_solo.load(std::memory_order_relaxed);
    for (std::size_t b = 0; b < kBands; ++b) {
        BandState& s = m_bands[b];
        s.sumSquares = 0.0;
        s.power = 0.0;
        s.reductionDb = 0.0f;
        s.trimDb = s.bypass ? 0.0f : s.makeupDb * m_amount;
        s.heard = solo == 0 || (solo >> b & 1u) != 0 ? 1.0f : 0.0f;
        s.gain = std::pow(10.0f, s.trimDb / 20.0f) * s.heard;
        s.gainStep = 0.0f;
    }
    m_hopPos = 0;
}

// The hop that ended sets the gains the next one ramps to.
void ClientMultiband::nextHop() noexcept
{
    bool moving = false;
    for (std::size_t i = 0; i < kCrossovers; ++i) {
        double& live = m_crossoverLive[i];
        const double target = m_crossoverTarget[i];
        if (live != target) {
            const double ratio = target / live;
            live = ratio > kGlideStep ? live * kGlideStep
                : ratio < 1.0 / kGlideStep ? live / kGlideStep : target;
            moving = true;
        }
    }
    if (moving) {
        updateFilters();
    }

    // One-pole steps that end on the target rather than creeping at it.
    const auto approach = [](float& now, float target, float coeff) {
        now += coeff * (target - now);
        if (std::fabs(target - now) < 1e-4f) {
            now = target;
        }
    };
    approach(m_amount, m_amountTarget, m_settingCoeff);
    approach(m_outputNowDb, m_outputTargetDb, m_settingCoeff);
    const float outputNext = m_outputNowDb == 0.0f ? 1.0f : std::pow(10.0f, m_outputNowDb / 20.0f);
    m_outputStep = (outputNext - m_outputGain) / kHopFrames;

    const std::uint32_t solo =
        m_onAir.load(std::memory_order_acquire) ? 0u : m_solo.load(std::memory_order_relaxed);
    m_liveNow.soloHeard = solo != 0 ? 1u : 0u;
    for (std::size_t b = 0; b < kBands; ++b) {
        BandState& s = m_bands[b];
        s.power += m_detectorCoeff * (s.sumSquares / kHopFrames - s.power);
        s.sumSquares = 0.0;
        // Twice the mean square is a sine's peak, the axis of the threshold.
        const float levelDb = static_cast<float>(10.0 * std::log10(2.0 * s.power + 1e-12));
        const float target = s.bypass ? 0.0f : curveGainDb(levelDb, s.thresholdDb, s.ratio);
        s.reductionDb += (target < s.reductionDb ? s.attack : s.release) * (target - s.reductionDb);
        if (std::fabs(target - s.reductionDb) < 1e-4f) {
            s.reductionDb = target;
        }
        approach(s.trimDb, s.bypass ? 0.0f : s.makeupDb * m_amount, m_settingCoeff);
        approach(s.heard, solo == 0 || (solo >> b & 1u) != 0 ? 1.0f : 0.0f, m_soloCoeff);

        const float compression = s.reductionDb * m_amount;
        const float gainDb = compression + s.trimDb;
        const float next = (gainDb == 0.0f ? 1.0f : std::pow(10.0f, gainDb / 20.0f)) * s.heard;
        s.gainStep = (next - s.gain) / kHopFrames;
        s.detectorDb = std::max(s.detectorDb, levelDb);
        s.shownGainDb = std::min(s.shownGainDb, compression);
    }
}

void ClientMultiband::publishLiveHop() noexcept
{
    auto& hop = m_liveNow.recent[m_liveNow.hops % MultibandLive::kHops];
    for (std::size_t b = 0; b < kBands; ++b) {
        BandState& s = m_bands[b];
        hop.bands[b] = {peakDb(s.inputPeak), s.detectorDb, s.shownGainDb, peakDb(s.outputPeak)};
        s.inputPeak = 0.0f;
        s.outputPeak = 0.0f;
        s.detectorDb = -120.0f;
        s.shownGainDb = 0.0f;
    }
    hop.outputDb = peakDb(m_outputPeak);
    m_outputPeak = 0.0f;
    for (std::size_t i = 0; i < kCrossovers; ++i) {
        m_liveNow.crossoversHz[i] = static_cast<float>(m_crossoverLive[i]);
    }
    ++m_liveNow.hops;
    m_live.publish(m_liveNow);
}

void ClientMultiband::process(float* interleaved, int frames, int channels) noexcept
{
    if (!interleaved || frames <= 0 || channels < 1 || channels > 2) {
        return;
    }
    const std::uint64_t version = m_version.load(std::memory_order_acquire);
    if (version != m_appliedVersion) {
        m_appliedVersion = version;
        applyParameters();
    }
    if (m_flushRequested.exchange(false, std::memory_order_acq_rel)) {
        clearState();
    }

    for (int f = 0; f < frames; ++f) {
        const float x = finiteOr(interleaved[f * channels], 0.0f);  // or it stays in the filters
        float low = m_lp2[1].process(m_lp2[0].process(x));
        float high = m_hp2[1].process(m_hp2[0].process(x));
        low = m_ap3Low.process(low);
        high = m_ap1High.process(high);
        const std::array<float, kBands> split{
            m_lp1[1].process(m_lp1[0].process(low)), m_hp1[1].process(m_hp1[0].process(low)),
            m_lp3[1].process(m_lp3[0].process(high)), m_hp3[1].process(m_hp3[0].process(high))};
        float y = 0.0f;
        for (std::size_t b = 0; b < kBands; ++b) {
            BandState& s = m_bands[b];
            const float in = split[b];
            s.sumSquares += static_cast<double>(in) * in;
            s.gain += s.gainStep;
            const float out = in * s.gain;
            s.inputPeak = std::max(s.inputPeak, std::fabs(in));
            s.outputPeak = std::max(s.outputPeak, std::fabs(out));
            y += out;
        }
        m_outputGain += m_outputStep;
        y *= m_outputGain;
        m_outputPeak = std::max(m_outputPeak, std::fabs(y));
        for (int c = 0; c < channels; ++c) {
            interleaved[f * channels + c] = y;
        }
        if (++m_hopPos == kHopFrames) {
            m_hopPos = 0;
            nextHop();
        }
        if (++m_liveFrames >= m_liveHopFrames) {
            m_liveFrames = 0;
            publishLiveHop();
        }
    }
}

}  // namespace AetherSDR
