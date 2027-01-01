#pragma once

#include "core/terrain/TerrainAnalysis.h"

#include <QByteArray>

#include <optional>
#include <vector>

namespace AetherSDR {

enum class TerrainUnits {
    Feet,
    Meters,
};

enum class TerrainProfileError {
    None,
    // No "feet" or "meters" header line: ask the operator, then read again.
    UnitsMissing,
    BadLine,
    // Distances must start at 0 and rise, and there must be two points or more.
    BadPoints,
    // Farther, higher or with more relief than the engine accepts.
    OutOfRange,
    TooLarge,
};

struct TerrainProfileResult {
    std::vector<TerrainPoint> points;
    TerrainProfileError error{TerrainProfileError::None};
    // The line at fault, counted from 1, or 0 if it is the file as a whole.
    int line{0};
};

inline constexpr qsizetype kTerrainProfileMaxBytes = 1024 * 1024;

// Reads a .PRO terrain profile: a units line, then a distance and a height on
// each line. Anything after the height is ignored. `units` is used only when the file has no units line.
TerrainProfileResult parseTerrainProfile(const QByteArray& data,
                                         std::optional<TerrainUnits> units = std::nullopt);

} // namespace AetherSDR
