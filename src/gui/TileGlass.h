#pragma once

#include "core/ColorContrast.h"
#include "core/ThemeManager.h"

#include <QByteArray>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QWidget>

#include <algorithm>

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

// A color only KDE themes define (docs/theming/canonical-tokens.md), or
// `otherwise`, the color every other theme uses.
[[nodiscard]] inline QColor kde(const QWidget* w, const char* token, const QColor& otherwise)
{
    const QString own = ThemeManager::instance().value(w, QLatin1String(token));
    return own.isEmpty() ? otherwise : QColor(own);
}

// Painted icons and labels on the applet's own ground.
[[nodiscard]] inline QColor glyph(const QWidget* w, const QColor& otherwise)
{
    return kde(w, "color.glyph", otherwise);
}

// A fixed color that carries a meaning, such as a curve or a level. A KDE theme
// may be light, so there it moves toward the theme's text until it stands out
// by `floor`: 3 for lines and shapes, 4.5 for words.
[[nodiscard]] inline QColor signal(const QWidget* w, const QColor& color, double floor = 3.0)
{
    const QColor ink = glyph(w, QColor());
    if (!ink.isValid()) {
        return color;
    }
    auto& theme = ThemeManager::instance();
    const QColor ground = theme.color(w, QStringLiteral("color.tile.clear"));
    const QColor well = theme.color(w, QStringLiteral("color.tile.well"));
    QColor tried = color;
    for (int step = 1; step <= 20; ++step) {
        if (std::min(contrastRatio(tried, ground), contrastRatio(tried, well)) >= floor) {
            break;
        }
        const auto mixed = [share = step / 20.0f](float from, float to) {
            return from + (to - from) * share;
        };
        tried = QColor::fromRgbF(mixed(color.redF(), ink.redF()), mixed(color.greenF(), ink.greenF()),
                                 mixed(color.blueF(), ink.blueF()), color.alphaF());
    }
    return tried;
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
