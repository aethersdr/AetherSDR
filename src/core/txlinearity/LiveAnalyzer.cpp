#include "LiveAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR::txlin {
namespace {

constexpr double kTiny = 1e-20;
constexpr double kReachHz = 10000.0;     // looked at on each side of the filter
constexpr double kEdgeGuardHz = 150.0;   // filter skirt plus the window's main lobe
constexpr double kShoulderHz = 1000.0;
constexpr double kResolutionHz = 100.0;
constexpr double kAdjacentGapHz = 500.0;
constexpr double kAdjacentWidthHz = 3000.0;
constexpr double kCarrierNotchHz = 100.0;
constexpr double kHistorySec = 2.0;
constexpr double kHistoryDropSec = 0.2;  // keying is reported after RF starts
constexpr double kUnkeySettleSec = 0.3;
constexpr double kSpeechRangeDb = 25.0;
constexpr double kPauseRangeDb = 40.0;
constexpr int kPauseDelayFrames = 5;     // unkeying is reported after RF stops
constexpr int kPauseFramesNeeded = 8;
constexpr double kAudioFloorPerBin = 1e-13;  // 16-bit rounding noise
constexpr double kAudioGate = 1e-6;          // -60 dBFS
constexpr double kEventRatio = 10.0;         // 10 dB over the average spill
constexpr std::int64_t kEventMergeMs = 300;
constexpr std::int64_t kEventHoldMs = 10000;
constexpr std::int64_t kConditionHoldMs = 2000;
constexpr int kPlotPoints = 600;

double toDb(double power) { return 10.0 * std::log10(std::max(power, kTiny)); }
double fromDb(double db) { return std::pow(10.0, db / 10.0); }

}  // namespace

LiveAnalyzer::LiveAnalyzer() = default;
LiveAnalyzer::~LiveAnalyzer() = default;

double LiveAnalyzer::hopSeconds() const
{
    return m_config.sampleRateHz > 0.0 ? double(m_hop) / m_config.sampleRateHz : 0.0;
}

int LiveAnalyzer::bin(double hz) const
{
    return std::clamp(int(std::lround(hz / m_binHz)) + m_fftSize / 2, 0, m_fftSize - 1);
}

double LiveAnalyzer::bandPower(const std::vector<double>& p, double lowHz, double highHz) const
{
    if (p.empty() || highHz <= lowHz) {
        return 0.0;
    }
    double sum = 0.0;
    for (int k = std::max(bin(lowHz), m_regionLow); k <= std::min(bin(highHz), m_regionHigh); ++k) {
        sum += p[std::size_t(k)];
    }
    return sum / m_fft->window().enbwBins;
}

void LiveAnalyzer::configure(const LiveConfig& config)
{
    if (config == m_config && m_fft) {
        return;
    }
    const bool sameInput = m_fft && config.sampleRateHz == m_config.sampleRateHz
        && config.source == m_config.source;
    m_config = config;
    if (m_config.source == LiveSource::None || m_config.sampleRateHz < 8000.0) {
        m_fft.reset();
        return;
    }
    if (!sameInput) {
        // About 85 ms a frame at any rate, so 12 Hz bins and 23 frames a second.
        int size = 256;
        while (size * 2 <= m_config.sampleRateHz * 0.0875) {
            size *= 2;
        }
        m_fftSize = size;
        m_hop = size / 2;
        m_binHz = m_config.sampleRateHz / double(size);
        m_fft = std::make_unique<TxSpectrumAnalyzer>(size, WindowKind::BlackmanHarris7);
        m_history.clear();
        m_historySamples = 0;
    }
    allocate();
    resetMeasurement();
}

