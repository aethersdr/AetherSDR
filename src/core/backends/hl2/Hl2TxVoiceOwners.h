#pragma once

#include "core/TxProcessingPolicy.h"
#include "core/TxProcessingSettings.h"
#include "core/TxStripFacts.h"
#include "core/backends/hl2/Hl2ModeVocabulary.h"
#include "core/dsp/WdspChannel.h"

#include <QString>

#include <cstdint>

namespace AetherSDR::hl2 {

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

constexpr std::uint8_t txFunctionBit(TxVoiceFunction f) noexcept
{
    return static_cast<std::uint8_t>(1u << txIndex(f));
}

inline bool txStageRampsOnRelease(TxVoiceFunction f) noexcept
{
    return f == TxVoiceFunction::Leveler || f == TxVoiceFunction::Cfc;
}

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
    WdspChannel::TxVoiceStages stages;
    TxProcessingDecision decision;
    TxTransmission transmission;
    std::uint8_t releasedMidOver = 0;
    std::uint8_t radioOwned = 0;
};

inline Hl2TxVoiceOwnerStep hl2TxVoiceOwnerStep(TxProcessingState& state,
                                               const WdspChannel::TxVoiceStages& wanted,
                                               const WdspChannel::TxVoiceStages& applied,
                                               WdspChannel::Mode mode, TxAudioSource source,
                                               const TxStripFacts& strip, bool overRunning)
{
    Hl2TxVoiceOwnerStep out;
    out.transmission = txTransmission(txPolicyModeString(mode), source, strip.passesStrip,
                                      overRunning, knownModeStrings(),
                                      txReceiveOnlyModeStrings());
    const TxProcessingInputs in = hl2TxPolicyInputs(wanted, strip);
    out.decision = txProcessingStep(state, in, out.transmission);

    constexpr auto kComp = txIndex(TxVoiceFunction::Compressor);
    constexpr auto kCessb = txIndex(TxVoiceFunction::Cessb);
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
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

}
