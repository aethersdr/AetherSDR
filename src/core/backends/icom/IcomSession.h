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

// The RS-BA1 session: login, authentication, token renewal, and the three
// streams it brings up — the layer that owns the protocol's ORDERING.
// IcomStream/IcomProtocol below it are mechanism. Knows nothing of the seam: it
// emits parsed CI-V frames and decoded audio for IcomCivBackend, so it can be
// tested against a fake radio on localhost.
class IcomSession : public QObject {
    Q_OBJECT

public:
    // Live IC-705 validation in #4799 matched kappanhang at 300 ms. Keep the
    // session default and every drain calculation on this one source.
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
        AudioCodec codec = AudioCodec::Lpcm1ch16; // TX stays mono for the single PA.
        // 0 auto-selects stereo RX from a high-end factory-address hint; 1/2
        // explicitly choose transport shape for a customized CI-V bus address.
        int rxChannels = 0;
        // Explicit chooser hint for the media request, which precedes CI-V identification.
        std::uint8_t modelHint = 0;
        // Whether to negotiate a transmit channel at all. False leaves the
        // radio with no TX codec, which is a stronger guarantee than simply
        // not sending audio — a receive-only session cannot key by accident.
        bool enableTx = true;
        quint16 txBufferMs = kDefaultTxBufferMs;
        bool adaptiveTxBuffer = true;
        // Production lease timing. Tests override these values to exercise the
        // renewal watchdog without waiting more than a minute.
        int tokenRenewalMs = 60000;
        int tokenAckGraceMs = 3000;
        int tokenDeadMs = 80000;
        // The one-time early renewal that covers a reconnect grant's shorter
        // first window. Overridable so a test can prove the early renewal
        // actually fires ahead of the steady cadence, rather than only that
        // the flag was set.
        int initialMaintenanceMs = 30000;
        // Zero selects a fresh random nonzero ID. Tests may override it to
        // prove reconnect correlation deterministically.
        quint16 tokenRequestId = 0;
        // The radio's CI-V address. Seeded from settings and CORRECTED from the
        // 0x19 0x00 reply once the session is up — never assumed, because the
        // address is user-changeable and other Icoms speak this same transport.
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
    [[nodiscard]] const RadioId& radioId() const noexcept { return m_radioId; }
    [[nodiscard]] std::uint8_t civAddress() const noexcept
    {
        return m_civAddress.load(std::memory_order_acquire);
    }

    // RETARGET the session at a different CI-V address mid-session. The opening
    // address is a seed from settings; the source address of the radio's 19 00
    // reply corrects it. The echo filter in onSerialPayload() reads this value, so
    // retarget BEFORE the connect-edge read burst so its echoes are recognised.
    void setCivAddress(std::uint8_t address) noexcept
    {
        m_params.civAddress = address;
        m_civAddress.store(address, std::memory_order_release);
    }

    // Send one CI-V frame. Frames are built by CivCodec's cmd* helpers.
    void sendCiv(std::span<const std::uint8_t> frame,
                 const std::optional<TxCoordinator::Command>& command = {},
                 std::function<bool()> replayAllowed = {});
    // Re-open only the RS-BA1 CI-V data pipe while retaining the authenticated
    // control and audio streams. The backend owns the bounded retry policy.
    Q_INVOKABLE [[nodiscard]] bool reopenCivPipe();
    // Queue transmit audio (mono float). Nothing leaves until a full 20 ms
    // frame is available — the radio's jitter buffer reads a short packet as a
    // discontinuity.
    void sendAudio(std::span<const float> mono, const TxCoordinator::Context& context);
    // Complete the last 20 ms transport frame with silence. Returns bytes
    // appended; the normal TX pump still sends the completed frame on cadence.
    [[nodiscard]] std::size_t padTxAudioToFrame(const TxCoordinator::Context& context);
    // Milliseconds of already-queued transmit audio still to be played: the
    // host queue at wire cadence, plus the TX buffer the radio was asked to
    // hold before its modulator. Measured from what is pending NOW, so a
    // finite-stream caller holds PTT for what is actually queued.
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
    // Discard queued transmit audio. Call on unkey.
    Q_INVOKABLE void flushTxAudio();

    struct Stats {
        IcomStream::Counters control;
        IcomStream::Counters serial;
        IcomStream::Counters audio;
    };
    [[nodiscard]] Stats stats() const;
    // Credential-free RS-BA1 lease state for health and automation diagnostics.
    [[nodiscard]] QVariantMap leaseDiagnostics() const;
    // Per-stream packet activity and socket health. Contains no endpoint,
    // session id, credential, or payload data, so it is safe in support logs.
    [[nodiscard]] QVariantMap transportDiagnostics() const;

signals:
    void connected(const QString& deviceName);
    void disconnected(const QString& reason);
    // One decoded CI-V frame from the radio. Echoes of our own commands are
    // already filtered out — see onSerialPayload().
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
    void sendDeadMediaDisconnect(const QHostAddress& host, quint16 remotePort,
                                 quint32 localSid, quint32 remoteSid);
    void cleanupDeadControlAssociation(const QHostAddress& host, quint16 controlPort,
                                       bool releaseLease);
    [[nodiscard]] bool isCurrentControlPacket(std::span<const std::uint8_t> packet) const;
    void recordHandshakeRttSample(int sampleMs) noexcept;
    void applyTxLowLatencyConfigLocked() noexcept;
    void requestStreamsIfReady();
    void openMediaStreams();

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
    // Re-sends the CI-V data-stream open until the radio actually starts
    // streaming. One open is not reliably enough — see onSerialReady().
    QTimer* m_civOpenRetry = nullptr;
    std::atomic<bool> m_civDataSeen{false};
    int     m_civOpenAttempts = 0;

    // Auth state. A grant may replace the auth ID, but only after its header
    // IDs prove it belongs to this control session.
    AuthId m_authId{};
    friend struct IcomCivBackendTestAccess;
    std::atomic<std::uint8_t> m_advertisedCivAddress{0};
    RadioId m_radioId{};
    QString m_radioName;
    QString m_deviceName;
    std::uint16_t m_innerSeq = 0;
    std::uint16_t m_tokenRequestId = 0;
    std::atomic<bool> m_authOk{false};
    // Token-renewal watchdog. References renew at 60 s; a live IC-7300MK2
    // expired a reconnect grant around 45 s and an established lease about
    // 90 s after its last accepted token, both in silence.
    mutable QElapsedTimer m_leaseClock;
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
    static constexpr qint64 kWakeProbeTimeoutMs = 4000;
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
    // Re-entrancy guard: a teardown makes several streams fail at once, and
    // each one calling stop() again would delete objects mid-signal.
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
    // Wire clock for the transmit pump: frames owed since the current stream
    // started flowing, so a late or coalesced tick can pay back what it missed
    // (bounded) instead of leaving a permanent backlog. Invalid while idle.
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

}  // namespace AetherSDR::icom

Q_DECLARE_METATYPE(AetherSDR::icom::IcomSession::Params)
Q_DECLARE_METATYPE(AetherSDR::icom::CivFrame)
