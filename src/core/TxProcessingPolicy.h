#pragma once

// Who runs each transmit voice function: nobody, the radio's modulator (WDSP
// TXA stages) or the AetherTX strip. One owner per function, never two, and the
// radio's stages change only between overs. Pure, like HostVoiceChainPolicy.h.

#include "core/TxVoiceModeGate.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace AetherSDR {

enum class TxVoiceFunction : std::uint8_t {
    PhaseRotator = 0, Eq, Leveler, Cfc, Compressor, Cessb,
};
inline constexpr std::size_t kTxVoiceFunctionCount = 6;

constexpr std::size_t txIndex(TxVoiceFunction f) noexcept
{
    return static_cast<std::size_t>(f);
}

enum class TxFunctionOwner : std::uint8_t { Off = 0, Radio, AetherTx };

// `aetherTxRunning` is what the strip would really run for audio that passes it,
// before suppression: not "enabled and not BYPASS". BYPASS clears the stages'
// enables once, so a stage switched on again runs. ClientComp's rotator is a
// function of its own: see AetherTxCompSwitches.
struct TxFunctionInputs {
    bool aetherTxRunning = false;
    bool radioWanted = false;      // false where the radio cannot offer the stage
};
using TxProcessingInputs = std::array<TxFunctionInputs, kTxVoiceFunctionCount>;
using TxProcessingOwners = std::array<TxFunctionOwner, kTxVoiceFunctionCount>;

// What ClientComp is set to. Off, the strip leaves the whole stage out. On, its
// curve compresses above 1:1; at 1:1 only gain into its limiter does, which is
// a clipper. The rotator alone leaves the compression to the radio.
struct AetherTxCompSwitches {
    bool enabled = false;
    float ratio = 1.0f;
    float driveDb = 0.0f;
    float makeupDb = 0.0f;
    bool limiter = false;
    int phaseRotatorStages = 0;

    [[nodiscard]] constexpr bool rotatorRuns() const noexcept
    {
        return enabled && phaseRotatorStages > 0;
    }
    [[nodiscard]] constexpr bool compressionRuns() const noexcept
    {
        // Makeup follows Drive (ClientComp::process), so Drive counts twice.
        return enabled && (ratio > 1.0f || (limiter && 2.0f * driveDb + makeupDb > 0.0f));
    }
};

// The strip's clarity stage (ClientClarity) is a phase rotator and an envelope
// clipper that removes its own overshoot, so it owns all three functions or,
// while the radio holds one of them, none.
inline constexpr std::array<TxVoiceFunction, 3> kTxClarityFunctions{
    TxVoiceFunction::PhaseRotator, TxVoiceFunction::Compressor, TxVoiceFunction::Cessb};
inline constexpr std::uint8_t kTxClarityMask = [] {
    unsigned mask = 0;
    for (const TxVoiceFunction f : kTxClarityFunctions)
        mask |= 1u << txIndex(f);
    return static_cast<std::uint8_t>(mask);
}();

// The audio of one over. Build it with txTransmission() so the gate and the
// path cannot disagree. An over is one admitted transmission: a different
// source inside it (TCI joining a microphone over) is the same over, so the
// latch below holds across it.
struct TxTransmission {
    TxAudioSource source = TxAudioSource::EngineGenerated;
    bool sourcePassesStrip = false;   // where the audio really goes
    bool voiceAllowed = false;
    bool running = false;             // this transmission has already started
};

// `sourcePassesStrip`: captured microphone audio yes, TCI/DAX only when routed
// through the strip. EngineGenerated and unknown sources never do.
inline TxTransmission txTransmission(const QString& mode, TxAudioSource source,
                                     bool sourcePassesStrip, bool running,
                                     const QStringList& knownModes,
                                     const QStringList& receiveOnlyModes)
{
    const bool passes = sourcePassesStrip
        && (source == TxAudioSource::Microphone || source == TxAudioSource::ClientLeveled);
    return {source, passes,
            txVoiceStagesAllowed(mode, source, passes, knownModes, receiveOnlyModes), running};
}

