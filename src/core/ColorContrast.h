#pragma once

#include <QColor>
#include <QList>

#include <algorithm>
#include <cmath>
#include <functional>

namespace AetherSDR {

// WCAG 2.1 relative luminance, 0 to 1.
[[nodiscard]] inline double relativeLuminance(const QColor& c)
{
    const auto linear = [](double v) {
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF())
        + 0.0722 * linear(c.blueF());
}

// WCAG 2.1 contrast ratio of two opaque colors, 1 to 21.
[[nodiscard]] inline double contrastRatio(const QColor& a, const QColor& b)
{
    const double la = relativeLuminance(a);
    const double lb = relativeLuminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

[[nodiscard]] inline QColor mix(const QColor& from, const QColor& to, double amount)
{
    const auto channel = [amount](float a, float b) {
        return static_cast<float>(std::clamp(a + (b - a) * amount, 0.0, 1.0));
    };
    return QColor::fromRgbF(channel(from.redF(), to.redF()),
                            channel(from.greenF(), to.greenF()),
                            channel(from.blueF(), to.blueF()));
}

[[nodiscard]] inline double worstContrast(const QColor& ink, const QList<QColor>& surfaces)
{
    double worst = 21.0;
    for (const QColor& surface : surfaces) {
        worst = std::min(worst, contrastRatio(ink, surface));
    }
    return worst;
}

// Moves `color` toward `goal` in small steps until `done` accepts it.
[[nodiscard]] inline QColor moveUntil(const QColor& color, const QColor& goal,
                 const std::function<bool(const QColor&)>& done)
{
    constexpr int kSteps = 50;
    for (int i = 0; i <= kSteps; ++i) {
        const QColor tried = mix(color, goal, static_cast<double>(i) / kSteps);
        if (done(tried)) {
            return tried;
        }
    }
    return goal;
}

// The guard for anything drawn on `surfaces`.
[[nodiscard]] inline QColor readable(const QColor& ink, const QList<QColor>& surfaces, double floor)
{
    const QColor white(Qt::white);
    const QColor black(Qt::black);
    const QColor goal =
        worstContrast(white, surfaces) >= worstContrast(black, surfaces) ? white : black;
    return moveUntil(ink, goal, [&](const QColor& tried) {
        return worstContrast(tried, surfaces) >= floor;
    });
}

} // namespace AetherSDR
