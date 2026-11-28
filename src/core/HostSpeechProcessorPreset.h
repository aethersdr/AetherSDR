#pragma once

#include "ClientComp.h"

#include <algorithm>

namespace AetherSDR {

// PROC's NOR / DX / DX+ on a host-modulating radio, written into the shared
// ClientComp (MainWindow::applySpeechProcessorToClientComp). NOR is also the
// HL2's default compressor setting (RadioCapabilities::HostTxVoiceDefault).
//
// Progressively lower thresholds and higher ratios, with makeup chosen to keep
// the average level rising with the setting rather than merely squashing
// peaks: "more processing" has to sound louder or the control reads as broken.
// The makeup comes from this stage alone: the modulator's ALC (Hl2TxAlc),
// downstream, only reduces level.
struct HostSpeechProcessorPreset {
    float thresholdDb;
    float ratio;
    float makeupDb;
};
inline constexpr HostSpeechProcessorPreset kHostSpeechProcessorPresets[3] = {
    {-18.0f, 2.5f, 4.0f},    // NOR
    {-24.0f, 4.0f, 8.0f},    // DX
    {-30.0f, 6.0f, 12.0f},   // DX+
};
// Fast enough to catch a syllable, slow enough not to pump on speech.
inline constexpr float kHostSpeechProcessorAttackMs = 5.0f;
inline constexpr float kHostSpeechProcessorReleaseMs = 120.0f;
inline constexpr float kHostSpeechProcessorKneeDb = 6.0f;

// Writes level 0 (NOR) to 2 (DX+); leaves the enable, drive, limiter and phase
// rotator alone.
inline void applyHostSpeechProcessorPreset(ClientComp& comp, int level)
{
    const HostSpeechProcessorPreset& p = kHostSpeechProcessorPresets[std::clamp(level, 0, 2)];
    comp.setThresholdDb(p.thresholdDb);
    comp.setRatio(p.ratio);
    comp.setMakeupDb(p.makeupDb);
    comp.setAttackMs(kHostSpeechProcessorAttackMs);
    comp.setReleaseMs(kHostSpeechProcessorReleaseMs);
    comp.setKneeDb(kHostSpeechProcessorKneeDb);
}

}  // namespace AetherSDR
