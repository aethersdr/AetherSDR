#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <vector>

// Elevation pattern of horizontally polarized HF antennas over a terrain
// profile, by the full wave or by rays: Fresnel reflection, and uniform-theory
// diffraction at the terrain's edges. The rays are ported from OpenHFTA and the
// full wave from LU5DX Terrain Analyzer; see THIRD_PARTY_LICENSES.

namespace AetherSDR {

// Distance from the antenna and height above any fixed datum.
struct TerrainPoint {
    double distanceFt{0.0};
    double heightFt{0.0};
};

enum class TerrainAntenna {
    Dipole,
    Yagi2,
    Yagi3,
    Yagi4,
    Yagi5,
    Yagi6,
    Yagi8,
};

struct TerrainAntennaElement {
    double heightFt{0.0};
    bool outOfPhase{false};
};

struct TerrainGround {
    double relativePermittivity{13.0};
    double conductivitySm{0.005};
};

enum class TerrainModel {
    // OpenHFTA's results: terrain edges conduct perfectly, and the strength
    // lost in a reflection is left out of the reflected-only rays.
    Reference,
    // Soil losses in every reflection and, by Luebbers' method, at every edge
    // (IEEE Trans. Antennas Propag. 32(1), 70-76, 1984).
    LossyGround,
    // The full wave over the terrain, from LU5DX Terrain Analyzer: no rays and
    // no edges, so it stays accurate where many bends lie close together.
    FullWave,
};

struct TerrainRequest {
    std::vector<TerrainPoint> profile;
    double frequencyMhz{14.2};
    TerrainGround ground;
    TerrainAntenna antenna{TerrainAntenna::Dipole};
    std::vector<TerrainAntennaElement> elements;
    TerrainModel model{TerrainModel::FullWave};
    // Used by the ray models only.
    bool diffraction{true};
    // Used by the full wave only: 4/3 of the earth's radius.
    bool earthCurvature{true};
};

struct TerrainPattern {
    static constexpr std::size_t kAngles = 140;
    static constexpr double kStepDegrees = 0.25;
    static constexpr double angleDegrees(std::size_t index)
    {
        return static_cast<double>(index + 1) * kStepDegrees;
    }

    // Gain at 0.25 to 35 degrees. The first two angles are not modelled and
    // always read -30.
    std::array<double, kAngles> gainDbi{};
};

inline constexpr std::size_t kTerrainMaxElements = 4;
inline constexpr std::size_t kTerrainMaxPoints = 1000;
inline constexpr double kTerrainMaxDistanceFt = 50000.0;
inline constexpr double kTerrainMaxHeightFt = 40000.0;
// Between the lowest and the highest point of one profile.
inline constexpr double kTerrainMaxReliefFt = 20000.0;
inline constexpr double kTerrainMinSpacingFt = 0.1;
inline constexpr double kTerrainMaxElementFt = 1000.0;
// Dry sand is about 2, and water 81.
inline constexpr double kTerrainMinPermittivity = 2.0;
inline constexpr double kTerrainMaxPermittivity = 100.0;
// Sea water is 5; the top of the range stands in for a perfect conductor.
inline constexpr double kTerrainMaxConductivitySm = 1e7;

// True if the request can be analysed: 2 to kTerrainMaxPoints finite points
// starting at distance 0 with rising distances, 1 to 4 elements above ground,
// 1.8 to 54 MHz, and everything within the limits above.
bool isValidTerrainRequest(const TerrainRequest& request);

// Runs for many seconds on the longest profiles at the highest frequencies: call it off the GUI thread.
// Returns nothing for an invalid request, or once `*cancelled` becomes true.
std::optional<TerrainPattern> analyzeTerrain(const TerrainRequest& request,
                                             const std::atomic<bool>* cancelled = nullptr);

} // namespace AetherSDR
