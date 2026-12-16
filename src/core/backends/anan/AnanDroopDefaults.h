#pragma once

#include "core/backends/anan/AnanDroopCorrection.h"

namespace AetherSDR::anan {

inline constexpr int kDefaultsGatewareVersion = 27;

[[nodiscard]] const DroopCorrectionTable* defaultDroopTableForRate(int rateKsps) noexcept;

[[nodiscard]] const std::array<int, 6>& defaultDroopRatesKsps() noexcept;

}
