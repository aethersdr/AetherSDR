#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace AetherSDR::rtl {

// Turns lumpy network arrivals back into the steady block rate a USB dongle has.
//
// rtl_tcp sends whole 256 KiB transfers (55 ms at 2.4 MS/s, 524 ms at 250 kS/s),
// and Wi-Fi adds its own gaps. The receive DSP runs in real time and drops audio
// when a lump is pushed through at once, so blocks are released on a clock.
//
// The release rate leans 2% either way to hold the backlog inside a band. That
// also absorbs the difference between the dongle's crystal and this computer's.
class RtlTcpPacer {
public:
    static constexpr std::size_t kBlockBytes = 16384;
    static constexpr std::size_t kTransferBytes = 262144;
    static constexpr int kMarginMs = 200;

    void configure(std::uint32_t sampleRateHz)
    {
        m_bytesPerSecond = std::max<std::uint64_t>(1, std::uint64_t(sampleRateHz) * 2);
        m_primed = false;
    }

    std::size_t marginBytes() const { return std::size_t(m_bytesPerSecond * kMarginMs / 1000); }
    // Backlog that starts playback: one transfer, plus the margin that must
    // remain when the next one is due.
    std::size_t startBytes() const { return kTransferBytes + marginBytes(); }

    // Nanoseconds until the next block may go; 0 releases it now. Negative means
    // the backlog must build first.
    std::int64_t waitNs(std::size_t backlogBytes, std::int64_t nowNs)
    {
        if (!m_primed) {
            if (backlogBytes < startBytes()) { return -1; }
            m_primed = true;
            m_dueNs = nowNs;
        }
        if (backlogBytes < kBlockBytes) {
            m_primed = false;
            return -1;
        }
        return std::max<std::int64_t>(0, m_dueNs - nowNs);
    }

    void released(std::size_t backlogBytes, std::int64_t nowNs)
    {
        const std::int64_t nominal = std::int64_t(kBlockBytes * 1'000'000'000 / m_bytesPerSecond);
        std::int64_t period = nominal;
        if (backlogBytes > startBytes() + marginBytes() / 2) { period -= nominal / 50; }
        else if (backlogBytes < marginBytes() / 2) { period += nominal / 50; }
        m_dueNs += period;
        // After a long scheduling stall, resume the pace instead of bursting.
        if (nowNs - m_dueNs > 50'000'000) { m_dueNs = nowNs; }
    }

private:
    std::uint64_t m_bytesPerSecond = 1;
    std::int64_t m_dueNs = 0;
    bool m_primed = false;
};

} // namespace AetherSDR::rtl
