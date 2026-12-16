#include "core/backends/hl2/Hl2EmergencyStop.h"

#include "core/FatalSignalRelease.h"
#include "core/LogManager.h"

#include <QHostAddress>

#include <atomic>
#include <cstring>

#ifdef Q_OS_WIN
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <netinet/in.h>
#  include <sys/socket.h>
#endif

namespace AetherSDR::hl2 {

namespace {

struct StopTarget {
    sockaddr_in  addr{};
    std::uint8_t packet[64]{};
    qintptr      fd{-1};
};

StopTarget g_slots[2];

unsigned   g_nextSlot = 0;
std::atomic<StopTarget*> g_armed{nullptr};

static_assert(std::atomic<StopTarget*>::is_always_lock_free,
              "the armed pointer is loaded from a signal handler");

constexpr int kStopRepeats = 3;

#ifndef Q_OS_WIN
using socket_t = int;
#else
using socket_t = SOCKET;
#endif

}

void armEmergencyStop(qintptr fd, const QHostAddress& host, quint16 port,
                      const std::array<std::uint8_t, 64>& stopPacket) noexcept
{
    bool ipv4 = false;
    const quint32 v4 = host.toIPv4Address(&ipv4);
    if (fd < 0 || !ipv4) {
        disarmEmergencyStop();
        return;
    }

    StopTarget& slot = g_slots[g_nextSlot & 1u];
    std::memset(&slot.addr, 0, sizeof(slot.addr));
    slot.addr.sin_family = AF_INET;
    slot.addr.sin_port = htons(port);
    slot.addr.sin_addr.s_addr = htonl(v4);
    std::memcpy(slot.packet, stopPacket.data(), sizeof(slot.packet));
    slot.fd = fd;
    if (!registerFatalSignalRelease(fireEmergencyStop)) {
        qCWarning(lcHl2) << "HL2 emergency stop: the fatal-signal release table is full;"
                            " a termination signal will not send the stop datagram";
    }

    g_armed.store(&slot, std::memory_order_release);
    ++g_nextSlot;
}

void disarmEmergencyStop() noexcept
{
    g_armed.store(nullptr, std::memory_order_release);
}

void fireEmergencyStop() noexcept
{
    const StopTarget* target = g_armed.load(std::memory_order_acquire);
    if (!target) {
        return;
    }

    for (int i = 0; i < kStopRepeats; ++i) {
        (void)::sendto(static_cast<socket_t>(target->fd),
                       reinterpret_cast<const char*>(target->packet),
                       sizeof(target->packet), 0,
                       reinterpret_cast<const sockaddr*>(&target->addr),
                       sizeof(target->addr));
    }
}

}
