#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace AetherSDR::anan {

inline constexpr int kDroopCorrectionFftSize = 1024;

using DroopCorrectionTable = std::array<float, kDroopCorrectionFftSize>;

extern const DroopCorrectionTable& kDroopCorrectionZero;

inline void applyDroopCorrectionDb(std::vector<float>& binsDbfs,
                                    const DroopCorrectionTable& table) noexcept
{
    if (binsDbfs.size() != table.size())
        return;
    for (std::size_t i = 0; i < binsDbfs.size(); ++i)
        binsDbfs[i] += table[i];
}

inline float droopCurveAt(const DroopCorrectionTable& table, std::size_t i,
                          std::size_t points) noexcept
{
    if (points < 2)
        return table[kDroopCorrectionFftSize / 2];
    const double x = static_cast<double>(i) * (kDroopCorrectionFftSize - 1)
        / static_cast<double>(points - 1);
    const auto j = std::min(static_cast<std::size_t>(x),
                            static_cast<std::size_t>(kDroopCorrectionFftSize - 2));
    const float frac = static_cast<float>(x - static_cast<double>(j));
    return table[j] + frac * (table[j + 1] - table[j]);
}

inline void applyDroopCorrectionDbResampled(std::vector<float>& pointsDb,
                                            const DroopCorrectionTable& table) noexcept
{
    const std::size_t n = pointsDb.size();
    if (n == table.size()) {
        applyDroopCorrectionDb(pointsDb, table);
        return;
    }
    if (n < 2)
        return;
    for (std::size_t i = 0; i < n; ++i)
        pointsDb[i] += droopCurveAt(table, i, n);
}

inline double lineMeanOver(const std::vector<float>& v, double a, double b) noexcept
{
    const std::size_t n = v.size();
    const auto at = [&](double x) {
        const auto j = std::min(static_cast<std::size_t>(x), n - 2);
        const double t = x - static_cast<double>(j);
        return static_cast<double>(v[j]) + t * (static_cast<double>(v[j + 1]) - v[j]);
    };
    if (b <= a)
        return at(a);
    double sum = 0.0;
    for (double x0 = a; x0 < b;) {
        const double x1 = std::min(b, std::floor(x0) + 1.0);
        sum += 0.5 * (at(x0) + at(x1)) * (x1 - x0);
        x0 = x1;
    }
    return sum / (b - a);
}

inline bool resampleToDroopGrid(const std::vector<float>& pointsDb,
                                DroopCorrectionTable& out) noexcept
{
    const std::size_t n = pointsDb.size();
    if (n < 2)
        return false;
    const double last = static_cast<double>(n - 1);
    const double step = last / (kDroopCorrectionFftSize - 1);
    const double half = n > kDroopCorrectionFftSize ? step / 2.0 : 0.0;
    for (std::size_t k = 0; k < kDroopCorrectionFftSize; ++k) {
        const double x = static_cast<double>(k) * step;
        const double h = std::min({half, x, last - x});
        out[k] = static_cast<float>(lineMeanOver(pointsDb, x - h, x + h));
    }
    return true;
}

inline void applyEdgeFade(std::vector<float>& binsDbfs,
                           float tailFraction = 0.03f,
                           float fadeDb = 12.0f) noexcept
{
    const auto n = binsDbfs.size();
    const auto tailBins = static_cast<std::size_t>(static_cast<float>(n) * tailFraction);
    if (tailBins < 2 || n <= tailBins * 2)
        return;

    constexpr float kPi = 3.14159265358979323846f;

    const float leftBoundary = binsDbfs[tailBins];
    for (std::size_t k = 0; k < tailBins; ++k) {
        const float u = static_cast<float>(tailBins - k) / static_cast<float>(tailBins);
        const float window = 0.5f * (1.0f - std::cos(u * kPi));
        binsDbfs[k] = leftBoundary - fadeDb * window;
    }

    const float rightBoundary = binsDbfs[n - 1 - tailBins];
    for (std::size_t k = 0; k < tailBins; ++k) {
        const std::size_t idx = n - 1 - k;
        const float u = static_cast<float>(tailBins - k) / static_cast<float>(tailBins);
        const float window = 0.5f * (1.0f - std::cos(u * kPi));
        binsDbfs[idx] = rightBoundary - fadeDb * window;
    }
}

}
