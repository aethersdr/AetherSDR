// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
//
// WSJT-X's two sets of decode highlight colors, the settings' defaults. They are data, not the window's look: operators know
// them from WSJT-X and change them one by one on the Colors page. So they are not theme tokens, and this file, with
// nothing else in it, is in COLOUR_ALLOWLIST (tools/audit_colours.py).
#include "Ft8ToolConfig.h"

namespace AetherSDR {

namespace {

Ft8ToolConfig::Highlight::Rule rule(const char* key, bool enabled, const char* color)
{
    return {QString::fromLatin1(key), enabled, QString::fromLatin1(color)};
}

} // namespace

// Each color is the WSJT-X background, or its foreground where there is none.
QList<Ft8ToolConfig::Highlight::Rule> Ft8ToolConfig::Highlight::scheme1()
{
    return {
        // The Filters menu's highlight items first: WSJT-X applies them after its
        // decode highlighting, so they win. Off by default, each
        // in the background WSJT-X draws it with (mainwindow.cpp highlight_callsign).
        rule("workedBand", false, "#c3c3c3"),
        rule("worked", false, "#969696"),   // not in WSJT-X: a gray between its two worked-before grays
        rule("workedToday", false, "#646464"),
        rule("ignored", false, "#550000"),
        rule("territory1", false, "#732bf5"),
        rule("territory2", false, "#732bf5"),
        rule("territory3", false, "#732bf5"),
        rule("territory4", false, "#732bf5"),
        rule("whitelist", false, "#aa007f"),
        rule("myCall", true, "#ff6666"),
        rule("continent", true, "#ff0063"),
        rule("continentBand", true, "#ff99c2"),
        rule("cqZone", true, "#ffbf00"),
        rule("cqZoneBand", true, "#ffe499"),
        rule("ituZone", false, "#a6ff00"),
        rule("ituZoneBand", false, "#ddff99"),
        rule("dxcc", true, "#ff00ff"),
        rule("dxccBand", true, "#ffaaff"),
        rule("grid", false, "#ff8000"),
        rule("gridBand", false, "#ffcc99"),
        rule("call", false, "#00ffff"),
        rule("callBand", false, "#99ffff"),
        rule("lotw", false, "#990000"),
        rule("cq", true, "#66ff66"),
        rule("tx", true, "#ffff00"),
    };
}

QList<Ft8ToolConfig::Highlight::Rule> Ft8ToolConfig::Highlight::scheme2()
{
    return {
        // The Filters menu's highlight items first: WSJT-X applies them after its
        // decode highlighting, so they win. Off by default, each
        // in the background WSJT-X draws it with (mainwindow.cpp highlight_callsign).
        rule("workedBand", false, "#c3c3c3"),
        rule("worked", false, "#969696"),   // not in WSJT-X: a gray between its two worked-before grays
        rule("workedToday", false, "#646464"),
        rule("ignored", false, "#550000"),
        rule("territory1", false, "#732bf5"),
        rule("territory2", false, "#732bf5"),
        rule("territory3", false, "#732bf5"),
        rule("territory4", false, "#732bf5"),
        rule("whitelist", false, "#aa007f"),
        rule("lotw", true, "#000000"),
        rule("myCall", true, "#00ffff"),
        rule("continent", true, "#ff50ff"),
        rule("continentBand", true, "#ff82ff"),
        rule("dxcc", true, "#ffff00"),
        rule("dxccBand", true, "#ffff9b"),
        rule("cqZone", true, "#aaaa00"),
        rule("cqZoneBand", true, "#aaaa7f"),
        rule("ituZone", true, "#37bdff"),
        rule("ituZoneBand", true, "#91deff"),
        rule("grid", true, "#ffa880"),
        rule("gridBand", true, "#ffcd9b"),
        rule("call", true, "#64ff64"),
        rule("callBand", true, "#b4ffb4"),
        rule("cq", true, "#c3c3c3"),
        rule("tx", true, "#ffa5c6"),
    };
}

} // namespace AetherSDR
