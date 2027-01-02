#include "TerrainSceneView.h"

#include "StageControls.h"

#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kLobeRangeDb = 30.0;
constexpr double kDegrees = 180.0 / std::numbers::pi;
constexpr double kMetersPerFoot = 0.3048;
constexpr double kMostRelief = 0.46;  // of the picture's height
constexpr double kEarth = 26.0;       // under the lowest ground
constexpr double kSkyCell = 2.0;      // pixels a side, at least: the light is soft
constexpr double kMostSkyCells = 60000.0;

double smooth(double from, double to, double x)
{
    const double t = std::clamp((x - from) / (to - from), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

void glowLine(QPainter& p, const QPolygonF& line, const QColor& halo, const QColor& core,
              double width, double glow = 1.0)
{
    p.setBrush(Qt::NoBrush);
    for (const auto& [alpha, extra] : {std::pair{0.10, 10.0}, {0.24, 4.0}}) {
        p.setPen(QPen(withAlpha(halo, alpha * glow), width + extra, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
        p.drawPolyline(line);
    }
    p.setPen(QPen(core, width, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
    p.drawPolyline(line);
}

} // namespace

TerrainSceneView::TerrainSceneView(QWidget* parent)
    : TerrainView(parent)
{
}

void TerrainSceneView::setTerrain(const QString& name, const std::vector<TerrainPoint>& profile,
                                  const std::vector<double>& heightsFt, double uprightFt,
                                  bool metric)
{
    m_name = name;
    m_profile = profile;
    m_heights = heightsFt;
    std::sort(m_heights.begin(), m_heights.end());
    m_uprightFt = uprightFt;
    m_metric = metric;
    place();
    invalidateStill();
}

void TerrainSceneView::setMessage(const QString& text)
{
    if (m_message != text) {
        m_message = text;
        update();
    }
}

void TerrainSceneView::resizeEvent(QResizeEvent* event)
{
    TerrainView::resizeEvent(event);
    place();
}

void TerrainSceneView::place()
{
    if (m_profile.size() < 2) {
        return;
    }
    Place s;
    s.left = 34.0;
    s.right = width() - 54.0;
    s.top = 44.0;
    s.bottom = height() - 20.0;
    const auto [low, high] = std::minmax_element(
        m_profile.begin(), m_profile.end(),
        [](const TerrainPoint& a, const TerrainPoint& b) { return a.heightFt < b.heightFt; });
    s.perFoot = (s.right - s.left) / m_profile.back().distanceFt;
    // The antenna counts too: in a low window there must be sky above it.
    const double highest = std::max(high->heightFt, m_profile.front().heightFt
                                                        + (m_heights.empty() ? 0.0 : m_heights.back())
                                                        + m_uprightFt);
    const double relief = (highest - low->heightFt) * s.perFoot;
    const double most = std::max(10.0, std::min(kMostRelief * (s.bottom - 10.0),
                                                s.bottom - kEarth - s.top - 60.0));
    // More than this would crowd the high angles together.
    for (const double stretch : {3.0, 2.5, 2.0, 1.5, 1.0, 0.8, 0.6, 0.5, 0.4, 0.3, 0.2}) {
        s.stretch = stretch;
        if (relief * stretch <= most) {
            break;
        }
    }
    if (relief * s.stretch > most) {
        s.stretch = most / relief;
    }
    s.lowFt = low->heightFt;
    s.lowY = s.bottom - kEarth;
    m_place = s;
    double middle = m_uprightFt / 2.0;
    for (const double height : m_heights) {
        middle += height / static_cast<double>(m_heights.size());
    }
    m_place.origin = {s.left, yOf(m_profile.front().heightFt + middle)};
    m_place.reachX = s.right - s.left - 8.0;
    m_place.reachY = std::max(1.0, m_place.origin.y() - s.top);
}

double TerrainSceneView::yOf(double heightFt) const
{
    return m_place.lowY - (heightFt - m_place.lowFt) * m_place.perFoot * m_place.stretch;
}

QPointF TerrainSceneView::onRay(double degrees, double share) const
{
    const double slope = m_place.stretch * std::tan(degrees / kDegrees);
    const double x = share / std::hypot(1.0 / m_place.reachX, slope / m_place.reachY);
    return m_place.origin + QPointF(x, -slope * x);
}

double TerrainSceneView::shareOf(double dbi) const
{
    return std::clamp((dbi - top() + kLobeRangeDb) / kLobeRangeDb, 0.0, 1.0);
}

double TerrainSceneView::angleAt(const QPointF& position) const
{
    const QPointF from = position - m_place.origin;
    return from.x() <= 0.0 ? (from.y() < 0.0 ? 35.0 : 0.0)
                           : kDegrees * std::atan(-from.y() / from.x() / m_place.stretch);
}

QPolygonF TerrainSceneView::lobe(const std::array<double, TerrainPattern::kAngles>& gains) const
{
    QPolygonF line;
    for (std::size_t i = kTerrainFirstAngle; i < gains.size(); ++i) {
        line << onRay(TerrainPattern::angleDegrees(i), shareOf(gains[i]));
    }
    return line;
}

// ── What stands still ───────────────────────────────────────────────────

void TerrainSceneView::paintStill(QPainter& p, const Palette& c)
{
    drawField(p, c, QRectF(rect()), m_place.origin);
    if (m_profile.size() < 2) {
        return;
    }
    p.setFont(sized(this, 9));
    p.setBrush(Qt::NoBrush);
    // Equal gain: the outermost line is the top of the scale.
    for (const int down : {0, 10, 20}) {
        QPolygonF line;
        for (int half = 2; half <= 70; ++half) {
            line << onRay(half / 2.0, 1.0 - down / kLobeRangeDb);
        }
        p.setPen(QPen(withAlpha(c.ink, down == 0 ? 0.22 : 0.11), 1.0));
        p.drawPolyline(line);
    }
    for (int degrees = 5; degrees <= 35; degrees += 5) {
        p.setPen(QPen(withAlpha(c.ink, 0.09), 1.0));
        p.drawLine(onRay(degrees, 0.08), onRay(degrees, 1.0));
        const QPointF end = onRay(degrees, 1.0);
        QPointF out = end - m_place.origin;
        out /= std::hypot(out.x(), out.y());
        const QPointF text = end + out * 11.0;
        p.setPen(c.muted);
        p.drawText(QRectF(text.x() - 16.0, text.y() - 7.0, 32.0, 14.0), Qt::AlignCenter,
                   QString::number(degrees) + QChar(0x00b0));
    }
    // Along the ground; the last number names the unit.
    const double perFoot = m_metric ? kMetersPerFoot : 1.0;
    const double reach = m_profile.back().distanceFt * perFoot;
    const bool thousands = m_metric && reach >= 2000.0;
    const double end = thousands ? reach / 1000.0 : reach;
    const QString unit = thousands ? tr("km") : m_metric ? tr("m") : tr("ft");
    const double step = terrainGridStep(end, 9);
    for (double at = 0.0; at <= end * 1.0001; at += step) {
        const double x = m_place.left + at / end * (m_place.right - m_place.left);
        const bool last = at + step > end * 1.0001;
        p.setPen(c.muted);
        const QString number = QString::number(at, 'f', step < 1.0 ? 1 : 0);
        p.drawText(QRectF(x - 40.0, height() - 17.0, 80.0, 13.0), Qt::AlignCenter,
                   last ? number + QLatin1Char(' ') + unit : number);
        p.setPen(QPen(c.lineHi, 1.0));
        p.drawLine(QPointF(x, m_place.bottom), QPointF(x, m_place.bottom + 3.0));
    }
    // The name of the ground, and how it is drawn.
    const QFont bold = sized(this, 12, QFont::DemiBold);
    const QFontMetricsF metrics(bold);
    const QString name = metrics.elidedText(m_name, Qt::ElideMiddle, width() * 0.3);
    p.setFont(bold);
    p.setPen(c.ink);
    p.drawText(QRectF(14.0, 8.0, width() * 0.3 + 2.0, 16.0), Qt::AlignLeft | Qt::AlignVCenter, name);
    p.setFont(sized(this, 10));
    p.setPen(c.muted);
    const double s = m_place.stretch;
    p.drawText(QRectF(14.0 + metrics.horizontalAdvance(name) + 10.0, 8.0, 190.0, 16.0),
               Qt::AlignLeft | Qt::AlignVCenter,
               std::abs(s - 1.0) < 0.01 ? tr("Drawn to scale")
                                        : tr("Heights and angles drawn %1×").arg(s, 0, 'g', 2));
}

// ── Light ───────────────────────────────────────────────────────────────

void TerrainSceneView::paintSky(QPainter& p, const Palette& c)
{
    const QRectF area(m_place.origin.x(), m_place.top - 2.0, m_place.reachX + 2.0,
                      m_place.reachY + 2.0);
    const double cell = std::max(kSkyCell, std::sqrt(area.width() * area.height() / kMostSkyCells));
    const QSize cells(std::max(1, qRound(area.width() / cell)),
                      std::max(1, qRound(area.height() / cell)));
    const SkyKey key{shown(), {m_place.reachX, m_place.reachY, m_place.stretch, top(), light()},
                     c.accent.rgba(), c.bright.rgba()};
    const auto draw = [&] {
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(QRectF(area.topLeft(), QSizeF(cells) * cell), m_sky);
    };
    if (m_sky.size() == cells && key == m_skyKey) {
        draw();
        return;
    }
    m_skyKey = key;
    if (m_sky.size() != cells) {
        m_sky = QImage(cells, QImage::Format_ARGB32_Premultiplied);
    }
    constexpr int kShades = 64;
    std::array<QColor, kShades> shades;
    for (int i = 0; i < kShades; ++i) {
        shades[static_cast<std::size_t>(i)] = mixed(c.accent, c.bright, i / (kShades - 1.0));
    }
    const double power = top();
    for (int row = 0; row < cells.height(); ++row) {
        auto* line = reinterpret_cast<QRgb*>(m_sky.scanLine(row));
        const double up = m_place.origin.y() - (area.top() + (row + 0.5) * cell);
        for (int column = 0; column < cells.width(); ++column) {
            const double along = (column + 0.5) * cell;
            const double degrees = kDegrees * std::atan(up / along / m_place.stretch);
            const double edge = smooth(0.6, 1.1, degrees) * (1.0 - smooth(34.6, 36.5, degrees));
            const double out = std::hypot(along / m_place.reachX, up / m_place.reachY);
            if (edge <= 0.0 || out >= 1.0) {
                line[column] = 0;
                continue;
            }
            const double spot = std::clamp(degrees / TerrainPattern::kStepDegrees - 1.0,
                                           static_cast<double>(kTerrainFirstAngle),
                                           static_cast<double>(TerrainPattern::kAngles - 1));
            const auto below = static_cast<std::size_t>(spot);
            const std::size_t above = std::min(below + 1, TerrainPattern::kAngles - 1);
            const double gain = std::lerp(shown()[below], shown()[above],
                                          spot - static_cast<double>(below));
            const double strength = std::min(1.0, std::pow(10.0, (gain - power) / 20.0));
            const double share = shareOf(gain);
            const double inside = 1.0 - smooth(share - 0.025, share + 0.005, out);
            // A body that brightens outward to the lobe's edge, and the beam
            // itself, which fades with distance and runs on past it.
            const double body = inside * (0.10 + 0.46 * strength * std::pow(out / std::max(share, 0.05), 2.0));
            const double beam = 0.62 * strength * strength * std::pow(1.0 - out, 0.9);
            const double alpha = std::clamp(edge * light() * (body + beam), 0.0, 0.95);
            const QColor& shade = shades[static_cast<std::size_t>(strength * (kShades - 1))];
            line[column] = qPremultiply(qRgba(shade.red(), shade.green(), shade.blue(),
                                              static_cast<int>(alpha * 255.0)));
        }
    }
    draw();
}

void TerrainSceneView::paintGround(QPainter& p, const Palette& c)
{
    QPolygonF surface;
    std::vector<bool> lit;
    surface.reserve(static_cast<qsizetype>(m_profile.size()));
    double steepest = -1e9;
    for (const TerrainPoint& point : m_profile) {
        const QPointF at(m_place.left + point.distanceFt * m_place.perFoot, yOf(point.heightFt));
        const double run = at.x() - m_place.left;
        const double rise = run > 0.0 ? (m_place.origin.y() - at.y()) / run : -1e9;
        lit.push_back(rise >= steepest - 1e-9);
        steepest = std::max(steepest, rise);
        surface << at;
    }
    // The ground runs on behind the antenna to the picture's edge.
    const QRectF field = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    QPolygonF body = surface;
    body << QPointF(m_place.right, m_place.bottom) << QPointF(field.left() + 12.0, m_place.bottom)
         << QPointF(field.left() + 12.0, surface.first().y());
    const double high = body.boundingRect().top();
    QLinearGradient earth(0.0, high, 0.0, m_place.bottom);
    earth.setColorAt(0.0, mixed(c.ground, c.accent, 0.26));
    earth.setColorAt(1.0, mixed(c.ground, c.accent, 0.05));
    p.setPen(Qt::NoPen);
    p.setBrush(earth);
    p.drawPolygon(body);

    // Layers under the surface, and the surface, lit or in the hill's shadow.
    const auto runs = [&](double down, const auto& draw) {
        QPolygonF run;
        for (qsizetype i = 0; i < surface.size(); ++i) {
            run << surface[i] + QPointF(0.0, down);
            const auto next = static_cast<std::size_t>(i + 1);
            if (next == lit.size() || lit[next] != lit[static_cast<std::size_t>(i)]) {
                const bool bright = lit[static_cast<std::size_t>(i)];
                if (next < lit.size()) {
                    run << surface[i + 1] + QPointF(0.0, down);
                }
                draw(run, bright);
                run.clear();
            }
        }
    };
    p.save();
    QPainterPath inside;
    inside.addPolygon(body);
    p.setClipPath(inside);
    p.setBrush(Qt::NoBrush);
    for (int layer = 1; layer <= 9; ++layer) {
        const double down = 5.0 * layer + 0.9 * layer * layer;
        runs(down, [&](const QPolygonF& run, bool bright) {
            p.setPen(QPen(withAlpha(c.accent, (bright ? 0.42 : 0.12) * std::pow(0.74, layer)), 1.0));
            p.drawPolyline(run);
        });
    }
    p.restore();
    p.setPen(QPen(withAlpha(c.accent, 0.5), 1.4));
    p.drawLine(QPointF(field.left() + 12.0, surface.first().y()), surface.first());
    runs(0.0, [&](const QPolygonF& run, bool bright) {
        if (bright) {
            glowLine(p, run, c.accent, mixed(c.accent, c.hot, 0.35), 1.8);
        } else {
            p.setPen(QPen(c.muted, 1.5));
            p.drawPolyline(run);
        }
    });

    // Heights, at the right.
    const double perFoot = m_metric ? kMetersPerFoot : 1.0;
    const double reliefFt = (m_place.lowY - high) / (m_place.perFoot * m_place.stretch);
    const double low = m_place.lowFt * perFoot;
    const double rangeUnits = reliefFt * perFoot;
    p.setFont(sized(this, 9));
    if (m_place.lowY - high < 24.0) {
        p.setPen(c.muted);
        p.drawText(QRectF(m_place.right + 6.0, surface.last().y() - 7.0, 50.0, 14.0),
                   Qt::AlignLeft | Qt::AlignVCenter,
                   tr("%1 %2").arg(QString::number(m_profile.back().heightFt * perFoot, 'f', 0),
                                   m_metric ? tr("m") : tr("ft")));
        return;
    }
    const double step = terrainGridStep(rangeUnits, 3);
    for (double at = std::ceil(low / step) * step; at <= low + rangeUnits * 1.001; at += step) {
        const double y = yOf(at / perFoot);
        const bool last = at + step > low + rangeUnits * 1.001;
        const QString number = QString::number(at, 'f', step < 1.0 ? 1 : 0);
        drawTick(p, c, y, m_place.right + 9.0, 46.0, Qt::AlignLeft,
                 last ? number + QLatin1Char(' ') + (m_metric ? tr("m") : tr("ft")) : number,
                 m_place.right + 2.0, m_place.right + 6.0);
    }
}

void TerrainSceneView::paintNumbers(QPainter& p, const Palette& c)
{
    const double wide = 132.0;
    const double x = width() - wide - 6.0;
    if (curves().isEmpty() || light() < 1.0) {
        p.setFont(sized(this, 12, QFont::DemiBold));
        p.setPen(c.soft);
        p.drawText(QRectF(x - wide, 10.0, 2.0 * wide - 8.0, 32.0),
                   Qt::AlignRight | Qt::AlignTop | Qt::TextWordWrap, m_message);
        return;
    }
    const TerrainPattern& pattern = curves().first().pattern;
    const std::size_t peak = strongestTerrainAngle(pattern);
    const auto number = [](double value, bool sign) {
        const double rounded = std::round(value * 10.0) / 10.0;
        return (rounded < 0.0 ? QString(QChar(0x2212)) : sign && rounded > 0.0 ? QStringLiteral("+") : QString())
            + QString::number(std::abs(rounded), 'f', 1);
    };
    const QString angle = QString::number(TerrainPattern::angleDegrees(peak), 'f', 2);
    drawNumeral(p, c, QRectF(x, 12.0, wide, 42.0), number(pattern.gainDbi[peak], false), tr("dBi"),
                tr("Strongest, at %1°").arg(angle));
    if (curves().size() > 1 && curves()[1].isReference) {
        drawNumeral(p, c, QRectF(x - wide, 12.0, wide, 42.0),
                    number(pattern.gainDbi[peak] - curves()[1].pattern.gainDbi[peak], true), tr("dB"),
                    tr("over level ground there"));
    }
}

void TerrainSceneView::paintLive(QPainter& p, const Palette& c)
{
    if (m_profile.size() < 2) {
        return;
    }
    const double reading = TerrainPattern::angleDegrees(marker());
    if (!curves().isEmpty()) {
        paintSky(p, c);
        for (qsizetype i = curves().size() - 1; i > 0; --i) {
            drawCurve(p, c, curves()[i], lobe(curves()[i].pattern.gainDbi));
        }
        p.setOpacity(light());
        glowLine(p, lobe(shown()), c.bright, c.bright, 1.0 + calm(), calm());
        p.setOpacity(1.0);
        // The angle being read: a ray, drawn before the ground, so that a hill
        // in its way hides it.
        const QPointF end = onRay(reading, 1.0);
        QLinearGradient ray(m_place.origin, end);
        ray.setColorAt(0.0, withAlpha(c.hot, 0.25));
        ray.setColorAt(1.0, withAlpha(c.hot, hasFocus() ? 1.0 : 0.75));
        p.setPen(QPen(ray, hasFocus() ? 2.4 : 1.4));
        p.drawLine(m_place.origin, end);
    }
    paintGround(p, c);

    // The mast, to the same scale as the ground.
    const double foot = yOf(m_profile.front().heightFt);
    p.setPen(QPen(c.soft, 2.0, Qt::SolidLine, Qt::RoundCap));
    if (!m_heights.empty()) {
        p.drawLine(QPointF(m_place.left, foot),
                   QPointF(m_place.left, yOf(m_profile.front().heightFt + m_heights.back())));
    }
    for (const double height : m_heights) {
        const QPointF at(m_place.left, yOf(m_profile.front().heightFt + height));
        drawGlow(p, at, 0.9 * light(), true);
        p.setPen(QPen(c.hot, 2.0, Qt::SolidLine, Qt::RoundCap));
        if (m_uprightFt > 0.0) {
            // Long enough to see, also where the whole scene is miles wide.
            const double top = yOf(m_profile.front().heightFt + height + m_uprightFt);
            p.drawLine(at, QPointF(at.x(), std::min(top, at.y() - 7.0)));
        }
        if (m_uprightFt <= 0.0 || height > 0.0) {
            p.drawLine(at - QPointF(5.0, 0.0), at + QPointF(5.0, 0.0));
        }
    }

    if (!curves().isEmpty()) {
        const std::size_t peak = strongestTerrainAngle(curves().first().pattern);
        p.setPen(QPen(c.ground, 1.0));
        p.setBrush(c.peak);
        p.drawEllipse(onRay(TerrainPattern::angleDegrees(peak), shareOf(shown()[peak])), 4.0, 4.0);
        const QPointF dot = onRay(reading, shareOf(shown()[marker()]));
        drawGlow(p, dot, 0.9 * light(), true);
        p.setPen(QPen(c.ground, 1.5));
        p.setBrush(c.hot);
        p.drawEllipse(dot, 4.5, 4.5);
        if (light() == 1.0) {
            // What is read, beside its dot.
            p.setFont(sized(this, 11, QFont::DemiBold));
            const QString text = tr("%1°  %2 dBi").arg(QString::number(reading, 'f', 2),
                                     QString::number(curves().first().pattern.gainDbi[marker()], 'f', 1));
            const double wide = QFontMetricsF(p.font()).horizontalAdvance(text) + 16.0;
            QRectF chip(dot.x() + 12.0, dot.y() - 10.0, wide, 20.0);
            if (chip.right() > width() - 8.0) {
                chip.moveRight(dot.x() - 12.0);
            }
            p.setPen(QPen(withAlpha(c.accent, 0.7), 1.0));
            p.setBrush(withAlpha(c.ground, 0.86));
            p.drawRoundedRect(chip, 6.0, 6.0);
            p.setPen(c.ink);
            p.drawText(chip, Qt::AlignCenter, text);
        }
    }
    paintNumbers(p, c);
}

} // namespace AetherSDR
