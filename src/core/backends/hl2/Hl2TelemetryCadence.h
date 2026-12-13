#pragma once

#include <array>
#include <cstdint>

#include <optional>

namespace AetherSDR::hl2 {

enum class Hl2LinkState {
    NotConnected,
    Streaming,
    StreamStalled,
    HeldByOther,
};

[[nodiscard]] constexpr int hl2PollIntervalMs(Hl2LinkState state,
                                              bool surfaceVisible) noexcept
{
    switch (state) {
    case Hl2LinkState::Streaming:
        return 0;
    case Hl2LinkState::StreamStalled:
        return 500;
    case Hl2LinkState::HeldByOther:
        return surfaceVisible ? 1000 : 0;
    case Hl2LinkState::NotConnected:
        return surfaceVisible ? 1000 : 0;
    }
    return 0;
}

inline constexpr long long kStreamStallDeclareMs = 2500;

[[nodiscard]] constexpr Hl2LinkState hl2LinkStateFor(bool connected,
                                                     bool heldByOther,
                                                     long long msSinceRxAdvanced) noexcept
{
    if (!connected)
        return heldByOther ? Hl2LinkState::HeldByOther : Hl2LinkState::NotConnected;
    return msSinceRxAdvanced >= kStreamStallDeclareMs ? Hl2LinkState::StreamStalled
                                                      : Hl2LinkState::Streaming;
}

struct ReplyAcceptance {
    bool accept = false;
    std::optional<std::array<std::uint8_t, 6>> latch;
    const char* why = "";
};

[[nodiscard]] inline ReplyAcceptance
acceptReply(bool isHermesLite2,
            const std::array<std::uint8_t, 6>& replyMac,
            const std::optional<std::array<std::uint8_t, 6>>& latched)
{
    if (!isHermesLite2)
        return {false, std::nullopt, "not a Hermes-Lite 2"};
    if (!latched)
        return {true, replyMac, "first answer at this target — latched"};
    return {replyMac == *latched, std::nullopt,
            replyMac == *latched ? "matches the latched MAC"
                                 : "the responder at this address CHANGED"};
}

}
