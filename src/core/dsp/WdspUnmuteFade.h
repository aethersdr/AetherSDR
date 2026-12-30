#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

// Fades receive IQ in after a mute, for RX stages that mute by clocking their
// WdspChannel with zeros. While muted the bandpass empties, so on unmute a
// strong carrier just outside the passband enters an empty filter as an
// abrupt onset and its start-up transient lands in band (a -30 dBFS carrier
// 100 Hz out: about -12 dBc in USB and -6 dBc in CW on HL2, -7 dBc on ANAN;
// near full scale with the AGC on). The channel never stops, so WDSP's own
// turn-on ramp does not run; this fade stands in for it, with that ramp's
// raised-cosine shape and the length of WdspChannel::kFilterChangeSlewUpSec.
// Cost: the band reaches half level about 50 ms later after each unmute.
// Shared by Hl2RxDsp and AnanRxDsp so the two can't drift. Pinned by
// hl2_rxdsp_filter_change_leak_test (e), anan_rxdsp_unmute_leak_test and
// hl2_rxdsp_unmute_return_test.
// Threading: DSP-thread state, per receiver. No allocation.
class WdspUnmuteFade final
{
public:
    static constexpr double kFadeSec = 0.100;

    // On the mute's release edge.
    void start() noexcept { m_pos = 0; }
    // On mute: a fade cut short restarts from zero at the next unmute.
    void cancel() noexcept { m_pos = -1; }
    [[nodiscard]] bool active() const noexcept { return m_pos >= 0; }

    // Scales the first samples of i and q (input rate) by the fade's gain.
    void apply(float* i, float* q, std::size_t samples, int inputSampleRateHz) noexcept
    {
        constexpr double kPi = 3.14159265358979323846;
        const long long length = std::max<long long>(
            1, std::llround(kFadeSec * static_cast<double>(inputSampleRateHz)));
        for (std::size_t n = 0; n < samples && m_pos >= 0; ++n) {
            if (m_pos >= length) {
                m_pos = -1;
                return;
            }
            const float g = static_cast<float>(
                0.5 * (1.0 - std::cos(kPi * static_cast<double>(m_pos)
                                      / static_cast<double>(length))));
            i[n] *= g;
            q[n] *= g;
            ++m_pos;
        }
    }

private:
    long long m_pos = -1;   // input samples into the fade; -1 when none runs
};
