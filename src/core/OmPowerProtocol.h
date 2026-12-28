#pragma once

#include <cstdint>
#include <optional>

namespace AetherSDR::OmPower {

// Observed on the tested OM3500A Remote Control Box; not specified in the cited manual.
inline constexpr std::uint16_t kDefaultPort = 10001;

// A wire event, not a persistent or authoritative amplifier state.
enum class EventKind {
    PowerSample, WarmingUp, StandbyUnavailable, StandbyReady, Operate,
    FatalFault, FaultCode, ResetAcknowledged, PowerOnAcknowledged,
    PowerOffAcknowledged
};

struct Event {
    EventKind kind;
    std::uint8_t value{0}; // Raw sample (0–127) or fault code (0–8; 0 = no fault).
};

// Unknown bytes are not interpreted. No watt conversion or state inference.
std::optional<Event> decodeByte(std::uint8_t byte);

} // namespace AetherSDR::OmPower
