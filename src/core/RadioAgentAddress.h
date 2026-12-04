#pragma once

#include <QAbstractSocket>
#include <QHostAddress>
#include <QPair>
#include <QString>

namespace AetherSDR {

// Where a receiver on the radio (RadioAgentClient.h) can be reached. It
// answers LAN callers, and a tailnet shim publishes it: a private, link-local
// or Tailscale (100.64.0.0/10) IPv4 address.
//
// The one statement of the rule. wspr::reachableAddress and
// ft8::reachableAddress return it, and RadioAgentClient refuses a request to
// any other address. Inline, so the receivers' socket-free JSON tests get it
// without linking the HTTP client.
inline bool radioAgentReachable(const QHostAddress& address)
{
    if (address.isNull() || address.protocol() != QAbstractSocket::IPv4Protocol) {
        return false;
    }
    static const QPair<QHostAddress, int> tailnet = QHostAddress::parseSubnet(QStringLiteral("100.64.0.0/10"));
    return address.isPrivateUse() || address.isLinkLocal() || address.isInSubnet(tailnet);
}

}  // namespace AetherSDR
