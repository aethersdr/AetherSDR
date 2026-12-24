#pragma once
#include "core/TxCoordinator.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QTimer>
#include <QList>
#include <QObject>

#include <array>
#include <atomic>
#include <chrono>
#include <complex>
#include <optional>
#include <span>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

#include "core/backends/hl2/Hl2ControlRequest.h"
#include "core/backends/hl2/Hl2BandMemoryPolicy.h"
#include "core/backends/hl2/Hl2CodecMic.h"
#include "core/backends/hl2/Hl2Settings.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/MetisProtocol.h"

class QUdpSocket;

namespace AetherSDR::hl2 {

class MetisClient : public QObject {
    Q_OBJECT

public:
    explicit MetisClient(QObject* parent = nullptr);
    ~MetisClient() override;

    struct Params {
        QHostAddress host;
        QHostAddress localAddress;
        quint16 port = kMetisPort;
        SampleRate sampleRate = SampleRate::R48k;
        std::uint32_t rxFrequencyHz = 10'000'000;
        int lnaGainDb = kLnaDefaultGainDb;
        int numRx = 1;
        int boardMaxRx = 0;
        bool pureSignal = false;
        std::uint8_t ocFilterByte = kOcNone;
        bool bandscope = false;

        bool ditherBit = false;
        bool randomBit = false;

        bool hasCodec = false;

        // An AK4951 mic input is declared: the 0x12 bank stays in rotation so
        // a dropped codec write of the mic boost is retried. The boost is set
        // only together with codecMicInput.
        bool codecMicInput = false;
        bool codecMicBoost = false;

        bool gatewareSidetone = false;
        int sidetoneVolume = 0;
        int sidetonePitchHz = 600;
        int cwHangTimeMs = 0;

        bool gatewareKeyer = false;
        CwKeyerSettings keyer;

        bool cl1RefClock = false;

        QString radioSerial;

        TxRoute txRoute = TxRoute::Ant;
    };

    struct Discovered {
        DiscoveryReply reply;
        QHostAddress address;
        QHostAddress localAddress;
    };

    struct LinkCounters {
        quint64 rxBytes = 0;
        quint64 txBytes = 0;
        quint64 rxPackets = 0;
        quint64 txPackets = 0;
        quint64 drops = 0;
        quint64 ep4Packets = 0;
        quint64 ep4Drops = 0;
        quint64 ep4Rewinds = 0;
        bool bandscopeEnabled = false;
        quint64 bandscopeBlocks = 0;
        quint64 bandscopeTimeouts = 0;
        quint64 silenceRecoveryAttempts = 0;
        quint64 silenceRecoveriesCompleted = 0;
        int meanGapMs = -1;
        int maxGapMs = -1;
        QString localEndpoint;
    };
    [[nodiscard]] LinkCounters linkCounters() const { return m_link; }

    QList<Discovered> discover(int timeoutMs = 2000,
                               const QHostAddress& broadcast = QHostAddress::Broadcast,
                               quint16 port = kMetisPort);

    [[nodiscard]] static bool discoveryWalksInterface(bool upAndRunning, bool isLoopbackInterface,
                                                      const QHostAddress& target);
    [[nodiscard]] static QHostAddress sessionBindAddress(const QHostAddress& host,
                                                         const QHostAddress& requested);
    [[nodiscard]] static QHostAddress sessionBindAddress(const QHostAddress& host,
                                                         const QHostAddress& requested,
                                                         const QList<QHostAddress>& hostAddresses);

    Q_INVOKABLE bool start(const Params& params);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void abandon();
    void answerSilenceProbeForTest(std::optional<bool> streaming) { onSilenceProbeAnswer(streaming); }
    [[nodiscard]] bool silenceProbeAskingForTest() const noexcept { return m_silenceProbeAsking; }
    [[nodiscard]] bool isRunning() const noexcept { return m_running.load(); }
    [[nodiscard]] quint64 droppedPackets() const noexcept { return m_drops; }
    [[nodiscard]] const Hl2Telemetry& telemetry() const noexcept { return m_telemetry; }

