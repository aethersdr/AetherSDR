#pragma once

#include <QtGlobal>

#include <array>
#include <cstdint>

class QHostAddress;

namespace AetherSDR::hl2 {

void armEmergencyStop(qintptr fd, const QHostAddress& host, quint16 port,
                      const std::array<std::uint8_t, 64>& stopPacket) noexcept;

void disarmEmergencyStop() noexcept;

void fireEmergencyStop() noexcept;

}
