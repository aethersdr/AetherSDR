#include "TerrainInstruments.h"

#include "StageControls.h"
#include "StageLight.h"
#include "core/ThemeManager.h"
#include "models/TerrainAnalysisModel.h"

#include <QConicalGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QSpinBox>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kMetersPerFoot = 0.3048;
constexpr double kMastTop = 17.0;     // in line with the other instruments
constexpr double kMastFoot = 20.0;
constexpr double kGrab = 14.0;
constexpr double kPi = std::numbers::pi;

} // namespace

// ── Mast ────────────────────────────────────────────────────────────────

TerrainMast::TerrainMast(QWidget* parent)
    : QWidget(parent)
{
    setFixedWidth(64);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
}

double TerrainMast::fullScale() const
{
    double tallest = 0.0;
    for (const Antenna& antenna : m_antennas) {
        tallest = std::max(tallest, antenna.heightFt * (m_metric ? kMetersPerFoot : 1.0));
    }
    const double limit = kTerrainMaxElementFt * (m_metric ? kMetersPerFoot : 1.0);
    for (const double scale : {20.0, 40.0, 60.0, 80.0, 120.0, 160.0, 200.0, 320.0, 480.0, 640.0}) {
        if (scale >= (m_metric ? 20.0 : 60.0) && scale >= 1.15 * tallest) {
            return scale;
        }
    }
    return limit;
}

void TerrainMast::setAntennas(const std::vector<Antenna>& antennas, bool metric)
{
    m_antennas = antennas;
    const bool sameUnits = m_metric == metric;
    m_metric = metric;
    // The scale stays put under a hand, except where it has run out.
    if (m_dragging < 0 || !sameUnits) {
        m_scale = fullScale();
    }
    QStringList parts;
    for (const Antenna& antenna : m_antennas) {
        parts << tr("%1 at %2 %3").arg(antenna.id).arg(
            QString::number(antenna.heightFt * (metric ? kMetersPerFoot : 1.0), 'f', 0),
            metric ? tr("m") : tr("ft"));
    }
    setAccessibleDescription(parts.join(QStringLiteral(", ")));
    update();
}

double TerrainMast::yOf(double heightFt) const
{
    const double share = heightFt * (m_metric ? kMetersPerFoot : 1.0) / m_scale;
    return height() - kMastFoot - std::clamp(share, 0.0, 1.0) * (height() - kMastFoot - kMastTop);
}

