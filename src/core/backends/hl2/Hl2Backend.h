#pragma once

#include "core/backends/AutoRfGainControl.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/ReconnectBusyProbe.h"
#include "core/TxProcessingSettings.h"
#include "core/dsp/WdspChannel.h"
#include "core/dsp/WdspSMeter.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QThread>
#include <QTimer>

#include "core/backends/hl2/Hl2AdcPairing.h"
#include "core/backends/hl2/Hl2AutoGainPolicy.h"
#include "core/backends/hl2/Hl2BandMemoryPolicy.h"
#include "core/backends/hl2/Hl2CapabilityAnnouncer.h"
#include "core/backends/hl2/Hl2CodecMic.h"
#include "core/backends/hl2/Hl2DbReference.h"
#include "core/backends/hl2/Hl2HardwareOptions.h"
#include "core/backends/hl2/Hl2IoBoardPolicy.h"
#include "core/backends/hl2/Hl2PureSignal.h"
#include "core/backends/hl2/Hl2TelemetryCadence.h"
#include "core/backends/hl2/Hl2TelemetryService.h"
#include "core/backends/hl2/Hl2TelemetrySource.h"
#include "core/backends/hl2/Hl2RateCommit.h"
#include "core/backends/hl2/Hl2Receivers.h"
#include "core/backends/hl2/Hl2TxLevelPolicy.h"
#include "core/backends/hl2/MetisProtocol.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <utility>
#include <optional>
#include <vector>

namespace AetherSDR::hl2 {

class MetisClient;
class Hl2RxDsp;
class Hl2TxDsp;
class Hl2PureSignal;

inline constexpr int kIqSampleRatesHz[] = {48000, 96000, 192000, 384000};

[[nodiscard]] AetherSDR::WidebandConverterView widebandConverterViewRecord() noexcept;

class Hl2Backend : public IRadioBackend, public IAutoRfGainControl {
    Q_OBJECT

public:
    explicit Hl2Backend(QObject* parent = nullptr);
    ~Hl2Backend() override;

    RadioCapabilities capabilities() const override;
    bool ownsRxAudio() const override { return true; }

    void connectRadio(const RadioConnectRequest& request) override;
    void armBusyProbeForTest(const RadioConnectRequest& request);
    ReconnectBusyProbe* busyProbeForTest() const { return m_busyProbe; }
    void applyRestoredState(const RestoredRadioState& state) override;
    const RestoredRadioState& restoredStateForTest() const { return m_restoredState; }
    RestoredRadioState currentOperatingState() const override;
    void disconnectRadio() override;
    bool isConnected() const override;

    void setSliceFrequency(int sliceId, double hz) override;
    void setSliceMode(int sliceId, const QString& requested) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    void setCwPitch(int hz) override;
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    void setSliceNoiseBlanker(int sliceId, AetherSDR::NoiseBlankerKind kind,
                              int level, AetherSDR::NoiseBlankerFill fill) override;
    ReceiveDispatch requestSliceDsp(int sliceId, const SliceDspRequest& request) override;
    ReceiveDispatch requestSliceControl(int sliceId, const SliceControlRequest& request) override;
    ReceiveDispatch requestTransmitControl(const TransmitControlRequest& request,
        TunePowerContext context = TunePowerContext::Deferred) override;
    ReceiveDispatch requestSliceAudio(int sliceId, const SliceAudioRequest& request) override;
    ReceiveDispatch requestSliceSquelch(int sliceId, const SliceSquelchRequest& request) override;
    ReceiveDispatch requestSliceRxAntenna(int sliceId, const QString& antenna) override;
    bool setSliceIqTap(int sliceId, bool on) override;
    void setSliceSquelch(int sliceId, bool on, int level) override;
    void setSliceApf(int sliceId, bool on, int level) override;
    void requestSliceAgc(int sliceId, const SliceAgcRequest& request) override;
    void setSliceAudioMute(int sliceId, bool mute) override;
    void setSliceAudioGain(int sliceId, int gainPercent) override;
    void setSliceAudioPan(int sliceId, int panPercent) override;
    void setTxSlice(int sliceId) override;
    ReceiveDispatch requestTxSlice(int sliceId, bool enabled,
                                   const RadioControlCompletion& completion,
                                   const RadioControlFence& current) override;
    void setActiveSlice(int sliceId) override;
    void setPanCenter(const QString& panId, double hz,
                      PanCenterIntent intent) override;
    void setPanBandwidth(const QString& panId, double hz) override;
    void setPanRfGain(const QString& panId, int gainDb) override;
    void setAutoRfGain(bool on);

private:
    void startConnect(const RadioConnectRequest& request);
    void finishBusyProbe(std::optional<bool> streaming);
    ReconnectBusyProbe* m_busyProbe = nullptr;
    RadioConnectRequest m_busyProbeRequest;
    bool m_busyWarned = false;
    void applyPanBandwidth(double hz);

public:
    void setPanFrameRate(const QString& panId, int fps) override;
    void setPanAverage(const QString& panId, int average) override;
    void setPanWeightedAverage(const QString& panId, bool on) override;

