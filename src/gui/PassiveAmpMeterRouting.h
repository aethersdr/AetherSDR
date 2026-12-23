#pragma once

#include "models/PassiveAmpModel.h"

namespace AetherSDR {

// What the S-Meter receives while a passive amplifier is the TX meter source:
// the amplifier's output to display, and the radio's own instantaneous forward
// power to qualify the radio's SWR, which is measured at the amplifier input.
struct PassiveAmpSMeterTx {
    float displayWatts{0.0f};
    float swrQualifyingWatts{0.0f};
};

inline PassiveAmpSMeterTx passiveAmpSMeterTx(const PassiveAmpModel& model,
                                             float radioForwardInstantWatts)
{
    return {static_cast<float>(model.estimate().watts), radioForwardInstantWatts};
}

// The cross-needle applies its own ballistics, so it takes the output for the
// raw forward sample, not the smoothed estimate.
inline float passiveAmpCrossNeedleWatts(const PassiveAmpModel& model,
                                        float radioForwardRawWatts)
{
    return static_cast<float>(model.outputWattsForDrive(radioForwardRawWatts));
}

} // namespace AetherSDR
