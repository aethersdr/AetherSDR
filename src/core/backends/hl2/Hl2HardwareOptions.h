#pragma once

#include "core/backends/hl2/MetisProtocol.h"

#include <cstdint>
#include <optional>

namespace AetherSDR {

class RadioSettingsScope;

struct Hl2HardwareOptions {
    enum class Codec : int {
        None       = 0,
        Ak4951     = 1,
        SquareSdr2 = 2,
    };
    static constexpr int kCodecCount = 3;

    enum class FilterBoard : int {
        None        = 0,
        N2adrRxTx   = 1,
        N2adrTxOnly = 2,
    };

    Codec codec = Codec::None;

    int speakerLevelPercent = 100;

    bool ditherBit = false;

    bool randomBit = false;

    FilterBoard filterBoard = FilterBoard::N2adrRxTx;

    bool n2adrHpf = false;

    bool cl1RefClock = false;

    bool atuGateware = false;

    // The AK4951's +20 dB mic boost, as the operator set it; on the wire only
    // while that codec's mic input is declared.
    bool codecMicBoost = false;

    [[nodiscard]] constexpr bool ditherBitOnWire() const noexcept
    {
        return ditherBit;
    }

    [[nodiscard]] static constexpr bool ditherBitOnCodecChange(Codec next,
                                                               bool current) noexcept
    {
        switch (next) {
        case Codec::None:
            return false;
        case Codec::Ak4951:
            return true;
        case Codec::SquareSdr2:
            return current;
        }
        return current;
    }

    [[nodiscard]] constexpr bool hasLocalCodec() const noexcept
    {
        return codec != Codec::None;
    }

    [[nodiscard]] constexpr bool hasGatewareSidetone() const noexcept
    {
        return codec == Codec::Ak4951;
    }

    [[nodiscard]] constexpr bool hasGatewareKeyer() const noexcept
    {
        return codec == Codec::Ak4951;
    }

    [[nodiscard]] constexpr bool hasCodecMicInput() const noexcept
    {
        return codec == Codec::Ak4951;
    }

    [[nodiscard]] constexpr bool codecMicBoostOnWire() const noexcept
    {
        return hasCodecMicInput() && codecMicBoost;
    }

    [[nodiscard]] constexpr float speakerGain() const noexcept
    {
        if (!hasLocalCodec())
            return 0.0f;
        return static_cast<float>(clampSpeakerLevel(speakerLevelPercent)) / 100.0f;
    }

    static constexpr int clampSpeakerLevel(int raw) noexcept
    {
        return raw < 0 ? 0 : (raw > 100 ? 100 : raw);
    }

    [[nodiscard]] std::uint8_t ocReceiveByteForHz(double hz) const noexcept
    {
        switch (filterBoard) {
        case FilterBoard::None:
            return hl2::kOcNone;
        case FilterBoard::N2adrRxTx:
            return hl2::ocFilterByteForHz(hz);
        case FilterBoard::N2adrTxOnly:
            if (!n2adrHpf)
                return hl2::kOcNone;
            return static_cast<std::uint8_t>(hl2::ocFilterByteForHz(hz)
                                             & hl2::kOcHpfAmBc);
        }
        return hl2::kOcNone;
    }

    [[nodiscard]] std::uint8_t ocTransmitByteForHz(double hz) const noexcept
    {
        return filterBoard == FilterBoard::None ? hl2::kOcNone
                                                : hl2::ocFilterByteForHz(hz);
    }

    [[nodiscard]] static constexpr Codec sessionCodec(std::optional<Codec> stored,
                                                      hl2::GatewareBoard board) noexcept
    {
        if (stored) {
            return *stored;
        }
        return board == hl2::GatewareBoard::SquareSdr2 ? Codec::SquareSdr2 : Codec::None;
    }

    [[nodiscard]] static constexpr FilterBoard sessionFilterBoard(
        std::optional<FilterBoard> stored, hl2::GatewareBoard board) noexcept
    {
        if (stored) {
            return *stored;
        }
        return board == hl2::GatewareBoard::SquareSdr2 ? FilterBoard::N2adrTxOnly
                                                       : FilterBoard::N2adrRxTx;
    }

    [[nodiscard]] bool operator==(const Hl2HardwareOptions&) const = default;

    static constexpr const char* kFeature = "Hardware";
    static constexpr int kSchemaVersion = 1;

    static Hl2HardwareOptions load(const RadioSettingsScope& scope,
                                   std::optional<Codec>* storedCodec = nullptr,
                                   std::optional<FilterBoard>* storedFilterBoard = nullptr);
    static void save(const RadioSettingsScope& scope, const Hl2HardwareOptions& opts,
                     bool writeCodec = true, bool writeFilterBoard = true);

    static constexpr Codec clampCodec(int raw) noexcept
    {
        switch (raw) {
        case static_cast<int>(Codec::Ak4951):     return Codec::Ak4951;
        case static_cast<int>(Codec::SquareSdr2): return Codec::SquareSdr2;
        default:                                  return Codec::None;
        }
    }
    static constexpr FilterBoard clampFilterBoard(int raw) noexcept
    {
        switch (raw) {
        case static_cast<int>(FilterBoard::None):        return FilterBoard::None;
        case static_cast<int>(FilterBoard::N2adrTxOnly): return FilterBoard::N2adrTxOnly;
        default:                                         return FilterBoard::N2adrRxTx;
        }
    }
};

static_assert(Hl2HardwareOptions::clampCodec(Hl2HardwareOptions::kCodecCount)
                  == Hl2HardwareOptions::Codec::None,
              "a new Codec enumerator needs a dither-bit decision: add it to "
              "ditherBitOnCodecChange() and clampCodec(), then bump kCodecCount");

}
