#pragma once

#include "core/backends/RadioCapabilities.h"
#include "models/ModeVocabulary.h"

namespace AetherSDR {

// APF needs the radio's audio peaking filter and a CW slice; a declared
// ReceiveDspControl record can only narrow that. Other features keep the
// radio-side default: no record means available.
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