// The owners the operator's choices ask for, before latching. The strip can own
// only what its audio passes. CESSB is valid only behind a compressor of the
// same owner, so it goes Off without one.
constexpr TxProcessingOwners txProcessingTargets(const TxProcessingInputs& in,
                                                 const TxTransmission& tx) noexcept
{
    TxProcessingOwners out{};
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        out[i] = in[i].aetherTxRunning && tx.sourcePassesStrip ? TxFunctionOwner::AetherTx
               : in[i].radioWanted && tx.voiceAllowed          ? TxFunctionOwner::Radio
                                                               : TxFunctionOwner::Off;
    }
    TxFunctionOwner& cessb = out[txIndex(TxVoiceFunction::Cessb)];
    if (cessb != out[txIndex(TxVoiceFunction::Compressor)])
        cessb = TxFunctionOwner::Off;
    return out;
}

struct TxFunctionDecision {
    TxFunctionOwner owner = TxFunctionOwner::Off;    // in effect now
    TxFunctionOwner target = TxFunctionOwner::Off;   // at the next over start
    [[nodiscard]] constexpr bool deferredUntilUnkey() const noexcept { return owner != target; }
    [[nodiscard]] constexpr bool operator==(const TxFunctionDecision&) const = default;
};
using TxProcessingDecision = std::array<TxFunctionDecision, kTxVoiceFunctionCount>;

// Latch `target` against the owners in effect. `overRunning` is false unkeyed
// and at an over start (Hl2TxDsp::reset): everything applies. During an over a
// radio stage neither starts nor stops; Off <-> AetherTx is the strip's own live
// toggle and applies at once; and a closed voice gate takes the function from
// the radio at once, because data or a beacon must not be compressed. The
// owner changes at once; how the stage leaves the audio is the backend's
// (Hl2TxVoiceOwners.h: the HL2 stops EQ and rotator by their flags and bypasses
// the compressor on that block, and ramps the leveler and CFC to neutral).
constexpr TxProcessingDecision txProcessingLatch(const TxProcessingOwners& current,
                                                 TxProcessingOwners target,
                                                 bool voiceAllowed,
                                                 bool overRunning) noexcept
{
    constexpr auto kCessb = txIndex(TxVoiceFunction::Cessb);
    constexpr auto kComp = txIndex(TxVoiceFunction::Compressor);
    TxProcessingDecision out{};
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        if (target[i] == TxFunctionOwner::Radio && !voiceAllowed)
            target[i] = TxFunctionOwner::Off;
        out[i].target = target[i];
        const bool radioRuns = current[i] == TxFunctionOwner::Radio && voiceAllowed;
        if (!overRunning) {
            out[i].owner = target[i];
        } else if (radioRuns) {
            out[i].owner = TxFunctionOwner::Radio;
        } else if (target[i] == TxFunctionOwner::Radio) {
            out[i].owner = TxFunctionOwner::Off;      // starts with the next over
        } else {
            out[i].owner = target[i];
        }
    }
    // CESSB never runs without its compressor, whichever of the two was held.
    if (out[kCessb].owner != out[kComp].owner)
        out[kCessb].owner = TxFunctionOwner::Off;
    return out;
}

// The owners in effect and the over they belong to.
struct TxProcessingState {
    TxProcessingOwners owners{};
    TxAudioSource source = TxAudioSource::EngineGenerated;
};

// One step, for every change of input: decides, and records what is now in
// effect. The over is the transmission, not its source: a source change while
// it runs re-asserts nothing (nothing starts, no parameter rises); only a new
// transmission (tx.running false at its first block) applies the targets.
constexpr TxProcessingDecision txProcessingStep(TxProcessingState& state,
                                                const TxProcessingInputs& in,
                                                const TxTransmission& tx) noexcept
{
    const bool sameOver = tx.running;
    const TxProcessingDecision d = txProcessingLatch(
        state.owners, txProcessingTargets(in, tx), tx.voiceAllowed, sameOver);
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i)
        state.owners[i] = d[i].owner;
    state.source = tx.source;
    return d;
}

// Must the strip skip this stage for this over's audio although the operator
// has it on? True while the radio holds the function to the end of the over,
// and for CESSB whose compressor has another owner. With nothing wanted from
// the radio it is false for every other stage: the strip behaves as today.
constexpr bool aetherTxSuppressed(const TxFunctionInputs& in, const TxTransmission& tx,
                                  const TxFunctionDecision& d) noexcept
{
    return in.aetherTxRunning && tx.sourcePassesStrip && d.owner != TxFunctionOwner::AetherTx;
}

}  // namespace AetherSDR
