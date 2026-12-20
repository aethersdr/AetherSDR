#pragma once

#include "core/backends/hl2/Hl2TelemetryCadence.h"
#include "core/backends/hl2/MetisProtocol.h"

#include <array>
#include <cstdint>
#include <optional>

#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>

class QTimer;
class QUdpSocket;

namespace AetherSDR::hl2 {

class Hl2TelemetryPoller : public QObject {
    Q_OBJECT

public:
    using LinkState = Hl2LinkState;

    explicit Hl2TelemetryPoller(QObject* parent = nullptr);
    ~Hl2TelemetryPoller() override;

    void setTarget(const QHostAddress& addr);
    void setAllowBroadcastFallback(bool allow);
    void setLinkState(LinkState s);
    void setSurfaceVisible(bool visible);

    [[nodiscard]] LinkState linkState() const noexcept { return m_state; }
    [[nodiscard]] int currentIntervalMs() const;

    [[nodiscard]] QHostAddress lastResponder() const noexcept { return m_lastResponder; }

signals:
    void readingReceived(const AetherSDR::hl2::DiscoveryReply& reply,
                         qint64 ageMs);

    void pollUnanswered(int consecutive);

private slots:
    void onPollTimer();
    void onReadyRead();

private:
    void applyCadence();
    [[nodiscard]] QHostAddress pollDestination() const;

    static constexpr std::uint16_t kAltPort = 1025;

    QUdpSocket* m_socket = nullptr;
    QTimer* m_timer = nullptr;
    QHostAddress m_target;
    QHostAddress m_lastResponder;
    std::optional<std::array<std::uint8_t, 6>> m_latchedMac;
    bool m_allowBroadcast = false;
    LinkState m_state = LinkState::NotConnected;
    bool m_surfaceVisible = false;
    int m_unanswered = 0;
    QElapsedTimer m_sinceRequest;
};

}