    static constexpr int kMsPerAverageStep = 10;
    [[nodiscard]] static constexpr int averageTimeMsForStep(int average) noexcept
    {
        return (average < 0 ? 0 : (average > 100 ? 100 : average)) * kMsPerAverageStep;
    }
    bool createPanadapter() override;
    bool removePanadapter(const QString& panId) override;
    void createNotch(double centerHz, double widthHz) override;
    void setNotch(int notchId, const AetherSDR::NotchDelta& delta) override;
    void removeNotch(int notchId) override;
    void setNotchesEnabled(bool on) override;
    void setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    ReceiveDispatch requestCwControl(const CwControlRequest& request,
        const TxCoordinator::Command& command) override;
    void setCwKeying(bool down, bool breakIn, int breakInDelayMs, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       TxAudioSource source,
                       const TxCoordinator::Context& context) override;
    void submitTxAudioBlock(const QByteArray& int16Stereo, int sampleRateHz,
                            TxAudioSource source,
                            const TxCoordinator::Context& context,
                            const TxStripFacts& strip) override;
    void setRadioMicrophoneContext(const TxCoordinator::Context& context) override;
    void setHostMicrophoneHeld(bool held) override;
    void setTxPower(int percent) override;
    void setTunePower(int percent) override;
    void setTransmitDriveCeiling(const TransmitDriveCeiling& ceiling) override;
    void setTxFilter(int lowHz, int highHz) override;
    void setMicGain(int level) override;
    void setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setTxAudioMonitor(bool on) override;
    void setTxFrequency(double hz);
    void setTxDriveLevel(int level);
    void setTxTestTone(double offsetHz, double amplitude, const TxCoordinator::Operation& operation);

    void invokeExtension(const QString& ns, const QString& verb, quint64 requestId,
                         const QVariant& arg) override;

    HealthSnapshot healthSnapshot() const override;
    QVariantList dspChains() const override;

    void setLnaAutoOffsetDb(int offsetDb);
    [[nodiscard]] int lnaAutoOffsetDb() const noexcept { return m_lnaAutoOffsetDb; }
    [[nodiscard]] int lnaBaselineDb() const noexcept { return m_lnaGainDb; }
    [[nodiscard]] int lnaEffectiveDb() const noexcept;
    [[nodiscard]] double displayOffsetDb() const noexcept;
    [[nodiscard]] bool autoRfGainEnabled() const noexcept { return m_autoRfGainEnabled; }

    void setAutoRfGainFloorDb(int floorDb);
    [[nodiscard]] int autoRfGainFloorDb() const noexcept
    {
        return m_autoGainConfig.maxOffsetDb;
    }
    static constexpr int kAutoRfGainFloorMaxDb = hl2::kLnaGainMaxDb - hl2::kLnaGainMinDb;

    bool setAutoRfGainMode(const QString& mode);

    IAutoRfGainControl* autoRfGainControl() override { return this; }
    void setArmed(bool on) override { setAutoRfGain(on); }
    [[nodiscard]] bool isArmed() const override { return m_autoRfGainEnabled; }
    [[nodiscard]] QString lastArmRefusalReason() const override
    {
        return m_autoRfGainRefusal;
    }
    void setFloorDb(int floorDb) override { setAutoRfGainFloorDb(floorDb); }
    [[nodiscard]] int floorDb() const override { return autoRfGainFloorDb(); }
    [[nodiscard]] int maxFloorDb() const override { return kAutoRfGainFloorMaxDb; }
    bool setLaw(const QString& name) override { return setAutoRfGainMode(name); }
    [[nodiscard]] QString law() const override { return m_autoGainMode; }
    [[nodiscard]] QStringList laws() const override
    {
        return {QStringLiteral("bandscope"), QStringLiteral("ramp"),
                QStringLiteral("probe"), QStringLiteral("binary")};
    }
    [[nodiscard]] QString autoRfGainMode() const { return m_autoGainMode; }

    static constexpr int kAutoRfGainMaxBaselineDb = hl2::kLnaGainMaxDb;

    static constexpr bool kAutoRfGainArmedByDefault = true;

    static QVariantList gatherDspChains(const std::vector<Hl2RxDsp*>& rxDsps,
                                        Hl2TxDsp* txDsp);
    void settleDspChainsForTest();
    LinkStats linkStats() const override;