    Q_INVOKABLE void setRxFrequencyHz(std::uint32_t hz);
    Q_INVOKABLE void setRxFrequencyHz(int rxIndex, std::uint32_t hz);
    Q_INVOKABLE void setSampleRate(SampleRate rate);

    Q_INVOKABLE void setReceiverCount(int count);
    Q_INVOKABLE void setLnaGainDb(int db);
    void setPureSignal(bool enabled, quint64 generation);
    Q_INVOKABLE void setPureSignalTxGainDb(int db);
    [[nodiscard]] bool pureSignal() const noexcept { return m_params.pureSignal; }
    [[nodiscard]] int pureSignalTxGainDb() const noexcept { return m_psTxGainDb; }
    // ADC overload reports so far; on the I/O thread it already counts the
    // datagram whose blocks iqBlocksReady is delivering.
    [[nodiscard]] std::uint64_t adcOverloadReports() const noexcept { return m_adcOverloadReports; }
    [[nodiscard]] Cc currentGainBank() const noexcept;
    [[nodiscard]] Cc currentTxLnaGainBank() const noexcept { return m_ccTxLnaGain; }
    Q_INVOKABLE void setBandFilter(int ocFilterByte);

    Q_INVOKABLE void setDitherRandomBits(bool dither, bool random);

    Q_INVOKABLE void setLocalCodec(bool present);

    Q_INVOKABLE void setCodecMicCapture(bool on);
    Q_INVOKABLE void setCodecMicBoost(bool codecMicInput, bool on);
    [[nodiscard]] bool codecMicCapture() const noexcept { return m_codecMicCapture; }

    Q_INVOKABLE void setGatewareSidetone(bool present, int volume, int pitchHz, int cwHangTimeMs);

    void setGatewareKeyer(bool present, const CwKeyerSettings& keyer);

    Q_INVOKABLE void submitSpeakerAudio(const QByteArray& interleavedInt16);

    Q_INVOKABLE void clearSpeakerAudio();

    Q_INVOKABLE void setCl1RefClock(bool externalRef);

    Q_INVOKABLE void setAtuTuneRequest(bool request);
    Q_INVOKABLE void setIoBoardTxFrequencyHz(quint64 hz);
    [[nodiscard]] std::uint8_t bandFilter() const noexcept { return m_params.ocFilterByte; }
    Q_INVOKABLE void requestPipelineReset();

    Q_INVOKABLE bool requestRegister(int addr, quint32 data, bool subsystemRead = false);
    Q_INVOKABLE void requestIoBoardStatus();

    [[nodiscard]] const Hl2ControlRequest& controlRequest() const noexcept
    {
        return m_ccRequest;
    }
    Q_INVOKABLE void setBandscopeEnabled(bool on);
    Q_INVOKABLE void requestBandscopeFrame();

    [[nodiscard]] static constexpr int bandscopeSamplePeriodMs() noexcept
    {
        return kBandscopeSampleMs;
    }
    [[nodiscard]] bool bandscopeEnabled() const noexcept { return m_params.bandscope; }
    [[nodiscard]] quint64 ep4Packets() const noexcept { return m_link.ep4Packets; }
    [[nodiscard]] quint64 ep4Drops() const noexcept { return m_ep4Drops; }
    [[nodiscard]] quint64 ep4Rewinds() const noexcept { return m_ep4Rewinds; }
    [[nodiscard]] quint64 bandscopeBlocks() const noexcept { return m_bsBlocks; }
    [[nodiscard]] quint64 bandscopeTimeouts() const noexcept { return m_bsTimeouts; }

    [[nodiscard]] int bandscopeGuardIntervalMs() const noexcept;

    static constexpr int kMaxTunableRx = 7;

    static int effectiveNumRx(const Params& p);
    int effectiveNumRx() const { return effectiveNumRx(m_params); }

    void enableTransmit(bool allowed) noexcept
    {
        m_txAllowed = allowed;
        if (!allowed) {
            m_mox = false;
            flushCwSchedule();
            resetCwShift();
        }
    }
    [[nodiscard]] bool transmitEnabled() const noexcept { return m_txAllowed; }

