// The full-wave method is ported from LU5DX Terrain Analyzer (engine.js),
// https://github.com/LU5DX/lu5dx-terrain-analyzer
// Copyright (C) 2026 LU5DX
// SPDX-License-Identifier: GPL-3.0-or-later
// Changed for AetherSDR in 2027: rewritten in C++, horizontal polarization and
// one kind of ground only, several sources in one march.

#pragma once

#include "core/terrain/TerrainAnalysis.h"

#include <atomic>
#include <functional>
#include <optional>
#include <vector>

namespace AetherSDR {

// One antenna of a stack as a wave source: its height above the ground at the
// foot of the mast, and its relative field (negative when fed out of phase).
struct FullWaveSource {
    double heightFt{0.0};
    double field{1.0};
};

struct FullWaveRequest {
    std::vector<TerrainPoint> profile;
    double frequencyMhz{14.2};
    TerrainGround ground;
    std::vector<FullWaveSource> sources;
    // Relative field against elevation in radians, 1 straight ahead.
    std::function<double(double)> elementPattern;
    std::vector<double> anglesDegrees;
    bool earthCurvature{true};
};

// Far field at each angle, relative to one source in free space. A horizontal
// field is marched over the terrain by the wide-angle split-step parabolic
// equation, with the ground as an impedance boundary (Dockery and Kuttler's
// discrete mixed Fourier transform). Good from about 1 to 35 degrees.
// Ported from LU5DX Terrain Analyzer; see THIRD_PARTY_LICENSES.
std::optional<std::vector<double>> fullWaveField(const FullWaveRequest& request,
                                                 const std::atomic<bool>* cancelled = nullptr);

} // namespace AetherSDR
