#include "TerrainGainView.h"

#include "core/ThemeManager.h"

#include <QAccessible>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kGainRangeDb = 35.0;
constexpr double kLastDegrees = TerrainPattern::angleDegrees(TerrainPattern::kAngles - 1);
constexpr double kLegendSample = 44.0;
constexpr double kGlideShare = 0.28;  // of the way, each frame

} // namespace

std::size_t strongestTerrainAngle(const TerrainPattern& pattern)
{
    return static_cast<std::size_t>(
        std::max_element(pattern.gainDbi.begin() + kTerrainFirstAngle, pattern.gainDbi.end())
        - pattern.gainDbi.begin());
}

double terrainGainTop(const QList<TerrainCurve>& curves)
{
    if (curves.isEmpty()) {
        return 20.0;
    }
    double strongest = -100.0;
    for (const TerrainCurve& curve : curves) {
        strongest = std::max(strongest, curve.pattern.gainDbi[strongestTerrainAngle(curve.pattern)]);
    }
    return 5.0 * std::ceil((strongest + 0.5) / 5.0);
}

double terrainGridStep(double range, int lines)
{
    const double raw = range / std::max(lines, 1);
    if (!(raw > 0.0) || !std::isfinite(raw)) {
        return 1.0;
    }
    const double power = std::pow(10.0, std::floor(std::log10(raw)));
    const double lead = raw / power;
    return power * (lead <= 1.0 ? 1.0 : lead <= 2.0 ? 2.0 : lead <= 5.0 ? 5.0 : 10.0);
}

// ── Both pictures ───────────────────────────────────────────────────────

TerrainView::TerrainView(QWidget* parent)
    : StageView(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);
    setRunning(true);
}

void TerrainView::setCurves(const QList<TerrainCurve>& curves)
{
    // From nothing, a picture starts at what was calculated.
    m_gliding = isVisible() && !isMotionReduced() && !m_curves.isEmpty() && !curves.isEmpty();
    m_curves = curves;
    m_top = terrainGainTop(curves);
    if (!m_gliding) {
        settle();
    }
    updateTimer();
    curvesChanged();
    update();
}

void TerrainView::setDimmed(bool dimmed)
{
    if (m_dimmed != dimmed) {
        m_dimmed = dimmed;
        update();
    }
}

void TerrainView::setMarker(std::size_t angle)
{
    angle = std::clamp(angle, kTerrainFirstAngle, TerrainPattern::kAngles - 1);
    if (m_marker != angle) {
        m_marker = angle;
        update();
    }
}

void TerrainView::setSummary(const QString& text)
{
    if (text == m_summary) {
        return;
    }
    m_summary = text;
    QAccessibleValueChangeEvent event(this, text);
    QAccessible::updateAccessibility(&event);
}

bool TerrainView::advance(qint64)
{
    if (!m_gliding) {
        return false;
    }
    const auto& target = m_curves.first().pattern.gainDbi;
    double furthest = 0.0;
    for (std::size_t i = 0; i < m_shown.size(); ++i) {
        m_shown[i] += kGlideShare * (target[i] - m_shown[i]);
        furthest = std::max(furthest, std::abs(target[i] - m_shown[i]));
    }
    if (furthest <= 0.05) {
        settle();
        update();
    }
    return m_gliding;
}

void TerrainView::settle()
{
    m_gliding = false;
    if (!m_curves.isEmpty()) {
        m_shown = m_curves.first().pattern.gainDbi;
    }
}

