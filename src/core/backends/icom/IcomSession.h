#pragma once
#include "core/TxCoordinator.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariantMap>

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomAudio.h"
#include "core/backends/icom/IcomProtocol.h"
#include "core/backends/icom/IcomStream.h"

class QTimer;

namespace AetherSDR::icom {

class IcomSession : public QObject {
    Q_OBJECT

public:
    static constexpr quint16 kDefaultTxBufferMs = 300;
    static constexpr quint16 kMinAdaptiveTxBufferMs = 100;
    static constexpr quint16 kMaxAdaptiveTxBufferMs = 300;

    [[nodiscard]] static int computeAdaptiveTxBufferMs(int rttMs, int jitterMs) noexcept;

    struct Params {
        QHostAddress host;
        quint16 controlPort = kControlPort;
        quint16 serialPort  = kSerialPort;
        quint16 audioPort   = kAudioPort;
        QString username;
        QString password;
        quint32 sampleRateHz = 48000;
        AudioCodec codec = AudioCodec::Lpcm1ch16;
        int rxChannels = 0;
        std::uint8_t modelHint = 0;
        bool enableTx = true;
        std::optional<quint16> txBufferMs;
        bool adaptiveTxBuffer = false;
        int tokenRenewalMs = 60000;
        int tokenAckGraceMs = 3000;
        int tokenDeadMs = 80000;
        int initialMaintenanceMs = 30000;
        quint16 tokenRequestId = 0;
        std::uint8_t civAddress = 0xA4;
        QHostAddress localBindAddress;
        bool requireExplicitLocalBind = false;
    };

    int rxChannels() const { return codecChannels(m_rxCodec.load(std::memory_order_acquire)); }
    explicit IcomSession(QObject* parent = nullptr);
    ~IcomSession() override;

    Q_INVOKABLE bool start(const AetherSDR::icom::IcomSession::Params& params);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void confirmCivReady();

    [[nodiscard]] bool isConnected() const noexcept { return m_connected.load(std::memory_order_acquire); }
    [[nodiscard]] bool isLinkHealthy() const noexcept { return m_linkHealthy.load(std::memory_order_acquire); }
    [[nodiscard]] bool isCivConfirmed() const noexcept { return m_civDataSeen.load(std::memory_order_acquire); }
    [[nodiscard]] bool ownsCivStream() const noexcept;
    [[nodiscard]] std::uint8_t advertisedCivAddress() const noexcept
    {
        return m_advertisedCivAddress.load(std::memory_order_acquire);
    }
    [[nodiscard]] QString deviceName() const;
    [[nodiscard]] RadioId radioId() const;
    [[nodiscard]] QHostAddress peerAddress() const;
    [[nodiscard]] std::uint8_t civAddress() const noexcept
    {
        return m_civAddress.load(std::memory_order_acquire);
    }

    void setCivAddress(std::uint8_t address) noexcept
    {
        m_civAddress.store(address, std::memory_order_release);
    }

    void sendCiv(std::span<const std::uint8_t> frame,
                 const std::optional<TxCoordinator::Command>& command = {},
                 std::function<bool()> replayAllowed = {});
    Q_INVOKABLE [[nodiscard]] bool reopenCivPipe();
    void sendAudio(std::span<const float> mono, const TxCoordinator::Context& context);
    [[nodiscard]] std::size_t padTxAudioToFrame(const TxCoordinator::Context& context);
    [[nodiscard]] int txAudioDrainMs() const;
    [[nodiscard]] int negotiatedTxBufferMs() const noexcept
    {
        return m_negotiatedTxBufferMs.load(std::memory_order_acquire);
    }
    Q_INVOKABLE void setTxLowLatencyMode(bool enabled);
    [[nodiscard]] bool txLowLatencyMode() const noexcept
    {
        return m_txLowLatency.load(std::memory_order_acquire);
    }
    Q_INVOKABLE void flushTxAudio();

    struct Stats {
        IcomStream::Counters control;
        IcomStream::Counters serial;
        IcomStream::Counters audio;
    };
    [[nodiscard]] Stats stats() const;
    [[nodiscard]] QVariantMap leaseDiagnostics() const;
    [[nodiscard]] QVariantMap transportDiagnostics() const;

signals:
    void connected(const QString& deviceName);
    void disconnected(const QString& reason);
    void civFrameReady(const AetherSDR::icom::CivFrame& frame);
    void audioReady(const std::vector<float>& mono);
    void audioLost(int packets);

private slots:
    void onControlReady();
    void onControlPayload(const QByteArray& packet);
    void onSerialReady();
    void onSerialPayload(const QByteArray& packet);
    void onAudioReady();
    void onAudioPayload(const QByteArray& packet);
    void onTokenRenew();
    void onSleepWatchTick();
    void onTxPump();
    void onCivFrameTimeout();

private:
    void fail(const QString& reason);
    void sendRenewal(const QString& reason);
    void updateLinkHealth() noexcept;
    [[nodiscard]] qint64 monotonicNowMs() const;
    void onTokenRenewAt(qint64 nowMonoMs);
    void onSleepWatchTickAt(qint64 nowMonoMs, qint64 nowWallMs);
    [[nodiscard]] quint16 nextInnerSequence();
    [[nodiscard]] bool isCurrentControlPacket(std::span<const std::uint8_t> packet) const;
    void recordHandshakeRttSample(int sampleMs) noexcept;
    void applyTxLowLatencyConfigLocked() noexcept;
    void requestStreamsIfReady();
    void openMediaStreams();