    void setTelemetryPollTarget(const QHostAddress& addr, bool heldByOther);
    void setTelemetryService(Hl2TelemetryService* svc) { m_telemetryService = svc; }

    void setOfflineHealthSource(IOfflineHealthSource* src) override
    {
        setTelemetryService(dynamic_cast<Hl2TelemetryService*>(src));
    }

    [[nodiscard]] const Hl2PureSignalStatus& pureSignalStatus() const noexcept { return m_psStatus; }
    bool setPureSignalEnabled(bool on);
    void setPureSignalAutoCalibrate(bool on);
    void pureSignalCalibrateOnce();
    void clearPureSignalAutoCalibrate();
    void pureSignalResetCorrection();
    void setPureSignalAutoAttenuate(bool on);
    void setPureSignalAttenuationDb(int att);
    void savePureSignalCorrection(const QString& path);
    void restorePureSignalCorrection(const QString& path);

signals:
    void dspSetupProgress(const QString& stage, int done, int total);
    void dspSetupFinished();

private:
    friend struct Hl2DspReadbackTestAccess;
    friend struct Hl2PanCreateTestAccess;
    friend struct Hl2PcmTestAccess;
    friend struct Hl2MixHeadroomTestAccess;
    friend struct Hl2RxAntennaTestAccess;
    friend struct Hl2TxGateTestAccess;
    friend struct Hl2CodecMicTestAccess;
    friend struct Hl2TxStageMeterTestAccess;
    friend struct Hl2UnkeyHoldTestAccess;
    friend struct Hl2TxProcessingVerbTestAccess;
    friend struct Hl2ApfAgcOffTestAccess;
    friend struct Hl2SquelchTestAccess;
    friend struct Hl2HealthBlockTestAccess;
    friend struct Hl2IoBoardStatusTestAccess;
    friend struct Hl2CwPitchReportTestAccess;
    friend struct Hl2RitXitTestAccess;
    friend struct Hl2Cl1ReferenceTestAccess;
    friend struct Hl2GatewareSidetoneTestAccess;
    friend struct Hl2RxOnlyTxChainTestAccess;
    friend struct Hl2AutoGainLawTestAccess;
    friend struct Hl2SessionMemoryTestAccess;
    friend struct Hl2LevelCalTestAccess;
    friend struct Hl2PureSignalBackendTestAccess;
    friend struct Hl2PersistTestAccess;
    friend struct Hl2HardwarePttTestAccess;
    friend struct Hl2TxRouteTestAccess;
    friend struct Hl2DriveCeilingTestAccess;
    friend struct Hl2RttyReceiveTestAccess;
    friend struct Hl2TxKeyedChangeTestAccess;
    friend struct Hl2RxGainDuringTxTestAccess;
    friend struct Hl2HwSetTailTestAccess;
    void onRadioPttChanged(bool keyed, bool keyRequest = false);
    void publishTransmitState(std::optional<bool> radioPtt = std::nullopt);
    friend struct Hl2AdcAgeTestAccess;
    friend struct Hl2FrontEndOverloadTestAccess;
    friend struct Hl2BoardIdentityTestAccess;
    friend struct Hl2ReconnectPortTestAccess;
    HealthSnapshot healthSnapshot(std::int64_t nowNs) const;
    void applyKeying(bool key, const TxCoordinator::Operation& operation,
                     const TxCoordinator::Completion& completion, bool cwBreakIn);
    bool transmitKeyed() const { return m_keyed || m_tuning || m_radioPtt; }
    bool refuseTransmitChangeWhileKeyed(int sliceId, const QString& message);
    void keyCwEdge(bool down, bool breakIn, int breakInDelayMs,
                   const TxCoordinator::Operation& operation,
                   const TxCoordinator::Completion& completion,
                   std::chrono::steady_clock::time_point scheduledAt,
                   std::chrono::steady_clock::time_point releaseAt);
    void invalidateTxDspConfiguration();
    void requestDspChainsPublish();
    void postDspChainsGather();
    void acceptDspChains(const QVariantList& chains, quint64 connectGeneration,
                         quint64 epoch);
    void withdrawCachedTxChain();
    friend struct Hl2DspChainsCacheTestAccess;
    void publishLinkStats();
    void applyBandFilter(const char* reason);
    void applyIoBoardFrequency();
    [[nodiscard]] bool sendIoBoardFrequency(quint64 hz);
    void resetIoBoardSchedule();
    void resetBandscopeMirrors();
    [[nodiscard]] std::int64_t bandscopeBlockAgeMs() const;
    void applyPerBandStateFor(double freqHz, const char* reason);
    void applyLnaGainDb(int gainDb);
    void pushEffectiveLnaGain();
    void rememberCurrentBandState();
    void notifyOperatingStateChanged();

