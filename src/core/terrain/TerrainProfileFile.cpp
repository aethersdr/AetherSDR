#include "core/terrain/TerrainProfileFile.h"

#include <QList>

#include <cmath>

namespace AetherSDR {
namespace {

constexpr double kFeetPerMeter = 1.0 / 0.3048;

std::optional<TerrainUnits> unitsFrom(const QByteArray& line)
{
    const QByteArray word = line.toLower();
    if (word == "feet" || word == "foot" || word == "ft") {
        return TerrainUnits::Feet;
    }
    if (word == "meters" || word == "meter" || word == "metres" || word == "metre" || word == "m") {
        return TerrainUnits::Meters;
    }
    return std::nullopt;
}

TerrainProfileResult failure(TerrainProfileError error, int line = 0)
{
    TerrainProfileResult result;
    result.error = error;
    result.line = line;
    return result;
}

} // namespace

TerrainProfileResult parseTerrainProfile(const QByteArray& data, std::optional<TerrainUnits> units)
{
    if (data.size() > kTerrainProfileMaxBytes) {
        return failure(TerrainProfileError::TooLarge);
    }

    TerrainProfileResult result;
    bool first = true;
    int number = 0;
    const QList<QByteArray> lines = data.split('\n');
    for (const QByteArray& raw : lines) {
        ++number;
        const QByteArray line = raw.simplified();
        if (line.isEmpty() || line.startsWith('#')) {
            continue;
        }
        if (first) {
            first = false;
            if (const std::optional<TerrainUnits> header = unitsFrom(line)) {
                units = header;
                continue;
            }
        }
        const QList<QByteArray> fields = line.split(' ');
        bool distanceOk = false;
        bool heightOk = false;
        const double distance = fields.value(0).toDouble(&distanceOk);
        const double height = fields.value(1).toDouble(&heightOk);
        if (!distanceOk || !heightOk || !std::isfinite(distance) || !std::isfinite(height)) {
            return failure(TerrainProfileError::BadLine, number);
        }
        if (result.points.size() == kTerrainMaxPoints) {
            return failure(TerrainProfileError::TooLarge);
        }
        if (result.points.empty() ? distance != 0.0
                                  : distance <= result.points.back().distanceFt) {
            return failure(TerrainProfileError::BadPoints);
        }
        result.points.push_back({distance, height});
    }
    if (result.points.size() < 2) {
        return failure(TerrainProfileError::BadPoints);
    }
    if (!units) {
        return failure(TerrainProfileError::UnitsMissing);
    }
    if (*units == TerrainUnits::Meters) {
        for (TerrainPoint& point : result.points) {
            point.distanceFt *= kFeetPerMeter;
            point.heightFt *= kFeetPerMeter;
        }
    }
    return result;
}

} // namespace AetherSDR
