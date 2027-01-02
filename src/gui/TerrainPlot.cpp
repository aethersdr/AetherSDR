#include "TerrainPlot.h"

#include "core/ThemeManager.h"

#include <QAccessible>
#include <QAccessibleWidget>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr double kLegendSample = 30.0;

// The plot is painted, so a screen reader gets its summary as the value.
class TerrainPlotAccessible final : public QAccessibleWidget {
public:
    explicit TerrainPlotAccessible(TerrainPlot* plot)
        : QAccessibleWidget(plot, QAccessible::Chart)
    {
    }
    QString text(QAccessible::Text role) const override
    {
        return role == QAccessible::Value ? widget()->accessibleDescription()
                                          : QAccessibleWidget::text(role);
    }
};

QAccessibleInterface* plotAccessibility(const QString&, QObject* object)
{
    if (auto* plot = qobject_cast<TerrainPlot*>(object)) {
        return new TerrainPlotAccessible(plot);
    }
    return nullptr;
}

QString tickText(double value, double step)
{
    const int decimals = std::max(0, static_cast<int>(std::ceil(-std::log10(step) - 1e-9)));
    const QString text = QString::number(value, 'f', decimals);
    return text.toDouble() == 0.0 ? QString::number(0.0, 'f', decimals) : text;
}

} // namespace

TerrainPlot::TerrainPlot(const QString& name, QWidget* parent)
    : QWidget(parent)
{
    static const bool installed = [] {
        QAccessible::installFactory(plotAccessibility);
        return true;
    }();
    Q_UNUSED(installed);
    setAccessibleName(name);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            qOverload<>(&QWidget::update));
}

void TerrainPlot::setAxes(const Axis& x, const Axis& y)
{
    m_x = x;
    m_y = y;
    update();
}

void TerrainPlot::setCurves(const QList<Curve>& curves, const QPolygonF& mast)
{
    m_curves = curves;
    m_mast = mast;
    update();
}

void TerrainPlot::setDimmed(bool dimmed)
{
    if (m_dimmed != dimmed) {
        m_dimmed = dimmed;
        update();
    }
}

void TerrainPlot::enableMarker(double step, double low)
{
    m_markerStep = step;
    m_markerLow = low;
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);
}

void TerrainPlot::setMarker(double x)
{
    m_marker = std::clamp(x, m_markerLow, m_x.high);
    update();
}

void TerrainPlot::setSummary(const QString& text)
{
    if (text == accessibleDescription()) {
        return;
    }
    setAccessibleDescription(text);
    QAccessibleValueChangeEvent event(this, text);
    QAccessible::updateAccessibility(&event);
}

double TerrainPlot::gridStep(double range, int lines)
{
    const double raw = range / std::max(lines, 1);
    if (!(raw > 0.0) || !std::isfinite(raw)) {
        return 1.0;
    }
    const double power = std::pow(10.0, std::floor(std::log10(raw)));
    const double lead = raw / power;
    return power * (lead <= 1.0 ? 1.0 : lead <= 2.0 ? 2.0 : lead <= 5.0 ? 5.0 : 10.0);
}

QList<QRectF> TerrainPlot::legendRects() const
{
    if (m_curves.size() < 2) {
        return {};
    }
    const QFontMetricsF fm(font());
    const double left = 12.0;
    const double right = width() - 12.0;
    QList<QRectF> rects;
    double x = left;
    double y = 0.0;
    for (const Curve& curve : m_curves) {
        const double wide =
            std::min(kLegendSample + 7.0 + fm.horizontalAdvance(curve.name), right - left);
        if (x > left && x + wide > right) {
            x = left;
            y += fm.height();
        }
        rects.append({x, y, wide, fm.height()});
        x += wide + 18.0;
    }
    const double top = height() - y - fm.height() - 2.0;
    for (QRectF& rect : rects) {
        rect.translate(0.0, top);
    }
    return rects;
}

QRectF TerrainPlot::plotRect() const
{
    const QFontMetricsF fm(font());
    double widest = 0.0;
    for (double v = std::ceil(m_y.low / m_y.step) * m_y.step; v <= m_y.high + 1e-9; v += m_y.step) {
        widest = std::max(widest, fm.horizontalAdvance(tickText(v, m_y.step)));
    }
    const QList<QRectF> legend = legendRects();
    const double bottom = legend.isEmpty() ? height() : legend.first().top() - 2.0;
    return QRectF(0.0, 0.0, width(), bottom).adjusted(widest + 12.0, 1.5 * fm.height() + 6.0, -14.0, -2.0 * fm.height() - 8.0);
}

