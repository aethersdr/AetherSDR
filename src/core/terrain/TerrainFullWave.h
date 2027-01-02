// The full-wave method is ported from LU5DX Terrain Analyzer (engine.js),
// https://github.com/LU5DX/lu5dx-terrain-analyzer
// Copyright (C) 2026 LU5DX
// SPDX-License-Identifier: GPL-3.0-or-later
// Changed for AetherSDR in 2027: rewritten in C++, one kind of ground only,
// several sources in one march, each with its own complex pattern.

#pragma once

#include "core/terrain/TerrainAnalysis.h"

#include <atomic>
#include <complex>
#include <functional>
#include <optional>
#include <vector>

namespace AetherSDR {

// An antenna, or a part of one, as a wave source: its height above the ground
// at the foot of the mast, and the field it sends out at each elevation in
// radians, which is negative below the horizon. Time runs as exp(+jwt).
struct FullWaveSource {
    double heightFt{0.0};
    std::function<std::complex<double>(double)> field;
};

struct FullWaveRequest {
    std::vector<TerrainPoint> profile;
    double frequencyMhz{14.2};
    TerrainGround ground;
    std::vector<FullWaveSource> sources;
    bool verticalPolarization{false};
    std::vector<double> anglesDegrees;
    bool earthCurvature{true};
};

// Far field at each angle, in the units of the sources' own fields. The field is
// marched over the terrain by the wide-angle split-step parabolic
// equation, with the ground as an impedance boundary (Dockery and Kuttler's
// discrete mixed Fourier transform). Good from about 1 to 35 degrees.
// Ported from LU5DX Terrain Analyzer; see THIRD_PARTY_LICENSES.
std::optional<std::vector<double>> fullWaveField(const FullWaveRequest& request,
                                                 const std::atomic<bool>* cancelled = nullptr);

} // namespace AetherSDR
