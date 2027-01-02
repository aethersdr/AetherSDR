#pragma once

#include <QColor>

#include <algorithm>
#include <cmath>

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

} // namespace AetherSDR
