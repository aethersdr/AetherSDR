#pragma once

// The HL2 side of TxProcessingPolicy.h: per block, which TXA voice stages the
// modulator runs, from the operator's request, the block's own strip facts, the
// mode and whether an over is running. Pure; Hl2TxDsp applies the result.
//
// Rules on top of the policy:
//  * Where the policy holds a radio stage and suppresses the strip's
//    (aetherTxSuppressed), the strip is told beforehand
//    (TxVoiceProcessor::setRadioHeldFunctions) and marks the function
//    suppressed in the block's facts: the radio keeps it to the end of the
//    over. A block on which the strip nevertheless ran it (it had not heard
//    the hold yet) releases the radio's stage instead: never two owners.
//  * While an over (one admitted transmission) runs, stages only stop;
//    parameters and starts wait for the next over, also across a change of
//    source inside it. A stop mid-over is a RELEASE: the owner is off at once,
//    and the stage leaves the audio before the block that released it is
//    processed (Hl2TxDsp), by the cheapest change that does not splatter
//    (hl2-lab runs/maxi-release-steps-2026-11):
//      - phase rotator and EQ: their run flags drop (a csDSP assignment; no
//        neutral rotator exists, phrot.c SetTXAPHROTCorner reallocates, and an
//        EQ ramp would redesign its filter on the I/O thread each step);
//      - compressor: bypassed (WDSP patch 25): no gain and no clip from that
//        block on, with its run flag and bp1 kept, because dropping the flag
//        takes bp1 out of the chain (TXASetupBPFilters) and splatters;
//      - leveler and CFC: ramped to neutral (hl2TxNeutralised) with their flags
//        on; the CFC's flag would drop its 15872-sample delay. The strip has no
//        leveler or CFC, so these release only when the voice gate closes.
//    Run flags follow the owners again at the next over (reset()).
// CESSB is never requested from here (working assumption pending ON8ST: not
// offered on the HL2 while it runs minimum phase).

#include "core/TxProcessingPolicy.h"
#include "core/TxProcessingSettings.h"
#include "core/TxStripFacts.h"
#include "core/backends/hl2/Hl2ModeVocabulary.h"
#include "core/dsp/WdspChannel.h"

#include <QString>

#include <cstdint>

namespace AetherSDR::hl2 {

// The mode as the policy's vocabulary spells it. SPEC and an unlisted mode are
// not in knownModeStrings(), so the gate fails closed on them.
inline QString txPolicyModeString(WdspChannel::Mode mode)
{
    switch (mode) {
    case WdspChannel::Mode::Lsb:  return QStringLiteral("LSB");
    case WdspChannel::Mode::Usb:  return QStringLiteral("USB");
    case WdspChannel::Mode::Dsb:  return QStringLiteral("DSB");
    case WdspChannel::Mode::Cwl:  return QStringLiteral("CWL");
    case WdspChannel::Mode::Cwu:  return QStringLiteral("CWU");
    case WdspChannel::Mode::Fm:   return QStringLiteral("FM");
    case WdspChannel::Mode::Am:   return QStringLiteral("AM");
    case WdspChannel::Mode::Digu: return QStringLiteral("DIGU");
    case WdspChannel::Mode::Digl: return QStringLiteral("DIGL");
    case WdspChannel::Mode::Sam:  return QStringLiteral("SAM");
    case WdspChannel::Mode::Drm:  return QStringLiteral("DRM");
    case WdspChannel::Mode::Wbfm: return QStringLiteral("WBFM");
    case WdspChannel::Mode::Spec: break;
    }
    return QStringLiteral("SPEC");
}

// Whether stage `f` is on in `s`. CESSB rides on the compressor.
inline bool txStageEnabled(const WdspChannel::TxVoiceStages& s, TxVoiceFunction f) noexcept
{
    switch (f) {
    case TxVoiceFunction::PhaseRotator: return s.phaseRotator.enabled;
    case TxVoiceFunction::Eq:           return s.eq.enabled;
    case TxVoiceFunction::Leveler:      return s.leveler.enabled;
    case TxVoiceFunction::Cfc:          return s.cfc.enabled;
    case TxVoiceFunction::Compressor:   return s.compressor.enabled;
    case TxVoiceFunction::Cessb:        return s.compressor.enabled && s.compressor.cessb;
    }
    return false;
}

inline void setTxStageEnabled(WdspChannel::TxVoiceStages& s, TxVoiceFunction f, bool on) noexcept
{
    switch (f) {
    case TxVoiceFunction::PhaseRotator: s.phaseRotator.enabled = on; break;
    case TxVoiceFunction::Eq:           s.eq.enabled = on; break;
    case TxVoiceFunction::Leveler:      s.leveler.enabled = on; break;
    case TxVoiceFunction::Cfc:          s.cfc.enabled = on; break;
    case TxVoiceFunction::Compressor:   s.compressor.enabled = on; break;
    case TxVoiceFunction::Cessb:        s.compressor.cessb = on; break;
    }
}

inline TxProcessingInputs hl2TxPolicyInputs(const WdspChannel::TxVoiceStages& wanted,
                                            const TxStripFacts& strip) noexcept
{
    TxProcessingInputs in{};
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        const auto f = static_cast<TxVoiceFunction>(i);
        in[i].aetherTxRunning = strip.wouldRun(f);
        in[i].radioWanted = f != TxVoiceFunction::Cessb && txStageEnabled(wanted, f);
    }
    return in;
}

