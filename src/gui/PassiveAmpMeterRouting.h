#pragma once

#include "models/PassiveAmpModel.h"

namespace AetherSDR {

// What the shared TX readouts receive while a passive amplifier is the TX meter
// source. The S-Meter shows the amplifier's output and qualifies the radio's
// SWR (measured at the amplifier input) on the radio's own instantaneous
// forward power. The TMate 2 LCD has no room for an estimate mark, so it keeps
// the radio's measured forward power.
struct PassiveAmpTxReadings {
    float displayWatts{0.0f};
    float swrQualifyingWatts{0.0f};
    float tmate2Watts{0.0f};
};

inline PassiveAmpTxReadings passiveAmpTxReadings(const PassiveAmpModel& model,
                                                 float radioForwardWatts,
                                                 float radioForwardInstantWatts)
{
    return {static_cast<float>(model.estimate().watts), radioForwardInstantWatts,
            radioForwardWatts};
}

// The cross-needle applies its own ballistics, so it takes the output for the
// raw forward sample, not the smoothed estimate.
inline float passiveAmpCrossNeedleWatts(const PassiveAmpModel& model,
                                        float radioForwardRawWatts)
{
    return static_cast<float>(model.outputWattsForDrive(radioForwardRawWatts));
}

} // namespace AetherSDR
