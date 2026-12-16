#pragma once
#include "core/TxCoordinator.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariantMap>

#include <cstdint>
#include <functional>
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
        quint16 txBufferMs = kDefaultTxBufferMs;
        int tokenRenewalMs = 60000;
        int tokenAckGraceMs = 3000;
        int tokenDeadMs = 80000;
        int initialMaintenanceMs = 30000;
        quint16 tokenRequestId = 0;
        std::uint8_t civAddress = 0xA4;
    };

    int rxChannels() const { return codecChannels(m_rxCodec); }
    explicit IcomSession(QObject* parent = nullptr);
    ~IcomSession() override;

    Q_INVOKABLE bool start(const AetherSDR::icom::IcomSession::Params& params);
    Q_INVOKABLE void stop();

    [[nodiscard]] bool isConnected() const noexcept { return m_connected; }
    [[nodiscard]] bool ownsCivStream() const noexcept;
    [[nodiscard]] std::uint8_t advertisedCivAddress() const noexcept { return m_advertisedCivAddress; }
    [[nodiscard]] QString deviceName() const { return m_deviceName; }
    [[nodiscard]] const RadioId& radioId() const noexcept { return m_radioId; }
    [[nodiscard]] QHostAddress peerAddress() const { return m_params.host; }
    [[nodiscard]] std::uint8_t civAddress() const noexcept { return m_params.civAddress; }

    void setCivAddress(std::uint8_t address) noexcept { m_params.civAddress = address; }

    void sendCiv(std::span<const std::uint8_t> frame,
                 const std::optional<TxCoordinator::Command>& command = {},
                 std::function<bool()> replayAllowed = {});
    [[nodiscard]] bool reopenCivPipe();
    void sendAudio(std::span<const float> mono, const TxCoordinator::Context& context);
    [[nodiscard]] std::size_t padTxAudioToFrame(const TxCoordinator::Context& context);
    [[nodiscard]] int txAudioDrainMs() const;
    void flushTxAudio();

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
    void onTxPump();
    void onCivFrameTimeout();

private:
    void fail(const QString& reason);
    void sendRenewal(const QString& reason);
    [[nodiscard]] bool isCurrentControlPacket(std::span<const std::uint8_t> packet) const;
    void requestStreamsIfReady();
    void openMediaStreams();

    Params m_params;

    IcomStream* m_control = nullptr;
    IcomStream* m_serial  = nullptr;
    AudioCodec m_rxCodec = AudioCodec::Lpcm1ch16;
    IcomStream* m_audio   = nullptr;

    QTimer* m_tokenTimer = nullptr;
    QTimer* m_txTimer = nullptr;
    QTimer* m_civTimeout = nullptr;
    QTimer* m_civOpenRetry = nullptr;
    bool    m_civDataSeen = false;
    int     m_civOpenAttempts = 0;

    AuthId m_authId{};
    friend struct IcomCivBackendTestAccess;
    std::uint8_t m_advertisedCivAddress = 0;
    RadioId m_radioId{};
    QString m_radioName;
    QString m_deviceName;
    std::uint16_t m_innerSeq = 0;
    std::uint16_t m_tokenRequestId = 0;
    bool m_authOk = false;
    qint64 m_lastAuthOkMs = 0;
    bool   m_renewUnacked = false;
    bool   m_initialMaintenancePending = false;
    int    m_renewRetries = 0;
    static constexpr int kTokenRenewMaxRetries = 4;
    QSet<quint16> m_pendingRenewals;
    quint16 m_lastRenewalSeq = 0;
    QString m_lastRenewalResult = QStringLiteral("not sent");
    quint32 m_lastRenewalResponse = 0;
    quint64 m_renewAcceptedCount = 0;
    quint64 m_tokenReissuedCount = 0;
    quint64 m_renewRejectedCount = 0;
    quint64 m_ignoredAuthReplies = 0;
    quint64 m_ignoredControlPackets = 0;
    bool m_haveRadioId = false;
    bool m_streamsRequested = false;
    bool m_streamGranted = false;
    bool m_connected = false;
    bool m_failing = false;

    std::uint16_t m_serialSendSeq = 0;
    std::uint16_t m_audioSendSeq = 1;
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