void LiveAnalyzer::allocate()
{
    const std::size_t n = std::size_t(m_fftSize);
    m_frame.assign(n, {});
    m_average.assign(n, 0.0);
    m_latest.assign(n, 0.0);
    m_held.assign(n, 0.0);
    m_shown.clear();

    // The outer 5 % of the capture is the radio's own filter skirt.
    const double usable = m_config.sampleRateHz * 0.45;
    const double lowest = m_config.source == LiveSource::AetherTxOutput ? 0.0 : -usable;
    m_regionLow = bin(std::max(lowest, m_config.passband.lowHz - kReachHz));
    m_regionHigh = bin(std::min(usable, m_config.passband.highHz + kReachHz));

    const double center = 0.5 * (m_config.passband.lowHz + m_config.passband.highHz);
    const double half = 0.5 * (m_config.passband.highHz - m_config.passband.lowHz) + 500.0;
    const double transition = 1500.0;
    const int taps = std::max(31, int(5.5 * m_config.sampleRateHz / transition)) | 1;
    m_channelTaps.resize(std::size_t(taps));
    const double cutoff = (half + transition / 2.0) / m_config.sampleRateHz;
    double sum = 0.0;
    for (int i = 0; i < taps; ++i) {
        const double x = double(i - taps / 2);
        const double sinc = x == 0.0 ? 2.0 * cutoff
            : std::sin(2.0 * std::numbers::pi * cutoff * x) / (std::numbers::pi * x);
        const double a = 2.0 * std::numbers::pi * double(i) / double(taps - 1);
        const double w = 0.42 - 0.5 * std::cos(a) + 0.08 * std::cos(2.0 * a);
        m_channelTaps[std::size_t(i)] = float(sinc * w);
        sum += sinc * w;
    }
    for (float& t : m_channelTaps) {
        t = float(double(t) / sum);
    }
    // Four times the passband keeps envelope peaks between samples under 0.4 dB.
    m_channelDecim = std::max(1, int(m_config.sampleRateHz / (8.0 * half)));
    m_channelDelay.assign(m_channelTaps.size() * 2, {});
    m_channelPos = 0;
    m_channelPhase = 0;
    m_mixer = {1.0, 0.0};
    m_mixerStep = std::polar(1.0, -2.0 * std::numbers::pi * center / m_config.sampleRateHz);
}

void LiveAnalyzer::resetMeasurement()
{
    m_fill = 0;
    m_unkeyed = {};
    m_pauses = {};
    m_pausePending.clear();
    m_gateLevel = 0.0;
    m_speechFrames = 0;
    std::fill(m_average.begin(), m_average.end(), 0.0);
    std::fill(m_held.begin(), m_held.end(), 0.0);
    std::fill(m_latest.begin(), m_latest.end(), 0.0);
    m_pep = 0.0;
    m_meanPower = 0.0;
    m_averageSpill[0] = m_averageSpill[1] = 0.0;
    m_measuredAtMs = 0;
    m_events.clear();
    m_peak = m_hopRawPeak = 0.0;
    m_hopPeak = m_hopSum = 0.0;
    m_hopCount = 0;
    m_overloadUntilMs = m_clipUntilMs = 0;
    m_zeroSec = 0.0;
    m_silentSec = 0.0;
    m_sinceEdgeSec = 0.0;
    if (m_keyed && m_fft) {
        buildBaselineFromHistory();
    }
}

void LiveAnalyzer::setKeyed(bool keyed)
{
    if (keyed == m_keyed) {
        return;
    }
    m_keyed = keyed;
    m_sinceEdgeSec = 0.0;
    m_fill = 0;
    m_zeroSec = 0.0;
    m_silentSec = 0.0;
    m_peak = m_hopRawPeak = 0.0;
    m_hopPeak = m_hopSum = 0.0;
    m_hopCount = 0;
    m_pausePending.clear();
    if (!m_fft) {
        return;
    }
    if (keyed) {
        m_pauses = {};
        buildBaselineFromHistory();
    } else {
        std::fill(m_latest.begin(), m_latest.end(), 0.0);
    }
    m_history.clear();
    m_historySamples = 0;
}

void LiveAnalyzer::discontinuity()
{
    m_fill = 0;
    if (!m_keyed) {
        m_history.clear();
        m_historySamples = 0;
    }
}

const std::vector<double>& LiveAnalyzer::transform(std::span<const std::complex<float>> frame)
{
    ++m_transforms;
    m_fft->reset();
    m_fft->accumulate(frame);
    return m_fft->powerSpectrum();
}