    void finishRateChange(bool ok, quint64 generation, int targetRate,
                          int previousRate,
                          const std::vector<QPointer<Hl2RxDsp>>& covered,
                          std::size_t failedIndex,
                          const std::string& error);

    AetherSDR::hl2::RateCommitLedger m_rateLedger {48000};

    void beginDspSetup();
    void armDspSetupWatchdog();
    void onDspSetupWatchdog();

    struct PendingConnect;
    struct DspSetupResult;
    void finishDspSetup(const DspSetupResult& result);

    std::unique_ptr<PendingConnect> m_pendingConnect;
    QTimer* m_dspSetupWatchdog = nullptr;
    std::unique_ptr<RadioConnectRequest> m_queuedConnect;
    quint64 m_connectGeneration = 0;
    QVariantList m_dspChains;
    quint64 m_dspChainsEpoch = 0;
    QTimer* m_dspChainsPublishTimer = nullptr;
    QTimer* m_dspChainsRefreshTimer = nullptr;
    static constexpr int kDspChainsRefreshIntervalMs = 1000;

    void emitSliceState(int ddc, bool forceAntennas = false);
    void emitPanState(int ddc);
    void emitAllSliceState(bool announceBlankers = false);
    void emitAllPanState();
    void pushInitialState();
    void seedReceiverAgc();
    void defineMeters();
    void defineTxStageMeters(bool withdrawUnwanted);

    void defineSliceLevelMeter(int uiNumber);
    void withdrawSliceLevelMeter(int uiNumber);
    void publishTelemetry(const Hl2Telemetry& t);

    void updateTelemetryPollState();
    [[nodiscard]] Hl2LinkState telemetryLinkState() const;
    void applyDrive(int percent);
    [[nodiscard]] int driveLevelFor(int percent) const noexcept;
    [[nodiscard]] int operatorDrivePercent() const noexcept;
    ReceiveDispatch requestTxRoute(const QString& token);
    bool transmitPathBusy() const override
    {
        return m_keyed || m_radioPtt || m_tuning || m_txTailPending;
    }
    void applyTxRoute(hl2::TxRoute next);
    void refuseTxRoute(const QString& why);
    void onMetisTxRouteRefused(int actual);
    void beginTxTail();
    void cancelTxTail();
    void finishTxTail();
    static double temperatureCelsius(int raw);
    static double wattsToDbm(double watts);

    MetisClient* m_metis = nullptr;
    Hl2TxDsp* m_txDsp = nullptr;
    Hl2PureSignal* m_pureSignal = nullptr;
    bool m_psEnabled = false;
    bool m_psAvailable = false;
    QString m_psUnavailableReason;
    int m_psFeedbackRateHz = 0;
    Hl2PureSignalStatus m_psStatus;
    quint64 m_psGeneration = 0;
    bool m_psAdcOverload = false;
    bool m_psAutoCalibrate = true;
    bool m_psAutoAttenuate = true;
    int m_psAttenuationDb = Hl2PsGain::kAttMax;
    bool m_psWanted = false;
    // Measuring the amplifier's output from the feedback: the GUI's request,
    // and whether the wire is on for that alone (the operator's PS is off).
    bool m_psMeasureWanted = false;
    bool m_psMeasureOnly = false;
    int m_psMeasureAttDb = Hl2PsGain::kAttMax;
    Hl2PsSamplerPath m_psSamplerPath;
    [[nodiscard]] bool pureSignalOperatorOn() const noexcept { return m_psEnabled && !m_psMeasureOnly; }
    void syncPureSignalMeasure();
    static constexpr int kPureSignalOutputMeterIndex = 16;
    void definePureSignalOutputMeter(bool withdrawUnwanted);
    void onPureSignalFeedbackWindow(const Hl2PsPowerWindow& window);
    void restorePureSignalEnabled();
    void loadPureSignalPreferences();
    void savePureSignalPreferences();
    [[nodiscard]] QString pureSignalBlocker() const;
    void invokePureSignal(const QString& verb, quint64 requestId, const QVariant& arg);
    [[nodiscard]] QVariantMap pureSignalFields() const;
    void invokeTxProcessing(const QString& verb, quint64 requestId, const QVariant& arg);
    [[nodiscard]] QVariantMap txProcessingFields() const;
    void applyTxProcessingWanted(const TxProcessingSettings& s);
    void refreshPureSignalAvailability();
    void applyPureSignalWire(bool on, bool measureOnly = false);
    bool m_connected = false;

    Hl2TelemetryService* m_telemetryService = nullptr;
    bool m_pollTargetHeldByOther = false;
    QElapsedTimer m_rxAdvanceClock;
    quint64 m_rxPacketsAtLastAdvance = 0;
    static constexpr int kTelemetryPollStateIntervalMs = 1000;

