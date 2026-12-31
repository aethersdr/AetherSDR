#include "core/DiversitySteering.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>

namespace AetherSDR {

namespace {
constexpr double kPi = std::numbers::pi;
constexpr double kTransitionHz = 400.0;  // filter skirt
constexpr int kPhaseSteps = 72;
constexpr double kStepSeconds = 0.02;    // short enough to fall inside a pause
constexpr std::size_t kHistory = 150;    // 3 s of steps
constexpr std::size_t kLeastHistory = 50;

double quantile(std::vector<double> values, double q)
{
    const auto at = values.begin() + static_cast<std::ptrdiff_t>(q * (values.size() - 1));
    std::nth_element(values.begin(), at, values.end());
    return *at;
}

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
    m_history.clear();
    for (Channel* channel : {&m_wanted, &m_interference}) {
        channel->a.clear();
        channel->b.clear();
        channel->stats = {};
        channel->step = {};
        channel->stepCount = 0;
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
        channel.step.aa += std::norm(a);
        channel.step.bb += std::norm(b);
        channel.step.ab += a * std::conj(b);
        ++channel.stepCount;
    }
}

void DiversitySteering::process(const std::complex<float>* a, const std::complex<float>* b,
                                std::size_t count)
{
    if (m_held) {
        return;
    }
    // Never more than one step at a time, so a pause is not averaged away.
    const auto most = static_cast<std::size_t>(kStepSeconds * m_sampleRate);
    for (; count > most; count -= most, a += most, b += most) {
        process(a, b, most);
    }
    if (count == 0) {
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
    if (m_wanted.stepCount * m_step >= most) {
        remember();
    }
}

void DiversitySteering::remember()
{
    const auto mean = [](const Channel& channel) {
        const double n = channel.stepCount;
        return Stats{channel.step.aa / n, channel.step.bb / n, channel.step.ab / n};
    };
    m_history.push_back({mean(m_wanted), mean(m_interference)});
    if (m_history.size() > kHistory) {
        m_history.pop_front();
    }
    for (Channel* channel : {&m_wanted, &m_interference}) {
        channel->step = {};
        channel->stepCount = 0;
    }
}

std::optional<DiversitySteering::Disturbance> DiversitySteering::disturbance() const
{
    if (m_history.size() < kLeastHistory) {
        return std::nullopt;
    }
    // With the neighbor nulled in each step by its own direction, what is left
    // in the passband is the wanted signal and noise: low means a pause.
    std::vector<double> left;
    std::vector<double> neighbor;
    for (const Step& s : m_history) {
        const std::complex<double> toward =
            s.neighbor.bb > 0.0 ? s.neighbor.ab / s.neighbor.bb : std::complex<double>{};
        left.push_back(s.wanted.power(-toward) / (1.0 + std::norm(toward)));
        neighbor.push_back(s.neighbor.aa + s.neighbor.bb);
    }
    // Only while the neighbor talks: in his pauses he has no direction.
    const double talking = 0.5 * std::accumulate(neighbor.begin(), neighbor.end(), 0.0)
        / static_cast<double>(neighbor.size());
    std::vector<double> leftTalking;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (neighbor[i] > talking) {
            leftTalking.push_back(left[i]);
        }
    }
    const double pause = leftTalking.empty() ? 0.0 : quantile(leftTalking, 0.2);
    const double quiet = quantile(neighbor, 0.2);
    std::vector<double> quietA;
    std::vector<double> quietB;
    for (std::size_t i = 0; i < m_history.size(); ++i) {
        if (neighbor[i] <= quiet) {
            quietA.push_back(m_history[i].wanted.aa);
            quietB.push_back(m_history[i].wanted.bb);
        }
    }
    Disturbance d{0.0, quantile(quietA, 0.1), quantile(quietB, 0.1)};
    double disturbed = 0.0;
    double loud = 0.0;
    for (std::size_t i = 0; i < m_history.size(); ++i) {
        if (neighbor[i] > talking && left[i] <= pause) {
            const Stats& wanted = m_history[i].wanted;
            disturbed += wanted.aa + wanted.bb - d.noiseA - d.noiseB;
            loud += neighbor[i];
        }
    }
    if (loud > 0.0) {
        d.share = std::max(0.0, disturbed / loud);
    }
    return d;
}

double DiversitySteering::ratio(std::complex<double> weight, const Disturbance& d) const
{
    // Statistics are sums over the same number of samples, the noise is a mean.
    const double samples = m_sampleRate / static_cast<double>(m_step)
        * m_memorySeconds * (1.0 - std::exp(-m_seconds / m_memorySeconds));
    const double noise = samples * (d.noiseA + std::norm(weight) * d.noiseB);
    return m_wanted.stats.power(weight)
        / (d.share * m_interference.stats.power(weight) + noise + 1e-30);
}

std::optional<double> DiversitySteering::splatterShare() const
{
    const std::optional<Disturbance> d = disturbance();
    return d ? std::optional<double>(d->share) : std::nullopt;
}

std::optional<double> DiversitySteering::escOffset(const std::array<double, 3>& power) const
{
    // Over the whole history, so that a pause can't decide it.
    Stats s;
    for (const Step& step : m_history) {
        s.aa += step.wanted.aa;
        s.bb += step.wanted.bb;
        s.ab += step.wanted.ab;
    }
    if (m_held || m_history.size() < kLeastHistory || std::norm(s.ab) < 0.25 * s.aa * s.bb) {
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
    const std::optional<Disturbance> d = disturbance();
    if (!d) {
        return std::nullopt;
    }
    // Search the settings the radio has, coarse and then finer around the best.
    // The unlimited optimum has a closed form, but not within the gain limit.
    double bestAngle = 0.0;
    double bestGain = 0.0;
    double best = ratio(0.0, *d);
    const auto look = [&](double angle, double size) {
        size = std::clamp(size, 0.0, kMaxGain);
        const double r = ratio(std::polar(size, angle), *d);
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
        10.0 * std::log10(best / ratio(std::polar(gain, offsetRad - phaseRad), *d));
    if (!(improvement >= m_deadBandDb)) {
        return std::nullopt;
    }
    return Setting{wrap(offsetRad - bestAngle), bestGain, improvement};
}

} // namespace AetherSDR
