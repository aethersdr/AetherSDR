#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <vector>

// Elevation pattern of horizontally polarized HF antennas over a terrain
// profile: ray tracing with Fresnel reflection, and uniform-theory diffraction
// at the terrain's edges. Ported from OpenHFTA; see THIRD_PARTY_LICENSES.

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
};

struct TerrainRequest {
    std::vector<TerrainPoint> profile;
    double frequencyMhz{14.2};
    TerrainGround ground;
    TerrainAntenna antenna{TerrainAntenna::Dipole};
    std::vector<TerrainAntennaElement> elements;
    TerrainModel model{TerrainModel::LossyGround};
    bool diffraction{true};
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

// True if the request can be analysed: 2 to kTerrainMaxPoints finite points
// starting at distance 0 with rising distances, 1 to 4 elements above ground,
// 1.8 to 54 MHz, and a physical ground.
bool isValidTerrainRequest(const TerrainRequest& request);

// Runs for up to seconds on long profiles: call it off the GUI thread.
// Returns nothing for an invalid request, or once `*cancelled` becomes true.
std::optional<TerrainPattern> analyzeTerrain(const TerrainRequest& request,
                                             const std::atomic<bool>* cancelled = nullptr);

} // namespace AetherSDR