    bool setMox(bool keyed, const TxCoordinator::Operation& operation);
    bool setCwMox(bool keyed, const TxCoordinator::Operation& operation);
    bool setCwKeyDownRaisingMox(const TxCoordinator::Operation& operation,
                                std::chrono::steady_clock::time_point scheduledAt,
                                std::chrono::steady_clock::time_point releaseAt,
                                const TxCoordinator::Completion& completion);
    [[nodiscard]] bool isKeyed() const noexcept { return m_mox; }
    Q_INVOKABLE void setTxFrequencyHz(std::uint32_t hz);
    Q_INVOKABLE void setTxDriveLevel(int level);
    Q_INVOKABLE void setTxRoute(int route, int level);
    [[nodiscard]] TxRoute txRoute() const noexcept { return m_txRoute; }

    bool setCwKeyDown(bool down, const TxCoordinator::Operation& operation,
                      std::chrono::steady_clock::time_point scheduledAt = {},
                      std::chrono::steady_clock::time_point releaseAt = {},
                      const TxCoordinator::Completion& completion = {});
    Q_INVOKABLE void clearCwKeying();
    [[nodiscard]] bool cwModeActive() const noexcept { return m_cwMode; }
    [[nodiscard]] bool cwKeyDown() const noexcept { return m_cwKeyDown || m_cwHoldCount > 0; }
    Q_INVOKABLE void setCwEdgeLeadMs(int ms);
    [[nodiscard]] int cwEdgeLeadMs() const noexcept
    {
        return m_cwEdgeLeadMsInForce.load(std::memory_order_acquire);
    }
    [[nodiscard]] int cwEdgeLeadRequestedMs() const noexcept { return m_cwEdgeLeadRequestedMs; }
    static constexpr int kCwMaxEdgeShiftMs = 250;
    static constexpr int kCwMaxScheduledElementMs = 3 * 1200 / 5;
    [[nodiscard]] std::uint64_t cwShiftedElements() const noexcept { return m_cwShiftedElements; }
    [[nodiscard]] std::uint64_t cwRefusedDowns() const noexcept { return m_cwRefusedDowns; }
    [[nodiscard]] std::uint64_t cwLateKeyUps() const noexcept { return m_cwLateKeyUps; }
    [[nodiscard]] std::int64_t cwShiftSamples() const noexcept { return m_cwShiftSamples; }
    [[nodiscard]] std::chrono::steady_clock::time_point cwScheduledUpOnAir() const noexcept
    {
        return std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(
            m_cwUpOnAirTicks.load(std::memory_order_acquire)));
    }
    [[nodiscard]] std::uint64_t cwScheduleOverflows() const noexcept { return m_cwScheduleOverflows; }
    [[nodiscard]] std::uint64_t cwForcedKeyUps() const noexcept { return m_cwForcedKeyUps; }

    std::array<std::uint8_t, kUsbPacketSize> buildNextControlPacket();
    std::array<std::uint8_t, kUsbPacketSize> buildNextControlPacket(qint64 nowMs);

    void queueTxIq(std::span<const std::complex<float>> iq, const TxCoordinator::Context& context);
    Q_INVOKABLE void flushTxIq();
    [[nodiscard]] std::size_t txQueueDepth() const noexcept { return m_txIq.size(); }

    [[nodiscard]] std::uint64_t txUnderflowPackets() const noexcept { return m_txUnderflowPackets; }
    [[nodiscard]] std::uint64_t txUnderflowSamples() const noexcept { return m_txUnderflowSamples; }
    [[nodiscard]] std::uint64_t txOverflowSamples() const noexcept { return m_txOverflowSamples; }
    [[nodiscard]] std::uint64_t txTrimSamples() const noexcept { return m_txTrimSamples; }
    [[nodiscard]] std::uint64_t txTrimEvents() const noexcept { return m_txTrimEvents; }
    [[nodiscard]] std::uint64_t lastKeyDownUnderflowSamples() const noexcept
    {
        return m_lastKeyDownUnderflowSamples;
    }
    [[nodiscard]] std::uint64_t lastKeyDownPrimeHoldPackets() const noexcept
    {
        return m_lastKeyDownPrimeHoldPackets;
    }
    [[nodiscard]] std::uint64_t txPrimeHoldPackets() const noexcept { return m_txPrimeHoldPackets; }
    [[nodiscard]] std::uint64_t txPrimeDeadlineReleases() const noexcept { return m_txPrimeDeadlineReleases; }

