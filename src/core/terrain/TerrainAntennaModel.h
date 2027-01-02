#pragma once

#include "core/terrain/TerrainAnalysis.h"
#include "core/terrain/TerrainFullWave.h"

#include <atomic>
#include <vector>

namespace AetherSDR {

// Sources of a field across the direction of travel, and of one in its plane.
struct TerrainSources {
    std::vector<FullWaveSource> horizontal;
    std::vector<FullWaveSource> vertical;
};

// The antennas of a request as wave sources, with the terrain left out: their
// free-space field at each elevation, squared, is the gain over isotropic.
//
// The currents come from every antenna's effect on every other, and from the
// real ground under them, taken as level. Dipoles and Yagis have one half-wave
// current on each element and the losses of aluminum tubing, and give one source
// for each antenna, in the order of the request. The others are solved with
// nec2++. Nothing if their wires cannot be solved, or `*cancelled` is true.
//
// The request must be valid.
TerrainSources terrainAntennaSources(const TerrainRequest& request,
                                     const std::atomic<bool>* cancelled = nullptr);

} // namespace AetherSDR
