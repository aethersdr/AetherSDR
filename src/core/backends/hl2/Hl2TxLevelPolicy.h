#pragma once

#include <cmath>
#include <cstddef>
#include <string_view>
#include <utility>

namespace AetherSDR::hl2 {

inline constexpr int kMicLevelDefaultPercent = 100;

[[nodiscard]] inline double micPercentToGainDb(int percent) noexcept
{
    if (percent <= 0)
        return -100.0;
    const int clamped = percent > 100 ? 100 : percent;
    return 20.0 * std::log10(static_cast<double>(clamped) / 100.0);
}

inline constexpr int kMicLevelCurve = 3;

[[nodiscard]] constexpr double micSliderToGainDb(int level) noexcept
{
    const int clamped = level < 0 ? 0 : (level > 100 ? 100 : level);
    const double fromUnity = static_cast<double>(clamped) - 50.0;
    return fromUnity <= 0.0 ? fromUnity * 0.4 : fromUnity * 0.8;
}

[[nodiscard]] inline double micSliderToLinear(int level) noexcept
{
    if (level <= 0)
        return 0.0;
    return std::pow(10.0, micSliderToGainDb(level) / 20.0);
}

[[nodiscard]] inline int micPercentFromCurve2(int level) noexcept
{
    if (level > 50)
        return 100;
    if (level <= 0)
        return 0;
    return static_cast<int>(std::lround(100.0 * micSliderToLinear(level)));
}

[[nodiscard]] constexpr double fwdPeakHoldStep(double previousPeakW,
                                               double instantW,
                                               bool keyed,
                                               double releaseAlpha) noexcept
{
    if (!keyed)
        return instantW;
    if (instantW >= previousPeakW)
        return instantW;
    return previousPeakW + releaseAlpha * (instantW - previousPeakW);
}

[[nodiscard]] constexpr std::pair<int, int>
defaultTxPassbandForModeName(std::string_view mode) noexcept
{
    constexpr auto eq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size())
            return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            char c = a[i];
            if (c >= 'a' && c <= 'z')
                c = static_cast<char>(c - 'a' + 'A');
            if (c != b[i])
                return false;
        }
        return true;
    };
    if (eq(mode, "DIGU") || eq(mode, "DIGL")) return {150, 3000};
    if (eq(mode, "CWU") || eq(mode, "CW") || eq(mode, "CWL")) return {300, 900};
    if (eq(mode, "AM") || eq(mode, "SAM") || eq(mode, "DSB")) return {100, 3000};
    if (eq(mode, "FM") || eq(mode, "NFM")) return {100, 3000};
    return {300, 2700};
}

inline constexpr double kTxAmCarrierLevel = 0.5;
inline constexpr double kTxFmDeviationHz = 5000.0;

}