void TerrainView::drawCurve(QPainter& p, const Palette& c, const TerrainCurve& curve,
                            const QPolygonF& line) const
{
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(withAlpha(c.ground, 0.8), 4.0, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
    p.drawPolyline(line);
    p.setPen(penFor(curve, 1.7));
    p.drawPolyline(line);
}

double TerrainView::calm() const
{
    double jumps = 0.0;
    for (std::size_t i = kTerrainFirstAngle + 1; i + 1 < m_shown.size(); ++i) {
        jumps += std::abs(m_shown[i - 1] - 2.0 * m_shown[i] + m_shown[i + 1]);
    }
    return std::clamp(1.3 - jumps / static_cast<double>(m_shown.size()), 0.0, 1.0);
}

QPen TerrainView::penFor(const TerrainCurve& curve, double width) const
{
    QPen pen(ThemeManager::instance().color(this, curve.colorToken), width, Qt::SolidLine,
             Qt::FlatCap, Qt::RoundJoin);
    if (!curve.dashes.isEmpty()) {
        pen.setDashPattern(curve.dashes);
    }
    return pen;
}

void TerrainView::moveMarker(double degrees)
{
    const double index = std::round(degrees / TerrainPattern::kStepDegrees) - 1.0;
    const auto angle = static_cast<std::size_t>(
        std::clamp(index, static_cast<double>(kTerrainFirstAngle),
                   static_cast<double>(TerrainPattern::kAngles - 1)));
    if (angle != m_marker) {
        setMarker(angle);
        emit markerMoved(angle);
    }
}

void TerrainView::mousePressEvent(QMouseEvent* event)
{
    moveMarker(angleAt(event->position()));
}

void TerrainView::mouseMoveEvent(QMouseEvent* event)
{
    moveMarker(angleAt(event->position()));
}

void TerrainView::keyPressEvent(QKeyEvent* event)
{
    const double now = TerrainPattern::angleDegrees(m_marker);
    switch (event->key()) {
    case Qt::Key_Left:
    case Qt::Key_Down: moveMarker(now - TerrainPattern::kStepDegrees); return;
    case Qt::Key_Right:
    case Qt::Key_Up: moveMarker(now + TerrainPattern::kStepDegrees); return;
    case Qt::Key_PageDown: moveMarker(now - 5.0); return;
    case Qt::Key_PageUp: moveMarker(now + 5.0); return;
    case Qt::Key_Home: moveMarker(0.0); return;
    case Qt::Key_End: moveMarker(kLastDegrees); return;
    default: StageView::keyPressEvent(event);
    }
}

// ── Gain by angle ───────────────────────────────────────────────────────

TerrainGainView::TerrainGainView(QWidget* parent)
    : TerrainView(parent)
{
}

QList<QRectF> TerrainGainView::legendRects() const
{
    if (curves().size() < 2) {
        return {};
    }
    const QFontMetricsF fm(sized(this, 10));
    const double left = 34.0;
    const double right = width() - 12.0;
    QList<QRectF> rects;
    double x = left;
    double y = 0.0;
    for (const TerrainCurve& curve : curves()) {
        const double wide =
            std::min(kLegendSample + 7.0 + fm.horizontalAdvance(curve.name), right - left);
        if (x > left && x + wide > right) {
            x = left;
            y += fm.height() + 1.0;
        }
        rects.append({x, y, wide, fm.height()});
        x += wide + 16.0;
    }
    const double up = height() - y - fm.height() - 6.0;
    for (QRectF& rect : rects) {
        rect.translate(0.0, up);
    }
    return rects;
}

QRectF TerrainGainView::plotRect() const
{
    const QList<QRectF> legend = legendRects();
    const double foot = (legend.isEmpty() ? height() - 6.0 : legend.first().top() - 2.0) - 15.0;
    return {34.0, 14.0, width() - 34.0 - 16.0, std::max(20.0, foot - 14.0)};
}

QPointF TerrainGainView::at(const QRectF& plot, double degrees, double dbi) const
{
    return {plot.left() + degrees / kLastDegrees * plot.width(),
            plot.top() + (top() - dbi) / kGainRangeDb * plot.height()};
}

double TerrainGainView::angleAt(const QPointF& position) const
{
    const QRectF plot = plotRect();
    return (position.x() - plot.left()) / plot.width() * kLastDegrees;
}

void TerrainGainView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF plot = plotRect();
    drawField(p, c, QRectF(rect()), QPointF(plot.left() + 0.25 * plot.width(), plot.center().y()));
    p.setFont(sized(this, 9));
    const int dbStep = plot.height() < 110.0 ? 10 : 5;
    for (int db = static_cast<int>(top()); db >= top() - kGainRangeDb; db -= dbStep) {
        const double y = at(plot, 0.0, db).y();
        p.setPen(QPen(withAlpha(c.ink, db == 0 ? 0.20 : 0.08), 1.0));
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        p.setPen(c.muted);
        p.drawText(QRectF(0.0, y - 7.0, plot.left() - 6.0, 14.0), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(db));
    }
    for (int degrees = 0; degrees <= 35; degrees += 5) {
        const double x = at(plot, degrees, 0.0).x();
        p.setPen(QPen(withAlpha(c.ink, 0.08), 1.0));
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        p.setPen(c.muted);
        p.drawText(QRectF(x - 20.0, plot.bottom() + 2.0, 40.0, 13.0), Qt::AlignCenter,
                   QString::number(degrees) + QChar(0x00b0));
    }
    p.setPen(c.muted);
    p.drawText(QRectF(4.0, 1.0, 40.0, 12.0), Qt::AlignLeft | Qt::AlignVCenter, tr("dBi"));
}

