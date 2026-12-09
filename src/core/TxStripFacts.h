#pragma once

// What the AetherTX strip did to one block of transmit audio, carried with the
// block to the modulator. The owner decision for a block is made from that
// block's own facts, never from the strip's state when the block arrives: a
// block the strip processed can reach the radio after the operator changed it.

#include "core/TxProcessingPolicy.h"
#include "core/backends/TxAudioSource.h"

#include <QMetaType>

#include <cstdint>

namespace AetherSDR {

struct TxStripFacts {
    bool passesStrip = false;   // the block came through the strip at all
    std::uint8_t ranMask = 0;   // bit txIndex(f): the strip really ran f on it
    // bit txIndex(f): the operator has f on in the strip, but the strip skipped
    // it on this block because the radio holds f to the end of the over
    // (TxVoiceProcessor::setRadioHeldFunctions). Never set together with ranMask.
    std::uint8_t suppressedMask = 0;

    [[nodiscard]] constexpr bool ran(TxVoiceFunction f) const noexcept
    {
        return passesStrip && (ranMask >> txIndex(f) & 1u) != 0;
    }
    [[nodiscard]] constexpr bool suppressed(TxVoiceFunction f) const noexcept
    {
        return passesStrip && !ran(f) && (suppressedMask >> txIndex(f) & 1u) != 0;
    }
    // What the strip would have run without the radio's hold: the policy's
    // `aetherTxRunning` (TxProcessingPolicy.h, "before suppression").
    [[nodiscard]] constexpr bool wouldRun(TxVoiceFunction f) const noexcept
    {
        return ran(f) || suppressed(f);
    }
    constexpr void markRan(TxVoiceFunction f) noexcept
    {
        ranMask = static_cast<std::uint8_t>(ranMask | (1u << txIndex(f)));
    }
    constexpr void markSuppressed(TxVoiceFunction f) noexcept
    {
        suppressedMask = static_cast<std::uint8_t>(suppressedMask | (1u << txIndex(f)));
    }
    // For a caller that carries no facts: the microphone came through the
    // strip with nothing on, every other source did not pass it.
    [[nodiscard]] static constexpr TxStripFacts assumedFor(TxAudioSource source) noexcept
    {
        return {source == TxAudioSource::Microphone, 0, 0};
    }
    constexpr bool operator==(const TxStripFacts&) const = default;
};

}  // namespace AetherSDR

// Travels on AudioEngine's txTransportPcmReady across a queued connection.
Q_DECLARE_METATYPE(AetherSDR::TxStripFacts)
