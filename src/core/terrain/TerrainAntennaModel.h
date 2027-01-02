#pragma once

#include "core/terrain/TerrainAnalysis.h"
#include "core/terrain/TerrainFullWave.h"

#include <vector>

namespace AetherSDR {

// The antennas of a request as wave sources, with the terrain left out: their
// free-space field at each elevation, squared, is the gain over isotropic.
//
// The currents come from every antenna's effect on every other, and from the
// real ground under them, taken as level. Each element is one half-wave current
// and its losses are those of aluminum tubing. A horizontal antenna gives one
// source, in the order of the request; a vertical gives several.
//
// The request must be valid.
std::vector<FullWaveSource> terrainAntennaSources(const TerrainRequest& request);

} // namespace AetherSDR
