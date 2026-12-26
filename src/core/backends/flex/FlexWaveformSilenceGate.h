#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

namespace AetherSDR {

// Makes the pauses in decoded audio truly silent before they go to the radio.
//
// Our audio passes something in the radio that raises its gain in pauses, most
// likely the slice AGC. A speech codec leaves a residue near -100 dBFS there,
// far too quiet to hear. Measured on a FLEX-8400: 200 ms into a pause it came
// back 64 dB louder, nearly as loud as the speech. Zero stays zero.
class FlexWaveformSilenceGate {
public:
    // RMS of a block, -80 dBFS. Word endings were measured down to about here.
    static constexpr float kThreshold = 1.0e-4f;
    // A word's tail can dip under the threshold and come back. About 20 ms.
    static constexpr std::size_t kHoldSamples = 512;
    // Opening ramp, 1.3 ms: no click, and too short to soften a consonant.
    static constexpr std::size_t kOpenRamp = 32;

    std::vector<float> process(std::span<const float> mono)
    {
        std::vector<float> out(mono.begin(), mono.end());
        if (out.empty()) { return out; }
        double sum = 0.0;
        for (const float s : out) { sum += double(s) * double(s); }
        const bool quiet = sum < double(kThreshold) * double(kThreshold) * double(out.size());

        if (!quiet) {
            m_quietSamples = 0;
            if (!m_open) {
                m_open = true;
                const std::size_t ramp = std::min(kOpenRamp, out.size());
                for (std::size_t i = 0; i < ramp; ++i) { out[i] *= float(i) / float(ramp); }
            }
            return out;
        }
        if (!m_open) {
            std::fill(out.begin(), out.end(), 0.0f);
            return out;
        }
        m_quietSamples += out.size();
        if (m_quietSamples > kHoldSamples) {
            m_open = false;
            const float n = float(out.size());
            for (std::size_t i = 0; i < out.size(); ++i) { out[i] *= 1.0f - float(i + 1) / n; }
        }
        return out;
    }

    void reset()
    {
        m_open = false;
        m_quietSamples = 0;
    }

private:
    bool m_open = false;
    std::size_t m_quietSamples = 0;
};

} // namespace AetherSDR