    [[nodiscard]] std::uint32_t ncoCommandHz(double trueHz) const noexcept;
    [[nodiscard]] double dspShiftHz(double sliceTrueHz, double ncoTrueHz) const noexcept;
    void repushAllFrequencies();
    void applyFreqCalPpb(int ppb, bool persist);
    QString applyRxFullScaleDbm(std::optional<double> fullScaleDbm);
    void invokeLevelCal(const QString& verb, quint64 requestId, const QVariant& arg);
    [[nodiscard]] QVariantMap levelCalReport() const;
    bool normalizeCl1Calibration(const char* why);
    std::optional<std::pair<bool, std::uint32_t>> pendingCl1ReferenceForTest() const;
    std::optional<int> pendingCwHangTimeMsForTest() const;

    int m_freqCalPpb = 0;
    double m_freqCalScale = 1.0;
    QString m_radioSerial;

    Hl2HardwareOptions m_hw;
    hl2::GatewareBoard m_gatewareBoard = hl2::GatewareBoard::Unknown;
    std::optional<int> m_gatewareMajor;
    bool m_hwCodecSuggested = false;
    bool m_hwFilterBoardSuggested = false;
    void loadBoardIdentity(const QString& gatewareVersion);
    void loadHardwareOptions(std::optional<std::uint8_t> gatewareMinor);
    void applyHardwareOptions(const Hl2HardwareOptions& next, bool persist);
    [[nodiscard]] QVariantMap hardwareOptionsReport() const;
    void applyAtuTuneRequest(bool tuning);
    void forwardSpeakerAudioToCodec(const std::vector<float>& mixed);
    float m_codecLastL = 0.0f;
    float m_codecLastR = 0.0f;
    bool m_codecHavePrev = false;

    struct Receiver {
        QString publishedTxAntenna;
        bool antennasPublished = false;
        Hl2RxDsp* dsp = nullptr;

        double sliceFreqHz = 10'000'000.0;
        double ncoHz       = 10'000'000.0;
        bool ncoMovedForRit = false;

        bool ritOn = false;
        int  ritHz = 0;
        bool xitOn = false;
        int  xitHz = 0;

        QString mode = QStringLiteral("USB");
        int filterLowHz = 150;
        int filterHighHz = 3000;
        QString agcMode = QStringLiteral("med");
        int agcThresholdDb = 65;
        QString agcModeBeforeDigital;
        int rttyMarkHz = 2125;
        int rttyShiftHz = 170;

        AetherSDR::NoiseBlankerKind nbKind = AetherSDR::NoiseBlankerKind::Off;
        int  nbLevel = 50;
        AetherSDR::NoiseBlankerFill nbFill = AetherSDR::kDefaultNoiseBlankerFill;
        bool nbEchoPending = false;

        bool apfOn = false;
        int  apfLevel = 50;
        bool nrOn = false;
        int  nrLevel = 50;
        bool anfOn = false;
        int  anfLevel = 50;
        bool dspEchoPending = false;
        bool nrEchoPending = false;
        bool anfEchoPending = false;
        int  agcOffLevel = 10;

        int  panAverage = 0;
        bool panWeightedAverage = false;

        bool squelchOn = false;
        int  squelchLevel = 20;

        bool audioMuted = false;
        float audioGain = 1.0f;
        int audioPanPercent = 50;

        int configuredRateHz = 0;

        bool dspBuildInFlight = false;

        quint64 dspBuildGeneration = 0;

        SMeterSmoother sMeter;
    };

    [[nodiscard]] double cwBfoHz(const QString& mode) const noexcept;
    [[nodiscard]] double rxBfoHz(const Receiver& r) const noexcept;
    ReceiveDispatch setRttyTone(int sliceId, bool mark, int hz);
    [[nodiscard]] std::pair<double, double> dspFilterHz(const Receiver& r) const noexcept;
    static bool followModeAgc(Receiver& r, const QString& previousMode);
    [[nodiscard]] double rxShiftHz(const Receiver& r) const noexcept;
    [[nodiscard]] double rxTunedHz(const Receiver& r) const noexcept;
    void retuneReceiver(int ddc);
    void handTransmitToOwner();
    void settleTxHandover();
    [[nodiscard]] static int clampRitXit(const char* what, int hz);
    void logRitXit(const char* what, int ddc, bool on, int hz) const;
    static constexpr int kRitXitMaxHz = 9999;

    int m_cwPitchHz = 600;
    bool m_cwSidetoneOn = true;
    int m_cwMonitorGainPct = 50;
    int m_cwBreakInDelayMs = 500;
    void pushGatewareSidetone();
    hl2::CwKeyerSettings m_cwKeyer;
    void pushGatewareKeyer();
    std::vector<Receiver> m_rx;
    bool m_rxCarriedState = false;