    // Tests substitute a packet sink here so start() exercises the real worker
    // and timer ownership without binding or contacting a radio.
    std::function<bool(IcomStream&, const IcomStream::Config&)> m_openStream =
        [](IcomStream& stream, const IcomStream::Config& config) {
            return config.role == IcomStream::Role::Control
                ? stream.start(config) : stream.bindOnly(config);
        };
    Params m_params;
    std::atomic<std::uint8_t> m_civAddress{0xA4};

    mutable QMutex m_stateMutex;
    IcomStream* m_control = nullptr;
    IcomStream* m_serial  = nullptr;
    std::atomic<AudioCodec> m_rxCodec{AudioCodec::Lpcm1ch16};
    IcomStream* m_audio   = nullptr;

    QTimer* m_tokenTimer = nullptr;
    QTimer* m_sleepWatchTimer = nullptr;
    QTimer* m_txTimer = nullptr;
    QTimer* m_civTimeout = nullptr;
    QTimer* m_civOpenRetry = nullptr;
    std::atomic<bool> m_civDataSeen{false};
    int     m_civOpenAttempts = 0;

    AuthId m_authId{};
    friend struct IcomCivBackendTestAccess;
    std::atomic<std::uint8_t> m_advertisedCivAddress{0};
    RadioId m_radioId{};
    QString m_radioName;
    QString m_deviceName;
    std::uint16_t m_innerSeq = 0;
    std::uint16_t m_tokenRequestId = 0;
    std::atomic<bool> m_authOk{false};
    QElapsedTimer m_leaseClock;
    std::optional<qint64> m_lastAuthOkMonoMs;
    qint64 m_lastWatchWallMs = -1;
    qint64 m_lastWatchMonoMs = -1;
    qint64 m_wakeProbeDeadlineMs = -1;
    qint64 m_wakeProbeBaselineRxMs = -1;
    bool   m_renewUnacked = false;
    bool   m_initialMaintenancePending = false;
    int    m_renewRetries = 0;
    static constexpr int kTokenRenewMaxRetries = 4;
    static constexpr qint64 kSleepJumpThresholdMs = 5000;
    QSet<quint16> m_pendingRenewals;
    quint16 m_lastRenewalSeq = 0;
    QString m_lastRenewalResult = QStringLiteral("not sent");
    quint32 m_lastRenewalResponse = 0;
    quint64 m_renewAcceptedCount = 0;
    quint64 m_tokenReissuedCount = 0;
    quint64 m_renewRejectedCount = 0;
    quint64 m_ignoredAuthReplies = 0;
    quint64 m_ignoredControlPackets = 0;
    std::atomic<bool> m_haveRadioId{false};
    bool m_streamsRequested = false;
    std::atomic<bool> m_streamGranted{false};
    std::atomic<bool> m_audioReady{false};
    std::atomic<bool> m_connected{false};
    std::atomic<bool> m_linkHealthy{false};
    quint64 m_sessionGeneration = 0;
    bool m_failing = false;
    bool m_stopping = false;

    std::uint16_t m_serialSendSeq = 0;
    std::uint16_t m_audioSendSeq = 1;
    std::optional<qint64> m_loginSentMonoMs;
    std::optional<qint64> m_initialRenewSentMonoMs;
    int m_handshakeRttMs = -1;
    int m_handshakeJitterMs = 0;
    std::atomic<int> m_negotiatedTxBufferMs{static_cast<int>(kDefaultTxBufferMs)};
    std::atomic<bool> m_txLowLatency{false};
    mutable QMutex m_txMutex;
    QElapsedTimer m_txPumpClock;
    qint64 m_txFramesSent = 0;

    CivReassembler m_civ;
    TxPacketizer m_tx;
    TxCoordinator::Context m_txContext;
    RxAssembler m_rx;
    quint64 m_rxReceivedPackets = 0;
    quint64 m_rxReceivedFrames = 0;
    quint64 m_rxConcealedFrames = 0;
    quint64 m_rxConcealmentBlocks = 0;
};

}

Q_DECLARE_METATYPE(AetherSDR::icom::IcomSession::Params)
Q_DECLARE_METATYPE(AetherSDR::icom::CivFrame)
