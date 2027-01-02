#pragma once

#include <QColor>
#include <QJsonObject>
#include <QString>

namespace AetherSDR {

class PlasmaColorScheme;

// Turns a KDE color scheme into an AetherSDR theme document (RFC #8394), which
// ThemeManager loads like any other. `base` is the built-in theme to start
// from: dark or light, to match the scheme's window. `dark` is our dark theme:
// the VFO flag is dark glass in every theme, so a light scheme's flag keeps its
// colors.
//
// Window, control and text colors come from the scheme. Transmit, warning and
// error colors, slices, meters, the spectrum and the waterfall keep the base
// theme's values, so a download can't change what they mean.
//
// A contrast guard then moves text and control colors toward black or white
// until they reach the floors in docs/a11y.md. Only the guard may change a
// status color, and only its lightness: red text on a mid-grey window gets
// lighter and stays red. The transmit fill is never touched.
QJsonObject kdeThemeDocument(const PlasmaColorScheme& scheme, const QJsonObject& base,
                             const QJsonObject& dark, const QString& name);

// The fill of our panels and groups, which most controls sit on.
QColor kdePanelColor(const PlasmaColorScheme& scheme);

// Lets the ground behind applets and dialogs show, for a style that draws it.
void showPanelArtwork(QJsonObject* document);
// The same for the main window's title bar and status bar.
void showBarArtwork(QJsonObject* document);

// The colors a built-in theme document would have as a KDE scheme, for a style
// that brings none.
PlasmaColorScheme kdeThemeColors(const QJsonObject& theme);

} // namespace AetherSDR
