#pragma once
#include "core/TxCoordinator.h"

#include <QAbstractSocket>
#include <QByteArray>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QMap>
#include <QMutex>
#include <QObject>
#include <QString>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <vector>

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
        QHostAddress localBindAddress;
        bool requireExplicitLocalBind = false;
    };

    explicit IcomStream(QObject* parent = nullptr);
    ~IcomStream() override;

    Q_INVOKABLE bool start(const AetherSDR::icom::IcomStream::Config& config);

    Q_INVOKABLE bool bindOnly(const AetherSDR::icom::IcomStream::Config& config);
    Q_INVOKABLE void beginHandshake();

    Q_INVOKABLE void stop();

    [[nodiscard]] bool isReady() const noexcept { return m_ready.load(std::memory_order_acquire); }
    [[nodiscard]] bool isLinkHealthy() const noexcept { return m_linkHealthy.load(std::memory_order_acquire); }
    [[nodiscard]] bool hasLocalAddressFailure() const noexcept { return m_hasLocalAddressFailure.load(std::memory_order_acquire); }
    [[nodiscard]] bool hasLiveSocket() const noexcept { return m_socket != nullptr && !m_testWriter; }
    [[nodiscard]] quint32 localSessionId() const noexcept { return m_localSid; }
    [[nodiscard]] quint32 remoteSessionId() const noexcept { return m_remoteSid; }
    [[nodiscard]] quint16 localPort() const noexcept { return m_boundPort; }
    [[nodiscard]] quint16 remotePort() const noexcept { return m_config.remotePort; }
    [[nodiscard]] QHostAddress remoteHost() const noexcept { return m_config.host; }
    [[nodiscard]] QHostAddress localBindAddress() const noexcept { return m_config.localBindAddress; }

    void sendPingNow();
    void setFallbackRtt(int rttMs, int jitterMs = 0) noexcept;
    bool prepareDisconnect();
    [[nodiscard]] qint64 lastAcceptedRxAtMs() const noexcept;
    [[nodiscard]] qint64 clockElapsedMs() const noexcept;
    [[nodiscard]] bool takeControlReply(AuthKind expectedKind, quint16 expectedInnerSeq,
                                        const QDeadlineTimer& deadline);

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
        quint64 retransmitDatagrams = 0;
        quint64 retransmitsServed = 0;
        int rttMs = -1;
        int jitterMs = -1;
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
    void localAddressLost(const QString& reason);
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
    std::function<std::optional<QByteArray>(int timeoutMs)> m_testReader;
    void handleSocketError(QAbstractSocket::SocketError error);
    void inspectControlReply(const QByteArray& buf, std::uint8_t expectedOp,
                                      quint16 expectedInnerSeq, bool& matched, bool& succeeded);
    void handleDatagram(const QByteArray& datagram);
    void handleDatagramAt(const QByteArray& datagram, qint64 nowMs);
    void handlePingAt(const Ping& ping, qint64 nowMs);
    void sendPingAt(qint64 nowMs);
    void checkLivenessAt(qint64 nowMs);
    void effectiveRttJitter(int& rttMs, int& jitterMs) const noexcept;
    [[nodiscard]] int livenessTimeoutMs() const noexcept;
    [[nodiscard]] int reorderDeadlineMs() const noexcept;
    [[nodiscard]] int retxRetryIntervalMs() const noexcept;
    [[nodiscard]] int maxRetxRetries() const noexcept;
    void recordSendFailureAt(qint64 nowMs, bool addressLost, const QString& detail);
    void handleRetransmitRequest(std::span<const std::uint8_t> pkt);
    void deliver(const QByteArray& packet);
    void queueForReorder(quint16 seq, const QByteArray& packet);
    void queueForReorderAt(quint16 seq, const QByteArray& packet, qint64 nowMs);
    void drainReorder(qint64 nowMs);
    void requestDueRetransmits(qint64 nowMs);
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
    std::atomic<bool> m_ready{false};
    std::atomic<bool> m_linkHealthy{false};
    std::atomic<bool> m_hasLocalAddressFailure{false};
    bool m_failedEmitted = false;
    bool m_inWrite = false;
    QAbstractSocket::SocketError m_lastWriteSocketError = QAbstractSocket::UnknownSocketError;
    int m_sendFailureStreak = 0;
    qint64 m_sendFailureFirstMs = -1;
    static constexpr int kLocalAddressFailureMinCount = 3;
    static constexpr qint64 kLocalAddressFailureMinSpanMs = 500;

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

    struct RetxState {
        qint64 lastSentAtMs = -1;
        int retries = 0;
    };
    QMap<quint16, QByteArray> m_reorder;
    QMap<quint16, qint64> m_reorderArrivals;
    QMap<quint16, RetxState> m_retxState;
    quint16 m_lastDelivered = 0;
    bool m_haveDelivered = false;
    std::optional<quint16> m_restartCandidate;
    std::deque<SeqRange> m_expiredGaps;
    qint64 m_headSinceMs = -1;
    quint16 m_waitingFor = 0;
    bool m_gapPending = false;

    struct PingSlot {
        quint16 seq = 0;
        std::array<std::uint8_t, 4> stamp{};
        qint64 sentAtMs = -1;
        bool valid = false;
    };
    static constexpr std::size_t kPingTrackerSlots = 16;
    std::array<PingSlot, kPingTrackerSlots> m_pingSlots{};
    std::size_t m_pingSlotCursor = 0;
    double m_rttEwmaMs = -1.0;
    double m_jitterEwmaMs = -1.0;
    int m_prevRttSampleMs = -1;
    int m_fallbackRttMs = -1;
    int m_fallbackJitterMs = 0;

    QElapsedTimer m_idleSince;
    QElapsedTimer m_activityClock;
    mutable QMutex m_countersMutex;
    qint64 m_lastRxAtMs = -1;
    qint64 m_lastAcceptedRxAtMs = -1;
    qint64 m_lastLivenessTickMs = 0;
    qint64 m_resumeDeadlineMs = -1;
    qint64 m_lastTxAtMs = -1;
    qint64 m_lastPayloadAtMs = -1;
    qint64 m_lastPingReplyAtMs = -1;
    Counters m_counters;
};

}

Q_DECLARE_METATYPE(AetherSDR::icom::IcomStream::Config)
Q_DECLARE_METATYPE(AetherSDR::icom::IcomStream::Counters)