// `params` with exactly the stages the radio owns switched on.
inline WdspChannel::TxVoiceStages hl2RadioOwnedStages(const WdspChannel::TxVoiceStages& params,
                                                      const TxProcessingDecision& d) noexcept
{
    WdspChannel::TxVoiceStages out = params;
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        const auto f = static_cast<TxVoiceFunction>(i);
        if (f != TxVoiceFunction::Cessb)
            setTxStageEnabled(out, f, d[i].owner == TxFunctionOwner::Radio);
    }
    out.compressor.cessb = false;
    return out;
}

// The operator's TxProcessing document as the channel's stage request:
// `wanted` becomes `enabled`. CESSB is not requested (see the top).
inline WdspChannel::TxVoiceStages hl2TxVoiceStagesFrom(const TxProcessingSettings& s)
{
    WdspChannel::TxVoiceStages out;
    out.phaseRotator = {s.phaseRotator.wanted, s.phaseRotator.cornerHz, s.phaseRotator.stages};
    out.eq.enabled = s.eq.wanted;
    out.eq.preampDb = s.eq.preampDb;
    for (const auto& b : s.eq.bands)
        out.eq.bands.push_back({b.hz, b.gainDb});
    out.leveler = {s.leveler.wanted, s.leveler.maxGainDb, s.leveler.attackMs, s.leveler.decayMs};
    out.cfc.enabled = s.cfc.wanted;
    out.cfc.precompDb = s.cfc.precompDb;
    out.cfc.postEqEnabled = s.cfc.postEqEnabled;
    out.cfc.postEqPreDb = s.cfc.postEqPreDb;
    for (const auto& p : s.cfc.points)
        out.cfc.points.push_back({p.hz, p.compressDb, p.postEqDb});
    out.compressor = {s.compressor.wanted, s.compressor.gainDb, false};
    return out;
}

// Bit txIndex(f) of a function mask.
constexpr std::uint8_t txFunctionBit(TxVoiceFunction f) noexcept
{
    return static_cast<std::uint8_t>(1u << txIndex(f));
}

// The stages a mid-over release ramps to neutral; see the top for the others.
inline bool txStageRampsOnRelease(TxVoiceFunction f) noexcept
{
    return f == TxVoiceFunction::Leveler || f == TxVoiceFunction::Cfc;
}

// `base`'s stages in `mask` moved toward neutral by `fraction` (0 = as they
// are, 1 = neutral), every gain scaled linearly in dB: EQ preamp and bands to
// flat, leveler maximum gain to 0 dB, CFC precompression, per-point
// compression and post-EQ to 0 dB, compressor gain to 0 dB. Frequencies,
// times, band counts and run flags are kept: only gains move, never up.
inline WdspChannel::TxVoiceStages hl2TxNeutralised(const WdspChannel::TxVoiceStages& base,
                                                   std::uint8_t mask, double fraction) noexcept
{
    const double keep = fraction <= 0.0 ? 1.0 : fraction >= 1.0 ? 0.0 : 1.0 - fraction;
    WdspChannel::TxVoiceStages out = base;
    if (mask & txFunctionBit(TxVoiceFunction::Eq)) {
        out.eq.preampDb *= keep;
        for (auto& b : out.eq.bands)
            b.gainDb *= keep;
    }
    if (mask & txFunctionBit(TxVoiceFunction::Leveler))
        out.leveler.maxGainDb *= keep;
    if (mask & txFunctionBit(TxVoiceFunction::Cfc)) {
        out.cfc.precompDb *= keep;
        out.cfc.postEqPreDb *= keep;
        for (auto& p : out.cfc.points) {
            p.compressDb *= keep;
            p.postEqDb *= keep;
        }
    }
    if (mask & txFunctionBit(TxVoiceFunction::Compressor))
        out.compressor.gainDb *= keep;
    return out;
}

