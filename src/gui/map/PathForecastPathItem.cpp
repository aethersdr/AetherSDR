#include "PathForecastPathItem.h"

#include "MapPathGeometry.h"
#include "WeatherRadarWorldWrap.h"

#include <QGeoView/QGVMap.h>
#include <QGeoView/QGVMapQGItem.h>
#include <QGeoView/QGVMapQGView.h>
#include <QGeoView/QGVProjection.h>
#include <QGraphicsScene>
#include <QPainter>
#include <QPainterPath>

namespace AetherSDR {

namespace {
constexpr double kLabelMargin = 320.0;  // px, room for a country name
}

PathForecastPathItem::PathForecastPathItem()
{
    setSelectable(false);
}

void PathForecastPathItem::setRoute(const PathForecastRoute& route)
{
    m_route = route;
    rebuildLine();
}

void PathForecastPathItem::rebuildLine()
{
    m_line = QPainterPath();
    if (getMap() == nullptr) {
        return;
    }
    if (m_route.destination) {
        const QGVProjection* projection = getMap()->getProjection();
        double previousX = 0.0;
        for (int step = 0; step <= PathForecastRoute::kSegments; ++step) {
            const PathForecastPosition place = m_route.at(step);
            QPointF point = projection->geoToProj(QGV::GeoPos(place.lat, place.lon));
            if (step == 0) {
                m_from = point;
                m_line.moveTo(point);
            } else {
                point.setX(MapPathGeometry::unwrapX(point.x(), previousX, kRadarWorldWidth));
                m_line.lineTo(point);
            }
            previousX = point.x();
            m_to = point;
        }
    }
    resetBoundary();
    refresh();
}

void PathForecastPathItem::onProjection(QGVMap* map)
{
    QGVDrawItem::onProjection(map);
    m_camera = map->getCamera().projRect().normalized();
    m_scale = map->getCamera().scale();
    for (QGraphicsItem* item : map->geoView()->scene()->items()) {
        if (QGVMapQGItem::geoObjectFromQGItem(item) == this) {
            item->setCacheMode(QGraphicsItem::NoCache);
            break;
        }
    }
    rebuildLine();
}

void PathForecastPathItem::onCamera(const QGVCameraState& oldState, const QGVCameraState& newState)
{
    const QVector<double> before = weatherRadarVisibleWorldOffsets(outline(), m_camera);
    const double oldScale = m_scale;
    m_camera = newState.projRect().normalized();
    m_scale = newState.scale();
    if (oldScale != m_scale || before != weatherRadarVisibleWorldOffsets(outline(), m_camera)) {
        resetBoundary();
        refresh();
    }
    QGVDrawItem::onCamera(oldState, newState);
}

QRectF PathForecastPathItem::outline() const
{
    if (m_line.isEmpty() || m_scale <= 0.0) {
        return {};
    }
    const double margin = kLabelMargin / m_scale;
    return m_line.boundingRect().adjusted(-margin, -margin, margin, margin);
}

QPainterPath PathForecastPathItem::projShape() const
{
    QPainterPath shape;
    const QRectF area = outline();
    for (double offset : weatherRadarVisibleWorldOffsets(area, m_camera)) {
        shape.addRect(area.translated(offset, 0.0));
    }
    return shape;
}

void PathForecastPathItem::projPaint(QPainter* painter)
{
    // Dots, rings, and text keep their size on screen at every zoom.
    const QTransform toPixels = painter->transform();
    painter->save();
    painter->resetTransform();
    for (double offset : weatherRadarVisibleWorldOffsets(outline(), m_camera)) {
        const QTransform copy = QTransform::fromTranslate(offset, 0.0) * toPixels;
        PathForecastRoute::paintLine(*painter, copy.map(m_line));
        PathForecastRoute::paintEnds(*painter, copy.map(m_from), copy.map(m_to), m_route);
    }
    painter->restore();
}

} // namespace AetherSDR
