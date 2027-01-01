#pragma once

#include <QGeoView/QGVDrawItem.h>

#include "MapView.h"

namespace AetherSDR {

// Pixel-sized (zoom-independent) dot + label marker for MapView.
// Shape is defined in pixel units around projAnchor() — the IgnoreScale
// item flag counter-scales by 1/cameraScale so the drawn size is constant
// on screen at every zoom level.
class MapMarkerItem : public QGVDrawItem {
    Q_OBJECT

public:
    explicit MapMarkerItem(const MapView::Marker& marker,
                           int relativeWorldOffset = 0);

    void setMarker(const MapView::Marker& marker);
    const MapView::Marker& marker() const { return m_marker; }

    // Sonar-pulse phase for the home marker: 0..1 sweeps one expanding
    // ring, negative disables. Driven by MapView's pulse animation.
    void setPulsePhase(double phase);

    // The label in this color, with an outline if one is given (MapView::setColoredMarkerLabels); an invalid color
    // (the default): dark text with a light outline.
    void setLabelColor(const QColor& color, const QColor& outline = {});
    QColor labelColor() const { return m_labelColor; }

private:
    void onProjection(QGVMap* geoMap) override;
    void onCamera(const QGVCameraState& oldState,
                  const QGVCameraState& newState) override;
    QPainterPath projShape() const override;
    QPointF projAnchor() const override;
    void projPaint(QPainter* painter) override;
    QString projTooltip(const QPointF& projPos) const override;

    QRectF labelRect() const;
    void moveToNearestWorld(const QGVCameraState& camera);

    MapView::Marker m_marker;
    int m_relativeWorldOffset{0};
    QPointF m_baseProjPos;
    QPointF m_projPos;
    double m_pulsePhase{-1.0};
    QColor m_labelColor;
    QColor m_labelOutline;   // used only with m_labelColor
};

} // namespace AetherSDR