    struct NotchRecord {
        int id = 0;
        double centerHz = 0.0;
        double widthHz = 0.0;
        bool active = true;
    };
    std::vector<NotchRecord> m_notches;
    int m_nextNotchId = 1;
    bool m_notchesEnabled = true;

    [[nodiscard]] int notchIndexFor(int notchId) const;

    std::vector<Receiver> m_restoredReceivers;
    std::vector<NotchRecord> m_restoredNotches;
    int m_restoredTxReceiver = 0;
    std::vector<Receiver> m_replayUnreopened;
    bool m_sessionReplayPending = false;
    void replayRestoredSession();
    void seedOpenReceiversFromMemory();
    void seedReceiverExtras(Receiver& r, const Receiver& memory) const;
    [[nodiscard]] double panCentreKeptOrRecentred(const Receiver& r, double ncoHz) const;
    // What a new panadapter's receiver starts from: the first receiver's
    // tuning, mode, passband and RTTY tones.
    [[nodiscard]] static Receiver panadapterSeed(const Receiver& first);
    [[nodiscard]] static QJsonObject receiverMemoryJson(const Receiver& r);
    [[nodiscard]] std::optional<Receiver> receiverFromMemory(const QJsonObject& o) const;
    bool addReceiver(const Receiver& seed);
    void seedNotches(const Receiver& r);
    void pushNotchTune(const Receiver& r);
    void pushNoiseBlanker(const Receiver& r);
    void pushSquelch(const Receiver& r);
    void pushPanAveraging(const Receiver& r);
    void dropPanAverage(const Receiver& r);
    void restartPanDc(const Receiver& r);
    void pushApf(const Receiver& r);
    void pushChannelNoiseFilters(const Receiver& r);
    void setSliceChannelNoiseFilter(int sliceId, const SliceDspRequest& request);
    void pushAgcOffLevel(const Receiver& r);
    quint64 m_panAverageDrops = 0;

    std::vector<Hl2RxDsp*> m_ioDsps;

    Hl2ReceiverMap m_ids;

    int m_txDdc = 0;

    QString m_agcMode;
    int     m_agcThresholdDb = 0;
    QList<int> m_agcOffLevels;
    bool       m_agcOffLevelsLive = false;
    int  rememberedAgcOffLevel(int receiverIndex) const;
    void rememberAgcOffLevel(int receiverIndex, int level);
    QString m_agcSeededSerial;

    int m_activeDdc = 0;

    [[nodiscard]] Receiver* rx(int ddc);
    [[nodiscard]] const Receiver* rx(int ddc) const;
    [[nodiscard]] int ddcForSlice(int sliceId) const;
    [[nodiscard]] int ddcForPan(const QString& panId) const;

    void buildReceivers(int count);
    bool openReceiverDsp(int ddc, std::string* error);

    void startReceiverDspBuild(int uiNumber);
    void finishReceiverDspBuild(int uiNumber, quint64 generation, bool ok,
                                int channelId, int builtRateHz,
                                const std::string& error);
    quint64 m_nextDspBuildGeneration = 0;
    [[nodiscard]] int receiverCeiling() const;
    void announceReceiverCeilingRevision();
    void publishWideState();
    void releaseReceiverDsps();
    void tearDownReceivers();

    void publishIoDsps();

    void withdrawIoDsps();

    void publishIoDspList(std::vector<Hl2RxDsp*> next);

    void mixReceiverAudio(int ddc, const std::vector<float>& pcm);

    void applyRxAudioMute(bool muted);
    void releaseRxAudioMuteAfterHold();

    static QString sliceMeterName(int uiNumber);

    static int sliceLevelMeterIndex(int uiNumber);

    std::vector<std::deque<float>> m_mixPending;
    std::vector<float> m_mixAccum;
    float m_mixLimiterAtten = 0.0f;
    static constexpr std::size_t kMixStarvationSamples = 2048;
    int m_sampleRateHz = 48000;
    QSet<int> m_iqTapUis;
    int m_requestedNumRx = 1;
    int m_boardMaxRx = 0;
    ReceiverCeilingAnnouncer m_ceilingAnnouncer;
    static constexpr int kAssumedBoardMaxRx = 4;
    static constexpr int kBandwidthThrottleMs = 150;
    QTimer* m_bandwidthThrottle = nullptr;
    double m_pendingBandwidthHz = 0.0;

    static constexpr int kIoBoardThrottleMs = 500;
    QTimer* m_ioBoardThrottle = nullptr;
    hl2::IoBoardSchedule m_ioBoardSchedule;
    QString m_ioBoardBandKey;

