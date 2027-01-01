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
    BadPoints,
    TooLarge,
};

struct TerrainProfileResult {
    std::vector<TerrainPoint> points;
    TerrainProfileError error{TerrainProfileError::None};
    // The line BadLine refers to, counted from 1.
    int line{0};
};

inline constexpr qsizetype kTerrainProfileMaxBytes = 1024 * 1024;

// Reads a .PRO terrain profile: a units line, then a distance and a height on
// each line. `units` is used only when the file has no units line.
TerrainProfileResult parseTerrainProfile(const QByteArray& data,
                                         std::optional<TerrainUnits> units = std::nullopt);

} // namespace AetherSDR
