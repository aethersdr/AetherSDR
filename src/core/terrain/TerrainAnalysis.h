#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

// Elevation pattern of HF antennas over a terrain profile, by the full wave or by
// rays: Fresnel reflection, and uniform-theory diffraction at the terrain's
// edges. The rays are ported from OpenHFTA and the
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
    // The operator's own beam or dipole, known by its gain alone.
    OwnGain,

    // From here on the wires are solved with nec2++.
    InvertedV,
    EndFedHalfWave,
    OffCenterFed,
    HorizontalLoop,
    Hexbeam,
    Moxon,
    Quad2,
    // Three elements with traps, for 20, 15 and 10 m only.
    Tribander,
    // On the ground, with its radials lying on the soil. It has no height.
    VerticalOnGround,
    // Over four radials in the air, which are at the height given.
    VerticalRaised,
    // Its lower end is at the height given.
    VerticalDipole,
    // The operator's own, from a NEC file, raised by the height given.
    OwnModel,
};

// Needs the full wave: bent and upright wires send out both polarizations.
constexpr bool usesWires(TerrainAntenna antenna)
{
    return antenna >= TerrainAntenna::InvertedV;
}

constexpr bool isVerticalAntenna(TerrainAntenna antenna)
{
    return antenna == TerrainAntenna::VerticalOnGround || antenna == TerrainAntenna::VerticalRaised
        || antenna == TerrainAntenna::VerticalDipole;
}

// Two to four can share a mast.
constexpr bool isStackable(TerrainAntenna antenna)
{
    return antenna < TerrainAntenna::OwnGain
        || (antenna >= TerrainAntenna::Hexbeam && antenna <= TerrainAntenna::Tribander);
}

// Can be turned away from the terrain. Beams point at it.
constexpr bool isTurnable(TerrainAntenna antenna)
{
    return antenna == TerrainAntenna::OwnModel
        || (antenna >= TerrainAntenna::InvertedV && antenna <= TerrainAntenna::HorizontalLoop);
}

struct NecModel;

// Each antenna reads only its own.
struct TerrainAntennaOptions {
    // Wires: the frequency they are cut for, or 0 for the one in use.
    double cutForMhz{0.0};
    // isTurnable() only: turned this far from facing the terrain.
    double turnedDegrees{0.0};
    // Verticals with radials: how tall, or 0 for a quarter wave.
    double lengthFt{0.0};
    int radials{32};       // VerticalOnGround
    double gainDbi{6.0};   // OwnGain, in free space
    std::shared_ptr<const NecModel> model;  // OwnModel
};

struct TerrainAntennaElement {
    double heightFt{0.0};
    bool outOfPhase{false};

    bool operator==(const TerrainAntennaElement&) const = default;
};

struct TerrainGround {
    double relativePermittivity{13.0};
    double conductivitySm{0.005};

    bool operator==(const TerrainGround&) const = default;
};

enum class TerrainModel {
    // OpenHFTA's results, with its fixed antennas: terrain edges conduct perfectly, and the strength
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
    TerrainAntennaOptions options;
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
inline constexpr int kTerrainMinRadials = 2;
inline constexpr int kTerrainMaxRadials = 120;
inline constexpr double kTerrainMinGainDbi = -20.0;
inline constexpr double kTerrainMaxGainDbi = 20.0;
// Dry sand is about 2, and water 81.
inline constexpr double kTerrainMinPermittivity = 2.0;
inline constexpr double kTerrainMaxPermittivity = 100.0;
// Sea water is 5; the top of the range stands in for a perfect conductor.
inline constexpr double kTerrainMaxConductivitySm = 1e7;

// How tall a vertical is at this frequency, within what can be solved: a
// twentieth to five eighths of a wavelength. 0 for any other antenna.
double terrainVerticalLengthFt(TerrainAntenna antenna, const TerrainAntennaOptions& options,
                               double frequencyMhz);

// False for a tribander off its bands.
bool terrainAntennaCovers(TerrainAntenna antenna, double frequencyMhz);

// True if the request can be analysed: 2 to kTerrainMaxPoints finite points
// starting at distance 0 with rising distances, 1.8 to 54 MHz, everything within
// the limits above, and 1 to 4 elements above ground, or one if the antenna
// cannot be stacked. VerticalOnGround has one element at height 0, and OwnModel can have: its
// height is added to those in the file. usesWires() needs the full wave.
bool isValidTerrainRequest(const TerrainRequest& request);

// Runs for many seconds on the longest profiles at the highest frequencies: call it off the GUI thread.
// Returns nothing for an invalid request, for wires that cannot be solved, or
// once `*cancelled` becomes true.
std::optional<TerrainPattern> analyzeTerrain(const TerrainRequest& request,
                                             const std::atomic<bool>* cancelled = nullptr);

} // namespace AetherSDR
