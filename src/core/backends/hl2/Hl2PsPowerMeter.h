#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace AetherSDR::hl2 {

// Why a feedback window gave no reading.
enum class Hl2PsPowerRefusal {
    None,
    NotKeyed,            // keying dropped inside the window
    AdcOverload,         // the ADC reported overload inside the window
    AttenuationChanged,  // the attenuation moved inside the window, or just before it
    GatewareKeying,      // the radio keyed itself (key or PTT jack): cw_on may force -12 dB
    BelowFloor,          // average level under kFloorDbfs
};

struct Hl2PsPowerWindow {
    Hl2PsPowerRefusal refusal{Hl2PsPowerRefusal::None};
    double avgDbfs{0.0};
    double peakDbfs{0.0};
    std::size_t samples{0};
    int attDb{0};
    [[nodiscard]] bool valid() const noexcept { return refusal == Hl2PsPowerRefusal::None; }
};

// What the radio reported alongside one block of feedback samples.
struct Hl2PsFeedContext {
    std::uint64_t adcOverloadReports{0};  // running count; a change is an overload
    bool gatewareKeying{false};           // the EP6 PTT bit (cw_on | ext_ptt)
};

// Average and peak power of the PureSignal feedback DDC (DDC2), 1.0 = DDC full
// scale, over windows of at least kWindowMs of samples. A window spoiled by
// anything that changes what the ADC sees is refused, never averaged. The
// first window that starts after an attenuation change is refused too: the
// new gain's C&C write and the EP6 round trip may still be in flight.
class Hl2PsPowerMeter {
public:
    static constexpr int kWindowMs = 100;
    static constexpr double kFloorDbfs = -80.0;

    void setSampleRateHz(int hz) noexcept
    {
        m_windowSamples = static_cast<std::size_t>(std::max(hz, 1)) * kWindowMs / 1000;
        reset();
    }
    [[nodiscard]] std::size_t windowSamples() const noexcept { return m_windowSamples; }

    void reset() noexcept
    {
        m_sum = 0.0;
        m_peak = 0.0;
        m_n = 0;
        m_refusal = Hl2PsPowerRefusal::None;
        m_haveStart = false;
        m_dropNext = false;
    }

    // One block. Returns a finished window when this block completes one; the
    // samples past the window's end start the next one.
    std::optional<Hl2PsPowerWindow> add(const std::complex<float>* fb, std::size_t n,
                                        bool keyed, int attDb, const Hl2PsFeedContext& ctx)
    {
        if (!keyed) {
            const bool cut = m_n > 0;
            reset();
            if (cut) {
                return Hl2PsPowerWindow{Hl2PsPowerRefusal::NotKeyed, 0.0, 0.0, 0, attDb};
            }
            return std::nullopt;
        }
        const bool attMoved = m_lastAttDb && *m_lastAttDb != attDb;
        m_lastAttDb = attDb;
        if (!m_haveStart) {
            m_haveStart = true;
            m_attDb = attDb;
            m_overloadAtStart = ctx.adcOverloadReports;
        }
        if (attMoved && m_n > 0) {
            m_dropNext = true;  // this window holds the change; the next one settles
        }
        if (attDb != m_attDb || (attMoved && m_n == 0)) {
            refuse(Hl2PsPowerRefusal::AttenuationChanged);
        }
        if (ctx.adcOverloadReports != m_overloadAtStart) {
            refuse(Hl2PsPowerRefusal::AdcOverload);
        }
        if (ctx.gatewareKeying) {
            refuse(Hl2PsPowerRefusal::GatewareKeying);
        }
        std::optional<Hl2PsPowerWindow> done;
        for (std::size_t i = 0; i < n; ++i) {
            const double p = std::norm(std::complex<double>(fb[i]));
            m_sum += p;
            m_peak = std::max(m_peak, p);
            if (++m_n >= m_windowSamples) {
                done = finish();
                m_haveStart = true;
                m_attDb = attDb;
                m_overloadAtStart = ctx.adcOverloadReports;
                if (m_dropNext) {
                    m_dropNext = false;
                    refuse(Hl2PsPowerRefusal::AttenuationChanged);
                }
            }
        }
        return done;
    }

    [[nodiscard]] static double powerDbfs(double meanSquare) noexcept
    {
        return meanSquare > 0.0 ? 10.0 * std::log10(meanSquare) : -300.0;
    }

private:
    void refuse(Hl2PsPowerRefusal why) noexcept
    {
        if (m_refusal == Hl2PsPowerRefusal::None) {
            m_refusal = why;
        }
    }

    Hl2PsPowerWindow finish() noexcept
    {
        Hl2PsPowerWindow w;
        w.samples = m_n;
        w.attDb = m_attDb;
        w.avgDbfs = powerDbfs(m_sum / static_cast<double>(m_n));
        w.peakDbfs = powerDbfs(m_peak);
        w.refusal = m_refusal;
        if (w.valid() && w.avgDbfs < kFloorDbfs) {
            w.refusal = Hl2PsPowerRefusal::BelowFloor;
        }
        m_sum = 0.0;
        m_peak = 0.0;
        m_n = 0;
        m_refusal = Hl2PsPowerRefusal::None;
        return w;
    }

    std::size_t m_windowSamples{48000 * kWindowMs / 1000};
    double m_sum{0.0};
    double m_peak{0.0};
    std::size_t m_n{0};
    Hl2PsPowerRefusal m_refusal{Hl2PsPowerRefusal::None};
    bool m_haveStart{false};
    bool m_dropNext{false};
    std::optional<int> m_lastAttDb;  // survives reset(): a change while idle still counts
    int m_attDb{0};
    std::uint64_t m_overloadAtStart{0};
};

}  // namespace AetherSDR::hl2