void TerrainMast::paintEvent(QPaintEvent*)
{
    const Palette c = paletteFor(this);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const double x = width() - 16.0;
    const double ground = height() - kMastFoot;
    p.setFont(sized(this, 9, QFont::DemiBold));
    p.setPen(c.soft);
    p.drawText(QRectF(0.0, -1.0, width(), 12.0), Qt::AlignCenter, tr("MAST"));
    p.setFont(sized(this, 9));
    for (int i = 0; i <= 4; ++i) {
        const double value = m_scale * i / 4.0;
        const double y = ground - (ground - kMastTop) * i / 4.0;
        drawTick(p, c, y, 0.0, x - 15.0, Qt::AlignRight, QString::number(value, 'f', 0), x - 12.0, x - 7.0);
    }
    p.setPen(c.muted);
    p.drawText(QRectF(0.0, height() - 13.0, x - 15.0, 12.0), Qt::AlignRight, m_metric ? tr("m") : tr("ft"));

    // The ground it stands on.
    p.setPen(QPen(withAlpha(c.accent, 0.6), 1.6));
    p.drawLine(QPointF(x - 12.0, ground), QPointF(x + 12.0, ground));
    for (int i = -2; i <= 2; ++i) {
        p.setPen(QPen(withAlpha(c.accent, 0.3), 1.0));
        p.drawLine(QPointF(x + 5.0 * i + 2.0, ground + 1.0), QPointF(x + 5.0 * i - 2.0, ground + 6.0));
    }
    p.setPen(QPen(withAlpha(c.lineHi, 0.8), 3.0, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(x, kMastTop), QPointF(x, ground));
    double highest = ground;
    for (const Antenna& antenna : m_antennas) {
        highest = std::min(highest, yOf(antenna.heightFt));
    }
    if (ground - highest > 0.5) {
        drawLightBar(p, QPointF(x, ground), QPointF(x, highest), c.accent, 3.0);
    }
    p.setFont(sized(this, 9, QFont::DemiBold));
    for (const Antenna& antenna : m_antennas) {
        const double y = yOf(antenna.heightFt);
        drawHandle(p, c, x, y, m_dragging == antenna.id);
        if (antenna.reversed) {
            // Fed the other way round: a hollow middle, not only another color.
            p.setPen(QPen(c.peak, 1.4));
            p.setBrush(c.ground);
            p.drawEllipse(QPointF(x, y), 2.6, 2.6);
        }
    }
}

void TerrainMast::drag(double y)
{
    const double room = height() - kMastFoot - kMastTop;
    const double share = std::clamp((height() - kMastFoot - y) / room, 0.0, 1.0);
    const double value = std::max(1.0, std::round(share * m_scale));
    emit heightDragged(m_dragging, value / (m_metric ? kMetersPerFoot : 1.0));
}

void TerrainMast::mousePressEvent(QMouseEvent* event)
{
    double nearest = kGrab;
    for (const Antenna& antenna : m_antennas) {
        const double away = std::abs(yOf(antenna.heightFt) - event->position().y());
        if (away < nearest) {
            nearest = away;
            m_dragging = antenna.id;
        }
    }
    if (m_dragging < 0) {
        QWidget::mousePressEvent(event);  // moves the window
        return;
    }
    update();
}

void TerrainMast::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging < 0) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    drag(event->position().y());
}

void TerrainMast::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_dragging < 0) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    m_dragging = -1;
    m_scale = fullScale();
    update();
}

// ── Compass ─────────────────────────────────────────────────────────────

TerrainCompass::TerrainCompass(QWidget* parent)
    : QWidget(parent)
    , m_field(new QSpinBox(this))
{
    m_field->setRange(0, 359);
    m_field->setWrapping(true);
    m_field->setSuffix(QStringLiteral("°"));
    m_field->setKeyboardTracking(false);
    m_field->setAlignment(Qt::AlignCenter);
    ThemeManager::instance().applyStyleSheet(m_field, QStringLiteral(
        "QSpinBox { background: transparent; color: {{color.canon.ink}}; border: 1px solid transparent;"
        " border-radius: 5px; padding: 0; font-size: 21px; font-weight: 600;"
        " selection-background-color: {{color.canon.cyan}}; selection-color: {{color.canon.onAccent}}; }"
        // Not NoButtons: with a style sheet Qt then leaves the number no room.
        "QSpinBox::up-button { subcontrol-origin: border; subcontrol-position: top right; width: 0; border: none; }"
        "QSpinBox::down-button { subcontrol-origin: border; subcontrol-position: bottom right; width: 0; border: none; }"
        "QSpinBox:focus { background: {{color.canon.control}}; border: 1px solid {{color.canon.cyan}}; }"));
    connect(m_field, &QSpinBox::valueChanged, this, qOverload<>(&QWidget::update));
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
    setCursor(Qt::PointingHandCursor);
    m_field->setCursor(Qt::IBeamCursor);
}

QRectF TerrainCompass::dial() const
{
    const double size = std::min(width(), height()) - 4.0;
    return {(width() - size) / 2.0, (height() - size) / 2.0, size, size};
}

void TerrainCompass::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    const QPointF center = dial().center();
    m_field->setGeometry(qRound(center.x()) - 31, qRound(center.y()) - 15, 62, 30);
}

