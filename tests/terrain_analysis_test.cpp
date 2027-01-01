#include "core/terrain/TerrainAnalysis.h"
#include "core/terrain/TerrainProfileFile.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <iostream>
#include <numbers>

using namespace AetherSDR;

namespace {

bool expect(bool condition, const char* label)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << label << '\n';
    return condition;
}

// Level ground has an exact solution: the antenna plus its image, weighted by
// the Fresnel coefficient, averaged over five angles as the engine does.
double worstFlatGroundError(double frequencyMhz, double heightFt, const TerrainGround& ground)
{
    TerrainRequest request;
    request.profile = {{0.0, 500.0}, {5000.0, 500.0}};
    request.frequencyMhz = frequencyMhz;
    request.ground = ground;
    request.elements = {{heightFt, false}};
    const std::optional<TerrainPattern> pattern = analyzeTerrain(request);
    if (!pattern) {
        return 1e9;
    }

    const double k = 2.0 * std::numbers::pi * frequencyMhz / 983.5712;
    const std::complex<double> soil(ground.relativePermittivity,
                                    -ground.conductivitySm * 17975.1 / frequencyMhz);
    const auto field = [&](std::size_t bin) {
        const double angle = static_cast<double>(bin) * 0.25 * std::numbers::pi / 180.0;
        const double s = std::sin(angle);
        const std::complex<double> root = std::sqrt(soil - (1.0 - s * s));
        const std::complex<double> gamma = (s - root) / (s + root);
        return 1.281 * std::cos(angle * 2.0 / 3.0)
            * std::abs(1.0 + gamma * std::polar(1.0, -2.0 * k * heightFt * s));
    };
    double worst = 0.0;
    for (std::size_t i = 2; i < TerrainPattern::kAngles; ++i) {
        double sum = 0.0;
        for (std::size_t bin = i - 1; bin <= i + 3; ++bin) {
            sum += field(bin);
        }
        worst = std::max(worst, std::abs(pattern->gainDbi[i] - 20.0 * std::log10(sum / 5.0)));
    }
    return worst;
}

// A 200 ft rise over 1000 ft, then a long fall, on perfectly conducting
// ground. Expected gains are the exact eigenfunction series for a wedge,
// evaluated with SciPy.
double worstWedgeError()
{
    TerrainRequest request;
    request.profile = {{0.0, 0.0}, {1000.0, 200.0}, {150000.0, -20000.0}};
    request.frequencyMhz = 14.2;
    request.ground = {10.0, 1e7};
    request.elements = {{70.0, false}};
    const std::optional<TerrainPattern> pattern = analyzeTerrain(request);
    if (!pattern) {
        return 1e9;
    }
    struct Expected {
        double degrees;
        double gainDbi;
    };
    constexpr std::array<Expected, 7> kExact{{{15.0, 0.64}, {18.0, 3.62}, {21.0, 5.97},
                                             {24.0, 7.48}, {27.0, 7.88}, {30.0, 6.97},
                                             {33.0, 4.80}}};
    double worst = 0.0;
    for (const Expected& point : kExact) {
        const auto index = static_cast<std::size_t>(std::lround(point.degrees * 4.0)) - 1;
        worst = std::max(worst, std::abs(pattern->gainDbi[index] - point.gainDbi));
    }
    return worst;
}

} // namespace

int main()
{
    bool ok = true;

    ok &= expect(worstFlatGroundError(14.2, 70.0, {13.0, 0.005}) < 0.02,
                 "level average ground matches the image solution");
    ok &= expect(worstFlatGroundError(7.15, 100.0, {5.0, 0.001}) < 0.02,
                 "level poor ground matches the image solution");
    ok &= expect(worstWedgeError() < 1.0, "a conducting wedge matches the exact series");

    {
        const TerrainProfileResult meters = parseTerrainProfile("meters\r\n 0 100\r\n 30 90.5\r\n");
        ok &= expect(meters.error == TerrainProfileError::None && meters.points.size() == 2
                         && std::abs(meters.points[1].distanceFt - 98.4252) < 1e-3,
                     "a profile in meters converts to feet");
        ok &= expect(parseTerrainProfile("0 100\n30 90\n").error
                         == TerrainProfileError::UnitsMissing,
                     "a profile without units is never guessed at");
        ok &= expect(parseTerrainProfile("feet\n0 100\n30 nan\n").error
                         == TerrainProfileError::BadLine,
                     "a height that is not a number is refused");
    }

    {
        TerrainRequest request;
        request.profile = {{0.0, 0.0}, {100.0, 10.0}, {100.0, 20.0}};
        request.elements = {{70.0, false}};
        ok &= expect(!analyzeTerrain(request), "a profile that doubles back is refused");
        request.profile = {{0.0, 0.0}, {100.0, 10.0}};
        const std::atomic<bool> cancelled{true};
        ok &= expect(!analyzeTerrain(request, &cancelled), "a cancelled run returns nothing");
    }

    return ok ? 0 : 1;
}
