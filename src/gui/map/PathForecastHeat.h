#pragma once

#include "models/PathForecastLayerModel.h"

#include <QColor>
#include <QImage>
#include <QRectF>
#include <QVector>

#include <atomic>

namespace AetherSDR::PathForecastHeat {

// The colors run from no chance to this chance and more.
constexpr double kFullChance = 0.6;

struct Stop {
    double at{0.0};  // 0-1
    QColor color;    // its alpha is how much the map shows through
};

// The color of a chance, straight between the stops around it.
QColor colorAt(const QVector<Stop>& stops, double chance);

// Drawn as one world copy in Web Mercator, in canonical (north-up) meters.
QRectF bounds();

// Smooth heat from `columns` x `rows` chances that run north to south, and west
// to east from 180 W. Clear within the distance the forecast does not cover.
// Runs on a worker; null if canceled or if the input does not fit.
QImage render(const QVector<float>& chances, int columns, int rows,
              const PathForecastPosition& station, const QVector<Stop>& stops,
              const std::atomic_bool* cancel = nullptr, int size = 1024);

} // namespace AetherSDR::PathForecastHeat
