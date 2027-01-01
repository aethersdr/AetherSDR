#include "core/DiversitySteering.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <utility>

namespace AetherSDR {

namespace {
constexpr double kPi = std::numbers::pi;
constexpr int kPhaseSteps = 72;
constexpr double kStepSeconds = 0.02;    // short enough to fall inside a pause
constexpr std::size_t kLeastHistory = 50;
constexpr std::size_t kHeardSteps = 10;  // a setting is in use for about 200 ms
constexpr double kLeastReplayedDb = 0.5;       // less than this doesn't pay
constexpr double kSwitchDb = 1.5;
constexpr int kLeastReadings = 9;
constexpr int kLagSteps = 15;            // 0.3 s
constexpr double kMostErrorDb = 2.5;     // of a usable phase measurement
constexpr double kLeastContrast = 2.0;   // the worst phase against the best
constexpr double kLeastContrastDb = 0.5;
constexpr double kMovedErrorDb = 2.5;

double quantile(std::vector<double> values, double q)
{
    if (values.empty()) {
        return 0.0;
    }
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

DiversitySteering::DiversitySteering(double sampleRate, Band wanted, Band interference, double skirtHz)
    : m_sampleRate(sampleRate)
    , m_skirtHz(skirtHz)
{
    const double widest = std::max(wanted.highHz - wanted.lowHz,
                                   interference.highHz - interference.lowHz);
    m_step = std::max<std::size_t>(
        1, static_cast<std::size_t>(sampleRate / (widest + 2.0 * m_skirtHz)));
    m_wanted = makeChannel(wanted);
    m_interference = makeChannel(interference);
}

DiversitySteering::Channel DiversitySteering::makeChannel(Band band) const
{
    // Blackman-windowed low-pass, shifted to the band's center.
    const int count = static_cast<int>(5.5 * m_sampleRate / m_skirtHz) | 1;
    const double center = 0.5 * (band.lowHz + band.highHz) / m_sampleRate;
    const double half = 0.5 * (band.highHz - band.lowHz) / m_sampleRate;
    Channel channel;
    channel.taps.resize(count);
    for (int i = 0; i < count; ++i) {
        const double t = i - (count - 1) / 2;
        const double u = 2.0 * kPi * i / (count - 1);
        const double window = 0.42 - 0.5 * std::cos(u) + 0.08 * std::cos(2.0 * u);
        const double sinc = t == 0.0 ? 2.0 * half : std::sin(2.0 * kPi * half * t) / (kPi * t);
        // The side lobes are negative, which std::polar() takes for no magnitude.
        channel.taps[i] = window * sinc * std::polar(1.0, 2.0 * kPi * center * t);
    }
    return channel;
}

void DiversitySteering::setMemory(double seconds)
{
    m_memorySeconds = std::max(0.02, seconds);
}

void DiversitySteering::setHistory(double seconds)
{
    m_mostHistory = std::max(kLeastHistory, static_cast<std::size_t>(std::lround(seconds / kStepSeconds)));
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
    m_stepSamples = 0;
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
    // Every step is as long as the next, however the samples arrive: the replay
    // counts in steps.
    const auto most = static_cast<std::size_t>(std::lround(kStepSeconds * m_sampleRate));
    while (count > 0) {
        const std::size_t part = std::min(count, most - m_stepSamples);
        take(a, b, part);
        a += part;
        b += part;
        count -= part;
        m_stepSamples += part;
        if (m_stepSamples == most) {
            m_stepSamples = 0;
            remember();
        }
    }
}

void DiversitySteering::take(const std::complex<float>* a, const std::complex<float>* b,
                             std::size_t count)
{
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

void DiversitySteering::remember()
{
    if (m_wanted.stepCount == 0) {
        return;  // the filters are still filling
    }
    const auto mean = [](const Channel& channel) {
        const double n = channel.stepCount;
        return Stats{channel.step.aa / n, channel.step.bb / n, channel.step.ab / n};
    };
    m_history.push_back({mean(m_wanted), mean(m_interference)});
    if (m_history.size() > m_mostHistory) {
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

double DiversitySteering::ratio(const Step& mean, std::complex<double> weight, const Disturbance& d)
{
    return mean.wanted.power(weight)
        / (d.share * mean.neighbor.power(weight) + d.noiseA + std::norm(weight) * d.noiseB + 1e-30);
}

double DiversitySteering::ratioSecond(const Step& mean, const Disturbance& d)
{
    return mean.wanted.bb / (d.share * mean.neighbor.bb + d.noiseB + 1e-30);
}

std::complex<double> DiversitySteering::best(const Step& mean, const Disturbance& d)
{
    // Search the settings the radio has, coarse and then finer around the best.
    // The unlimited optimum has a closed form, but not within the gain limit.
    double bestAngle = 0.0;
    double bestGain = 0.0;
    double most = ratio(mean, 0.0, d);
    const auto look = [&](double angle, double size) {
        size = std::clamp(size, 0.0, kMaxGain);
        const double r = ratio(mean, std::polar(size, angle), d);
        if (r > most) {
            most = r;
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
    return std::polar(bestGain, bestAngle);
}

double DiversitySteering::talking() const
{
    double sum = 0.0;
    for (const Step& step : m_history) {
        sum += step.wanted.aa + step.wanted.bb;
    }
    return m_history.empty() ? 0.0 : 0.1 * sum * kHeardSteps / static_cast<double>(m_history.size());
}

DiversitySteering::Step DiversitySteering::moment(std::size_t from) const
{
    Step sum;
    for (std::size_t k = from; k < from + kHeardSteps; ++k) {
        for (const auto& [to, s] : {std::pair{&sum.wanted, &m_history[k].wanted},
                                    std::pair{&sum.neighbor, &m_history[k].neighbor}}) {
            to->aa += s->aa;
            to->bb += s->bb;
            to->ab += s->ab;
        }
    }
    return sum;
}

std::vector<float> DiversitySteering::map(double offsetRad) const
{
    const std::optional<Disturbance> d = disturbance();
    if (!d) {
        return {};
    }
    const Disturbance sum{d->share, d->noiseA * kHeardSteps, d->noiseB * kHeardSteps};
    const double least = talking();
    std::vector<float> result(static_cast<std::size_t>(kMapPhases * kMapGains), 0.0f);
    int moments = 0;
    for (std::size_t from = 0; from + kHeardSteps <= m_history.size(); from += kHeardSteps) {
        const Step heard = moment(from);
        if (heard.wanted.aa + heard.wanted.bb < least) {
            continue;
        }
        const double first = ratio(heard, 0.0, sum) + 1e-30;
        for (int i = 0; i < kMapPhases; ++i) {
            const double angle = offsetRad - 2.0 * kPi * i / kMapPhases;
            for (int k = 1; k < kMapGains; ++k) {  // gain 0 is antenna a itself
                const double gain = kMaxGain * k / (kMapGains - 1);
                result[static_cast<std::size_t>(i * kMapGains + k)] += static_cast<float>(
                    10.0 * std::log10((ratio(heard, std::polar(gain, angle), sum) + 1e-30) / first));
            }
        }
        ++moments;
    }
    if (moments == 0) {
        return {};
    }
    for (float& db : result) {
        db /= static_cast<float>(moments);
    }
    return result;
}

DiversitySteering::Replayed DiversitySteering::replay(const Disturbance& d) const
{
    const auto delay = static_cast<std::size_t>(std::lround(m_delaySeconds / kStepSeconds));
    const double keep = std::exp(-kStepSeconds / m_memorySeconds);
    const auto add = [](Stats& sum, const Stats& s, double old) {
        sum.aa = old * sum.aa + s.aa;
        sum.bb = old * sum.bb + s.bb;
        sum.ab = old * sum.ab + s.ab;
    };
    Step recent;
    double samples = 0.0;
    const double least = talking();
    Replayed gain;
    int moments = 0;
    for (std::size_t i = 0; i < m_history.size(); ++i) {
        add(recent.wanted, m_history[i].wanted, keep);
        add(recent.neighbor, m_history[i].neighbor, keep);
        samples = keep * samples + 1.0;
        const std::size_t from = i + 1 + delay;
        if ((i + 1) % kHeardSteps != 0 || from + kHeardSteps > m_history.size()) {
            continue;
        }
        Disturbance sum = d;  // the noise is a mean, the rest here are sums
        sum.noiseA *= samples;
        sum.noiseB *= samples;
        const std::complex<double> weight = best(recent, sum);
        // Judge moment by moment: over the total, one loud moment decides, though
        // the radio's AGC evens it out.
        const Step heard = moment(from);
        if (heard.wanted.aa + heard.wanted.bb < least) {
            continue;
        }
        sum.noiseA = d.noiseA * kHeardSteps;
        sum.noiseB = d.noiseB * kHeardSteps;
        const double first = ratio(heard, 0.0, sum) + 1e-30;
        gain.combinedDb += 10.0 * std::log10((ratio(heard, weight, sum) + 1e-30) / first);
        gain.secondDb += 10.0 * std::log10((ratioSecond(heard, sum) + 1e-30) / first);
        gain.firstDb += 10.0 * std::log10(first);
        ++moments;
    }
    if (moments > 0) {
        gain.combinedDb /= moments;
        gain.secondDb /= moments;
        gain.firstDb /= moments;
    }
    return gain;
}

std::optional<DiversitySteering::Replayed> DiversitySteering::replayed() const
{
    const std::optional<Disturbance> d = disturbance();
    return d ? std::optional<Replayed>(replay(*d)) : std::nullopt;
}

std::optional<double> DiversitySteering::splatterShare() const
{
    const std::optional<Disturbance> d = disturbance();
    if (!d) {
        return std::nullopt;
    }
    // Speech comes and goes: a level that doesn't is noise. And what is 20 dB
    // below the wanted signal is that signal's own skirt, not a neighbor.
    std::vector<double> neighbor;
    std::vector<double> wanted;
    for (const Step& s : m_history) {
        neighbor.push_back(s.neighbor.aa + s.neighbor.bb);
        wanted.push_back(s.wanted.aa + s.wanted.bb);
    }
    const double loud = quantile(neighbor, 0.9);
    if (loud < 4.0 * quantile(neighbor, 0.1) || loud < 0.01 * quantile(wanted, 0.9)) {
        return std::nullopt;
    }
    return d->share;
}

std::vector<DiversitySteering::Compared>
DiversitySteering::compare(const std::vector<EscReading>& readings, double lag) const
{
    std::vector<Compared> result;
    double loud = 0.0;
    for (const EscReading& r : readings) {
        // The meter averages about 0.1 s.
        const auto middle = static_cast<std::ptrdiff_t>(m_history.size()) - 1
            - static_cast<std::ptrdiff_t>(std::lround((r.secondsAgo + lag) / kStepSeconds));
        if (middle < 2 || middle + 2 >= static_cast<std::ptrdiff_t>(m_history.size())) {
            continue;
        }
        Compared c{{}, std::polar(r.gain, -r.phaseRad), r.levelDb, 0.0};
        for (std::ptrdiff_t k = middle - 2; k <= middle + 2; ++k) {
            const Stats& w = m_history[static_cast<std::size_t>(k)].wanted;
            c.heard.aa += w.aa;
            c.heard.bb += w.bb;
            c.heard.ab += w.ab;
        }
        c.weight = c.heard.aa + r.gain * r.gain * c.heard.bb;
        loud = std::max(loud, c.weight);
        result.push_back(c);
    }
    // In a pause, or on the edge of one, the two don't see quite the same.
    for (Compared& c : result) { c.weight = loud > 0.0 ? c.weight / (c.weight + 0.2 * loud) : 0.0; }
    if (static_cast<int>(result.size()) < kLeastReadings) { result.clear(); }
    return result;
}

double DiversitySteering::misfit(const std::vector<Compared>& compared, double offset,
                                 std::optional<double> reference, double* mean)
{
    const std::complex<double> turn = std::polar(1.0, offset);
    double weights = 0.0;
    double sum = 0.0;
    double squares = 0.0;
    for (const Compared& c : compared) {
        // A deep null is never as deep as calculated.
        const double most = c.heard.aa + std::norm(c.setting) * c.heard.bb;
        const double predicted = std::max(c.heard.power(turn * c.setting), 0.02 * most) + 1e-30;
        double level = c.levelDb;
        if (reference) { level = std::max(level, *reference + 10.0 * std::log10(0.02 * most + 1e-30)); }
        const double error = level - 10.0 * std::log10(predicted);
        weights += c.weight;
        sum += c.weight * error;
        squares += c.weight * error * error;
    }
    if (weights <= 0.0) { return 0.0; }
    const double average = sum / weights;
    if (mean) { *mean = average; }
    const double off = reference.value_or(average);
    return std::sqrt(std::max(0.0, squares / weights - 2.0 * off * average + off * off));
}

std::optional<double> DiversitySteering::balance() const
{
    double a = 0.0;
    double b = 0.0;
    for (const Step& s : m_history) {
        a += s.wanted.aa;
        b += s.wanted.bb;
    }
    return b > 0.0 ? std::optional<double>(std::sqrt(a / b)) : std::nullopt;
}

bool DiversitySteering::escMoved(const std::vector<EscReading>& readings, const EscFit& fit) const
{
    if (m_held) { return false; }
    const std::vector<Compared> compared = compare(readings, fit.lagSeconds);
    if (compared.empty()) { return false; }
    const double now = misfit(compared, fit.offsetRad, fit.referenceDb);
    double best = now;
    for (int i = 0; i < kPhaseSteps; ++i) {
        best = std::min(best, misfit(compared, 2.0 * kPi * i / kPhaseSteps, fit.referenceDb));
    }
    return now > kMovedErrorDb && best < 0.5 * now;
}

std::optional<DiversitySteering::EscFit>
DiversitySteering::escOffset(const std::vector<EscReading>& readings) const
{
    if (m_held || m_history.size() < kLeastHistory) {
        return std::nullopt;
    }
    std::optional<EscFit> found;
    std::vector<Compared> compared;  // at the best lag
    for (int l = 0; l <= kLagSteps; ++l) {
        const double lag = l * kStepSeconds;
        const std::vector<Compared> here = compare(readings, lag);
        if (here.empty()) {
            continue;
        }
        for (int i = 0; i < kPhaseSteps; ++i) {
            const double offset = 2.0 * kPi * i / kPhaseSteps;
            const double error = misfit(here, offset);
            if (!found || error < found->errorDb) {
                found = EscFit{offset, lag, error};
                compared = here;
            }
        }
    }
    double worst = 0.0;
    for (int i = 0; i < kPhaseSteps; ++i) {
        worst = std::max(worst, misfit(compared, 2.0 * kPi * i / kPhaseSteps));
    }
    // With antennas that share nothing, or are far from equally loud, every
    // offset fits as well as the next.
    if (!found || found->errorDb > kMostErrorDb || worst < kLeastContrast * found->errorDb + kLeastContrastDb) {
        return std::nullopt;
    }
    for (double step = kPi / kPhaseSteps; step > 0.002; step *= 0.5) {
        for (const double offset : {found->offsetRad - step, found->offsetRad + step}) {
            const double error = misfit(compared, offset);
            if (error < found->errorDb) {
                found->offsetRad = offset;
                found->errorDb = error;
            }
        }
    }
    misfit(compared, found->offsetRad, std::nullopt, &found->referenceDb);
    found->offsetRad = wrap(found->offsetRad);
    return found;
}

std::optional<DiversitySteering::Setting> DiversitySteering::advise(
    std::optional<double> offsetRad, double phaseRad, double gain, bool second) const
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
    // The statistics are sums over the same number of samples.
    const double samples = m_sampleRate / static_cast<double>(m_step)
        * m_memorySeconds * (1.0 - std::exp(-m_seconds / m_memorySeconds));
    const Disturbance sum{d->share, samples * d->noiseA, samples * d->noiseB};
    const Step recent{s, n};
    // Changing between one antenna and the other, or to one, is heard: only for
    // more than the measurement's own ups and downs.
    const Replayed gained = replay(*d);
    const bool combining = !second && gain > 0.0 && offsetRad;
    const double first = 0.0;
    const double other = gained.secondDb + (second ? kSwitchDb : -kSwitchDb);
    const double both = offsetRad ? gained.combinedDb - (combining ? 0.0 : 0.5 * kSwitchDb) - kLeastReplayedDb
                                  : -1.0e9;
    if (m_secondAllowed && other > first && other > both) {
        return second ? std::nullopt : std::optional<Setting>(Setting{phaseRad, gain, gained.secondDb, true});
    }
    if (both < first) {
        return second || gain > 0.0 ? std::optional<Setting>(Setting{phaseRad, 0.0, 0.0, false}) : std::nullopt;
    }
    const std::complex<double> weight = best(recent, sum);
    const double improvement =
        10.0 * std::log10(ratio(recent, weight, sum)
                          / (second ? ratioSecond(recent, sum)
                                    : ratio(recent, std::polar(gain, *offsetRad - phaseRad), sum)));
    if (!second && !(improvement >= m_deadBandDb)) {
        return std::nullopt;
    }
    return Setting{wrap(*offsetRad - std::arg(weight)), std::abs(weight), improvement, false};
}

} // namespace AetherSDR