void TerrainPlot::paintEvent(QPaintEvent*)
{
    const QRectF plot = plotRect();
    if (plot.width() < 40.0 || plot.height() < 30.0) {
        return;
    }
    ThemeManager& theme = ThemeManager::instance();
    const QColor muted = theme.color(this, QStringLiteral("color.canon.muted"));
    const QColor ink = theme.color(this, QStringLiteral("color.canon.ink"));
    const QColor line = theme.color(this, QStringLiteral("color.canon.line"));

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QFontMetricsF fm(font());
    const auto at = [&](const QPointF& v) {
        return QPointF(plot.left() + (v.x() - m_x.low) / (m_x.high - m_x.low) * plot.width(),
                       plot.bottom() - (v.y() - m_y.low) / (m_y.high - m_y.low) * plot.height());
    };

    p.setPen(QPen(line, 1.0));
    p.setBrush(theme.color(this, QStringLiteral("color.canon.nested")));
    p.drawRoundedRect(plot, 4.0, 4.0);
    for (double v = std::ceil(m_x.low / m_x.step) * m_x.step; v <= m_x.high + 1e-9; v += m_x.step) {
        const double x = at({v, 0.0}).x();
        p.setPen(QPen(line, 1.0));
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        p.setPen(muted);
        p.drawText(QRectF(x - 40.0, plot.bottom() + 3.0, 80.0, fm.height()), Qt::AlignCenter,
                   tickText(v, m_x.step));
    }
    for (double v = std::ceil(m_y.low / m_y.step) * m_y.step; v <= m_y.high + 1e-9; v += m_y.step) {
        const double y = at({0.0, v}).y();
        p.setPen(QPen(line, 1.0));
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        p.setPen(muted);
        p.drawText(QRectF(0.0, y - fm.height() / 2.0, plot.left() - 6.0, fm.height()),
                   Qt::AlignRight | Qt::AlignVCenter, tickText(v, m_y.step));
    }
    p.setPen(muted);
    p.drawText(QRectF(plot.left(), plot.bottom() + fm.height() + 4.0, plot.width(), fm.height()),
               Qt::AlignCenter, m_x.title);
    p.drawText(QRectF(4.0, 2.0, width() - 8.0, fm.height()), Qt::AlignLeft, m_y.title);

    const auto penFor = [&](const Curve& curve) {
        QPen pen(theme.color(this, curve.colorToken), curve.width, Qt::SolidLine, Qt::FlatCap,
                 Qt::RoundJoin);
        if (!curve.dashes.isEmpty()) {
            pen.setDashPattern(curve.dashes);
        }
        return pen;
    };
    p.save();
    p.setClipRect(plot);
    p.setOpacity(m_dimmed ? 0.35 : 1.0);
    for (auto it = m_curves.crbegin(); it != m_curves.crend(); ++it) {  // the first on top
        if (it->points.size() < 2) {
            continue;
        }
        QPolygonF points;
        points.reserve(it->points.size());
        for (const QPointF& v : it->points) {
            points.append(at(v));
        }
        if (it->filled) {
            QPolygonF area = points;
            area.append({points.last().x(), plot.bottom()});
            area.append({points.first().x(), plot.bottom()});
            QColor fill = theme.color(this, it->colorToken);
            fill.setAlphaF(0.18f);
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawPolygon(area);
        }
        p.setBrush(Qt::NoBrush);
        p.setPen(penFor(*it));
        p.drawPolyline(points);
    }
    if (m_mast.size() > 1) {
        p.setPen(QPen(ink, 2.0));
        p.drawLine(at(m_mast.first()), at(m_mast.last()));
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        for (qsizetype i = 1; i < m_mast.size(); ++i) {
            p.drawEllipse(at(m_mast[i]), 4.0, 4.0);
        }
    }
    p.restore();

    if (m_markerStep > 0.0) {
        p.setPen(QPen(theme.color(this, hasFocus() ? QStringLiteral("color.canon.aqua")
                                                   : QStringLiteral("color.canon.muted")),
                      hasFocus() ? 2.0 : 1.0));
        const double x = at({m_marker, 0.0}).x();
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
    }

    const QList<QRectF> legend = legendRects();
    for (qsizetype i = 0; i < legend.size(); ++i) {
        const QRectF& box = legend[i];
        p.setPen(penFor(m_curves[i]));
        p.drawLine(QPointF(box.left(), box.center().y()),
                   QPointF(box.left() + kLegendSample, box.center().y()));
        p.setPen(ink);
        const QRectF text = box.adjusted(kLegendSample + 6.0, 0.0, 0.0, 0.0);
        p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                   fm.elidedText(m_curves[i].name, Qt::ElideRight, text.width() + 1.0));
    }
}

void TerrainPlot::moveMarker(double x)
{
    const double stepped =
        std::clamp(std::round(x / m_markerStep) * m_markerStep, m_markerLow, m_x.high);
    if (stepped != m_marker) {
        setMarker(stepped);
        emit markerMoved(m_marker);
    }
}

void TerrainPlot::moveMarkerTo(const QPointF& position)
{
    const QRectF plot = plotRect();
    if (plot.width() > 0.0) {
        moveMarker(m_x.low + (position.x() - plot.left()) / plot.width() * (m_x.high - m_x.low));
    }
}

void TerrainPlot::mousePressEvent(QMouseEvent* event)
{
    // Without a marker, let the press through: it drags the window.
    if (m_markerStep <= 0.0) {
        QWidget::mousePressEvent(event);
        return;
    }
    moveMarkerTo(event->position());
}

void TerrainPlot::mouseMoveEvent(QMouseEvent* event)
{
    if (m_markerStep <= 0.0) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    moveMarkerTo(event->position());
}

void TerrainPlot::keyPressEvent(QKeyEvent* event)
{
    if (m_markerStep > 0.0) {
        switch (event->key()) {
        case Qt::Key_Left: moveMarker(m_marker - m_markerStep); return;
        case Qt::Key_Right: moveMarker(m_marker + m_markerStep); return;
        case Qt::Key_PageDown: moveMarker(m_marker - m_x.step); return;
        case Qt::Key_PageUp: moveMarker(m_marker + m_x.step); return;
        case Qt::Key_Home: moveMarker(m_markerLow); return;
        case Qt::Key_End: moveMarker(m_x.high); return;
        default: break;
        }
    }
    QWidget::keyPressEvent(event);
}

} // namespace AetherSDR
