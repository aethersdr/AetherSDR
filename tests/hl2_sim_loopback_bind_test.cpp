// A session to a peer on this host binds an address its replies pass the sender
// filter from: 127.0.0.1 for hpsdrsim at 127.0.0.1, the target itself for one of
// this host's own IPv4 addresses (#7477). Socket-free: the three-argument form is
// a pure function of the target, the reported route and an address list; the
// two-argument form reads this host's interfaces for that list. No bind, no peer.

#include "core/backends/hl2/MetisClient.h"

#include <QNetworkInterface>

#include <cstdio>

using AetherSDR::hl2::MetisClient;

namespace {
int g_failures = 0;
void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    g_failures += !ok;
}
}  // namespace

int main()
{
    const QHostAddress sim(QStringLiteral("127.0.0.1"));
    const QHostAddress lan(QStringLiteral("192.168.36.55"));    // the host's own en0
    const QHostAddress radio(QStringLiteral("192.168.8.2"));
    const QHostAddress nic(QStringLiteral("192.168.8.10"));
    const QHostAddress broadcast(QHostAddress::Broadcast);

    // The d281 case: discovery reported en0 as the route to 127.0.0.1.
    check(MetisClient::sessionBindAddress(sim, lan) == QHostAddress(QHostAddress::LocalHost),
          "a session to 127.0.0.1 binds loopback, whatever route discovery reported");
    check(MetisClient::sessionBindAddress(sim, {}) == QHostAddress(QHostAddress::LocalHost),
          "and with no route reported");
    check(MetisClient::sessionBindAddress(QHostAddress(QStringLiteral("127.0.0.2")), lan)
              == QHostAddress(QHostAddress::LocalHost),
          "a 127.0.0.2 target binds 127.0.0.1 too (the bind only: its replies come from "
          "127.0.0.1, so that session still fails the sender filter)");
    // IPv6 loopback is not mapped to an IPv4 bind that cannot reach it.
    check(MetisClient::sessionBindAddress(QHostAddress(QHostAddress::LocalHostIPv6), {})
              == QHostAddress(QHostAddress::AnyIPv4),
          "::1 keeps the wildcard bind, never an IPv4 127.0.0.1 one");

    // #7477: a target that is one of this host's own non-loopback addresses (an
    // hpsdrsim reached through its LAN address) binds that address, so the reply
    // comes from the address the sender filter expects. The host's addresses are
    // passed in, so the check does not depend on this machine's interfaces.
    const QList<QHostAddress> own{QHostAddress(QHostAddress::LocalHost),
                                  QHostAddress(QHostAddress::LocalHostIPv6), lan};
    check(MetisClient::sessionBindAddress(lan, nic, own) == lan,
          "a session to one of this host's own addresses binds that address, "
          "not the route discovery reported");
    check(MetisClient::sessionBindAddress(lan, {}, own) == lan,
          "and with no route reported");
    check(MetisClient::sessionBindAddress(radio, nic, own) == nic,
          "a LAN radio that is not one of this host's addresses keeps the reported route");
    check(MetisClient::sessionBindAddress(radio, {}, own) == QHostAddress(QHostAddress::AnyIPv4),
          "and the wildcard when none was found");
    check(MetisClient::sessionBindAddress(sim, lan, own) == QHostAddress(QHostAddress::LocalHost),
          "127.0.0.1 still binds loopback");
    check(MetisClient::sessionBindAddress(QHostAddress(QHostAddress::LocalHostIPv6), {}, own)
              == QHostAddress(QHostAddress::AnyIPv4),
          "::1 still keeps the wildcard bind, although it is one of this host's addresses");
    check(MetisClient::sessionBindAddress(broadcast, nic, own) == nic,
          "a broadcast target keeps the reported route");

    // An IPv4-mapped target (::ffff:a.b.c.d, as typed) binds as its IPv4 form.
    const QHostAddress mappedLan(QStringLiteral("::ffff:192.168.36.55"));
    const QHostAddress mappedSim(QStringLiteral("::ffff:127.0.0.1"));
    const QHostAddress mappedRadio(QStringLiteral("::ffff:192.168.8.2"));
    check(mappedLan.protocol() == QAbstractSocket::IPv6Protocol
              && mappedSim.protocol() == QAbstractSocket::IPv6Protocol
              && mappedRadio.protocol() == QAbstractSocket::IPv6Protocol,
          "the mapped fixtures parse as IPv6 addresses");
    check(MetisClient::sessionBindAddress(mappedLan, nic, own) == lan,
          "a mapped form of one of this host's own addresses binds its IPv4 address");
    check(MetisClient::sessionBindAddress(mappedLan, {}, own) == lan,
          "the mapped own address binds its IPv4 address with no route reported too");
    check(MetisClient::sessionBindAddress(mappedSim, lan, own)
              == QHostAddress(QHostAddress::LocalHost),
          "::ffff:127.0.0.1 binds loopback, as 127.0.0.1 does");
    check(MetisClient::sessionBindAddress(mappedSim, {}, own)
              == QHostAddress(QHostAddress::LocalHost),
          "::ffff:127.0.0.1 binds loopback with no route reported too");
    check(MetisClient::sessionBindAddress(mappedRadio, nic, own) == nic,
          "a mapped address that is not one of this host's keeps the reported route");
    check(MetisClient::sessionBindAddress(mappedRadio, {}, own)
              == QHostAddress(QHostAddress::AnyIPv4),
          "a mapped address that is not one of this host's takes the wildcard with no "
          "route reported");
    // toIPv4Address() also unwraps the unspecified addresses, to 0.0.0.0.
    check(MetisClient::sessionBindAddress(QHostAddress(QHostAddress::AnyIPv6), nic, own) == nic
              && MetisClient::sessionBindAddress(QHostAddress(QHostAddress::Any), nic, own) == nic,
          ":: and Any keep the reported route");
    check(MetisClient::sessionBindAddress(QHostAddress(QHostAddress::AnyIPv6), {}, own)
              == QHostAddress(QHostAddress::AnyIPv4),
          "and :: takes the wildcard with no route reported");
    // The two-argument form reads this host's own addresses (an interface listing,
    // no socket). Checked against the first non-loopback IPv4 one, with no route
    // reported: code that ignores the listing returns the wildcard. A host with no
    // such address (an isolated build sandbox) cannot run the check, and says so.
    bool checkedOwnAddress = false;
    for (const QHostAddress& a : QNetworkInterface::allAddresses()) {
        if (a.protocol() != QAbstractSocket::IPv4Protocol || a.isLoopback())
            continue;
        check(MetisClient::sessionBindAddress(a, {}) == a,
              "the two-argument form binds this host's own IPv4 address when targeted");
        checkedOwnAddress = true;
        break;
    }
    if (!checkedOwnAddress) {
        std::printf("[SKIP] the two-argument form against this host: it has no "
                    "non-loopback IPv4 address\n");
    }

    check(MetisClient::discoveryWalksInterface(true, true, sim),
          "a probe to 127.0.0.1 goes out on loopback");
    check(!MetisClient::discoveryWalksInterface(true, false, sim),
          "and not from a LAN interface, whose reply would come from the LAN address");
    check(MetisClient::discoveryWalksInterface(true, false, radio)
              && !MetisClient::discoveryWalksInterface(true, true, radio),
          "a unicast probe to a radio walks the LAN interfaces only, as before");
    check(MetisClient::discoveryWalksInterface(true, false, broadcast)
              && !MetisClient::discoveryWalksInterface(true, true, broadcast),
          "the broadcast sweep walks the LAN interfaces only, as before");
    check(!MetisClient::discoveryWalksInterface(false, true, sim)
              && !MetisClient::discoveryWalksInterface(false, false, radio),
          "an interface that is down or not running is never walked");

    std::printf("%s\n", g_failures == 0 ? "hl2_sim_loopback_bind_test: all checks passed"
                                        : "hl2_sim_loopback_bind_test: FAILURES");
    return g_failures == 0 ? 0 : 1;
}
