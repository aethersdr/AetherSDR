#pragma once

#include <cmath>
#include <complex>
#include <numbers>
#include <span>
#include <vector>

// Real audio to a complex signal without its negative frequencies, so audio and
// IQ share one analyzer. A tone of amplitude A becomes a circle of radius A.
// Within 0.1 dB from about 150 Hz to 11.8 kHz at 24 kHz.
namespace AetherSDR::txlin {

class AnalyticFilter {
public:
    AnalyticFilter() : m_taps(kTaps), m_delay(2 * kTaps)
    {
        for (int i = 0; i < kTaps; ++i) {
            const int n = i - kTaps / 2;
            const double a = 2.0 * std::numbers::pi * double(i) / double(kTaps - 1);
            const double w = 0.54 - 0.46 * std::cos(a);
            m_taps[std::size_t(i)] = (n % 2 != 0) ? float(2.0 / (std::numbers::pi * n) * w) : 0.0f;
        }
    }

    void process(std::span<const float> in, std::vector<std::complex<float>>& out)
    {
        out.resize(in.size());
        for (std::size_t s = 0; s < in.size(); ++s) {
            m_delay[m_pos] = m_delay[m_pos + kTaps] = in[s];
            m_pos = (m_pos + 1) % kTaps;
            // Oldest first; the convolution runs over it backwards.
            const float* x = m_delay.data() + m_pos;
            float quadrature = 0.0f;
            for (int i = (kTaps / 2 + 1) % 2; i < kTaps; i += 2) {
                quadrature += m_taps[std::size_t(i)] * x[kTaps - 1 - i];
            }
            out[s] = {x[kTaps / 2], quadrature};
        }
    }

private:
    static constexpr int kTaps = 255;
    std::vector<float> m_taps;
    std::vector<float> m_delay;
    std::size_t m_pos = 0;
};

}  // namespace AetherSDR::txlin
