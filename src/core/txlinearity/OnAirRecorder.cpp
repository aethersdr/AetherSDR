#include "OnAirRecorder.h"

#include "TxLinearityTypes.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace AetherSDR::txlin {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr std::size_t kMaxFrames = std::size_t(OnAirRecorder::kRate) * OnAirRecorder::kMaxSeconds;
constexpr std::size_t kChannelTaps = 511;
constexpr double kMarginHz = 100.0;       // wider than the transmit filter on each side
constexpr double kWidestHz = 10000.0;     // what the decimator leaves whole
constexpr double kDeemphasisHz = 300.0;   // narrow FM: 6 dB an octave from here
constexpr std::size_t kLevelBlock = 480;  // 20 ms
constexpr std::size_t kEnvelopeBlock = 120;                        // 5 ms
constexpr std::size_t kMostDelay = OnAirRecorder::kRate;           // 1 s
constexpr int kSwitchingBlocks = 4;       // a click when the radio changes over is no overload
constexpr double kSureOfDelay = 0.6;      // correlation

double blackman(std::size_t i, std::size_t count)
{
    const double x = 2.0 * kPi * double(i) / double(count - 1);
    return 0.42 - 0.5 * std::cos(x) + 0.08 * std::cos(2.0 * x);
}

double sinc(double x)
{
    return std::abs(x) < 1e-9 ? 1.0 : std::sin(kPi * x) / (kPi * x);
}

double rms(std::span<const float> x)
{
    double sum = 0.0;
    for (float v : x) { sum += double(v) * double(v); }
    return x.empty() ? 0.0 : std::sqrt(sum / double(x.size()));
}

// Mean magnitude of each 5 ms.
template <typename At>
std::vector<double> envelope(std::size_t frames, const At& at)
{
    std::vector<double> out(frames / kEnvelopeBlock);
    for (std::size_t b = 0; b < out.size(); ++b) {
        for (std::size_t i = 0; i < kEnvelopeBlock; ++i) {
            out[b] += std::abs(at(b * kEnvelopeBlock + i));
        }
    }
    return out;
}

}  // namespace

void OnAirRecorder::start(std::int64_t nowMs)
{
    *this = OnAirRecorder{};
    m_startMs = nowMs;
    m_recording = true;
}

void OnAirRecorder::configure(const Signal& signal, int rate)
{
    const bool sameFilter = m_signal && m_signal->passband.mode == signal.passband.mode && m_rate == rate
        && m_signal->passband.lowHz - m_signal->passband.carrierHz == signal.passband.lowHz - signal.passband.carrierHz
        && m_signal->passband.highHz - m_signal->passband.carrierHz == signal.passband.highHz - signal.passband.carrierHz;
    m_signal = signal;
    m_turn = std::polar(1.0, -2.0 * kPi * signal.passband.carrierHz / rate);
    if (sameFilter) {
        return;   // only retuned: the oscillator goes on from its phase
    }
    m_rate = rate;
    m_step = rate / kRate;
    m_anchored = false;

    // Whole to 10 kHz, gone from 14 kHz, where the lower rate folds.
    const std::size_t taps = std::size_t(m_step) * 33 + 1;
    m_decimator.assign(taps, 0.0f);
    double sum = 0.0;
    for (std::size_t i = 0; i < taps; ++i) {
        const double t = double(i) - double(taps - 1) / 2.0;
        const double v = sinc(2.0 * 12000.0 / rate * t) * blackman(i, taps);
        m_decimator[i] = float(v);
        sum += v;
    }
    for (float& v : m_decimator) { v = float(v / sum); }

    double low = signal.passband.lowHz - signal.passband.carrierHz - kMarginHz;
    double high = signal.passband.highHz - signal.passband.carrierHz + kMarginHz;
    if (signal.passband.mode == LiveMode::Voice || signal.passband.mode == LiveMode::Digital) {
        // Never across the carrier: that is the other sideband.
        if (high - kMarginHz > 0.0) { low = std::max(0.0, low); } else { high = std::min(0.0, high); }
    }
    low = std::max(low, -kWidestHz);
    high = std::min(high, kWidestHz);
    const double center = (low + high) / 2.0;
    const double width = std::max(200.0, high - low);
    m_channel.assign(kChannelTaps, {});
    for (std::size_t i = 0; i < kChannelTaps; ++i) {
        const double t = double(i) - double(kChannelTaps - 1) / 2.0;
        const double v = width / kRate * sinc(width / kRate * t) * blackman(i, kChannelTaps);
        // Reversed, so that it runs along the window.
        // The side lobes are negative, which std::polar() takes for no magnitude.
        m_channel[kChannelTaps - 1 - i] =
            std::complex<float>(v * std::polar(1.0, 2.0 * kPi * center / kRate * t));
    }
}