void TerrainCompass::paintEvent(QPaintEvent*)
{
    const Palette c = paletteFor(this);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = dial();
    const QPointF center = r.center();
    const double radius = r.width() / 2.0;
    const auto away = [&](double degrees, double share) {
        const double turn = degrees * kPi / 180.0;
        return center + QPointF(std::sin(turn), -std::cos(turn)) * radius * share;
    };

    QRadialGradient deep(center, radius);
    deep.setColorAt(0.0, withAlpha(c.ground, 0.95));
    deep.setColorAt(0.8, withAlpha(c.ground, 0.80));
    deep.setColorAt(1.0, withAlpha(c.ground, 0.45));
    p.setPen(Qt::NoPen);
    p.setBrush(deep);
    p.drawEllipse(r);
    drawGlassLip(p, c, r, radius);

    // The beam: a wedge of light, brightest in its middle.
    const double bearing = m_field->value();
    constexpr double kHalf = 24.0;
    QConicalGradient sweep(center, 90.0 - bearing - kHalf);
    const double turn = 2.0 * kHalf / 360.0;
    sweep.setColorAt(0.0, withAlpha(c.accent, 0.0));
    sweep.setColorAt(0.5 * turn, withAlpha(c.accent, 0.62));
    sweep.setColorAt(turn, withAlpha(c.accent, 0.0));
    sweep.setColorAt(1.0, withAlpha(c.accent, 0.0));
    QPainterPath wedge;
    wedge.addEllipse(center, 0.80 * radius, 0.80 * radius);
    QPainterPath hub;
    hub.addEllipse(center, 0.44 * radius, 0.44 * radius);
    p.setPen(Qt::NoPen);
    p.setBrush(sweep);
    p.drawPath(wedge.subtracted(hub));

    for (int degrees = 0; degrees < 360; degrees += 10) {
        const bool major = degrees % 30 == 0;
        p.setPen(QPen(major ? c.soft : c.lineHi, major ? 1.4 : 1.0));
        p.drawLine(away(degrees, 0.96), away(degrees, major ? 0.88 : 0.92));
    }
    p.setPen(QPen(c.lineHi, 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(center, 0.44 * radius, 0.44 * radius);
    const std::pair<int, QString> points[] = {{0, tr("N")}, {90, tr("E")}, {180, tr("S")}, {270, tr("W")}};
    for (const auto& [degrees, letter] : points) {
        const QPointF at = away(degrees, 0.73);
        p.setFont(sized(this, 12, QFont::DemiBold));
        p.setPen(degrees == 0 ? c.bright : c.soft);
        p.drawText(QRectF(at.x() - 10.0, at.y() - 9.0, 20.0, 18.0), Qt::AlignCenter, letter);
    }

    const QPointF tip = away(bearing, 0.92);
    QRadialGradient glow(tip, 14.0);
    glow.setColorAt(0.0, withAlpha(c.accent, 0.8));
    glow.setColorAt(1.0, withAlpha(c.accent, 0.0));
    p.setPen(Qt::NoPen);
    p.setBrush(glow);
    p.drawEllipse(tip, 14.0, 14.0);
    p.setPen(QPen(c.accent, 1.6));
    p.setBrush(c.hot);
    p.drawEllipse(tip, 5.0, 5.0);
}

void TerrainCompass::turnTo(const QPointF& position)
{
    const QPointF from = position - dial().center();
    if (std::hypot(from.x(), from.y()) < 4.0) {
        return;
    }
    const int degrees = qRound(std::atan2(from.x(), -from.y()) * 180.0 / kPi);
    m_field->setValue((degrees + 360) % 360);
}

void TerrainCompass::mousePressEvent(QMouseEvent* event)
{
    turnTo(event->position());
}

void TerrainCompass::mouseMoveEvent(QMouseEvent* event)
{
    if (event->buttons() & Qt::LeftButton) {
        turnTo(event->position());
    }
}

} // namespace AetherSDR
