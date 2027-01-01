#pragma once

#include <QColor>

#include <array>

namespace AetherSDR {

// How AetherTX draws the EQ's icon row and parameter row, so that they match
// the picture between them. Without one, a row has the colors AetherRX and the
// docked applets show.
struct EqRowColors {
    std::array<QColor, 16> band;   // text and glyphs of a band that is on
    QColor off;                    // and of one that is not
    QColor ink, field, focus;      // a value being edited
    QColor cell, cellLine;         // an icon's

    bool operator==(const EqRowColors&) const = default;
};

}  // namespace AetherSDR
