#pragma once

#include "core/backends/DspParameter.h"

#include <array>

namespace AetherSDR {

struct DspParameterWire {
    DspParameter parameter;
    const char* command;
    const char* status;
};

// Published FlexLib 4.3.16 setters and parsers use different LMS field names.
inline constexpr std::array<DspParameterWire, 17> kDspParameterWire{{
    {DspParameter::NrDelay, "nr_delay", "nr_delay"},
    {DspParameter::NrWindow, "nr_wlen", "nr_wlen"},
    {DspParameter::NrIsdft, "nr_isdft_mode", "nr_isdft_mode"},
    {DspParameter::NrAdapt, "nr_adapt_mode", "nr_adapt_mode"},
    {DspParameter::AnfDelay, "anf_delay", "anf_delay"},
    {DspParameter::AnfWindow, "anf_wlen", "anf_wlen"},
    {DspParameter::AnfIsdft, "anf_isdft_mode", "anf_isdft_mode"},
    {DspParameter::AnfAdapt, "anf_adapt_mode", "anf_adapt_mode"},
    {DspParameter::NrlDelay, "lms_nr_delay", "nrl_delay"},
    {DspParameter::NrlTaps, "lms_nr_taps", "nrl_filter_size"},
    {DspParameter::NrlLeakage, "lms_nr_leakage_level", "nrl_leakage_level"},
    {DspParameter::AnflDelay, "lms_anf_delay", "anfl_delay"},
    {DspParameter::AnflTaps, "lms_anf_taps", "anfl_filter_size"},
    {DspParameter::AnflLeakage, "lms_anf_leakage_level", "anfl_leakage_level"},
    {DspParameter::AnftMinDb, "anft_min_db", "anft_min_db"},
    {DspParameter::AnftToneDiff, "anft_tone_db_diff", "anft_tone_db_diff"},
    {DspParameter::NrfWindow, "nrf_wlen", "nrf_wlen"}
}};

} // namespace AetherSDR
