#include "core/DiversityIqPair.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace AetherSDR {

namespace {

// In place, for a power of two.
void transform(std::vector<std::complex<double>>& x)
{
    const std::size_t n = x.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(x[i], x[j]);
        }
    }
    for (std::size_t half = 1; half < n; half *= 2) {
        for (std::size_t k = 0; k < half; ++k) {
            const auto turn = std::polar(1.0, -std::numbers::pi * static_cast<double>(k)
                                                  / static_cast<double>(half));
            for (std::size_t i = k; i < n; i += 2 * half) {
                const auto odd = turn * x[i + half];
                x[i + half] = x[i] - odd;
                x[i] += odd;
            }
        }
    }
}

}  // namespace

// The lag at which both antennas agree best, every frequency counting alike, so
// that one strong station does not decide. Nothing if no lag stands out.
std::optional<int> DiversityIqPair::leftOver(const std::complex<float>* a,
                                             const std::complex<float>* b)
{
    std::vector<std::complex<double>> x(kFft);
    std::vector<std::complex<double>> y(kFft);
    std::vector<std::complex<double>> cross(kFft);
    std::vector<double> powerA(kFft);
    std::vector<double> powerB(kFft);
    for (std::size_t at = 0; at < kTrimSamples; at += kFft) {
        for (std::size_t i = 0; i < kFft; ++i) {
            const double window = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi
                * static_cast<double>(i) / static_cast<double>(kFft));
            x[i] = window * std::complex<double>(a[at + i]);
            y[i] = window * std::complex<double>(b[at + i]);
        }
        transform(x);
        transform(y);
        for (std::size_t i = 0; i < kFft; ++i) {
            cross[i] += x[i] * std::conj(y[i]);
            powerA[i] += std::norm(x[i]);
            powerB[i] += std::norm(y[i]);
        }
    }
    int best = 0;
    double most = 0.0;
    double next = 0.0;
    for (int lag = -kMostTrim; lag <= kMostTrim; ++lag) {
        std::complex<double> sum;
        for (std::size_t i = 0; i < kFft; ++i) {
            const double power = std::sqrt(powerA[i] * powerB[i]);
            if (power > 0.0) {
                sum += cross[i] / power * std::polar(1.0, 2.0 * std::numbers::pi * lag
                    * static_cast<double>(i) / static_cast<double>(kFft));
            }
        }
        const double level = std::abs(sum);
        if (level > most) {
            next = most;
            most = level;
            best = lag;
        } else {
            next = std::max(next, level);
        }
    }
    // Real captures: 4 to 7 times the next.
    return most > 2.0 * next ? std::optional<int>(best) : std::nullopt;
}

void DiversityIqPair::startOver()
{
    for (Side& side : m_sides) {
        side = {};
    }
    m_trim.reset();
    m_restarted = true;
    m_unaligned = false;
}

void DiversityIqPair::reset()
{
    startOver();
    m_rate = 0;
}

void DiversityIqPair::feed(int antenna, std::int64_t timeNs, int sampleRate,
                           const float* interleaved, std::size_t frames)
{
    if (antenna < 0 || antenna > 1 || timeNs <= 0 || sampleRate <= 0 || !interleaved
        || frames == 0) {
        return;
    }
    // It would stay in the averages for good. Without the packet it is a gap.
    if (!std::all_of(interleaved, interleaved + 2 * frames, [](float v) { return std::isfinite(v); })) {
        return;
    }
    if (sampleRate != m_rate) {
        // Also while only one of the two streams has changed over: its
        // neighbor's old packets start it over once more.
        startOver();
        m_rate = sampleRate;
    }
    if (!m_sides[0].started && !m_sides[1].started) {
        m_baseNs = timeNs;
    }
    const std::int64_t at = std::llround(static_cast<double>(timeNs - m_baseNs) * m_rate * 1.0e-9)
        + (antenna == 1 ? trim() : 0);
    Side* side = &m_sides[antenna];
    // The stamps are rounded, so one sample either way is no gap.
    if (side->started && std::abs(at - side->next()) > 1) {
        ++m_gaps;
        startOver();
        m_baseNs = timeNs;
    }
    if (!side->started) {
        side->started = true;
        side->first = m_baseNs == timeNs ? 0 : at;
    }
    side->samples.reserve(side->samples.size() + frames);
    for (std::size_t i = 0; i < frames; ++i) {
        side->samples.emplace_back(interleaved[2 * i], interleaved[2 * i + 1]);
    }
    // The other side has gone quiet: wait for it with the newest only.
    const auto most = std::max(static_cast<std::size_t>(m_rate * kLongestWaitSec),
                               2 * kTrimSamples);
    if (side->samples.size() > most) {
        const std::size_t old = side->samples.size() - most;
        side->samples.erase(side->samples.begin(),
                            side->samples.begin() + static_cast<std::ptrdiff_t>(old));
        side->first += static_cast<std::int64_t>(old);
        m_restarted = true;
    }
}

DiversityIqPair::Block DiversityIqPair::take()
{
    Block block;
    Side& a = m_sides[0];
    Side& b = m_sides[1];
    if (!a.started || !b.started) {
        return block;
    }
    std::int64_t from = std::max(a.first, b.first);
    if (!m_trim) {
        if (std::min(a.next(), b.next()) - from < static_cast<std::int64_t>(kTrimSamples)) {
            return block;
        }
        m_trim = leftOver(a.samples.data() + (from - a.first), b.samples.data() + (from - b.first));
        if (!m_trim) {
            // Nothing in common yet: these go by the stamps, and the next ones
            // are tried.
            const std::int64_t to = from + static_cast<std::int64_t>(kTrimSamples);
            for (const auto& [side, out] : {std::pair{&a, &block.a}, std::pair{&b, &block.b}}) {
                const auto end = side->samples.begin() + (to - side->first);
                out->assign(side->samples.begin() + (from - side->first), end);
                side->samples.erase(side->samples.begin(), end);
                side->first = to;
            }
            block.restarted = std::exchange(m_restarted, false);
            m_unaligned = true;
            return block;
        }
        m_restarted = m_restarted || std::exchange(m_unaligned, false);
        b.first += *m_trim;
        from = std::max(a.first, b.first);
    }
    const std::int64_t to = std::min(a.next(), b.next());
    if (to <= from) {
        return block;
    }
    const auto cut = [from, to](Side& side, std::vector<std::complex<float>>& out) {
        const auto begin = side.samples.begin() + (from - side.first);
        const auto end = side.samples.begin() + (to - side.first);
        out.assign(begin, end);
        side.samples.erase(side.samples.begin(), end);
        side.first = to;
    };
    cut(a, block.a);
    cut(b, block.b);
    block.restarted = m_restarted;
    m_restarted = false;
    return block;
}

}  // namespace AetherSDR
