#include "StageLight.h"

#include "core/ThemeManager.h"

#include <QLineF>
#include <QLinearGradient>
#include <QList>
#include <QPainter>
#include <QPen>
#include <QWidget>

#include <algorithm>
#include <cmath>

namespace AetherSDR::stagelight {

namespace {

template <typename Color, typename Value>
Palette collect(const Color& colorOf, const Value& valueOf)
{
    const auto token = [&colorOf](const char* name) { return colorOf(QString::fromLatin1(name)); };
    Palette c;
    c.ground = token("color.canon.ground");
    c.control = token("color.canon.control");
    c.accent = token("color.canon.cyan");
    c.bright = token("color.canon.aqua");
    c.hot = token("color.canon.sparkHot");
    c.peak = token("color.meter.gainReduction");
    c.danger = token("color.canon.danger");
    c.ink = token("color.canon.ink");
    c.soft = token("color.canon.inkSoft");
    c.muted = token("color.canon.muted");
    c.line = token("color.canon.line");
    c.lineHi = token("color.canon.lineHi");
    const QString glint = valueOf(QStringLiteral("color.canon.glass.glint"));
    c.glint = glint.isEmpty() ? QColor() : QColor(glint);
    return c;
}

} // namespace

Palette paletteFor(const QWidget* widget)
{
    auto& theme = ThemeManager::instance();
    return collect([&](const QString& token) { return theme.color(widget, token); },
                   [&](const QString& token) { return theme.value(widget, token); });
}

Palette paletteAt(const QString& scope)
{
    auto& theme = ThemeManager::instance();
    return collect([&](const QString& token) { return theme.colorAt(scope, token); },
                   [&](const QString& token) { return theme.valueAt(scope, token); });
}

QFont sized(const QWidget* w, int px, QFont::Weight weight)
{
    QFont font = w->font();
    font.setPixelSize(px);
    font.setWeight(weight);
    return font;
}

QColor withAlpha(QColor color, double alpha)
{
    color.setAlphaF(static_cast<float>(color.alphaF() * std::clamp(alpha, 0.0, 1.0)));
    return color;
}

QColor mixed(const QColor& ground, const QColor& color, double share)
{
    const auto t = static_cast<float>(std::clamp(share, 0.0, 1.0));
    return QColor::fromRgbF(std::lerp(ground.redF(), color.redF(), t),
                            std::lerp(ground.greenF(), color.greenF(), t),
                            std::lerp(ground.blueF(), color.blueF(), t));
}

void drawLight(QPainter& p, const QPolygonF& line, const QBrush& brush, const QColor& halo,
               double width, double strength)
{
    if (line.size() < 2) {
        return;
    }
    // A wide pen costs by the point, and the halo needs few.
    constexpr qsizetype kHaloPoints = 24;
    const qsizetype stride = std::max<qsizetype>(1, line.size() / kHaloPoints);
    QPolygonF coarse;
    coarse.reserve(line.size() / stride + 2);
    for (qsizetype i = 0; i < line.size() - 1; i += stride) {
        coarse << line[i];
    }
    coarse << line.last();
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(withAlpha(halo, 0.10 * strength), width + 11.0, Qt::SolidLine, Qt::FlatCap,
                  Qt::BevelJoin));
    p.drawPolyline(coarse);
    p.setPen(QPen(withAlpha(halo, 0.24 * strength), width + 4.0, Qt::SolidLine, Qt::FlatCap,
                  Qt::BevelJoin));
    p.drawPolyline(coarse);
    p.setPen(QPen(brush, width, Qt::SolidLine, Qt::FlatCap, Qt::BevelJoin));
    p.drawPolyline(line);
}

void drawLightBar(QPainter& p, const QPointF& foot, const QPointF& top, const QColor& color,
                  double width, double strength)
{
    const auto bar = [&](double w) {
        return QRectF(QPointF(foot.x() - w / 2.0, top.y()), QPointF(foot.x() + w / 2.0, foot.y()))
            .normalized();
    };
    p.fillRect(bar(width + 8.0), withAlpha(color, 0.10 * strength));
    p.fillRect(bar(width + 3.0), withAlpha(color, 0.22 * strength));
    QLinearGradient light(foot, top);
    light.setColorAt(0.0, withAlpha(color, 0.30 * strength));
    light.setColorAt(1.0, withAlpha(color, strength));
    p.fillRect(bar(width), light);
}

void drawGlassLip(QPainter& p, const Palette& c, const QRectF& rect, double radius)
{
    if (!c.glint.isValid()) {
        return;
    }
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient lip(rect.topLeft(), rect.bottomLeft());
    const bool light = c.ground.lightnessF() > 0.5f;
    lip.setColorAt(0.0, light ? withAlpha(c.lineHi, 0.55) : withAlpha(c.ground, 0.9));
    lip.setColorAt(0.5, withAlpha(c.accent, 0.18));
    lip.setColorAt(1.0, withAlpha(c.glint, light ? 1.0 : 0.42));
    p.setPen(QPen(QBrush(lip), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    p.restore();
}

void drawTrace(QPainter& p, const QPolygonF& line, const QColor& color, double width)
{
    QList<QLineF> segments;
    segments.reserve(line.size());
    for (qsizetype i = 1; i < line.size(); ++i) {
        segments << QLineF(line[i - 1], line[i]);
    }
    p.setPen(QPen(color, width, Qt::SolidLine, Qt::SquareCap));
    p.drawLines(segments);
}

}  // namespace AetherSDR::stagelight
