#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>

namespace AetherSDR {
// Receipt-time, sample-weighted statistics (not RF envelope/PEP measurement).
class OmPowerStatistics {
public:
    struct Value { int watts; bool extrapolated; };
    void reset() { clearWindow(); m_max.reset(); }
    void clearWindow() { m_samples.clear(); }
    void record(std::int64_t now, int watts, bool extrapolated) {
        prune(now);
        if (!m_samples.empty() && now - m_samples.back().time >= 2000) {
            clearWindow();
        }
        const Value v{watts, extrapolated};
        m_samples.push_back({now, v});
        if (!m_max || watts > m_max->watts) { m_max = v; }
        else if (watts == m_max->watts) { m_max->extrapolated |= extrapolated; }
        // Bounded storage; ordinary 10 Hz telemetry is far below this limit.
        while (m_samples.size() > 16384) { m_samples.pop_front(); }
    }
    std::array<std::optional<Value>, 4> values(std::int64_t now, int avgMs, int peakMs) {
        prune(now);
        std::array<std::optional<Value>, 4> result{};
        result[3] = m_max;
        // A missing telemetry stream invalidates the rolling readings, not MAX.
        if (!m_samples.empty() && now - m_samples.back().time >= 2000) {
            clearWindow();
        }
        if (m_samples.empty()) { return result; }
        result[0] = m_samples.back().value;
        std::int64_t sum = 0;
        int count = 0;
        bool estimated = false;
        for (const auto& sample : m_samples) {
            const auto age = now - sample.time;
            const auto v = sample.value;
            if (age <= avgMs) { sum += v.watts; ++count; estimated |= v.extrapolated; }
            if (age <= peakMs) {
                if (!result[2] || v.watts > result[2]->watts) { result[2] = v; }
                else if (v.watts == result[2]->watts) { result[2]->extrapolated |= v.extrapolated; }
            }
        }
        if (count) { result[1] = Value{int(std::lround(double(sum) / count)), estimated}; }
        return result;
    }
private:
    struct Sample { std::int64_t time; Value value; };
    void prune(std::int64_t now) {
        while (!m_samples.empty() && now - m_samples.front().time > 10000) { m_samples.pop_front(); }
    }
    std::deque<Sample> m_samples;
    std::optional<Value> m_max;
};
} // namespace AetherSDR