    bool m_passbandDerivedThisConnect = false;

    int m_lnaGainDb = hl2::kLnaDefaultGainDb;
    int m_lnaAutoOffsetDb = 0;
    bool m_autoRfGainEnabled = false;
    bool m_autoRfGainWanted = kAutoRfGainArmedByDefault;
    QString m_autoRfGainRefusal;
    AetherSDR::hl2::AutoGainState m_autoGainState;
    AetherSDR::hl2::AutoGainConfig m_autoGainConfig;

    void publishFrontEndOverload();
    AetherSDR::FrontEndOverload m_lastFrontEndOverload;
    QString m_autoGainMode;
    bool m_autoGainLawChosen = false;
    bool m_autoGainFloorChosen = false;
    struct AutoGainLaw {
        QString name;
        AetherSDR::hl2::AutoGainConfig config;
    };
    [[nodiscard]] static AutoGainLaw defaultAutoGainLaw();
    void installDefaultAutoGainLaw();
    QString m_autoGainBandKey;
    int m_autoGainBaselineDb = 0;
    int m_autoGainSampleRateHz = 0;
    AetherSDR::hl2::AutoGainReason m_autoGainReason =
        AetherSDR::hl2::AutoGainReason::Disarmed;
    QElapsedTimer m_sinceUnkey;
    void stepAutoGain(const Hl2Telemetry& t);
    void applyBandscopeForAutoGain();
    bool m_bandscopeOwnedByAutoGain = false;
    int m_ocFilterByte = 0xFF;
    Hl2DbReference m_dbRef;

    QThread* m_ioThread = nullptr;

    QThread* m_dspBuildThread = nullptr;
    QObject* m_dspBuildContext = nullptr;

    bool m_txAllowed = false;
    Hl2Telemetry m_telemetry;
    quint64 m_drops = 0;
    quint64 m_ep4Packets = 0;
    quint64 m_ep4Drops = 0;
    quint64 m_ep4Rewinds = 0;
    quint64 m_ep4Blocks = 0;
    quint64 m_ep4Timeouts = 0;
    quint64 m_silenceRecoveryAttempts = 0;
    quint64 m_silenceRecoveriesCompleted = 0;
    bool m_bandscopeEnabled = false;
    quint64 m_bandscopeFrameRequest = 0;
    quint64 m_ioBoardStatusRequest = 0;
    AetherSDR::hl2::Ep4Stats m_bandscopeBlock;
    QElapsedTimer m_bandscopeBlockClock;
    LinkStats m_link;
    QTimer* m_linkStatsTimer = nullptr;
    quint64 m_linkRxPacketsAtLastTick = 0;
    static constexpr int kLinkStatsIntervalMs = 1000;
    bool m_adcOverload = false;
    QElapsedTimer m_adcOverloadClock;
    int m_adcOverloadAssertions = 0;
    static constexpr qint64 kAdcOverloadWarnIntervalMs = 10000;

    int m_adcWindowSamples = 0;
    int m_adcOverloadWindowSamples = 0;
    int m_adcWindowMs = 0;
    quint64 m_adcTotalSamples = 0;
    quint64 m_adcTotalOverloadSamples = 0;
    QElapsedTimer m_adcWindowClock;
    quint64 m_fwdTotalResponses = 0;
    quint64 m_fwdTotalSkipped = 0;
    static constexpr int kAdcMinWindowSamples = 4;
    bool m_keyed = false;
    bool m_radioPtt = false;
    bool m_publishedTransmit = false;
    bool m_tuning = false;
    TxCoordinator::Operation m_tuneOperation;
    bool m_cwAutoKeyed = false;
    QTimer* m_cwHangTimer = nullptr;
    TxCoordinator::Operation m_cwHangOperation;
    TxCoordinator::Operation m_lastTxOperation;
    TxCoordinator::Completion m_cwHangCompletion;
    int m_cwHangDelayMs = 0;
    bool m_txMonitor = false;
    bool m_rxAudioMuted = false;
    static constexpr int kUnkeyUnmuteHoldMs = 70;
    int m_unkeyUnmuteHoldMs = kUnkeyUnmuteHoldMs;
    QTimer* m_unkeyUnmuteTimer = nullptr;
    static constexpr int kTxTailHoldMs = kUnkeyUnmuteHoldMs;
    int m_txTailHoldMs = kTxTailHoldMs;
    QTimer* m_txTailTimer = nullptr;
    bool m_txTailPending = false;
    bool m_txHandoverOwed = false;
    bool m_rfDriveOwed = false;
    hl2::SliceSamplingGate m_sliceSampling;
    bool m_toneFromTune = false;
    int m_rfPowerPercent = 100;
    int m_txDriveRegister = -1;
    // The percent the last drive write was asked for, before the ceiling; -1: none.
    int m_driveRequestPercent = -1;
    TransmitDriveCeiling m_driveCeiling;
    double m_txRfHz = 0.0;  // TX RF after XIT, as last commanded
    std::optional<int> m_heldCeilingPercent;
    double m_heldCeilingWatts = 0.0;
    [[nodiscard]] std::optional<double> driveCeilingWattsNow() const;
    void refreshDriveCeiling();
    void reportDriveCeiling();
    // Keyed, TUNE, the radio's own PTT, or the transmit tail still running.
    [[nodiscard]] bool transmittingForDriveCeiling() const noexcept;
    // Applies a raise or lift refreshDriveCeiling() deferred while transmitting.
    void applyOwedDriveCeiling();
    bool m_driveCeilingRaiseOwed = false;
    hl2::TxRoute m_txRoute = hl2::TxRoute::Ant;
    static constexpr int kRf1StartDrivePercent = 0;
    int m_rf1DrivePercent = kRf1StartDrivePercent;
    bool m_haveRestoredState = false;
    RestoredRadioState m_restoredState;
    QMap<QString, int> m_lnaDbByBand;
    QMap<QString, int> m_driveByBand;
    bool m_lnaSessionPin = false;
    int m_driveDefaultPercent = -1;
    QString m_currentBandKey;
    bool m_applyingBandMemory = false;
    QMap<QString, int> m_tuneByBand;
    int m_tuneDefaultPercent = -1;
    int m_tunePowerPercent = -1;
    bool recordTunePower(int percent);
    void applyTuneMemoryFor(const QString& bandKey);
    void seedConnectDrive();