    void setTxTestTone(double offsetHz, double amplitude, const TxCoordinator::Operation& operation);
    [[nodiscard]] bool txTestToneEnabled() const noexcept { return m_toneAmp > 0.0; }

signals:
    void linkUp();
    void linkDown();
    void iqBlockReady(const std::vector<std::complex<float>>& block);
    void iqBlocksReady(const std::vector<std::vector<std::complex<float>>>& blocks);
    void codecMicReady(const std::vector<float>& mono48);
    void dropsUpdated(quint64 drops);
    void rxSequenceGap(quint32 lost);
    void linkCountersUpdated(const AetherSDR::hl2::MetisClient::LinkCounters& c);
    void telemetryUpdated(const AetherSDR::hl2::Hl2Telemetry& t);
    void radioPttChanged(bool keyed, bool keyRequest);
    void txRouteRefused(int actual);
    void cwOverRefused();
    void bandscopeBlockReady(const AetherSDR::hl2::Ep4Stats& block);
    void bandscopeFrameReady(const QList<float>& samples);
    void bandscopeFrameFailed(const QString& reason);
    void connectFailed(const QString& reason);

    void controlReplyReady(int addr, quint32 data);
    void controlRequestFailed(int addr, bool refused);
    void ioBoardStatusReady(quint32 registers);
    void ioBoardStatusFailed(const QString& reason);

private slots:
    void onBandscopeTick();
    void onBandscopeGuardTimeout();
    void onReadyRead();
    void onEp2PacerTick();
    void onWatchdogTick();

private:
    void sendControlPacket();
    void queueOneShotIfRunning(const Cc& bank);
    void handleDatagram(std::span<const std::uint8_t> bytes);
    void handleEp4(std::uint32_t seq, std::span<const std::uint8_t> bytes);
    enum class BandscopeState { Idle, Arming, Flushing, Capturing };
    void onRadioPttEdge(bool keyed);
    void clearRadioPtt();
    bool acceptPttSequence(std::uint32_t seq);
    struct GatedBank {
        std::optional<Cc> applied;
        std::uint64_t changedAtReport = 0;
    };
    [[nodiscard]] static int gatedIndex(std::uint8_t c0) noexcept;
    [[nodiscard]] bool keyerIdleSince(std::uint64_t since, qint64 nowMs) const noexcept;
    [[nodiscard]] bool gatedMayGo(const Cc& bank, qint64 nowMs) const noexcept;
    std::optional<Cc> gatedRotationBank(const Cc& wanted, qint64 nowMs);
    void markGatedChanged(std::uint8_t c0) noexcept;
    void resetGatedBanks() noexcept;
    void bandscopeOnPacket(std::uint32_t seq, std::uint32_t drops,
                           std::span<const std::uint8_t> bytes);
    void bandscopeArm();
    void bandscopeDisarm(bool expectTrailing);
    [[nodiscard]] bool bandscopeInterlocked() const noexcept;
    void sendBandscopeRunByte(bool wideSpectrum);
    void applyBandscopeGate();
    void failPendingBandscopeFrame(const QString& reason);
    void resetBandscopeGate() noexcept;
    void accountReceiveWakeup();
    void publishLinkCountersIfDue();
    void countTx(qint64 bytesWritten) noexcept;
    void sendPrimingBurst(int countPerBank);
    void sendPrimingBank(int countPerBank);
    qint64 sendCommandDatagram(const std::array<std::uint8_t, 64>& cmd);
    bool hasCommandTransport() const noexcept
    {
        return m_socket != nullptr || static_cast<bool>(m_commandSinkForTest);
    }
    void advanceReceiverCountRestart();
    void scheduleReceiverCountRestartStep();
    void cancelReceiverCountRestart() noexcept;
    bool restartAwaitingStart() const noexcept
    {
        return m_restartStep == RestartStep::PrimeBeforeStart
            || m_restartStep == RestartStep::Start;
    }
    void armStartRetry();
    void ingestControlResponse(const Ep6Response& resp);
    void tickControlRequest(qint64 nowMs);
    [[nodiscard]] qint64 controlNowMs() const noexcept;
    void publishControlVerdict();
    void publishControlFailure(int addr, bool refused);
    void onControlPacketSent(qint64 bytesWritten, qint64 nowMs) noexcept;
    void dropControlRequest();