void OnAirRecorder::anchor(std::int64_t nowMs, std::size_t frames)
{
    m_input.assign(m_decimator.size() - 1, {});
    m_window.assign(2 * kChannelTaps, {});
    m_at = 0;
    m_phase = 0;
    m_last = {};
    const std::int64_t end = std::max<std::int64_t>(0, nowMs - m_startMs) * kRate / 1000;
    const std::size_t first = std::size_t(std::max<std::int64_t>(0, end - std::int64_t(frames)));
    const std::size_t from = std::min(kMaxFrames, std::max(m_audio.size(), first));
    m_audio.resize(from, 0.0f);
    m_level.resize(from, 0.0f);
    m_anchored = true;
}

void OnAirRecorder::feed(std::span<const float> iq, int rate, double fullScale, std::int64_t nowMs,
                         const std::optional<Signal>& signal)
{
    if (!m_recording || m_audio.size() >= kMaxFrames) {
        return;
    }
    if (!signal || !hears(signal->passband.mode) || rate < kRate || rate % kRate != 0 || fullScale <= 0.0) {
        m_anchored = false;
        return;
    }
    if (m_signal != signal || m_rate != rate) {
        configure(*signal, rate);
    }
    const std::size_t count = iq.size() / 2;
    if (!m_anchored) {
        anchor(nowMs, count / std::size_t(m_step));
    }

    const double limit = std::pow(10.0, kFeedbackOverloadDbfs / 20.0);
    bool overloaded = false;
    for (std::size_t i = 0; i < count; ++i) {
        const std::complex<double> z{double(iq[2 * i]) / fullScale, double(iq[2 * i + 1]) / fullScale};
        overloaded = overloaded || std::norm(z) > limit * limit;
        m_input.push_back(std::complex<float>(z * m_oscillator));
        m_oscillator *= m_turn;
    }
    m_oscillator /= std::abs(m_oscillator);
    m_overloadedBlocks += overloaded ? 1 : 0;

    const std::size_t taps = m_decimator.size();
    std::size_t at = std::size_t(m_phase);
    for (; at + taps <= m_input.size(); at += std::size_t(m_step)) {
        float re = 0.0f;
        float im = 0.0f;
        for (std::size_t k = 0; k < taps; ++k) {
            re += m_decimator[k] * m_input[at + k].real();
            im += m_decimator[k] * m_input[at + k].imag();
        }
        demodulate({re, im});
    }
    const std::size_t used = std::min(at, m_input.size());
    m_input.erase(m_input.begin(), m_input.begin() + std::ptrdiff_t(used));
    m_phase = int(at - used);
}

void OnAirRecorder::demodulate(std::complex<float> z)
{
    if (m_audio.size() >= kMaxFrames) {
        return;
    }
    m_window[m_at] = m_window[m_at + kChannelTaps] = z;
    m_at = (m_at + 1) % kChannelTaps;
    const std::complex<float>* x = m_window.data() + m_at;   // oldest first
    float re = 0.0f;
    float im = 0.0f;
    for (std::size_t k = 0; k < kChannelTaps; ++k) {
        re += m_channel[k].real() * x[k].real() - m_channel[k].imag() * x[k].imag();
        im += m_channel[k].real() * x[k].imag() + m_channel[k].imag() * x[k].real();
    }
    const std::complex<float> y{re, im};
    switch (m_signal->passband.mode) {
    case LiveMode::Am:
        m_audio.push_back(std::abs(y));
        m_level.push_back(std::abs(y));
        break;
    case LiveMode::Fm:
        m_audio.push_back(float(double(std::arg(y * std::conj(m_last))) * kRate
                                / (2.0 * kPi * std::max(500.0, m_signal->fmDeviationHz))));
        m_level.push_back(std::abs(y));
        break;
    default:
        m_audio.push_back(re);
        m_level.push_back(-1.0f);
        break;
    }
    m_last = y;
}

