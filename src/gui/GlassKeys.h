#pragma once

#include "RoundedMenu.h"

#include <QString>

namespace AetherSDR {

enum class GlassKey {
    Plain,
    Main,    // the window's main action: lit
    Danger,  // dark, with red text
};

// A button's sheet: AetherTX's key (StageControls.h) on a theme with glass,
// `flat` on any other. Needs the color.canon.key* tokens of the dialog, canon
// and applet scopes. Build it in applyCanonSheet(), which follows the theme.
inline QString keySheet(const QString& flat, int fontPx, const QString& padding,
                        GlassKey kind = GlassKey::Plain)
{
    if (!glassMenus()) {
        return flat;
    }
    const char* fill = kind == GlassKey::Main ? "keyOn" : kind == GlassKey::Danger ? "keyOnDark" : "key";
    const char* ink = kind == GlassKey::Main ? "keyOnInk" : kind == GlassKey::Danger ? "danger" : "keyInk";
    return QStringLiteral(
        "QPushButton { background: {{color.canon.%1}}; color: {{color.canon.%2}};"
        " border: 1px solid {{color.canon.%3}}; border-radius: 6px;"
        " font-size: %4px; font-weight: 600; padding: %5; }"
        "QPushButton:hover { color: {{color.canon.aqua}}; border-color: {{color.canon.cyan}}; }"
        "QPushButton:checked { background: {{color.canon.keyOn}}; color: {{color.canon.keyOnInk}};"
        " border-color: {{color.canon.cyan}}; }"
        "QPushButton:disabled { background: transparent; color: {{color.control.unavailable}};"
        " border-color: {{color.canon.line}}; }"
        "QPushButton:focus { border-color: {{color.canon.ink}}; }")
        .arg(QLatin1String(fill), QLatin1String(ink),
             QLatin1String(kind == GlassKey::Main ? "cyan" : "lineHi"))
        .arg(fontPx).arg(padding);
}

}  // namespace AetherSDR