void LiveAnalyzer::addToBaseline(Baseline& baseline, const std::vector<double>& power)
{
    if (baseline.mean.empty()) {
        baseline.mean.assign(power.size(), 0.0);
        baseline.peak.assign(power.size(), 0.0);
    }
    ++baseline.frames;
    const double weight = std::max(1.0 / double(baseline.frames), 0.02);
    for (int k = m_regionLow; k <= m_regionHigh; ++k) {
        const std::size_t i = std::size_t(k);
        baseline.mean[i] += (power[i] - baseline.mean[i]) * weight;
        baseline.peak[i] = std::max(baseline.peak[i], power[i]);
    }
}

void LiveAnalyzer::buildBaselineFromHistory()
{
    if (m_config.source != LiveSource::RadioOutput) {
        return;
    }
    std::vector<std::complex<float>> all;
    all.reserve(m_historySamples);
    for (const auto& block : m_history) {
        all.insert(all.end(), block.begin(), block.end());
    }
    const std::size_t drop = std::size_t(kHistoryDropSec * m_config.sampleRateHz);
    const std::size_t usable = all.size() > drop ? all.size() - drop : 0;
    if (usable < std::size_t(m_fftSize) * 4) {
        return;   // keep what the last gap in transmission gave us
    }
    m_unkeyed = {};
    for (std::size_t at = 0; at + std::size_t(m_fftSize) <= usable; at += std::size_t(m_fftSize)) {
        addToBaseline(m_unkeyed, transform({all.data() + at, std::size_t(m_fftSize)}));
    }
}

const LiveAnalyzer::Baseline* LiveAnalyzer::activeBaseline() const
{
    // The operator's own pauses are the better reference: the radio is in the
    // same state as when they speak.
    if (m_pauses.frames >= kPauseFramesNeeded) {
        return &m_pauses;
    }
    return m_unkeyed.frames > 0 ? &m_unkeyed : nullptr;
}

void LiveAnalyzer::push(std::span<const std::complex<float>> samples, std::int64_t nowMs)
{
    if (!m_fft || samples.empty()) {
        return;
    }
    const double seconds = double(samples.size()) / m_config.sampleRateHz;
    m_sinceEdgeSec += seconds;
    m_silentSec = 0.0;

    if (!m_keyed) {
        if (m_config.source != LiveSource::RadioOutput || m_sinceEdgeSec < kUnkeySettleSec) {
            return;
        }
        m_history.emplace_back(samples.begin(), samples.end());
        m_historySamples += samples.size();
        while (double(m_historySamples - m_history.front().size())
               > kHistorySec * m_config.sampleRateHz) {
            m_historySamples -= m_history.front().size();
            m_history.pop_front();
        }
        return;
    }
    if (m_sinceEdgeSec < kSettleSec) {
        return;
    }

    const std::size_t taps = m_channelTaps.size();
    for (const std::complex<float>& s : samples) {
        const double magnitude = double(std::norm(s));
        m_hopRawPeak = std::max(m_hopRawPeak, magnitude);

        const std::complex<float> mixed(std::complex<double>(s) * m_mixer);
        m_mixer *= m_mixerStep;
        m_channelDelay[m_channelPos] = mixed;
        m_channelDelay[m_channelPos + taps] = mixed;
        m_channelPos = (m_channelPos + 1) % taps;
        if (++m_channelPhase >= m_channelDecim) {
            m_channelPhase = 0;
            float re = 0.0f;
            float im = 0.0f;
            const std::complex<float>* x = m_channelDelay.data() + m_channelPos;
            for (std::size_t i = 0; i < taps; ++i) {
                re += x[i].real() * m_channelTaps[i];
                im += x[i].imag() * m_channelTaps[i];
            }
            const double power = double(re) * re + double(im) * im;
            m_hopPeak = std::max(m_hopPeak, power);
            m_hopSum += power;
            ++m_hopCount;
        }

        m_frame[std::size_t(m_fill++)] = s;
        if (m_fill == m_fftSize) {
            processHop(nowMs);
            std::copy(m_frame.begin() + m_hop, m_frame.end(), m_frame.begin());
            m_fill = m_fftSize - m_hop;
        }
    }
    m_mixer /= std::abs(m_mixer);
}

void LiveAnalyzer::noteClipping(std::int64_t nowMs)
{
    if (m_keyed) {
        m_clipUntilMs = nowMs + kConditionHoldMs;
    }
}