    bool m_txFilterFromOperator = false;
    int m_txFilterLowHz = 300;
    int m_txFilterHighHz = 2700;
    int m_txPassbandSentLowHz = 300;
    int m_txPassbandSentHighHz = 2700;

    float m_txMicPeakMaxDbfs = -140.0f;

    bool m_txAudioClientLeveled = false;
    bool m_txAudioEngineGenerated = false;

    std::pair<int, int> effectiveTxPassband(const QString& mode) const;
    void pushTxPassband(const QString& mode);
    int m_lastFwdRaw = -1;

    static constexpr int kSliceLevelMeterBase = 100;
    static constexpr double kPaTempAlpha = 0.2;
    double m_paTempC = 0.0;
    bool   m_havePaTemp = false;

    static constexpr double kFwdPeakReleaseAlpha = 0.05;
    double m_fwdPeakWatts = 0.0;
    KeyedSwrGate m_swrGate;

    int m_keyedSwrGateClears = 0;
    quint64 m_swrPublicationEpoch = 0;
    quint64 m_sessionSwrForwardWindows = 0;
    quint64 m_sessionSwrGateClears = 0;

    int m_micLevel = hl2::kMicLevelDefaultPercent;
    hl2::MicSource m_micSource = hl2::MicSource::Pc;
    TxCoordinator::Context m_radioMicContext;
    std::unique_ptr<hl2::CodecMicResampler> m_codecMicResampler;
    bool m_codecMicResamplerPrimed = false;
    qint64 m_otherTxAudioMs = -1;
    bool m_hostMicHeld = false;
    void selectMicSource(hl2::MicSource source);
    void setCodecMicBoost(bool on);
    void pushCodecMicBoost();
    void onCodecMic(const std::vector<float>& mono48);

    int m_restoredMicLevel = -1;

    double m_alcGainDb = std::numeric_limits<double>::quiet_NaN();
    double m_alcPeakDbfs = std::numeric_limits<double>::quiet_NaN();
    double m_appliedMicGainLinear = std::numeric_limits<double>::quiet_NaN();

    double m_alcTargetPeak = 0.95;

    WdspChannel::TxVoiceStages m_txStagesWanted;

    static constexpr double kUsablePassbandFraction = 0.8;
    static constexpr float kMixCeiling = 1.0f;
    static constexpr float kMixLimit = 0.98855f;
    static constexpr float kMixReleaseSeconds = 0.1f;
    static constexpr float kMixReleasePerFrame = 1.0f - 1.0f / (kMixReleaseSeconds * 24000.0f);
    static constexpr float kMixAttenSnap = 1e-5f;
    static constexpr int kAudioPanCentre = 50;

    static constexpr int kLnaGainMinDb  = hl2::kLnaGainMinDb;
    static constexpr int kLnaGainMaxDb  = hl2::kLnaGainMaxDb;
    static constexpr int kLnaGainStepDb = hl2::kLnaGainStepDb;

    static constexpr int kTxAudioMaxHz = 12000;
};

}