    static constexpr int kEp2AudioRateHz     = 48000;
    static constexpr int kStartRetryMs       = 300;
    static constexpr int kMaxStartAttempts   = 5;
    static constexpr int kStartResendsAfterArm = kMaxStartAttempts - 1;
    static constexpr int kEp6FlowingWithinMs = 100;
    static constexpr int kEp2PacerTickMs     = 2;
    static constexpr int kEp2MaxBurstPerTick = 16;
    static constexpr int kWatchdogTickMs     = 25;
    static constexpr int kConnectTimeoutMs   = 2000;
    static constexpr int kSilenceTimeoutMs   = 2000;
    static_assert(kMaxStartAttempts * kStartRetryMs < kSilenceTimeoutMs,
                  "the start-retry budget must expire inside one silence window");

    QTimer* m_ep2Timer = nullptr;
    QTimer* m_watchdogTimer = nullptr;
    QTimer* m_connectWatchdog = nullptr;
    QTimer* m_startRetryTimer = nullptr;
    int     m_startAttempts = 0;
    enum class RestartStep : std::uint8_t {
        Idle,
        PrimeBeforeStart,
        Start,
        PrimeAfterStart,
        Finish,
    };
    static constexpr int kPrimingBankSpacingMs = 10;
    static constexpr int kPrimingFramesPerBank = 3;
    QTimer* m_restartTimer = nullptr;
    QElapsedTimer m_restartStepClock;
    RestartStep m_restartStep = RestartStep::Idle;
    int m_restartStalePackets = 0;
    QElapsedTimer m_ep2Clock;
    QElapsedTimer m_sinceLastEp6;
    bool m_silenceRecoveryArmed = false;
    void stopSession(bool sendStopPacket);
    void beginSilenceProbe();
    void onSilenceProbeAnswer(std::optional<bool> streaming);
    QTimer* m_silenceProbeTimer = nullptr;
    bool m_silenceProbeAsking = false;
    bool m_silenceProbeCleared = false;
    static constexpr int kSilenceProbeMs = 500;
    QElapsedTimer m_controlClock;
    quint64 m_ep2Sent = 0;
    qint64  m_ep2IntervalUs = 2625;
    bool    m_watchdogEnabled = true;

    QUdpSocket* m_socket = nullptr;
    QHostAddress m_host;
    quint16 m_port = kMetisPort;
    Params m_params;

    Cc m_ccConfig{};
    Cc m_ccGain{};
    Cc m_ccTxLnaGain{};
    std::vector<Cc> m_ccRxFreq;
    Cc m_ccTxFreq{};
    int m_psTxGainDb = -12;
    void applyPureSignalNcos();
    void applyTxLnaGain(bool alsoGainBank = false);
    void relayoutReceivers(int before);
    void queueCl1Sequence(bool externalRef);
    void dropQueuedCl1Banks();
    [[nodiscard]] static bool isCl1Bank(const Cc& bank) noexcept;
    [[nodiscard]] bool cl1RecoveryPending() const noexcept
    {
        return cl1RecoveryPendingFor(m_params.radioSerial);
    }
    [[nodiscard]] static bool cl1RecoveryPendingFor(const QString& serial) noexcept;
    QString m_cl1SequenceRadio;
    bool    m_cl1SequenceIsOff = false;
    int     m_cl1BanksUnsent = 0;
    bool    m_cl1BankOnBuiltPacket = false;