void LiveAnalyzer::processHop(std::int64_t nowMs)
{
    m_peak = std::max(m_hopRawPeak, m_peak * fromDb(-20.0 * hopSeconds()));
    if (m_hopRawPeak <= 0.0) {
        m_zeroSec += hopSeconds();
    } else {
        m_zeroSec = 0.0;
        if (m_config.source == LiveSource::RadioOutput
            && toDb(m_hopRawPeak) > kOverloadDbfs) {
            // The receiver bends too, so nothing in this frame is evidence,
            // and bursts from just before it are not worth more.
            m_overloadUntilMs = nowMs + kConditionHoldMs;
            m_events.clear();
            m_fill = 0;
        } else {
            processFrame(nowMs);
        }
    }
    m_hopRawPeak = 0.0;
    m_hopPeak = m_hopSum = 0.0;
    m_hopCount = 0;
}

void LiveAnalyzer::adjacentBand(bool upper, double& lowHz, double& highHz) const
{
    const LivePassband& p = m_config.passband;
    lowHz = upper ? p.highHz + kAdjacentGapHz : p.lowHz - kAdjacentGapHz - kAdjacentWidthHz;
    highHz = lowHz + kAdjacentWidthHz;
}

void LiveAnalyzer::processFrame(std::int64_t nowMs)
{
    const std::vector<double>& power = transform(m_frame);
    const LivePassband& pass = m_config.passband;
    const bool audio = m_config.source == LiveSource::AetherTxOutput;
    const Baseline* base = activeBaseline();

    const double inBand = bandPower(power, pass.lowHz, pass.highHz);
    double gate = inBand;
    double gateFloor = base ? bandPower(base->mean, pass.lowHz, pass.highHz) : 0.0;
    if (pass.mode == LiveMode::Am && !audio) {
        gate = bandPower(power, pass.lowHz, pass.carrierHz - kCarrierNotchHz)
            + bandPower(power, pass.carrierHz + kCarrierNotchHz, pass.highHz);
    }
    m_gateLevel = std::max(gate, m_gateLevel * fromDb(-2.0 * hopSeconds()));

    const bool present = audio ? gate > kAudioGate : gate > 100.0 * gateFloor;
    const bool speech = present && gate > 0.0 && gate >= m_gateLevel * fromDb(-kSpeechRangeDb);

    std::copy(power.begin() + m_regionLow, power.begin() + m_regionHigh + 1,
              m_latest.begin() + m_regionLow);

    if (!speech) {
        if (!audio && m_speechFrames > 0 && gate < m_gateLevel * fromDb(-kPauseRangeDb)) {
            // What is left inside the filter is the operator's own (an AM
            // carrier, breath), so only the noise there belongs to the port.
            std::vector<double> pause = power;
            std::fill(pause.begin() + std::max(bin(pass.lowHz - kEdgeGuardHz), m_regionLow),
                      pause.begin() + std::min(bin(pass.highHz + kEdgeGuardHz), m_regionHigh) + 1,
                      medianInRegion(power));
            m_pausePending.push_back(std::move(pause));
            if (int(m_pausePending.size()) > kPauseDelayFrames) {
                addToBaseline(m_pauses, m_pausePending.front());
                m_pausePending.pop_front();
            }
        }
        return;
    }

    ++m_speechFrames;
    m_measuredAtMs = nowMs;
    const double weight = std::max(1.0 / double(m_speechFrames), hopSeconds() / kAverageSec);
    const double release = fromDb(-3.0 * hopSeconds());
    for (int k = m_regionLow; k <= m_regionHigh; ++k) {
        const std::size_t i = std::size_t(k);
        m_average[i] += (power[i] - m_average[i]) * weight;
        m_held[i] = std::max(power[i], m_held[i] * release);
    }
    m_pep = std::max(m_hopPeak, m_pep * fromDb(-1.0 * hopSeconds()));
    if (m_hopCount > 0) {
        m_meanPower += (m_hopSum / double(m_hopCount) - m_meanPower) * weight;
    }

    const double reference = bandPower(m_average, pass.lowHz, pass.highHz);
    for (int side = 0; side < 2; ++side) {
        double low = 0.0;
        double high = 0.0;
        adjacentBand(side == 1, low, high);
        const double spill = bandPower(power, low, high);
        noteSplatter(side == 1, spill, reference, base, low, high, m_averageSpill[side], nowMs);
        m_averageSpill[side] += (spill - m_averageSpill[side]) * weight;
    }
}

