#include "OmPowerProtocol.h"

namespace AetherSDR::OmPower {

std::optional<Event> decodeByte(std::uint8_t byte)
{
    if (byte >= 128) {
        return Event{EventKind::PowerSample, static_cast<std::uint8_t>(byte - 128)};
    }
    if (byte >= '0' && byte <= '8') {
        return Event{EventKind::FaultCode, static_cast<std::uint8_t>(byte - '0')};
    }
    switch (byte) {
    case 'W': return Event{EventKind::WarmingUp};
    case 'Z': return Event{EventKind::StandbyUnavailable};
    case 'S': return Event{EventKind::StandbyReady};
    case 'O': return Event{EventKind::Operate};
    case 'T': return Event{EventKind::FatalFault};
    case 'G': return Event{EventKind::ResetAcknowledged};
    case '>': return Event{EventKind::PowerOnAcknowledged};
    case '<': return Event{EventKind::PowerOffAcknowledged};
    default: return std::nullopt;
    }
}

} // namespace AetherSDR::OmPower
