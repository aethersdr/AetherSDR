#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

namespace AetherSDR::hl2 {

inline constexpr double kAdcMeterSilentDbfs = -200.0;

inline constexpr double kSliceHotHeadroomDb = 3.0;

inline constexpr std::int64_t kSliceStaleMs = 150;

[[nodiscard]] inline std::int64_t steadyNowNs() noexcept
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] constexpr std::optional<std::int64_t> slicePeakAgeMs(
    std::int64_t peakAtNs, std::int64_t nowNs) noexcept
{
    if (peakAtNs == 0) {
        return std::nullopt;
    }
    const std::int64_t ago = (nowNs - peakAtNs) / 1'000'000;
    return ago < 0 ? 0 : ago;
}

[[nodiscard]] constexpr bool slicePeakIsCurrent(std::optional<std::int64_t> agoMs) noexcept
{
    return agoMs && *agoMs <= kSliceStaleMs;
}

[[nodiscard]] constexpr bool slicePeakIsCurrent(std::int64_t peakAtNs,
                                                std::int64_t nowNs) noexcept
{
    return slicePeakIsCurrent(slicePeakAgeMs(peakAtNs, nowNs));
}

class SliceSamplingGate {
public:
    void setRequested(bool requested, std::int64_t nowNs) noexcept
    {
        if (requested && !m_requested) {
            m_resumedAtNs = nowNs;
        }
        m_requested = requested;
    }

    [[nodiscard]] bool applied(std::int64_t peakAtNs) const noexcept
    {
        return m_requested && peakAtNs != 0 && peakAtNs > m_resumedAtNs;
    }

private:
    bool m_requested = true;
    std::int64_t m_resumedAtNs = 0;
};

inline bool adcMeterReadingIsReal(double dbfs) noexcept
{
    return std::isfinite(dbfs) && dbfs > kAdcMeterSilentDbfs;
}

inline double sliceHeadroomDb(double slicePeakDbfs) noexcept
{
    return -slicePeakDbfs;
}

enum class AdcPairing {
    Unknown,
    BothClear,
    ConverterOnly,
    SliceOnly,
    BothHot,
};

inline AdcPairing adcPairing(bool haveSlicePeak,
                             double slicePeakDbfs,
                             bool sliceReadingIsCurrent,
                             bool sliceSideSampling,
                             bool haveHardwareFlag,
                             bool hardwareOverload) noexcept
{
    if (!haveHardwareFlag || !haveSlicePeak || !adcMeterReadingIsReal(slicePeakDbfs)) {
        return AdcPairing::Unknown;
    }
    if (!sliceReadingIsCurrent) {
        return AdcPairing::Unknown;
    }
    if (!sliceSideSampling) {
        return AdcPairing::Unknown;
    }
    const bool sliceHot = sliceHeadroomDb(slicePeakDbfs) <= kSliceHotHeadroomDb;
    if (hardwareOverload) {
        return sliceHot ? AdcPairing::BothHot : AdcPairing::ConverterOnly;
    }
    return sliceHot ? AdcPairing::SliceOnly : AdcPairing::BothClear;
}

}
