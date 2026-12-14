#include "core/backends/anan/AnanDroopDefaults.h"

#include "core/backends/anan/P2Protocol.h"

#include <algorithm>
#include <array>

namespace AetherSDR::anan {
namespace {

#include "core/backends/anan/AnanDroopDefaultTables.inc"

static_assert(kDroopCorrectionGw27.size() == kDroopCorrectionFftSize,
              "generated default table must match the droop storage grid");

}

const DroopCorrectionTable* defaultDroopTableForRate(int rateKsps) noexcept
{
    return std::find(kDdc0RatesKsps.begin(), kDdc0RatesKsps.end(), rateKsps)
            != kDdc0RatesKsps.end()
        ? &kDroopCorrectionGw27
        : nullptr;
}

const std::array<int, 6>& defaultDroopRatesKsps() noexcept
{
    return kDdc0RatesKsps;
}

}
