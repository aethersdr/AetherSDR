#include "core/terrain/TerrainAnalysis.h"
#include "core/terrain/TerrainAntennaModel.h"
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

// The dipole's field in free space. The ground under it changes its feed
// resistance, and the solutions below are for a fixed 2.15 dBi.
double dipoleField(const TerrainRequest& request)
{
    return std::abs(terrainAntennaSources(request).horizontal.front().field(0.0));
}

double atFixedGain(const TerrainRequest& request, double gainDbi)
{
    return gainDbi + 2.15 - 20.0 * std::log10(dipoleField(request));
}

// Level ground has an exact solution: the antenna plus its image, weighted by
// the Fresnel coefficient. The ray model averages over five angles.
double worstFlatGroundError(TerrainModel model, double frequencyMhz, double heightFt, const TerrainGround& ground)
{
    TerrainRequest request;
    request.model = model;
    request.earthCurvature = false;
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
    const double dipole = dipoleField(request);
    const auto field = [&](std::size_t bin) {
        const double angle = static_cast<double>(bin) * 0.25 * std::numbers::pi / 180.0;
        const double s = std::sin(angle);
        const std::complex<double> root = std::sqrt(soil - (1.0 - s * s));
        const std::complex<double> gamma = (s - root) / (s + root);
        return dipole
            * std::abs(1.0 + gamma * std::polar(1.0, -2.0 * k * heightFt * s));
    };
    double worst = 0.0;
    for (std::size_t i = 2; i < TerrainPattern::kAngles; ++i) {
        double exact = field(i + 1);
        if (model == TerrainModel::LossyGround) {
            exact = (field(i - 1) + field(i) + exact + field(i + 2) + field(i + 3)) / 5.0;
        }
        worst = std::max(worst, std::abs(pattern->gainDbi[i] - 20.0 * std::log10(exact)));
    }
    return worst;
}

// A 200 ft rise over 1000 ft, then a long fall, on perfectly conducting
// ground. Expected gains are the exact eigenfunction series for a wedge,
// evaluated with SciPy.
double worstWedgeError()
{
    TerrainRequest request;
    request.model = TerrainModel::LossyGround;
    request.profile = {{0.0, 0.0}, {1000.0, 200.0}, {50000.0, -6443.0}};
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
    constexpr std::array<Expected, 7> kExact{{{15.0, 0.77}, {18.0, 3.81}, {21.0, 6.23},
                                             {24.0, 7.82}, {27.0, 8.32}, {30.0, 7.51},
                                             {33.0, 5.46}}};
    double worst = 0.0;
    for (const Expected& point : kExact) {
        const auto index = static_cast<std::size_t>(std::lround(point.degrees * 4.0)) - 1;
        worst = std::max(worst, std::abs(atFixedGain(request, pattern->gainDbi[index]) - point.gainDbi));
    }
    return worst;
}

// Five bends in perfectly conducting ground, where rays miss by up to 5 dB.
// Expected gains at 3, 6, ... 33 degrees are a method-of-moments solution with
// 20 unknowns per wavelength.
double worstRollingError()
{
    TerrainRequest request;
    request.model = TerrainModel::FullWave;
    request.earthCurvature = false;
    request.profile = {{0.0, 0.0}, {600.0, 60.0}, {1200.0, -30.0}, {2000.0, 90.0},
                       {3000.0, -60.0}, {4500.0, 30.0}, {6000.0, 0.0}};
    request.frequencyMhz = 14.2;
    request.ground = {10.0, 1e7};
    request.elements = {{50.0, false}};
    const std::optional<TerrainPattern> pattern = analyzeTerrain(request);
    if (!pattern) {
        return 1e9;
    }
    constexpr std::array<double, 11> kExpected{-8.77, -3.84, -0.71, 2.42, 3.43, 5.56,
                                               7.45, 7.72, 8.55, 7.70, 6.96};
    double worst = 0.0;
    for (std::size_t i = 0; i < kExpected.size(); ++i) {
        worst = std::max(worst, std::abs(atFixedGain(request, pattern->gainDbi[12 * i + 11])
                                         - kExpected[i]));
    }
    return worst;
}

