#include "core/DiversitySteering.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR {

namespace {
constexpr double kPi = std::numbers::pi;
constexpr double kTransitionHz = 400.0;  // filter skirt
constexpr int kPhaseSteps = 72;

double wrap(double phase)
{
    phase = std::fmod(phase, 2.0 * kPi);
    return phase < 0.0 ? phase + 2.0 * kPi : phase;
}
} // namespace

double DiversitySteering::Stats::power(std::complex<double> weight) const
{
    // |a + w b|^2
    return aa + std::norm(weight) * bb + 2.0 * std::real(std::conj(weight) * ab);
}

DiversitySteering::DiversitySteering(double sampleRate, Band wanted, Band interference)
    : m_sampleRate(sampleRate)
{
    const double widest = std::max(wanted.highHz - wanted.lowHz,
                                   interference.highHz - interference.lowHz);
    m_step = std::max<std::size_t>(
        1, static_cast<std::size_t>(sampleRate / (widest + 2.0 * kTransitionHz)));
    m_wanted = makeChannel(wanted);
    m_interference = makeChannel(interference);
}

DiversitySteering::Channel DiversitySteering::makeChannel(Band band) const
{
    // Blackman-windowed low-pass, shifted to the band's center.
    const int count = static_cast<int>(5.5 * m_sampleRate / kTransitionHz) | 1;
    const double center = 0.5 * (band.lowHz + band.highHz) / m_sampleRate;
    const double half = 0.5 * (band.highHz - band.lowHz) / m_sampleRate;
    Channel channel;
    channel.taps.resize(count);
    for (int i = 0; i < count; ++i) {
        const double t = i - (count - 1) / 2;
        const double u = 2.0 * kPi * i / (count - 1);
        const double window = 0.42 - 0.5 * std::cos(u) + 0.08 * std::cos(2.0 * u);
        const double sinc = t == 0.0 ? 2.0 * half : std::sin(2.0 * kPi * half * t) / (kPi * t);
        channel.taps[i] = std::polar(window * sinc, 2.0 * kPi * center * t);
    }
    return channel;
}

void DiversitySteering::setMemory(double seconds)
{
    m_memorySeconds = std::max(0.02, seconds);
}

void DiversitySteering::setHeld(bool held)
{
    if (held != m_held) {
        m_held = held;
        reset();
    }
}

void DiversitySteering::reset()
{
    m_seconds = 0.0;
    m_phase = 0;
    for (Channel* channel : {&m_wanted, &m_interference}) {
        channel->a.clear();
        channel->b.clear();
        channel->stats = {};
    }
}

void DiversitySteering::run(Channel& channel, double keep) const
{
    const std::size_t count = channel.taps.size();
    std::size_t at = m_phase;
    for (; at + count <= channel.a.size(); at += m_step) {
        std::complex<double> a;
        std::complex<double> b;
        for (std::size_t i = 0; i < count; ++i) {
            const std::complex<double> tap = channel.taps[count - 1 - i];
            a += tap * channel.a[at + i];
            b += tap * channel.b[at + i];
        }
        Stats& s = channel.stats;
        s.aa = keep * s.aa + std::norm(a);
        s.bb = keep * s.bb + std::norm(b);
        s.ab = keep * s.ab + a * std::conj(b);
    }
}

void DiversitySteering::process(const std::complex<float>* a, const std::complex<float>* b,
                                std::size_t count)
{
    if (m_held || count == 0) {
        return;
    }
    const double keep = std::exp(-static_cast<double>(m_step) / (m_sampleRate * m_memorySeconds));
    for (Channel* channel : {&m_wanted, &m_interference}) {
        channel->a.insert(channel->a.end(), a, a + count);
        channel->b.insert(channel->b.end(), b, b + count);
        run(*channel, keep);
    }
    // Both channels have the same number of taps, so they advance together.
    const std::size_t have = m_wanted.a.size();
    const std::size_t taps = m_wanted.taps.size();
    if (have >= m_phase + taps) {
        m_phase += ((have - m_phase - taps) / m_step + 1) * m_step;
    }
    const std::size_t drop = std::min(m_phase, have);
    for (Channel* channel : {&m_wanted, &m_interference}) {
        channel->a.erase(channel->a.begin(), channel->a.begin() + static_cast<std::ptrdiff_t>(drop));
        channel->b.erase(channel->b.begin(), channel->b.begin() + static_cast<std::ptrdiff_t>(drop));
    }
    m_phase -= drop;
    m_seconds += count / m_sampleRate;
}

double DiversitySteering::ratio(std::complex<double> weight) const
{
    // The floor stands for noise the interference band doesn't show, and keeps
    // a perfect null from counting as infinitely good.
    const Stats& n = m_interference.stats;
    return m_wanted.stats.power(weight) / (n.power(weight) + 1e-4 * (n.aa + std::norm(weight) * n.bb));
}

std::optional<double> DiversitySteering::escOffset(const std::array<double, 3>& power) const
{
    const Stats& s = m_wanted.stats;
    if (m_held || m_seconds < m_memorySeconds || std::norm(s.ab) < 0.25 * s.aa * s.bb) {
        return std::nullopt;  // the antennas share too little to compare
    }
    std::complex<double> sum;
    for (std::size_t i = 0; i < power.size(); ++i) {
        sum += std::polar(power[i], 2.0 * kPi * static_cast<double>(i) / 3.0);
    }
    const double mean = (power[0] + power[1] + power[2]) / 3.0;
    if (std::abs(sum) < 0.05 * mean) {
        return std::nullopt;  // turning the phase made no difference
    }
    return wrap(std::arg(sum) + std::arg(s.ab));
}

std::optional<DiversitySteering::Setting> DiversitySteering::advise(double offsetRad, double phaseRad,
                                                                    double gain) const
{
    const Stats& s = m_wanted.stats;
    const Stats& n = m_interference.stats;
    if (m_held || m_seconds < m_memorySeconds || s.aa <= 0.0 || n.aa <= 0.0 || n.bb <= 0.0) {
        return std::nullopt;
    }
    // Search the settings the radio has, coarse and then finer around the best.
    // The unlimited optimum has a closed form, but not within the gain limit.
    double bestAngle = 0.0;
    double bestGain = 0.0;
    double best = ratio(0.0);
    const auto look = [&](double angle, double size) {
        size = std::clamp(size, 0.0, kMaxGain);
        const double r = ratio(std::polar(size, angle));
        if (r > best) {
            best = r;
            bestAngle = angle;
            bestGain = size;
        }
    };
    double angleStep = 2.0 * kPi / kPhaseSteps;
    double gainStep = 0.1;
    for (int i = 0; i < kPhaseSteps; ++i) {
        for (int k = 1; k * gainStep <= kMaxGain + 1e-9; ++k) {
            look(i * angleStep, k * gainStep);
        }
    }
    for (int round = 0; round < 10; ++round) {
        angleStep *= 0.5;
        gainStep *= 0.5;
        const double angle = bestAngle;
        const double size = bestGain;
        for (int i = -2; i <= 2; ++i) {
            for (int k = -2; k <= 2; ++k) {
                look(angle + i * angleStep, size + k * gainStep);
            }
        }
    }
    const double improvement =
        10.0 * std::log10(best / ratio(std::polar(gain, offsetRad - phaseRad)));
    if (!(improvement >= m_deadBandDb)) {
        return std::nullopt;
    }
    return Setting{wrap(offsetRad - bestAngle), bestGain, improvement};
}

} // namespace AetherSDR
