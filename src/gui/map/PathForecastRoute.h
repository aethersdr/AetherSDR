#pragma once

#include "models/PathForecastLayerModel.h"

#include <QPointF>
#include <QString>

#include <optional>

class QPainter;
class QPainterPath;

namespace AetherSDR {

// From the station to the chosen destination. Without a destination there is
// nothing to draw. The flat map and the globe share the look.
struct PathForecastRoute {
    static constexpr int kSegments = 96;

    PathForecastPosition station;
    std::optional<PathForecastPosition> destination;
    QString stationLabel;  // empty: the station marker has a label of its own
    QString destinationLabel;

    bool operator==(const PathForecastRoute&) const = default;

    // Point 0 to kSegments of the great circle to the destination.
    PathForecastPosition at(int step) const;

    // Both take widget pixels.
    static void paintLine(QPainter& painter, const QPainterPath& line);
    // The destination's label is on the side away from the station.
    static void paintEnds(QPainter& painter, const std::optional<QPointF>& station,
                          const std::optional<QPointF>& destination,
                          const PathForecastRoute& route);
};

} // namespace AetherSDR
