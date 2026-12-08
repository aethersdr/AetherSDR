#pragma once

#include "core/backends/anan/P2Protocol.h"
#include "core/backends/anan/AnanReceiverRoutes.h"
#include "core/backends/anan/AnanSpeakerPacing.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>
#include <QSet>
#include <QString>

#include <array>
#include <complex>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

class QTimer;
class QUdpSocket;

namespace AetherSDR::anan {

class P2Client : public QObject {
    Q_OBJECT

public:
    explicit P2Client(QObject* parent = nullptr);
    ~P2Client() override;

    struct Params {
        QString host;
        int rx1RateKsps = 48;
        bool ditherEnabled = true;
        bool randomEnabled = true;
        int rx1AdcIndex = kRx1Route.adc;
        bool bypassAdc0Filters = true;
        bool bypassAdc1Filters = true;
        int adc0AttenuationDb = 0;
        int adc1AttenuationDb = 0;

        bool speakerAudioEnabled = false;

        bool bandFiltersEnabled = false;
        bool speakerAmpMuted = false;

        std::vector<DdcConfig> activeDdcs;
    };

    Q_INVOKABLE bool start(const Params& params, int connectTimeoutMs = kConnectTimeoutMs);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void abandon() { teardown(false); }

    Q_INVOKABLE void setDdcFrequencyHz(int ddcIndex, double hz);

    Q_INVOKABLE void setStepAttenuationDb(int adcIndex, int db);

    Q_INVOKABLE void setBandFiltersEnabled(bool on);

    Q_INVOKABLE void setSpeakerAmpMuted(bool on);

    Q_INVOKABLE void setSpeakerAudioEnabled(bool on);

    Q_INVOKABLE void enqueueSpeakerAudio(const QByteArray& interleavedInt16);

    [[nodiscard]] int speakerUnderflowReports() const noexcept
    {
        return m_speakerUnderflowReports;
    }
    [[nodiscard]] std::uint16_t lastSpeakerFifoLevel() const noexcept
    {
        return m_lastSpeakerFifoLevel;
    }

    Q_INVOKABLE bool setDdcRateLive(int ddcIndex, int rateKsps);

    bool setActiveDdcsLive(const std::vector<DdcConfig>& ddcs);

    [[nodiscard]] bool isRunning() const noexcept { return m_running; }
    [[nodiscard]] quint64 droppedPackets() const noexcept { return m_drops; }

    struct LinkCounters {
        quint64 rxBytes = 0;
        quint64 rxPackets = 0;
        quint64 txBytes = 0;
        quint64 drops = 0;
        QString localEndpoint;
    };

signals:
    void linkUp();
    void linkDown();
    void connectionError(const QString& reason);
    void ddcIqReady(int ddcIndex, const std::vector<std::complex<float>>& block);
    void dropsUpdated(quint64 totalDrops);
    void linkCountersUpdated(const P2Client::LinkCounters& counters);
    void ddcSequenceGap(int ddcIndex);
    void discoveryInfoReceived(quint8 boardId, quint8 firmwareVer, quint8 numDdc);
    void supplyRailSampled(int counts);

private slots:
    void onReadyRead();
    void onKeepaliveTick();
    void checkStreamSilence(qint64 silentMs);
    void teardown(bool sendStopPacket);
    void onConnectTimeout();
    void onSpeakerDrainTick();

private:
    friend struct P2ClientTestAccess;
    void handleDatagramFrom(const QHostAddress& sender,
                            std::span<const std::uint8_t> bytes, quint16 senderPort);
    void handleDatagram(std::span<const std::uint8_t> bytes, quint16 senderPort);
    void noteSpeakerFifoStatus(const HighPriorityStatus& status);

    static constexpr int kKeepaliveMs = 100;
    static constexpr int kStreamSilenceMs = 3000;
    static constexpr int kConnectTimeoutMs = 2000;

    QUdpSocket* m_socket = nullptr;
    QTimer* m_keepaliveTimer = nullptr;
    QTimer* m_speakerDrainTimer = nullptr;
    static constexpr int kSpeakerDrainMs = 5;
    static constexpr int kMaxQueuedSpeakerPackets = 64;
    std::vector<std::int16_t> m_speakerPending;
    SpeakerAudioPacer m_speakerPacer;
    std::uint32_t m_speakerSequence = 0;
    QElapsedTimer m_speakerClock;
    bool m_speakerAudioEnabled = false;
    bool m_speakerOverflowLogged = false;
    int m_speakerUnderflowReports = 0;
    std::uint16_t m_lastSpeakerFifoLevel = 0;
    QTimer* m_connectTimeoutTimer = nullptr;
    int m_activeConnectTimeoutMs = kConnectTimeoutMs;
    bool m_discoveryInfoSent = false;

    QHostAddress m_host;
    std::array<std::uint32_t, kMaxDdcs> m_ddcFreqWords{};
    bool m_bypassAdc0Filters = true;
    bool m_bypassAdc1Filters = true;
    int m_adc0AttenuationDb = 0;
    int m_adc1AttenuationDb = 0;
    bool m_bandFiltersEnabled = false;
    bool m_speakerAmpMuted = false;
    std::array<double, kMaxDdcs> m_ddcFreqHz{};

    std::vector<DdcConfig> m_activeDdcs;
    bool m_ditherEnabled = true;
    bool m_randomEnabled = true;

    bool m_running = false;
    QElapsedTimer m_lastRxClock;
    bool m_linkUp = false;

    std::array<std::optional<std::uint32_t>, kMaxDdcs> m_expectedSeq{};
    quint64 m_drops = 0;
    quint64 m_rxBytes = 0;
    quint64 m_rxPackets = 0;
    quint64 m_txBytes = 0;
    static constexpr int kLinkCountersMs = 1000;
    QTimer* m_linkCountersTimer = nullptr;
    void publishLinkCounters();
    [[nodiscard]] QString localEndpoint() const;

    static_assert(kMaxDdcs <= 8, "m_enabledDdcs holds one bit per DDC");
    std::uint8_t m_enabledDdcs = static_cast<std::uint8_t>(1u << kRx1Route.ddc);
    int m_linkDdc = kRx1Route.ddc;
    [[nodiscard]] bool isEnabledDdc(int ddcIndex) const noexcept
    {
        return ddcIndex >= 0 && ddcIndex < kMaxDdcs
            && (m_enabledDdcs & (1u << ddcIndex)) != 0;
    }

    [[nodiscard]] HighPriorityOptions highPriorityOptions() const;

    [[nodiscard]] std::array<std::uint8_t, 1444> ddcSpecificPacket() const;
    [[nodiscard]] std::array<std::uint8_t, 1444> runningHighPriorityPacket() const;

    void sendRunningHighPriority();
    QSet<quint16> m_warnedUnexpectedPorts;
    bool m_warnedForeignSender = false;

    std::vector<std::complex<float>> m_decodeScratch;
};

}

Q_DECLARE_METATYPE(AetherSDR::anan::P2Client::LinkCounters)