void LiveAnalyzer::noteSplatter(bool upper, double spill, double reference, const Baseline* base,
                                double lowHz, double highHz, double averageSpill,
                                std::int64_t nowMs)
{
    const bool audio = m_config.source == LiveSource::AetherTxOutput;
    if (nowMs < m_overloadUntilMs
        || double(m_speechFrames) * hopSeconds() < kNeededSpeechSec || reference <= 0.0
        || (!base && !audio)) {
        return;
    }
    const double floorPower = base ? bandPower(base->peak, lowHz, highHz) : kAudioFloorPerBin * 300.0;
    if (spill < kEventRatio * averageSpill || spill < kEventRatio * floorPower) {
        return;
    }
    const double level = toDb(spill / reference);
    for (auto it = m_events.rbegin(); it != m_events.rend(); ++it) {
        if (it->upper == upper && nowMs - it->atMs < kEventMergeMs) {
            it->levelDb = std::max(it->levelDb, level);
            return;
        }
    }
    m_events.push_back({nowMs, upper, level});
}

double LiveAnalyzer::medianInRegion(const std::vector<double>& p) const
{
    std::vector<double> sorted(p.begin() + m_regionLow, p.begin() + m_regionHigh + 1);
    const auto middle = sorted.begin() + std::ptrdiff_t(sorted.size() / 2);
    std::nth_element(sorted.begin(), middle, sorted.end());
    return *middle;
}

SpillSide LiveAnalyzer::measureSide(bool upper, const Baseline& base, double reference100,
                                    double inBand) const
{
    SpillSide out;
    const LivePassband& pass = m_config.passband;
    const double enbw = m_fft->window().enbwBins;
    const int width = std::max(1, int(std::lround(kResolutionHz / m_binHz)));

    // A bin where the port was already busy says nothing about this station,
    // whether it was busy before the over or in a pause: the other operator
    // may pause at the same moment.
    const double quiet = medianInRegion(base.mean);
    const double quietBefore = m_unkeyed.frames > 0 ? medianInRegion(m_unkeyed.mean) : 0.0;
    const auto busy = [&](int k) {
        const std::size_t i = std::size_t(k);
        return base.mean[i] > 10.0 * quiet
            || (m_unkeyed.frames > 0 && m_unkeyed.mean[i] > 10.0 * quietBefore);
    };

    const double edge = upper ? pass.highHz : pass.lowHz;
    const double nearHz = upper ? edge + kEdgeGuardHz : edge - kEdgeGuardHz - kShoulderHz;
    const int first = std::max(bin(nearHz), m_regionLow);
    const int last = std::min(bin(nearHz + kShoulderHz), m_regionHigh);
    double best = 0.0;
    double floorPower = 0.0;
    int at = -1;
    for (int k = first; k + width - 1 <= last; ++k) {
        double signal = 0.0;
        double noise = 0.0;
        bool skip = false;
        for (int j = k; j < k + width; ++j) {
            signal += m_average[std::size_t(j)];
            noise += base.mean[std::size_t(j)];
            skip = skip || busy(j);
        }
        if (skip) {
            out.otherSignals = true;
            continue;
        }
        floorPower = std::max(floorPower, noise);
        // 3 dB over the floor before a level is called measured.
        if (signal > 2.0 * noise && signal - noise > best) {
            best = signal - noise;
            at = k + width / 2;
        }
        out.valid = true;
    }
    if (!out.valid) {
        return out;
    }
    out.limitedByFloor = at < 0;
    out.shoulderDb = toDb((at < 0 ? floorPower : best) / enbw / reference100);
    out.shoulderHz = at < 0 ? edge - pass.carrierHz
                            : double(at - m_fftSize / 2) * m_binHz - pass.carrierHz;

    adjacentBand(upper, out.adjacentLowHz, out.adjacentHighHz);
    double signal = 0.0;
    double noise = 0.0;
    for (int k = std::max(bin(out.adjacentLowHz), m_regionLow);
         k <= std::min(bin(out.adjacentHighHz), m_regionHigh); ++k) {
        if (busy(k)) {
            out.otherSignals = true;
            continue;
        }
        signal += m_average[std::size_t(k)];
        noise += base.mean[std::size_t(k)];
    }
    const bool adjacentLimited = signal <= 2.0 * noise;
    out.adjacentValid = noise > 0.0;
    out.adjacentDb = toDb((adjacentLimited ? std::max(signal, noise) : signal - noise) / enbw / inBand);
    out.adjacentLowHz -= pass.carrierHz;
    out.adjacentHighHz -= pass.carrierHz;
    return out;
}

