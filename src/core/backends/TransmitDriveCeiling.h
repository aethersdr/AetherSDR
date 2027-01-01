#pragma once

#include <QVector>

#include <algorithm>
#include <cmath>
#include <optional>

namespace AetherSDR {

// A ceiling on transmit drive, in watts at the radio's output, by transmit
// frequency (IRadioBackend::setTransmitDriveCeiling). It only ever lowers drive:
// the operator's setting stays as set and comes back when the ceiling lifts.
// Empty (no ranges, no otherwiseWatts): no ceiling.
struct TransmitDriveCeiling {
    struct Range {
        double lowHz = 0.0;
        double highHz = 0.0;          // inclusive
        std::optional<double> watts;  // nullopt: no ceiling in this range
        bool operator==(const Range&) const = default;
    };
    QVector<Range> ranges;
    // Outside every range. nullopt: no ceiling there.
    std::optional<double> otherwiseWatts;

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return !otherwiseWatts && std::none_of(ranges.cbegin(), ranges.cend(),
            [](const Range& r) { return r.watts.has_value(); });
    }

    [[nodiscard]] std::optional<double> wattsAt(double frequencyHz) const noexcept
    {
        for (const Range& r : ranges) {
            if (frequencyHz >= r.lowHz && frequencyHz <= r.highHz) {
                return r.watts;
            }
        }
        return otherwiseWatts;
    }

    bool operator==(const TransmitDriveCeiling&) const = default;
};

// Convert a watt target to a drive percentage (0..100) using the declared
// full-drive rating `fullDriveWatts`. Rounded down. Actual RF output depends on
// calibration and hardware, so this is not a guarantee of measured watts.
// nullopt for unusable inputs: the caller then holds nothing.
[[nodiscard]] inline std::optional<int> driveCeilingPercent(double ceilingWatts,
                                                            double fullDriveWatts) noexcept
{
    if (!std::isfinite(ceilingWatts) || ceilingWatts < 0.0
        || !std::isfinite(fullDriveWatts) || fullDriveWatts <= 0.0) {
        return std::nullopt;
    }
    const double percent = std::floor(100.0 * ceilingWatts / fullDriveWatts + 1e-9);
    return percent >= 100.0 ? 100 : static_cast<int>(percent);
}

} // namespace AetherSDR
