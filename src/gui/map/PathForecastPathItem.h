#pragma once

#include "PathForecastRoute.h"

#include <QGeoView/QGVDrawItem.h>

namespace AetherSDR {

// The route of the path forecast on the flat map, in every visible world copy.
class PathForecastPathItem final : public QGVDrawItem {
public:
    PathForecastPathItem();
    void setRoute(const PathForecastRoute& route);

protected:
    void onProjection(QGVMap* map) override;
    void onCamera(const QGVCameraState& oldState, const QGVCameraState& newState) override;
    QPainterPath projShape() const override;
    void projPaint(QPainter* painter) override;

private:
    void rebuildLine();
    QRectF outline() const;  // of one copy, labels included

    PathForecastRoute m_route;
    QPainterPath m_line;
    QPointF m_from;
    QPointF m_to;
    QRectF m_camera;
    double m_scale{1.0};  // pixels per projected meter
};

} // namespace AetherSDR
