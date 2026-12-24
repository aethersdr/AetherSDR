#pragma once

// Who would run each transmit voice function in the next voice over, for the
// operator surfaces (the TX proc applet, the P/CW Source line, the EQ applet,
// the AetherTX window). The same pure policy the modulator runs per block
// (TxProcessingPolicy.h txProcessingTargets), asked once for the microphone
// through the strip and once for TCI voice, which joins after it. A voice mode
// is assumed: in DIGU/DIGL/CW nothing of the radio's runs, for any source.

#include "core/TxProcessingPolicy.h"
#include "core/TxProcessingSettings.h"

#include <cstdint>

namespace AetherSDR {

struct TxProcessingOwnerView {
    TxProcessingOwners microphone{};
    TxProcessingOwners tci{};
    // What the radio would run if the strip did not (bit txIndex(f)): the TX
    // proc stages the operator has on. The strip latches its twins of these
    // per over (TxVoiceProcessor::setRadioTwinFunctions).
    std::uint8_t radioWanted = 0;
    [[nodiscard]] constexpr TxFunctionOwner mic(TxVoiceFunction f) const noexcept
    {
        return microphone[txIndex(f)];
    }
    [[nodiscard]] constexpr TxFunctionOwner tciVoice(TxVoiceFunction f) const noexcept
    {
        return tci[txIndex(f)];
    }
    bool operator==(const TxProcessingOwnerView&) const = default;
};

// What the AetherTX strip would run on microphone audio now, as the policy's
// `aetherTxRunning` (bit txIndex(f)). Each strip stage is the twin of a radio
// stage (TxVoiceProcessor::lastStripFacts): its EQ; ClientComp's phase rotator
// and its compression (enabled, or drive into the limiter); CFC; LVLR; and
// Peak control, which is compression, and CESSB while its overshoot control
// is on. One owner per function, so two clippers never run.
struct AetherTxStrip {
    bool eqEnabled = false;
    int rotatorStages = 0;
    bool compEnabled = false;
    float driveDb = 0.0f;
    bool limiter = false;
    bool cfcEnabled = false;
    bool levelerEnabled = false;
    bool peakEnabled = false;
    bool peakOvershootControl = false;
};
constexpr std::uint8_t aetherTxRunningMask(const AetherTxStrip& s) noexcept
{
    std::uint8_t m = 0;
    const auto add = [&m](TxVoiceFunction f) {
        m = static_cast<std::uint8_t>(m | (1u << txIndex(f)));
    };
    if (s.eqEnabled)
        add(TxVoiceFunction::Eq);
    if (aetherTxRotatorRunning(s.rotatorStages))
        add(TxVoiceFunction::PhaseRotator);
    if (aetherTxCompressorRunning(s.compEnabled, s.driveDb, s.limiter) || s.peakEnabled)
        add(TxVoiceFunction::Compressor);
    if (s.peakEnabled && s.peakOvershootControl)
        add(TxVoiceFunction::Cessb);
    if (s.cfcEnabled)
        add(TxVoiceFunction::Cfc);
    if (s.levelerEnabled)
        add(TxVoiceFunction::Leveler);
    return m;
}
// EQ and ClientComp alone, everything else off.
constexpr std::uint8_t aetherTxRunningMask(bool eqEnabled, int rotatorStages, bool compEnabled,
                                           float driveDb, bool limiter) noexcept
{
    return aetherTxRunningMask(
        AetherTxStrip{eqEnabled, rotatorStages, compEnabled, driveDb, limiter});
}

inline TxProcessingInputs txProcessingUiInputs(const TxProcessingSettings& s,
                                               std::uint8_t aetherTxRunning)
{
    TxProcessingInputs in{};
    const bool wanted[kTxVoiceFunctionCount] = {
        s.phaseRotator.wanted, s.eq.wanted, s.leveler.wanted,
        s.cfc.wanted, s.compressor.wanted, s.compressor.wanted && s.cessb.wanted,
    };
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        in[i].radioWanted = wanted[i];
        in[i].aetherTxRunning = (aetherTxRunning >> i & 1u) != 0;
    }
    return in;
}

inline TxProcessingOwnerView txProcessingOwnerView(const TxProcessingSettings& s,
                                                   std::uint8_t aetherTxRunning)
{
    const TxProcessingInputs in = txProcessingUiInputs(s, aetherTxRunning);
    TxTransmission mic;
    mic.source = TxAudioSource::Microphone;
    mic.sourcePassesStrip = true;
    mic.voiceAllowed = true;
    TxTransmission tci;
    tci.source = TxAudioSource::ClientLeveled;
    tci.sourcePassesStrip = false;
    tci.voiceAllowed = true;
    std::uint8_t wanted = 0;
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        if (in[i].radioWanted)
            wanted = static_cast<std::uint8_t>(wanted | (1u << i));
    }
    return {txProcessingTargets(in, mic), txProcessingTargets(in, tci), wanted};
}

}  // namespace AetherSDR
