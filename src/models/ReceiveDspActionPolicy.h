#pragma once

#include "core/backends/RadioCapabilities.h"
#include "models/ModeVocabulary.h"

namespace AetherSDR {

inline bool receiveDspActionAvailable(const RadioCapabilities& caps,
                                      ReceiveDspControl::Feature feature,
                                      const QString& mode)
{
    if (feature == ReceiveDspControl::Feature::Apf
        && !(caps.hasAudioPeakingFilter && isCwMode(mode))) {
        return false;
    }
    return !caps.receiveDspControl || caps.receiveDspControl->supports(feature, mode);
}

}  // namespace AetherSDR
