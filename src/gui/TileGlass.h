#pragma once

#include "core/ThemeManager.h"

#include <QByteArray>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QWidget>

// Painted parts of the docked applets on a theme with glass tiles: one whose
// "applet" scope defines color.tile.*. Elsewhere each of them keeps its colors.
namespace AetherSDR::tileglass {

[[nodiscard]] inline bool active(const QWidget* w)
{
    return !ThemeManager::instance().value(w, QStringLiteral("color.tile.clear")).isEmpty();
}

// color.tile.<name>, or `otherwise` without glass tiles.
[[nodiscard]] inline QColor color(const QWidget* w, const char* name, const QColor& otherwise)
{
    return active(w) ? ThemeManager::instance().color(w, QStringLiteral("color.tile.") + QLatin1String(name))
                     : otherwise;
}

// A part of the green of a good state: `ok` and its `Ink` or `Edge`. A theme made
// from 2027 before it had `ok` keeps that green in `good`.
[[nodiscard]] inline QByteArray okName(const QWidget* w, const char* part = "")
{
    const bool has = !ThemeManager::instance().value(w, QStringLiteral("color.tile.okEdge")).isEmpty();
    return QByteArray(has ? "ok" : "good") + part;
}

[[nodiscard]] inline QColor faded(QColor color, double alpha)
{
    color.setAlphaF(static_cast<float>(color.alphaF() * alpha));
    return color;
}

// The dark recess a picture sits in, as in AetherTX. False, and nothing drawn,
// without glass tiles.
inline bool drawWell(QPainter& p, const QWidget* w, const QRectF& rect, double radius = 6.0)
{
    if (!active(w)) {
        return false;
    }
    auto& theme = ThemeManager::instance();
    const QColor ground = theme.color(w, QStringLiteral("color.tile.well"));
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient deep(rect.topLeft(), rect.bottomLeft());
    deep.setColorAt(0.0, faded(ground, 0.45));
    deep.setColorAt(0.45, faded(ground, 0.85));
    deep.setColorAt(1.0, faded(ground, 0.95));
    QLinearGradient lip(rect.topLeft(), rect.bottomLeft());
    lip.setColorAt(0.0, ground);
    lip.setColorAt(0.5, faded(theme.color(w, QStringLiteral("color.tile.accent")), 0.18));
    lip.setColorAt(1.0, faded(theme.color(w, QStringLiteral("color.canon.glass.glint")), 0.42));
    p.setBrush(deep);
    p.setPen(QPen(QBrush(lip), 1.0));
    p.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    p.restore();
    return true;
}

// A bar inside a well: lit along the top.
[[nodiscard]] inline QBrush barBrush(const QColor& color, const QRectF& rect)
{
    QLinearGradient g(rect.topLeft(), rect.bottomLeft());
    g.setColorAt(0.0, color.lighter(135));
    g.setColorAt(0.5, color);
    g.setColorAt(1.0, color.darker(140));
    return g;
}

// A line of light: a soft halo, then the line itself.
inline void drawLight(QPainter& p, const QPainterPath& path, const QColor& color, double width)
{
    p.save();
    p.setBrush(Qt::NoBrush);
    for (const auto& [alpha, extra] : {std::pair{0.10, 8.0}, std::pair{0.24, 3.5}, std::pair{1.0, 0.0}}) {
        p.setPen(QPen(faded(color, alpha), width + extra, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
    }
    p.restore();
}

}  // namespace AetherSDR::tileglass