void TerrainGainView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF plot = plotRect();
    const auto lineOf = [&](const std::array<double, TerrainPattern::kAngles>& gains) {
        QPolygonF line;
        for (std::size_t i = kTerrainFirstAngle; i < gains.size(); ++i) {
            line.append(at(plot, TerrainPattern::angleDegrees(i), gains[i]));
        }
        return line;
    };
    p.save();
    p.setClipRect(plot);
    p.setBrush(Qt::NoBrush);
    const double x = at(plot, TerrainPattern::angleDegrees(marker()), 0.0).x();
    if (!curves().isEmpty()) {
        p.setOpacity(light());
        const QPolygonF line = lineOf(shown());
        QPolygonF area = line;
        area << QPointF(line.last().x(), plot.bottom()) << QPointF(line.first().x(), plot.bottom());
        QLinearGradient fill(plot.topLeft(), plot.bottomLeft());
        fill.setColorAt(0.0, withAlpha(c.accent, 0.34));
        fill.setColorAt(1.0, withAlpha(c.accent, 0.02));
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawPolygon(area);
        p.setOpacity(1.0);
        for (qsizetype i = curves().size() - 1; i > 0; --i) {
            drawCurve(p, c, curves()[i], lineOf(curves()[i].pattern.gainDbi));
        }
        p.setOpacity(light());
        p.setBrush(Qt::NoBrush);
        const double glow = calm();
        for (const auto& [alpha, width] : {std::pair{0.10 * glow, 11.0}, {0.24 * glow, 5.5}, {1.0, 1.2 + 0.8 * glow}}) {
            p.setPen(QPen(withAlpha(c.bright, alpha), width, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
            p.drawPolyline(line);
        }
        const std::size_t peak = strongestTerrainAngle(curves().first().pattern);
        p.setPen(QPen(c.ground, 1.0));
        p.setBrush(c.peak);
        p.drawEllipse(at(plot, TerrainPattern::angleDegrees(peak), shown()[peak]), 3.6, 3.6);
        p.setOpacity(1.0);
        const QPointF dot(x, at(plot, 0.0, shown()[marker()]).y());
        p.setPen(QPen(withAlpha(c.hot, hasFocus() ? 1.0 : 0.55), hasFocus() ? 2.0 : 1.0));
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        drawGlow(p, dot, 0.8 * light(), true);
        p.setPen(QPen(c.ground, 1.5));
        p.setBrush(c.hot);
        p.drawEllipse(dot, 4.5, 4.5);
    }
    p.restore();

    p.setFont(sized(this, 10));
    const QFontMetricsF fm(p.font());
    const QList<QRectF> legend = legendRects();
    for (qsizetype i = 0; i < legend.size(); ++i) {
        const QRectF& box = legend[i];
        p.setPen(penFor(curves()[i], 2.0));
        p.drawLine(QPointF(box.left(), box.center().y()),
                   QPointF(box.left() + kLegendSample, box.center().y()));
        p.setPen(c.soft);
        const QRectF text = box.adjusted(kLegendSample + 6.0, 0.0, 0.0, 0.0);
        p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                   fm.elidedText(curves()[i].name, Qt::ElideRight, text.width() + 1.0));
    }
}

} // namespace AetherSDR
