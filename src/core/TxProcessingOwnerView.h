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
// `aetherTxRunning` (bit txIndex(f)): its EQ, ClientComp's phase rotator, and
// its compression (enabled, or drive into the limiter). Leveler, CFC and CESSB
// have no strip stage.
constexpr std::uint8_t aetherTxRunningMask(bool eqEnabled, int rotatorStages, bool compEnabled,
                                           float driveDb, bool limiter) noexcept
{
    std::uint8_t m = 0;
    if (eqEnabled)
        m = static_cast<std::uint8_t>(m | (1u << txIndex(TxVoiceFunction::Eq)));
    if (aetherTxRotatorRunning(rotatorStages))
        m = static_cast<std::uint8_t>(m | (1u << txIndex(TxVoiceFunction::PhaseRotator)));
    if (aetherTxCompressorRunning(compEnabled, driveDb, limiter))
        m = static_cast<std::uint8_t>(m | (1u << txIndex(TxVoiceFunction::Compressor)));
    return m;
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
