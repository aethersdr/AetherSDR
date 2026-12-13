#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace AetherSDR::anan {

inline constexpr double kSliceAudioRangeDb = 40.0;

[[nodiscard]] inline float sliceAudioAmplitude(int gainPercent) noexcept
{
    if (gainPercent <= 0) {
        return 0.0f;
    }
    if (gainPercent >= 100) {
        return 1.0f;
    }
    const double db = -kSliceAudioRangeDb + (kSliceAudioRangeDb / 100.0) * gainPercent;
    return static_cast<float>(std::pow(10.0, 0.05 * db));
}

[[nodiscard]] inline float sliceAudioLeftPanGain(int panPercent) noexcept
{
    return panPercent >= 50 ? static_cast<float>(100 - panPercent) / 50.0f : 1.0f;
}

[[nodiscard]] inline float sliceAudioRightPanGain(int panPercent) noexcept
{
    return panPercent <= 50 ? static_cast<float>(panPercent) / 50.0f : 1.0f;
}

[[nodiscard]] inline std::int16_t sliceAudioToInt16(float v) noexcept
{
    if (!std::isfinite(v)) {
        return 0;
    }
    return static_cast<std::int16_t>(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
}

inline void applySliceAudioInPlace(float* stereo, std::size_t frames, bool muted,
                                  int gainPercent, int panPercent) noexcept
{
    if (stereo == nullptr || frames == 0) {
        return;
    }
    if (muted) {
        for (std::size_t i = 0; i < frames * 2; ++i) {
            stereo[i] = 0.0f;
        }
        return;
    }
    const float amplitude = sliceAudioAmplitude(gainPercent);
    const float left = amplitude * sliceAudioLeftPanGain(panPercent);
    const float right = amplitude * sliceAudioRightPanGain(panPercent);
    if (left == 1.0f && right == 1.0f) {
        return;
    }
    for (std::size_t i = 0; i < frames; ++i) {
        stereo[i * 2]     *= left;
        stereo[i * 2 + 1] *= right;
    }
}

}
