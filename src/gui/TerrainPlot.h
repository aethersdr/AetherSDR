#pragma once

#include <QList>
#include <QPolygonF>
#include <QString>
#include <QWidget>

namespace AetherSDR {

// A line plot for the Terrain Analysis window: named curves over a grid, with a
// legend below when there is more than one, and optionally a marker the operator moves
// with the mouse or the arrow keys.
class TerrainPlot : public QWidget {
    Q_OBJECT

public:
    struct Curve {
        QString name;
        QPolygonF points;  // rising x, in the axes' units
        QString colorToken;
        QList<qreal> dashes;  // empty for a solid line
        double width{2.0};
        bool filled{false};  // down to the bottom of the plot
    };

    struct Axis {
        QString title;
        double low{0.0};
        double high{1.0};
        double step{0.5};  // between grid lines, which fall on its multiples
    };

    explicit TerrainPlot(const QString& name, QWidget* parent = nullptr);

    void setAxes(const Axis& x, const Axis& y);
    // `mast` is drawn as a line with a dot at every point but its first.
    void setCurves(const QList<Curve>& curves, const QPolygonF& mast = {});
    // For results that no longer match the inputs.
    void setDimmed(bool dimmed);
    // Moves in steps of `step`, from `low` to the end of the x axis.
    void enableMarker(double step, double low);
    void setMarker(double x);
    double marker() const { return m_marker; }
    // What a screen reader says the plot shows.
    void setSummary(const QString& text);

    // 1, 2 or 5 times a power of ten, for about `lines` grid lines.
    static double gridStep(double range, int lines);

    QSize sizeHint() const override { return {640, 260}; }
    QSize minimumSizeHint() const override { return {360, 140}; }

signals:
    void markerMoved(double x);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    // Where each curve's line sample and name go, below the plot; empty for a
    // single curve.
    QList<QRectF> legendRects() const;
    QRectF plotRect() const;
    void moveMarker(double x);
    void moveMarkerTo(const QPointF& position);

    Axis m_x;
    Axis m_y;
    QList<Curve> m_curves;
    QPolygonF m_mast;
    bool m_dimmed{false};
    double m_markerStep{0.0};  // 0 without a marker
    double m_markerLow{0.0};
    double m_marker{0.0};
};

} // namespace AetherSDR