    Cc m_ccTxDrive{};
    [[nodiscard]] Cc txDriveBank() const noexcept;
    [[nodiscard]] bool txRouteChangeBlocked() const noexcept;
    void resetTxDriveForSession();
    int m_txDriveLevel = 0;
    TxRoute m_txRoute = TxRoute::Ant;
    bool m_txRouteInRotation = false;
    static constexpr int kTxRouteUnkeyHoldMs = 60;
    bool m_atuTune = false;
    std::deque<std::int16_t> m_speakerAudio;
    static constexpr std::size_t kSpeakerAudioCapSamples = 48000 / 4 * 2;

    bool m_txAllowed = false;
    std::deque<std::complex<float>> m_txIq;
    TxCoordinator::Context m_txIqContext;
    static constexpr std::size_t kTxQueueMax = 12000;
    static constexpr std::size_t kTxPrimeBlockSamples =
        static_cast<std::size_t>(Hl2TxDsp::kDefaultDspBlockSize)
        * static_cast<std::size_t>(Hl2TxDsp::kDefaultOutputSampleRateHz
                                   / Hl2TxDsp::kDefaultInputSampleRateHz);
    static constexpr std::size_t kTxPrimeMarginSamples = 2048;
    static constexpr std::size_t kTxPrimeTargetSamples =
        kTxPrimeMarginSamples + kTxPrimeBlockSamples;
    static constexpr std::uint64_t kTxPrimeMaxHoldPackets =
        (2 * kTxPrimeMarginSamples) / static_cast<std::size_t>(kTxSamplesPerPacket);
    static_assert(kTxPrimeTargetSamples < kTxQueueMax,
                  "the prime target must fit below the overflow bound");
    static constexpr std::size_t kTxTrimMarginSamples = 2048;
    static_assert(kTxPrimeTargetSamples + kTxTrimMarginSamples < kTxQueueMax,
                  "the trim threshold must sit below the overflow bound");
    std::size_t m_txIqPrimeTarget = 0;
    std::uint64_t m_txIqPrimeHeldPackets = 0;
    std::uint64_t m_txPrimeHoldPackets = 0;
    std::uint64_t m_txPrimeDeadlineReleases = 0;
    void armTxIqPrime() noexcept;
    void abandonTxIq();
    [[nodiscard]] bool txIqPrimeHolds();
    std::uint64_t m_txUnderflowPackets = 0;
    std::uint64_t m_txUnderflowSamples = 0;
    std::uint64_t m_txOverflowSamples = 0;
    std::uint64_t m_txTrimSamples = 0;
    std::uint64_t m_txTrimEvents = 0;
    std::uint64_t m_txUnderflowRunPackets = 0;
    std::uint64_t m_txUnderflowRunSamples = 0;
    static constexpr std::uint64_t kUnderflowRunQuietPackets =
        (static_cast<std::uint64_t>(kEp2AudioRateHz) / 10u)
            / static_cast<std::uint64_t>(kTxSamplesPerPacket);
    std::uint64_t m_txUnderflowRunQuietPackets = 0;
    void reportTxUnderflowRun();
    bool m_txIqTrimArmed = false;
    void trimTxIqAfterUnderflow();
    bool m_keyDownReportPending = false;
    std::uint64_t m_keyDownUnderflowBase = 0;
    std::uint64_t m_lastKeyDownUnderflowSamples = 0;
    std::uint64_t m_keyDownPrimeHoldBase = 0;
    std::uint64_t m_lastKeyDownPrimeHoldPackets = 0;
    void reportKeyDown();
    double m_toneHz = 0.0;
    double m_toneAmp = 0.0;
    double m_tonePhase = 0.0;
    bool m_cwMode = false;
    bool m_cwKeyDown = false;
    double m_cwEnvelope = 0.0;
    bool m_mox = false;
    TxCoordinator::Operation m_moxOperation;
    TxCoordinator::Operation m_cwOperation;
    TxCoordinator::Completion m_cwFallCompletion;
    struct CwScheduledEdge {
        std::int64_t sample = 0;
        bool down = false;
        TxCoordinator::Operation operation;
        bool release = false;
        TxCoordinator::Completion completion;
    };
    static constexpr std::size_t kCwScheduleCapacity = 32;
    static constexpr int kCwFastestEdgeSpacingMs = 1200 / 100;
    static_assert((Hl2Settings::kCwEdgeLeadMaxMs + kCwMaxEdgeShiftMs) / kCwFastestEdgeSpacingMs + 2
                      <= static_cast<int>(kCwScheduleCapacity),
                  "the largest lead plus the largest shift must fit in the edge schedule at 100 WPM");
    static constexpr std::int64_t kCwMaxScheduledElementSamples =
        static_cast<std::int64_t>(kCwMaxScheduledElementMs + Hl2Settings::kCwEdgeLeadDefaultMs)
        * kEp2AudioRateHz / 1000;
    static constexpr std::int64_t cwLeadSamplesOfMs(int ms) noexcept
    {
        return static_cast<std::int64_t>(ms) * kEp2AudioRateHz / 1000;
    }
    std::int64_t m_cwEdgeLeadSamples = cwLeadSamplesOfMs(Hl2Settings::kCwEdgeLeadDefaultMs);
    int m_cwEdgeLeadRequestedMs = Hl2Settings::kCwEdgeLeadDefaultMs;
    std::atomic<int> m_cwEdgeLeadMsInForce{Hl2Settings::kCwEdgeLeadDefaultMs};
    static constexpr std::int64_t kCwMaxEdgeShiftSamples =
        static_cast<std::int64_t>(kCwMaxEdgeShiftMs) * kEp2AudioRateHz / 1000;
    std::array<CwScheduledEdge, kCwScheduleCapacity> m_cwSchedule{};
    std::size_t m_cwScheduleCount = 0;
    std::chrono::steady_clock::time_point m_cwAnchor{};
    std::int64_t m_cwFrameSample = 0;
    std::int64_t m_cwForceUpSample = -1;
    std::int64_t m_cwShiftSamples = 0;
    bool m_cwOverRefused = false;
    bool m_cwReleaseOwed = false;
    std::atomic<std::chrono::steady_clock::rep> m_cwUpOnAirTicks{0};
    std::uint64_t m_cwShiftedElements = 0;
    std::uint64_t m_cwRefusedDowns = 0;
    std::uint64_t m_cwLateKeyUps = 0;
    std::uint64_t m_cwScheduleOverflows = 0;
    std::uint64_t m_cwForcedKeyUps = 0;
    QElapsedTimer m_cwFailSafeLogClock;
    [[nodiscard]] std::int64_t cwSampleAt(std::chrono::steady_clock::time_point t) const noexcept;
    void enterCwMode(const TxCoordinator::Operation& operation);
    void applyDueCwEdges(std::int64_t sample, qint64 nowMs);
    void flushCwSchedule() noexcept;
    void resetCwShift() noexcept;
    bool insertCwEdge(const CwScheduledEdge& edge);
    void scheduleCwKeyUp(std::int64_t target, const TxCoordinator::Operation& operation, bool release,
                         const TxCoordinator::Completion& completion);
    void publishCwUpOnAir(std::int64_t sample) noexcept;
    static constexpr std::size_t kCwHoldCapacity = 8;
    std::array<TxCoordinator::Operation, kCwHoldCapacity> m_cwHolds{};
    std::size_t m_cwHoldCount = 0;
    void addCwHold(const TxCoordinator::Operation& operation);
    void pruneCwHolds(qint64 nowMs);
    void releaseCwHolds() noexcept;
    void logCwFailSafe(const char* what);
    TxCoordinator::Operation m_toneOperation;
    bool setMoxImpl(bool keyed, const TxCoordinator::Operation& operation, bool cwBreakIn);
    bool m_overFlushOwed = false;

