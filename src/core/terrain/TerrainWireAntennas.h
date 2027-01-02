#pragma once

#include "core/terrain/TerrainAnalysis.h"
#include "core/terrain/TerrainWireSolver.h"

namespace AetherSDR {

// The wires of a built-in antenna, for those that usesWires() names. Its height
// is where z is 0: the feed of an inverted V, the boom of a beam, or the foot of
// a vertical.
NecModel terrainWireModel(const TerrainRequest& request);

} // namespace AetherSDR
