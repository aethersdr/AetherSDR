#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace AetherSDR::rtl {

// Dates the bytes of an rtl_tcp stream, which carries no marks of its own.
//
// The dongle samples at a constant rate, so byte n was sampled at n / rate after
// some fixed instant. Delays only ever add to that: the least-delayed arrival in
// a recent window gives the instant, and bytes that queued in a socket or in the
// server show up as late against it. After a retune, that tells how many bytes
// were sampled before the command, however many are still queued.
//
// Straight after a restart the queue may still be draining, and every arrival is
// less delayed than the one before. converged() turns true once that stops.
//
// The window bounds the error from the dongle's crystal (3 ms at 100 ppm). A
// link that stays backlogged for the whole window looks undelayed; such a link
// cannot carry the rate, which RtlTcpRateCheck reports.
class RtlTcpStreamClock {
public:
    void restart(std::uint32_t sampleRateHz, std::uint64_t receivedBytes)
    {
        m_bytesPerNs = std::max<std::uint32_t>(1, sampleRateHz) * 2 / 1e9;
        m_baseBytes = receivedBytes;
        m_buckets = {};
        m_leastStartNs = std::numeric_limits<double>::max();
        m_converged = false;
    }
    bool converged() const { return m_converged; }

    void observe(std::uint64_t receivedBytes, std::int64_t nowNs)
    {
        const std::int64_t epoch = nowNs / kBucketNs;
        Bucket& bucket = m_buckets[std::size_t(epoch) % m_buckets.size()];
        if (bucket.epoch != epoch) { bucket = {epoch, std::numeric_limits<double>::max()}; }
        const double startNs = double(nowNs) - double(receivedBytes - m_baseBytes) / m_bytesPerNs;
        bucket.startNs = std::min(bucket.startNs, startNs);
        m_newestEpoch = epoch;
        if (startNs < m_leastStartNs - kDrainStepNs) {
            m_leastStartNs = startNs;
            m_leastAtBytes = receivedBytes;
        }
        m_converged = m_converged || receivedBytes - m_leastAtBytes >= kConvergedBytes;
    }

    // Stream position sampled at an instant. Empty before the first arrival.
    std::optional<std::uint64_t> positionAt(std::int64_t ns) const
    {
        double startNs = std::numeric_limits<double>::max();
        for (const Bucket& bucket : m_buckets) {
            if (bucket.epoch > m_newestEpoch - std::int64_t(m_buckets.size())) {
                startNs = std::min(startNs, bucket.startNs);
            }
        }
        if (startNs == std::numeric_limits<double>::max()) { return {}; }
        return m_baseBytes + std::uint64_t(std::max(0.0, std::ceil((double(ns) - startNs) * m_bytesPerNs)));
    }

private:
    static constexpr std::int64_t kBucketNs = 5'000'000'000;
    static constexpr double kDrainStepNs = 2e6;
    // Two of the server's transfers without an earlier start.
    static constexpr std::uint64_t kConvergedBytes = 2 * 262144;
    struct Bucket {
        std::int64_t epoch = std::numeric_limits<std::int64_t>::min();
        double startNs = std::numeric_limits<double>::max();
    };
    double m_bytesPerNs = 1;
    std::uint64_t m_baseBytes = 0;
    std::int64_t m_newestEpoch = 0;
    double m_leastStartNs = std::numeric_limits<double>::max();
    std::uint64_t m_leastAtBytes = 0;
    bool m_converged = false;
    std::array<Bucket, 6> m_buckets;
};

// Compares the rate samples arrive at with the rate that was requested.
// rtl_tcp says nothing when the dongle refuses a rate, but the stream shows it.
class RtlTcpRateCheck {
public:
    enum class Verdict { Unknown, Matches, Slow, Fast };
    static constexpr std::int64_t kWindowNs = 8'000'000'000;
    // Offered rates are at least 17% apart. One 256 KiB transfer more or less
    // in a window is 6.5% at 250 kS/s.
    static constexpr double kTolerance = 0.12;

    void setRate(std::uint32_t sampleRateHz)
    {
        *this = {};
        m_requestedHz = sampleRateHz;
    }

    void observe(std::uint64_t receivedBytes, std::int64_t nowNs)
    {
        if (!m_open) {
            m_open = true;
            m_startBytes = receivedBytes;
            m_startNs = nowNs;
            return;
        }
        if (m_requestedHz == 0 || nowNs - m_startNs < kWindowNs) { return; }
        const double hz = double(receivedBytes - m_startBytes) / 2 * 1e9 / double(nowNs - m_startNs);
        m_measuredHz = std::uint32_t(std::lround(hz));
        const Verdict window = hz > m_requestedHz * (1 + kTolerance) ? Verdict::Fast
            : hz < m_requestedHz * (1 - kTolerance) ? Verdict::Slow : Verdict::Matches;
        // One bad window can be a Wi-Fi gap or the burst that follows it.
        if (window == Verdict::Matches || window == m_previous) { m_verdict = window; }
        m_previous = window;
        m_startBytes = receivedBytes;
        m_startNs = nowNs;
    }

    Verdict verdict() const { return m_verdict; }
    std::uint32_t measuredHz() const { return m_measuredHz; }

private:
    std::uint32_t m_requestedHz = 0;
    std::uint32_t m_measuredHz = 0;
    std::uint64_t m_startBytes = 0;
    std::int64_t m_startNs = 0;
    bool m_open = false;
    Verdict m_previous = Verdict::Unknown;
    Verdict m_verdict = Verdict::Unknown;
};

} // namespace AetherSDR::rtl