    std::uint32_t m_txSeq = 0;
    unsigned m_roundRobin = 0;
    friend struct MetisClientTestAccess;
    std::function<qint64(const std::array<std::uint8_t, kUsbPacketSize>&)> m_packetSinkForTest;
    std::function<qint64(const std::array<std::uint8_t, 64>&)> m_commandSinkForTest;
    std::function<bool(const Params&)> m_startTransportForTest;
    std::deque<Cc> m_oneShot;
    Hl2ControlRequest m_ccRequest;
    bool m_requestOnBuiltPacket = false;
    static constexpr qint64 kI2cBusSpacingMs = 2;
    qint64 m_builtAtMs = 0;
    bool   m_busReadOnBuiltPacket = false;
    bool   m_i2cWriteOnBuiltPacket = false;
    static constexpr std::uint32_t kConfigBus2Unknown = 0xFFFFFFFFu;
    std::uint32_t m_configBus2OnBuiltPacket = kConfigBus2Unknown;
    std::uint32_t m_lastConfigBus2Sent = kConfigBus2Unknown;
    qint64 m_lastBusReadSentMs = -kI2cBusSpacingMs;
    qint64 m_lastI2cWriteSentMs = -kI2cBusSpacingMs;
    quint64 m_ioBoardTxFreqHz = 0;
    bool m_ioBoardTxFreqSent = false;
    std::uint32_t m_expectedRxSeq = 0;
    bool m_haveRxSeq = false;
    quint64 m_drops = 0;
    std::uint32_t m_expectedEp4Seq = 0;
    bool m_haveEp4Seq = false;
    quint64 m_ep4Drops = 0;
    quint64 m_ep4Rewinds = 0;