void LiveAnalyzer::fillFigures(LiveSnapshot& out, const Baseline& base) const
{
    const LivePassband& pass = m_config.passband;
    const double enbw = m_fft->window().enbwBins;
    const double reference100 = fromDb(out.referenceDbfs);
    const double inBand = std::max(bandPower(m_average, pass.lowHz, pass.highHz)
                                       - bandPower(base.mean, pass.lowHz, pass.highHz), kTiny);

    // Signed differences, so noise averages out instead of adding up.
    double total = 0.0;
    for (int k = m_regionLow; k <= m_regionHigh; ++k) {
        total += m_average[std::size_t(k)] - base.mean[std::size_t(k)];
    }
    const auto crossing = [&](int from, int step) {
        double sum = 0.0;
        int k = from;
        for (; k >= m_regionLow && k <= m_regionHigh; k += step) {
            sum += m_average[std::size_t(k)] - base.mean[std::size_t(k)];
            if (sum >= 0.005 * total) {
                break;
            }
        }
        return double(k - m_fftSize / 2) * m_binHz - pass.carrierHz;
    };
    out.occupiedLowHz = crossing(m_regionLow, 1);
    out.occupiedHighHz = crossing(m_regionHigh, -1);

    out.noiseFloorDb = toDb(medianInRegion(base.mean) * (kResolutionHz / m_binHz) / enbw / reference100);

    out.lower = measureSide(false, base, reference100, inBand);
    out.upper = measureSide(true, base, reference100, inBand);

    out.powerValid = pass.mode != LiveMode::Fm && pass.mode != LiveMode::Digital;
    out.pepDbfs = toDb(m_pep);
    out.averageDbfs = toDb(m_meanPower);
    out.peakToAverageDb = out.pepDbfs - out.averageDbfs;
    out.measuredAtMs = m_measuredAtMs;
    out.figuresValid = true;
}

