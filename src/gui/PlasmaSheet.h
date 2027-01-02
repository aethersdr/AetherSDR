#pragma once

#include <QColor>
#include <QString>

#include <functional>

class QWidget;

namespace AetherSDR {

// The standard controls a Plasma Style has artwork for (RFC #8394).
enum class PlasmaControl { None, Button, Field, Combo, Slider, Check, ScrollBar, Tab, Progress };

struct PlasmaSheetRules {
    // False for a control this theme has no artwork for. It keeps our look.
    std::function<bool(PlasmaControl)> hasArtwork;
    // Text color that can be read on the theme's text field.
    std::function<QColor(const QColor&)> fieldInk;
    // A color that stands for one of the radio's slices.
    std::function<bool(const QColor&)> isSliceColor;
    // Resolves one {{token}} value for a widget.
    std::function<QString(const QWidget*, const QString&)> resolve;
};

// Our stylesheet template for `widget`, with the borders and fills of standard
// controls taken out. Qt then asks the application's style to draw them, and
// PlasmaStyle uses the theme's artwork. A built-in theme never comes here.
//
// A fill that carries a meaning, such as green for "on" or red for transmit,
// reaches PlasmaStyle as a tint: see plasmaTint(). Buttons with no border and no
// fill of their own stay as they are. So does everything over the spectrum,
// where a theme gives its colors only.
QString plasmaSheet(const QWidget* widget, const QString& sheet, const PlasmaSheetRules& rules);

// True inside the spectrum display: VFO flags and panadapter overlays.
bool isOverSpectrum(const QWidget* widget);

// Qt hands a stylesheet's colors to the style in a palette. A tint travels as
// its alternate base color, marked by an opacity nothing else uses.
inline constexpr int kPlasmaTintAlpha = 254;

} // namespace AetherSDR