// Gain at 15 degrees over level average ground at 14.2 MHz, against NEC-2 with
// Sommerfeld ground (nec2++ 2.3.6): two coupled 3-element Yagis, a dipole a
// tenth of a wavelength up, and a vertical over four radials at that height.
// The geometry is in docs/terrain-analysis.md.
bool antennasMatchNec2()
{
    struct Case {
        TerrainAntenna antenna;
        std::vector<double> wavelengthsUp;
        double gainDbi;
        double tolerance;
    };
    const std::array<Case, 3> cases{{{TerrainAntenna::Yagi3, {0.5, 0.75}, 13.48, 0.2},
                                     {TerrainAntenna::Dipole, {0.1}, -5.61, 0.05},
                                     {TerrainAntenna::VerticalRaised, {0.1}, -0.14, 0.1}}};
    bool ok = true;
    for (const Case& c : cases) {
        TerrainRequest request;
        request.earthCurvature = false;
        request.profile = {{0.0, 0.0}, {5000.0, 0.0}};
        request.antenna = c.antenna;
        for (const double up : c.wavelengthsUp) {
            request.elements.push_back({up * 983.5712 / request.frequencyMhz, false});
        }
        const std::optional<TerrainPattern> pattern = analyzeTerrain(request);
        ok &= pattern && std::abs(pattern->gainDbi[59] - c.gainDbi) < c.tolerance;
    }
    return ok;
}

} // namespace

int main()
{
    bool ok = true;

    ok &= expect(worstFlatGroundError(TerrainModel::LossyGround, 14.2, 70.0, {13.0, 0.005}) < 0.02,
                 "rays over level average ground match the image solution");
    ok &= expect(worstFlatGroundError(TerrainModel::LossyGround, 7.15, 100.0, {5.0, 0.001}) < 0.02,
                 "rays over level poor ground match the image solution");
    ok &= expect(worstFlatGroundError(TerrainModel::FullWave, 14.2, 70.0, {13.0, 0.005}) < 0.3,
                 "the full wave over level average ground matches the image solution");
    ok &= expect(worstWedgeError() < 1.0,
                 "rays over a conducting wedge match the exact series");
    ok &= expect(worstRollingError() < 1.0,
                 "the full wave over rolling ground matches the method of moments");
    ok &= expect(antennasMatchNec2(),
                 "stacked, low and vertical antennas match NEC-2");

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
        ok &= expect(parseTerrainProfile("\xEF\xBB\xBF" "feet\n0 100\n30 90\n").points.size() == 2,
                     "a byte order mark does not hide the units");
        const TerrainProfileResult far = parseTerrainProfile("meters\n0 1\n1e308 1\n");
        ok &= expect(far.error == TerrainProfileError::OutOfRange && far.line == 3,
                     "a distance that overflows in feet is refused, with its line");
    }

    {
        TerrainRequest request;
        request.profile = {{0.0, 0.0}, {100.0, 10.0}, {100.0, 20.0}};
        request.elements = {{70.0, false}};
        ok &= expect(!analyzeTerrain(request), "a profile that doubles back is refused");
        request.profile = {{0.0, 0.0}, {100.0, 10.0}};
        request.ground.conductivitySm = 1e308;
        ok &= expect(!analyzeTerrain(request), "an impossible conductivity is refused");
        request.ground = {};
        request.profile = {{0.0, 0.0}, {1e-320, 40.0}};
        ok &= expect(!analyzeTerrain(request), "points on top of each other are refused");
        request.profile = {{0.0, 0.0}, {100.0, 10.0}};
        const std::atomic<bool> cancelled{true};
        ok &= expect(!analyzeTerrain(request, &cancelled), "a cancelled run returns nothing");
    }

    return ok ? 0 : 1;
}