void LiveAnalyzer::snapshot(std::int64_t nowMs, double elapsedSec, LiveSnapshot& out)
{
    out = {};
    out.sequence = ++m_sequence;
    out.source = m_config.source;
    out.mode = m_config.passband.mode;
    out.keyed = m_keyed;
    m_silentSec = m_keyed ? m_silentSec + elapsedSec : 0.0;
    out.neededSeconds = kNeededSpeechSec;
    if (!m_fft) {
        out.reason = "Nothing to measure";
        return;
    }
    const LivePassband& pass = m_config.passband;
    const bool audio = m_config.source == LiveSource::AetherTxOutput;
    out.filterLowHz = pass.lowHz - pass.carrierHz;
    out.filterHighHz = pass.highHz - pass.carrierHz;
    out.speechSeconds = double(m_speechFrames) * hopSeconds();
    out.peakDbfs = toDb(m_peak);
    out.clipping = audio && m_keyed && nowMs < m_clipUntilMs;

    std::erase_if(m_events, [&](const SplatterEvent& e) { return nowMs - e.atMs > kEventHoldMs; });
    out.events = m_events;

    Baseline audioFloor;
    const Baseline* base = activeBaseline();
    if (audio) {
        audioFloor.mean.assign(std::size_t(m_fftSize), kAudioFloorPerBin);
        audioFloor.peak = audioFloor.mean;
        audioFloor.frames = 1;
        base = &audioFloor;
    }

    // Reference: the strongest 100 Hz of the passband. Before there is an
    // average, the newest frame sets the scale so the picture can move.
    const double enbw = m_fft->window().enbwBins;
    const int width = std::max(1, int(std::lround(kResolutionHz / m_binHz)));
    const std::vector<double>& scale = m_speechFrames > 0 ? m_average : m_latest;
    double reference = 0.0;
    for (int k = bin(pass.lowHz); k + width - 1 <= bin(pass.highHz); ++k) {
        double sum = 0.0;
        for (int j = k; j < k + width; ++j) {
            sum += scale[std::size_t(j)];
        }
        reference = std::max(reference, sum / enbw);
    }
    out.referenceDbfs = toDb(reference);

    const int count = m_regionHigh - m_regionLow + 1;
    const int step = std::max(1, (count + kPlotPoints - 1) / kPlotPoints);
    const int points = count / step;
    out.startHz = (double(m_regionLow - m_fftSize / 2) + 0.5 * double(step - 1)) * m_binHz
        - pass.carrierHz;
    out.stepHz = double(step) * m_binHz;
    const double toRbw = (kResolutionHz / m_binHz) / enbw;
    if (int(m_shown.size()) != points) {
        m_shown.assign(std::size_t(points), -200.0f);
    }
    const auto trace = [&](const std::vector<double>& p, std::vector<float>& into) {
        into.resize(std::size_t(points));
        for (int i = 0; i < points; ++i) {
            double sum = 0.0;
            for (int j = 0; j < step; ++j) {
                sum += p[std::size_t(m_regionLow + i * step + j)];
            }
            into[std::size_t(i)] = float(toDb(sum / double(step) * toRbw / std::max(reference, kTiny)));
        }
    };
    if (reference > 0.0) {
        trace(m_latest, out.currentDb);
        const float fall = float(30.0 * elapsedSec);
        for (int i = 0; i < points; ++i) {
            float& shown = m_shown[std::size_t(i)];
            shown = std::max({out.currentDb[std::size_t(i)], shown - fall, -200.0f});
            out.currentDb[std::size_t(i)] = shown;
        }
        if (m_speechFrames > 0) {
            trace(m_average, out.averageDb);
            trace(m_held, out.heldDb);
        }
        if (base) {
            trace(base->mean, out.baselineDb);
        }
    }

    const bool enough = out.speechSeconds >= kNeededSpeechSec;
    const double range = base && reference > 0.0
        ? toDb(reference / std::max(bandPower(base->mean, pass.lowHz, pass.highHz)
                                        * kResolutionHz / (pass.highHz - pass.lowHz), kTiny))
        : 0.0;
    if (m_keyed && m_silentSec >= 0.5) {
        out.state = LiveState::NoSignal;
        out.reason = audio ? "No audio is leaving AetherTX. Another program may be supplying the transmit audio"
                           : "The feedback stream has stopped arriving";
        return;
    }
    if (m_keyed && m_zeroSec >= 0.5) {
        out.state = LiveState::NoSignal;
        out.reason = audio ? "No audio is leaving AetherTX"
                           : "The feedback receiver delivers only zeros while you transmit. This radio "
                             "may mute that port on transmit: choose another receiver";
        return;
    }
    if (m_keyed && nowMs < m_overloadUntilMs) {
        out.state = LiveState::Overloaded;
        out.reason = "The feedback receiver is overloaded, so what you see may be the receiver's own "
                     "distortion. Add attenuation";
        return;
    }
    if (!enough) {
        out.state = m_keyed ? LiveState::Collecting : LiveState::Idle;
        out.reason = !m_keyed ? "Transmit as usual to measure your signal"
            : m_speechFrames == 0 && !audio && m_sinceEdgeSec > 3.0
            ? "No signal recognized yet. Check the feedback level"
            : "Collecting speech";
        return;
    }
    if (!base) {
        out.state = LiveState::NoBaseline;
        out.reason = "Pause for a second, so other signals on this port can be told from yours";
        return;
    }
    if (!audio && range < kMinRangeDb) {
        out.state = LiveState::TooLow;
        out.reason = "The feedback is too weak to judge: less than 30 dB above the noise. "
                     "Use less attenuation";
        return;
    }
    out.state = m_keyed ? LiveState::Valid : LiveState::Held;
    fillFigures(out, *base);
    if (!audio && m_keyed && out.peakDbfs > kCautionDbfs) {
        out.reason = "High feedback level. Check with 10 dB more attenuation: every level must stay "
                     "the same relative to your signal";
    }
}

}  // namespace AetherSDR::txlin
