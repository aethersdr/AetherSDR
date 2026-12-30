#include "PathForecastHeat.h"

#include "WeatherRadarWorldWrap.h"
#include "core/PathForecastHistory.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

namespace AetherSDR::PathForecastHeat {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kEarthRadiusKm = 6371.0;
constexpr double kFadeKm = 350.0;  // beyond the covered distance, to full color
constexpr int kShades = 512;

// Uniform cubic B-spline: it smooths as well as interpolates, so no cell edge
// shows.
struct Spline {
    std::array<int, 4> cell{};
    std::array<float, 4> weight{};
};

Spline splineAt(double position, int cells, bool wrap)
{
    const double base = std::floor(position);
    const double t = position - base;
    const double u = 1.0 - t;
    Spline spline;
    spline.weight = {static_cast<float>(u * u * u / 6.0),
                     static_cast<float>((3.0 * t * t * t - 6.0 * t * t + 4.0) / 6.0),
                     static_cast<float>((3.0 * u * u * u - 6.0 * u * u + 4.0) / 6.0),
                     static_cast<float>(t * t * t / 6.0)};
    for (int i = 0; i < 4; ++i) {
        const int cell = static_cast<int>(base) - 1 + i;
        spline.cell[i] = wrap ? ((cell % cells) + cells) % cells
                              : std::clamp(cell, 0, cells - 1);
    }
    return spline;
}

} // namespace

QColor colorAt(const QVector<Stop>& stops, double chance)
{
    if (stops.isEmpty()) {
        return {};
    }
    const double at = std::clamp(chance / kFullChance, 0.0, 1.0);
    const auto next = std::ranges::find_if(stops, [at](const Stop& s) { return s.at >= at; });
    if (next == stops.begin() || next == stops.end()) {
        return next == stops.end() ? stops.last().color : stops.first().color;
    }
    const Stop& low = *(next - 1);
    const double t = (at - low.at) / std::max(1e-6, next->at - low.at);
    const auto mix = [t](float a, float b) { return static_cast<float>(a + (b - a) * t); };
    return QColor::fromRgbF(mix(low.color.redF(), next->color.redF()),
                            mix(low.color.greenF(), next->color.greenF()),
                            mix(low.color.blueF(), next->color.blueF()),
                            mix(low.color.alphaF(), next->color.alphaF()));
}

QRectF bounds()
{
    return {-kRadarMercatorExtent, -kRadarMercatorExtent, kRadarWorldWidth, kRadarWorldWidth};
}

QImage render(const QVector<float>& chances, int columns, int rows,
              const PathForecastPosition& station, const QVector<Stop>& stops,
              const std::atomic_bool* cancel, int size)
{
    if (columns < 4 || rows < 4 || chances.size() != columns * rows || stops.isEmpty()
        || size < 2) {
        return {};
    }
    QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) {
        return {};
    }
    std::array<QRgba64, kShades> shade;
    for (int i = 0; i < kShades; ++i) {
        shade[i] = colorAt(stops, kFullChance * i / (kShades - 1)).rgba64();
    }
    std::vector<Spline> across(size);
    std::vector<double> cosLon(size);
    const double stationLat = station.lat * kPi / 180.0;
    const double stationLon = station.lon * kPi / 180.0;
    for (int x = 0; x < size; ++x) {
        const double u = (x + 0.5) / size;
        across[x] = splineAt(u * columns - 0.5, columns, true);
        cosLon[x] = std::cos(u * 2.0 * kPi - kPi - stationLon);
    }
    std::vector<float> line(columns);
    for (int y = 0; y < size; ++y) {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            return {};
        }
        const double lat = std::atan(std::sinh(kPi * (1.0 - 2.0 * (y + 0.5) / size)));
        const Spline down = splineAt((0.5 - lat / kPi) * rows - 0.5, rows, false);
        for (int column = 0; column < columns; ++column) {
            line[column] = 0.0f;
            for (int i = 0; i < 4; ++i) {
                line[column] += down.weight[i] * chances.at(down.cell[i] * columns + column);
            }
        }
        const double sinPart = std::sin(lat) * std::sin(stationLat);
        const double cosPart = std::cos(lat) * std::cos(stationLat);
        auto* out = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < size; ++x) {
            const double km = kEarthRadiusKm
                * std::acos(std::clamp(sinPart + cosPart * cosLon[x], -1.0, 1.0));
            const double shown = std::clamp((km - PathForecastHistory::kMinDistanceKm) / kFadeKm,
                                            0.0, 1.0);
            float chance = 0.0f;
            for (int i = 0; i < 4; ++i) {
                chance += across[x].weight[i] * line[across[x].cell[i]];
            }
            const double level = std::isfinite(chance)
                ? std::clamp(chance / kFullChance, 0.0, 1.0)
                : 0.0;
            QRgba64 color = shade[static_cast<size_t>(std::lround(level * (kShades - 1)))];
            color.setAlpha(static_cast<quint16>(color.alpha() * shown));
            out[x] = color.premultiplied().toArgb32();
        }
    }
    return image;
}

} // namespace AetherSDR::PathForecastHeat
