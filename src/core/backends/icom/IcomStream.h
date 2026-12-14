#pragma once
#include "core/TxCoordinator.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QMap>
#include <QString>

#include <deque>
#include <QObject>

#include <cstdint>
#include <array>
#include <span>
#include <vector>
#include <optional>
#include <functional>

#include "core/backends/icom/IcomProtocol.h"

class QTimer;
class QUdpSocket;

namespace AetherSDR::icom {

class IcomStream : public QObject {
    Q_OBJECT

public:
    enum class Role { Control, Serial, Audio };

    struct Config {
        QHostAddress host;
        quint16 remotePort = 0;
        quint16 localPort = 0;
        Role role = Role::Control;
    };

    explicit IcomStream(QObject* parent = nullptr);
    ~IcomStream() override;

    Q_INVOKABLE bool start(const AetherSDR::icom::IcomStream::Config& config);

    Q_INVOKABLE bool bindOnly(const AetherSDR::icom::IcomStream::Config& config);
    Q_INVOKABLE void beginHandshake();

    Q_INVOKABLE void stop();

    [[nodiscard]] bool isReady() const noexcept { return m_ready; }
    [[nodiscard]] quint32 localSessionId() const noexcept { return m_localSid; }
    [[nodiscard]] quint32 remoteSessionId() const noexcept { return m_remoteSid; }
    [[nodiscard]] quint16 localPort() const noexcept { return m_boundPort; }

    void sendTracked(std::vector<std::uint8_t> packet, std::function<bool()> replayAllowed = {});
    void sendTrackedTxAudio(std::vector<std::uint8_t> packet, const TxCoordinator::Context& context);
    void sendTrackedTxCommand(std::vector<std::uint8_t> packet, const TxCoordinator::Command& command);

    void sendRaw(std::span<const std::uint8_t> packet);
    void sendRawTwice(std::span<const std::uint8_t> packet);
    void flush();

    struct Counters {
        quint64 rxBytes = 0;
        quint64 txBytes = 0;
        quint64 rxPackets = 0;
        quint64 txPackets = 0;
        quint64 rxLost = 0;
        quint64 retransmitsAsked = 0;
        quint64 retransmitsServed = 0;
        int rttMs = -1;
        qint64 lastRxAgeMs = -1;
        qint64 lastTxAgeMs = -1;
        qint64 lastPayloadAgeMs = -1;
        qint64 lastPingReplyAgeMs = -1;
        quint64 socketErrors = 0;
        QString lastSocketError;
    };
    [[nodiscard]] Counters counters() const;

signals:
    void ready();
    void failed(const QString& reason);
    void payloadReady(const QByteArray& packet);
    void packetsLost(int count);

private slots:
    void onReadyRead();
    void onIdleTick();
    void onPingTick();
    void onReorderTick();

private:
    friend struct IcomStreamTestAccess;
    std::function<void(std::span<const std::uint8_t>)> m_testWriter;
    void handleDatagram(const QByteArray& datagram);
    void handleRetransmitRequest(std::span<const std::uint8_t> pkt);
    void deliver(const QByteArray& packet);
    void queueForReorder(quint16 seq, const QByteArray& packet);
    void queueForReorderAt(quint16 seq, const QByteArray& packet, qint64 nowMs);
    void drainReorder(qint64 nowMs);
    void requestMissing(quint16 first, int count);
    void onReorderTickAt(qint64 nowMs, bool force = false);
    void retain(quint16 seq, const std::vector<std::uint8_t>& packet,
                const std::optional<TxCoordinator::Context>& context = {},
                const std::optional<TxCoordinator::Command>& command = {},
                std::function<bool()> replayAllowed = {});

public:
    [[nodiscard]] QList<quint16> retainedSequences() const
    {
        return QList<quint16>(m_replayOrder.begin(), m_replayOrder.end());
    }
    void retainForTest(quint16 seq, const std::vector<std::uint8_t>& packet)
    {
        retain(seq, packet);
    }

private:
    void sendTrackedImpl(std::vector<std::uint8_t> packet, bool isPayload,
                         std::optional<TxCoordinator::Context> context = {},
                         std::optional<TxCoordinator::Command> command = {},
                         std::function<bool()> replayAllowed = {});

    QUdpSocket* m_socket = nullptr;
    QTimer* m_idleTimer = nullptr;
    QTimer* m_pingTimer = nullptr;
    QTimer* m_reorderTimer = nullptr;

    Config m_config;
    quint32 m_localSid = 0;
    quint32 m_remoteSid = 0;
    quint16 m_boundPort = 0;
    bool m_ready = false;

    QTimer* m_handshakeTimer = nullptr;
    int m_handshakeAttempts = 0;
    static constexpr int kHandshakeRetryMs = 1000;
    static constexpr int kHandshakeAttempts = 6;
    bool m_gotRemoteSid = false;

    quint16 m_txSeq = 0;
    quint16 m_pingSeq = 0;

    struct ReplayPacket {
        std::vector<std::uint8_t> bytes;
        std::optional<TxCoordinator::Context> context;
        std::optional<TxCoordinator::Command> command;
        std::function<bool()> replayAllowed{};
        bool superseded{false};
    };
    QMap<quint16, ReplayPacket> m_replay;
    std::array<quint64, 4> m_replayCommandGeneration{};
    std::array<quint64, 4> m_replayCleanupGeneration{};
    std::deque<quint16> m_replayOrder;
    static constexpr int kReplayDepth = 256;

    QMap<quint16, QByteArray> m_reorder;
    QMap<quint16, qint64> m_reorderArrivals;
    quint16 m_lastDelivered = 0;
    bool m_haveDelivered = false;
    qint64 m_headSinceMs = -1;
    quint16 m_waitingFor = 0;
    bool m_gapPending = false;

    QElapsedTimer m_pingSentAt;
    QElapsedTimer m_idleSince;
    QElapsedTimer m_activityClock;
    qint64 m_lastRxAtMs = -1;
    qint64 m_lastTxAtMs = -1;
    qint64 m_lastPayloadAtMs = -1;
    qint64 m_lastPingReplyAtMs = -1;
    Counters m_counters;
};

}

Q_DECLARE_METATYPE(AetherSDR::icom::IcomStream::Config)
Q_DECLARE_METATYPE(AetherSDR::icom::IcomStream::Counters)