    static constexpr int kBandscopeSampleMs = 1000;
    static constexpr int kMaxConsecutiveBandscopeTimeouts = 10;
    static constexpr int kBandscopeUnkeyHoldoffMs = 300;

    BandscopeState m_bsState = BandscopeState::Idle;
    QTimer* m_bandscopeTimer = nullptr;
    QTimer* m_bandscopeGuard = nullptr;
    int m_bsPhase = 0;
    Ep4Stats m_bsBlock;
    bool m_bsFrameRequested = false;
    bool m_bsCaptureSamples = false;
    std::vector<float> m_bsSamples;
    bool m_bsTrailingPending = false;
    std::uint8_t m_lastBandscopeRunByte = 0;
    quint64 m_bsBlocks = 0;
    quint64 m_bsTimeouts = 0;
    int m_bsConsecutiveTimeouts = 0;
    QElapsedTimer m_sinceUnkey;
    std::atomic<bool> m_running{false};
    bool m_linkUp = false;
    std::vector<std::vector<std::complex<float>>> m_blocks;
    bool m_codecMicCapture = false;
    CodecMicDecimator m_codecMicDecimator;
    std::vector<std::int16_t> m_codecMicRounds;
    std::vector<float> m_codecMicPending;
    Hl2Telemetry m_telemetry;
    bool m_radioPttArmed = false;
    std::uint32_t m_pttFenceSeq = 0;
    bool m_havePttFence = false;
    int m_pttStaleRun = 0;
    std::uint64_t m_pttReports = 0;
    bool m_pttLastReportIdle = false;
    qint64 m_pttLastReportMs = 0;
    static constexpr qint64 kKeyerIdleReportMaxAgeMs = 10;
    std::array<GatedBank, 3> m_gated{};
    static constexpr int kPttStaleRunRestart = 64;
    QElapsedTimer m_telemetryEmitClock;
    static constexpr qint64 kTelemetryMinIntervalMs = 100;
    int m_adcWindowSamples = 0;
    int m_adcWindowOverload = 0;
    std::uint64_t m_adcOverloadReports = 0;
    quint64 m_psGeneration = 0;
    quint64 m_psAdcWindowGeneration = 0;
    ForwardPowerWindow m_fwdWindow;

    LinkCounters  m_link;
    bool          m_linkEndpointResolved = false;
    QElapsedTimer m_linkWindowClock;
    QElapsedTimer m_sinceLastWakeup;
    int           m_linkWindowWakeups = 0;
    qint64        m_linkWindowGapSumUs = 0;
    qint64        m_linkWindowGapMaxUs = 0;
    static constexpr qint64 kLinkPublishIntervalMs = 1000;
};

}

Q_DECLARE_METATYPE(AetherSDR::hl2::Hl2Telemetry)
Q_DECLARE_METATYPE(AetherSDR::hl2::MetisClient::LinkCounters)
Q_DECLARE_METATYPE(AetherSDR::hl2::Ep4Stats)
