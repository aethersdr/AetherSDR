#pragma once

#include <optional>

namespace AetherSDR {

struct PathForecastPosition {
    double lat{0.0};
    double lon{0.0};
    bool operator==(const PathForecastPosition&) const = default;
};

// The only reader and writer of the "PathForecast" settings object. Every
// setter saves at once and keeps the other fields.
namespace PathForecastSettings {

bool collectReports();
void setCollectReports(bool on);

bool layerShown();
void setLayerShown(bool on);

int bandMeters();
void setBandMeters(int meters);

std::optional<PathForecastPosition> destination();
void setDestination(const std::optional<PathForecastPosition>& place);

} // namespace PathForecastSettings
} // namespace AetherSDR
