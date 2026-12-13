#pragma once

#include <cmath>
#include <cstdint>

#include "core/backends/hl2/MetisProtocol.h"

namespace AetherSDR::hl2 {

inline constexpr std::int64_t kHeadroomMaxAgeMs = 3000;

[[nodiscard]] inline constexpr bool bandscopeBlockIsCurrent(
    const Ep4Stats& block,
    std::int64_t ageMs,
    std::int64_t maxAgeMs = kHeadroomMaxAgeMs) noexcept
{
    return block.samples > 0 && ageMs >= 0 && ageMs <= maxAgeMs;
}

enum class BandscopeHeadroom {
    Absent,
    AtRail,
    NearRail,
    Measured,
};

struct HeadroomObservation {
    BandscopeHeadroom state = BandscopeHeadroom::Absent;
    double headroomDb = 0.0;
    int clippedSamples = 0;
    std::int64_t ageMs = 0;
    [[nodiscard]] constexpr bool isMeasurement() const noexcept
    {
        return state == BandscopeHeadroom::NearRail
            || state == BandscopeHeadroom::Measured;
    }
    [[nodiscard]] constexpr bool railed() const noexcept
    {
        return state == BandscopeHeadroom::AtRail;
    }
};

inline constexpr int kGoodLevelCode = 1536;

inline const double kGoodLevelKneeHeadroomDb =
    -20.0 * std::log10(static_cast<double>(kGoodLevelCode)
                       / static_cast<double>(kEp4FullScale));

[[nodiscard]] inline HeadroomObservation bandscopeHeadroom(
    const Ep4Stats& block,
    std::int64_t ageMs,
    std::int64_t maxAgeMs = kHeadroomMaxAgeMs) noexcept
{
    HeadroomObservation out;
    out.ageMs = ageMs;
    if (!bandscopeBlockIsCurrent(block, ageMs, maxAgeMs)) {
        return out;
    }
    out.clippedSamples = block.clippedSamples;
    if (block.clippedSamples > 0) {
        out.state = BandscopeHeadroom::AtRail;
        out.headroomDb = 0.0;
        return out;
    }
    const double headroom = -block.peakDbfs();
    out.headroomDb = headroom < 0.0 ? 0.0 : headroom;
    out.state = block.peakAbs >= kGoodLevelCode ? BandscopeHeadroom::NearRail
                                                : BandscopeHeadroom::Measured;
    return out;
}

[[nodiscard]] inline double gatedPeakBiasDb(
    double observedSamplesPerSecond,
    double fullRateSamplesPerSecond = kAdcSampleRateHz) noexcept
{
    if (!(observedSamplesPerSecond > 1.0) || !(fullRateSamplesPerSecond > 1.0)
        || observedSamplesPerSecond >= fullRateSamplesPerSecond) {
        return 0.0;
    }
    const double expectedMaxObserved = std::sqrt(2.0 * std::log(observedSamplesPerSecond));
    const double expectedMaxFull     = std::sqrt(2.0 * std::log(fullRateSamplesPerSecond));
    return -20.0 * std::log10(expectedMaxObserved / expectedMaxFull);
}

[[nodiscard]] inline double gatedPeakBiasDbForPeriod(std::int64_t gatePeriodMs) noexcept
{
    if (gatePeriodMs <= 0) {
        return 0.0;
    }
    const double perSecond = static_cast<double>(kEp4BlockSamples)
                           * 1000.0 / static_cast<double>(gatePeriodMs);
    return gatedPeakBiasDb(perSecond);
}

[[nodiscard]] inline bool headroomLicensesStepDb(const HeadroomObservation& obs,
                                                 double stepDb,
                                                 double marginDb,
                                                 double biasDb) noexcept
{
    if (!obs.isMeasurement()) {
        return false;
    }
    if (stepDb <= 0.0) {
        return false;
    }
    const double required = stepDb
                          + (biasDb > 0.0 ? biasDb : 0.0)
                          + (marginDb > 0.0 ? marginDb : 0.0);
    return obs.headroomDb >= required;
}

enum class BandscopeClipAgreement {
    Unknown,
    Clear,
    ApproachingRail,
    Agreed,
    ClippedBetweenBlocks,
};

[[nodiscard]] inline BandscopeClipAgreement bandscopeClipAgreement(
    const HeadroomObservation& obs, bool haveFlag, bool flagOverload) noexcept
{
    if (!haveFlag || obs.state == BandscopeHeadroom::Absent) {
        return BandscopeClipAgreement::Unknown;
    }
    if (flagOverload) {
        return obs.railed() ? BandscopeClipAgreement::Agreed
                            : BandscopeClipAgreement::ClippedBetweenBlocks;
    }
    if (obs.railed()) {
        return BandscopeClipAgreement::Agreed;
    }
    return obs.state == BandscopeHeadroom::NearRail
             ? BandscopeClipAgreement::ApproachingRail
             : BandscopeClipAgreement::Clear;
}

}
