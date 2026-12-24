#pragma once

#include "core/backends/RadioCapabilities.h"
#include "models/ModeVocabulary.h"

#include <QLatin1String>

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

enum class RadioNoiseReduction {
    Nrl,
    Nrs,
    Rnn,
    Nrf,
};

inline bool isFmDspExcludedMode(QStringView mode)
{
    return mode == u"FM" || mode == u"NFM" || mode == u"DFM" || mode == u"DSTR"
        || mode == u"FMN" || mode == u"WFM" || mode == u"WBFM";
}

// Radio-side noise-reduction availability matches the VFO DSP grid:
// NRL requires radio-side DSP plus the LMS filter family; NRS, RNN and NRF
// require extended firmware DSP (FLEX-8000 / Aurora). FM-family modes hide
// radio-side DSP, and RNN is additionally unavailable in CW modes.
inline bool radioNoiseReductionActionAvailable(const RadioCapabilities& caps,
                                               RadioNoiseReduction filter,
                                               const QString& mode)
{
    if (mode.isEmpty() || isFmDspExcludedMode(mode) || !caps.hasRadioSideDsp) {
        return false;
    }
    switch (filter) {
    case RadioNoiseReduction::Nrl:
        return caps.hasLmsNoiseFilters;
    case RadioNoiseReduction::Nrs:
    case RadioNoiseReduction::Nrf:
        return caps.hasExtendedDsp;
    case RadioNoiseReduction::Rnn:
        return caps.hasExtendedDsp && !isCwMode(mode);
    }
    return false;
}

inline constexpr QLatin1String kNoiseMitigationLicenseFeature{"noise_reduction"};

inline bool noiseMitigationUnlicensed(bool licenseSeen, bool licenseEnabled)
{
    return licenseSeen && !licenseEnabled;
}

}  // namespace AetherSDR