struct Hl2TxVoiceOwnerStep {
    WdspChannel::TxVoiceStages stages;   // what the radio owns from this block on
    TxProcessingDecision decision;       // owner and target per function
    TxTransmission transmission;
    // Owned in `applied` and released by this step while the over runs on
    // (no boundary): the channel ramps these to neutral, run flag on.
    std::uint8_t releasedMidOver = 0;
    // What the radio owns after this step: the strip must skip these.
    std::uint8_t radioOwned = 0;
};

// `applied` is what the radio owned until now (its stages' parameters as the
// over started them); `overRunning` whether this block continues a
// transmission whose stages are already latched (Hl2TxDsp: from its first
// block to reset()). Updates `state`.
inline Hl2TxVoiceOwnerStep hl2TxVoiceOwnerStep(TxProcessingState& state,
                                               const WdspChannel::TxVoiceStages& wanted,
                                               const WdspChannel::TxVoiceStages& applied,
                                               WdspChannel::Mode mode, TxAudioSource source,
                                               const TxStripFacts& strip, bool overRunning,
                                               bool txaBuild = true)
{
    Hl2TxVoiceOwnerStep out;
    out.transmission = txTransmission(txPolicyModeString(mode), source, strip.passesStrip,
                                      overRunning, knownModeStrings(),
                                      txReceiveOnlyModeStrings(txaBuild));
    const TxProcessingInputs in = hl2TxPolicyInputs(wanted, strip);
    out.decision = txProcessingStep(state, in, out.transmission);

    constexpr auto kComp = txIndex(TxVoiceFunction::Compressor);
    constexpr auto kCessb = txIndex(TxVoiceFunction::Cessb);
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        // The policy holds the radio's stage and suppresses the strip's. The
        // strip skipped it (suppressed): kept. It ran it anyway: released.
        if (aetherTxSuppressed(in[i], out.transmission, out.decision[i])
            && out.decision[i].owner == TxFunctionOwner::Radio
            && strip.ran(static_cast<TxVoiceFunction>(i))) {
            out.decision[i].owner = TxFunctionOwner::Off;
        }
    }
    if (out.decision[kCessb].owner != out.decision[kComp].owner)
        out.decision[kCessb].owner = TxFunctionOwner::Off;
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i)
        state.owners[i] = out.decision[i].owner;

    const WdspChannel::TxVoiceStages target = hl2RadioOwnedStages(wanted, out.decision);
    if (!overRunning) {
        out.stages = target;
    } else {
        // Mid-over: what runs keeps its parameters; only what lost the radio stops.
        out.stages = applied;
        for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
            const auto f = static_cast<TxVoiceFunction>(i);
            if (f != TxVoiceFunction::Cessb && out.decision[i].owner != TxFunctionOwner::Radio)
                setTxStageEnabled(out.stages, f, false);
        }
        out.stages.compressor.cessb = false;
        for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
            const auto f = static_cast<TxVoiceFunction>(i);
            if (f != TxVoiceFunction::Cessb && txStageEnabled(applied, f)
                && !txStageEnabled(out.stages, f))
                out.releasedMidOver = static_cast<std::uint8_t>(out.releasedMidOver | txFunctionBit(f));
        }
    }
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        const auto f = static_cast<TxVoiceFunction>(i);
        if (f != TxVoiceFunction::Cessb && txStageEnabled(out.stages, f))
            out.radioOwned = static_cast<std::uint8_t>(out.radioOwned | txFunctionBit(f));
    }
    return out;
}

}  // namespace AetherSDR::hl2