// AM and FM are only audio while there is a carrier; without one they are a
// thump or a roar.
void OnAirRecorder::clearGaps()
{
    std::vector<double> level((m_level.size() + kLevelBlock - 1) / kLevelBlock);
    for (std::size_t i = 0; i < m_level.size(); ++i) {
        level[i / kLevelBlock] += std::max(0.0, double(m_level[i])) / double(kLevelBlock);
    }
    if (level.empty()) {
        return;
    }
    std::vector<double> sorted = level;
    std::ranges::sort(sorted);
    const double loud = sorted[(sorted.size() - 1) * 9 / 10];
    if (loud <= 0.0) {
        return;   // SSB throughout
    }
    const bool am = m_signal && m_signal->passband.mode == LiveMode::Am;
    const double follow = 1.0 - std::exp(-2.0 * kPi * 3.0 / kRate);
    const double soften = 1.0 - std::exp(-2.0 * kPi * kDeemphasisHz / kRate);
    double carrier = 0.0;
    double smooth = 0.0;
    double open = 0.0;
    for (std::size_t i = 0; i < m_audio.size(); ++i) {
        const std::size_t b = i / kLevelBlock;
        const auto there = [&](std::size_t block) { return block < level.size() && level[block] > 0.25 * loud; };
        // Not its first and last stretch, where it comes and goes: a block may
        // hold only part of it.
        const bool on = b > 1 && there(b - 2) && there(b - 1) && there(b) && there(b + 1) && there(b + 2);
        if (!on && open <= 0.0) {
            carrier = level[b];
            smooth = 0.0;
            m_audio[i] = 0.0f;
            continue;
        }
        open = std::clamp(open + (on ? 1.0 : -1.0) / 240.0, 0.0, 1.0);   // 10 ms
        double v = double(m_audio[i]);
        if (am) {
            carrier += follow * (v - carrier);
            v = v / std::max(carrier, 0.25 * loud) - 1.0;
        } else {
            smooth += soften * (v - smooth);
            v = smooth;
        }
        m_audio[i] = float(v * open);
    }
}

std::size_t OnAirRecorder::delayBehind(std::span<const std::int16_t> chain) const
{
    const auto sent = envelope(chain.size() / 2, [&](std::size_t i) { return double(chain[2 * i]); });
    const auto heard = envelope(m_audio.size(), [&](std::size_t i) { return double(m_audio[i]); });
    double best = kSureOfDelay;
    std::size_t delay = 0;
    for (std::size_t lag = 0; lag <= kMostDelay / kEnvelopeBlock && lag < heard.size(); ++lag) {
        const std::size_t n = std::min(sent.size(), heard.size() - lag);
        if (n < 100) {
            break;   // half a second to compare
        }
        double a = 0.0, b = 0.0, aa = 0.0, bb = 0.0, ab = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double x = sent[i];
            const double y = heard[i + lag];
            a += x; b += y; aa += x * x; bb += y * y; ab += x * y;
        }
        const double spread = (aa - a * a / double(n)) * (bb - b * b / double(n));
        const double match = spread > 0.0 ? (ab - a * b / double(n)) / std::sqrt(spread) : 0.0;
        if (match > best) {
            best = match;
            delay = lag * kEnvelopeBlock;
        }
    }
    return delay;
}

OnAirTake OnAirRecorder::finish(std::span<const std::int16_t> chain)
{
    OnAirTake take;
    if (!std::exchange(m_recording, false)) {
        return take;
    }
    take.overloaded = m_overloadedBlocks > kSwitchingBlocks;
    clearGaps();
    const std::size_t delay = delayBehind(chain);
    m_audio.erase(m_audio.begin(), m_audio.begin() + std::ptrdiff_t(std::min(delay, m_audio.size())));
    if (m_endMs >= 0) {
        // Without a measured delay the last words may still be on their way.
        const std::int64_t after = delay > 0 ? 0 : kRate / 4;
        const auto end = std::size_t(std::max<std::int64_t>(0, m_endMs - m_startMs) * kRate / 1000 + after);
        m_audio.resize(std::min(m_audio.size(), end));
    }
    const auto peakAt = std::ranges::max_element(m_audio, {}, [](float v) { return std::abs(v); });
    const double peak = peakAt == m_audio.end() ? 0.0 : std::abs(double(*peakAt));
    const double level = rms(m_audio);
    if (peak > 0.0 && level > 0.0) {
        std::vector<float> sent(std::min(chain.size() / 2, m_audio.size()));
        for (std::size_t i = 0; i < sent.size(); ++i) { sent[i] = float(chain[2 * i]) / 32768.0f; }
        const double wanted = rms(sent);
        const double fullest = 0.97 / peak;
        const double gain = wanted > 1e-4 ? std::min(wanted / level, fullest) : 0.5 / peak;
        take.stereo.reserve(2 * m_audio.size());
        for (float v : m_audio) {
            const auto s = std::int16_t(std::lround(std::clamp(double(v) * gain, -1.0, 1.0) * 32767.0));
            take.stereo.insert(take.stereo.end(), {s, s});
        }
    }
    m_audio = {};
    m_level = {};
    return take;
}

}  // namespace AetherSDR::txlin
