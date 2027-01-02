#pragma once

#include "core/terrain/TerrainAnalysis.h"

#include <array>
#include <atomic>
#include <complex>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace AetherSDR {

// One line of an antenna model, as in a NEC-2 file: two letters, four whole
// numbers and seven others. Lengths are in meters, unless a GS card scales them;
// x points at the far end of the terrain, y to the left and z up.
struct NecCard {
    std::string name;
    std::array<int, 4> whole{};
    std::array<double, 7> real{};

    bool operator==(const NecCard&) const = default;
};

// An antenna made of wires. Supported cards are GW, GC, GA, GH, GM, GR, GS and
// GX, then EX (voltage sources), LD, TL, NT and EK.
struct NecModel {
    std::vector<NecCard> geometry;
    std::vector<NecCard> program;

    bool operator==(const NecModel&) const = default;
};

// The current on a short piece of wire, as peak amperes times meters along each
// axis. Time runs as exp(+jwt).
struct WireCurrent {
    std::array<double, 3> at{};
    std::array<std::complex<double>, 3> moment{};
};

struct WireSolution {
    std::vector<WireCurrent> currents;
    double watts{0.0};             // into all feeds together
    std::complex<double> ohms{};   // at the first feed
};

inline constexpr std::size_t kMaxWireSegments = 2000;

// Solves the currents on the wires with nec2++, over level ground with the
// exact (Sommerfeld) ground model. The model stands at each of `heights`, as a
// stack, turned counterclockwise about the mast as seen from above. Nothing if it
// cannot be solved: a wire on or under the ground, no source, more than
// kMaxWireSegments, a segment of half a wavelength, or anything nec2++ refuses.
// One solve runs at a time. Others wait, and give up if `*cancelled` is true by
// then. The last solution is kept: the same question again is answered at once.
std::optional<WireSolution> solveWires(const NecModel& model, double frequencyMhz,
                                       const TerrainGround& ground,
                                       const std::vector<TerrainAntennaElement>& heights,
                                       double turnedDegrees,
                                       const std::atomic<bool>* cancelled = nullptr);

} // namespace AetherSDR
