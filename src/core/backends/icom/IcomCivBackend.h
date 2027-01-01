#pragma once

#include <QHostAddress>
#include <QMap>

#include <QByteArray>
#include <QObject>
#include <QSet>
#include <QVariantMap>
#include <QString>
#include <QVariantList>
#include <QElapsedTimer>

#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <map>
#include <set>
#include <utility>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/RadioSettingsScope.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/SliceDelta.h"
#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomCivScheduler.h"
#include "core/backends/icom/IcomMeters.h"
#include "core/backends/icom/IcomMemoryCodec.h"
#include "core/backends/icom/IcomControls.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/icom/IcomNtpAccess.h"
#include "core/backends/icom/IcomScope.h"
#include "core/backends/icom/IcomSession.h"

class QHostInfo;
class QThread;
class QTimer;

namespace AetherSDR {
class Resampler;
}

namespace AetherSDR::icom {

class IcomCivBackend : public IRadioBackend {
    Q_OBJECT

public:
    enum class ScopeView { ScrollF, Center, Fixed };
    explicit IcomCivBackend(QObject* parent = nullptr);
    ~IcomCivBackend() override;

    [[nodiscard]] RadioCapabilities capabilities() const override;

    [[nodiscard]] bool ownsRxAudio() const override { return true; }

    void connectRadio(const RadioConnectRequest& request) override;
    void configureSettingsScope(const RadioSettingsScope& scope,
                                const RadioSerialIdentity& identity) override;
    void disconnectRadio() override;
    void disconnectRadio(const RadioDisconnectRequest& request) override;
    void retireReceiveData() override;
    [[nodiscard]] bool isConnected() const override;

    void setActiveSlice(int sliceId) override;
    bool createPanadapter() override;
    bool removePanadapter(const QString& panId) override;
    bool removeSlice(int sliceId) override;
    void setSliceFrequency(int sliceId, double hz) override;
    void requestSliceTune(int sliceId, const SliceTuneRequest& request) override;
    void setSliceMode(int sliceId, const QString& mode) override;
    void requestSliceFilter(int receiver, const SliceFilterRequest& request) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    void setSliceFilterPreset(int sliceId, int presetId) override;
    void setTxFilter(int lowHz, int highHz) override;
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    void setPanCenter(const QString& panId, double hz,
                      PanCenterIntent intent) override;
    void setPanBandwidth(const QString& panId, double hz) override;
    void setPanRfGain(const QString& panId, int gainDb) override;
    void setPanPreamp(const QString& panId, int step) override;
    void setPanAttenuator(const QString& panId, int step) override;
    void setPanScopeMode(const QString& panId, int index) override;
    void setSliceRxAntenna(int sliceId, const QString& antenna) override;
    ReceiveDispatch requestSliceDsp(int sliceId, const SliceDspRequest& request) override;
    ReceiveDispatch requestSliceControl(int sliceId, const SliceControlRequest& request) override;
    ReceiveDispatch requestTransmitControl(const TransmitControlRequest& request,
        TunePowerContext context = TunePowerContext::Deferred) override;
    ReceiveDispatch requestSliceAudio(int sliceId, const SliceAudioRequest& request) override;
    ReceiveDispatch requestSliceSquelch(int sliceId, const SliceSquelchRequest& request) override;
    ReceiveDispatch requestSliceRxAntenna(int sliceId, const QString& antenna) override;
    ReceiveDispatch requestSliceLock(int sliceId, bool locked) override;
    void setRadioDialLock(bool locked) override;
    void setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setTxPower(int percent) override;
    void setTunePower(int percent) override;
    QString sendCwText(const QString& text, const TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    ReceiveDispatch requestCwTextControl(const CwTextRequest& request,
        const TxCoordinator::Command& command, const RadioControlFence& current,
        const CwTextCompletion& completion = {}) override;
    void abortCwText(const TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setCwSpeed(int wpm) override;
    void setCwPitch(int hz) override;
    void setCwBreakIn(bool on) override;
    void setSpeechProcessor(bool on, int level) override;
    void setMicGain(int gainPercent) override;
    void setTxAudioMonitor(bool on) override;
    void setTxMonitor(bool on, int level) override;
    void setSliceNoiseReduction(int sliceId, bool on, int level) override;
    void setSliceNoiseBlanker(int sliceId, AetherSDR::NoiseBlankerKind kind,
                              int level, AetherSDR::NoiseBlankerFill fill) override;
    void setSliceAutoNotch(int sliceId, bool on) override;
    void setSliceManualNotch(int sliceId, bool on, int position) override;
    void setSliceSquelch(int sliceId, bool on, int level) override;
    void setSliceAudioGain(int sliceId, int gainPercent) override;
    void setSliceFmToneMode(int sliceId, const QString& mode) override;
    void setSliceFmToneValue(int sliceId, double hz) override;
    void setSliceFmToneRxValue(int sliceId, double hz) override;
    void setSliceFmDtcs(int sliceId, int code, bool txReverse,
                        bool rxReverse) override;
    void setSliceRepeaterOffsetDir(int sliceId, const QString& direction) override;
    void setSliceFmRepeaterOffset(int sliceId, double hz) override;
    bool applyMemoryRecallDetails(const MemoryRecallDetails& details) override;
    void refreshMemories(const QString& group) override;
    void setTransmitFrequencyCheck(bool on) override;
    void setVox(bool on, int level, int delayMs) override;
    void setAtu(bool start, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setSliceRitEnabled(int sliceId, bool on) override;
    void setSliceXitEnabled(int sliceId, bool on) override;
    void setSliceRitOffset(int sliceId, int hz) override;
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       TxAudioSource source,
                       const TxCoordinator::Context& context) override;
    int finishTxAudio(const TxCoordinator::Context& context) override;
    void invokeExtension(const QString& ns, const QString& verb, quint64 requestId,
                         const QVariant& arg = {}) override;

    [[nodiscard]] HealthSnapshot healthSnapshot() const override;

    [[nodiscard]] QVariantList controlMap() const;
    [[nodiscard]] QVariantMap profileMap() const;
    [[nodiscard]] QVariantMap repeaterStateMap() const;
    [[nodiscard]] QVariantList meterMap() const;
    [[nodiscard]] QVariantMap controlScrub(const QString& filter);
    bool scrubDrive(const icom::ControlSpec& spec);
    [[nodiscard]] LinkStats linkStats() const override;

    void setMeterVisible(MeterId id, bool visible);

    [[nodiscard]] const IcomModel& model() const noexcept { return *m_model; }

private slots:
    void onSessionConnected(const QString& deviceName);
    void onSessionDisconnected(const QString& reason);
    void onCivFrame(const AetherSDR::icom::CivFrame& frame,
                    std::uint64_t sessionGeneration);
    void onAudio(const std::vector<float>& mono);
    void onMeterTick();
    void onLinkTick();
    void onTuneAudioTick();

private:
    friend struct IcomCivBackendTestAccess;

    void sendDisconnectSafetyWrites(bool abortCw);
    void resetDpdState();
    void startSession(const IcomSession::Params& params, std::uint64_t sessionGeneration,
                      std::unique_ptr<IcomSession> session = std::make_unique<IcomSession>());
    void stopAndDestroySession();
    void cancelPendingHostLookup();
    void refreshAntennaReplayPermits(qint64 now);
    [[nodiscard]] bool shouldMuteTxSpeaker(qint64 now) const noexcept;
    [[nodiscard]] int pttPollIntervalMs(qint64 now) const noexcept;
    void publishBasicFmToneMode();
    void clearConfirmedEnableGuard(const std::string& key);
    [[nodiscard]] static bool isTxPermittedRead(const CivFrame& parsed) noexcept;
    [[nodiscard]] static bool confirmsCivOpen(const CivFrame& frame) noexcept;
    void sendStandbyCiv(const std::vector<std::uint8_t>& frame);
    void handleStandbyCivFrame(const CivFrame& frame);
    void finishStandbyDisconnect(const QString& message);

    void queueTuneAudioFrame();
    [[nodiscard]] int stopTuneProducer();
    void writeTxPowerLevel(int percent);
    [[nodiscard]] bool txAudioGateOpen() const;
    void reassertPanPreampWireStep(int step);
    void queueFrontEndInterlockRead(const std::vector<std::uint8_t>& read);
    [[nodiscard]] bool tunerSupported() const;
    bool sendTunerCommandIfSupported(bool start, const TxCoordinator::Operation& operation,
                                     const TxCoordinator::Completion& completion);
    bool queueTunerReadIfSupported(std::uint8_t address,
                                   IcomCivScheduler::Priority priority);
    void publishCapabilities();
    void publishIdentity(const QHostAddress& peer = {});
    void publishScopeDbmRange();
    void startNtpAccess(qint64 now);
    void publishNtpAccessResult(std::uint8_t result);
    [[nodiscard]] bool expireNtpAccess(qint64 now);
    QString currentNeutralMode() const;
    static std::string filterMode(CivMode mode, bool data);
    QString currentLadderMode() const;
    struct FilterCapabilitiesKey {
        std::string ladder;
        int preset;
        int widthHz;
        bool operator==(const FilterCapabilitiesKey&) const = default;
    };
    FilterCapabilitiesKey filterCapabilitiesKey() const;
    std::optional<FilterCapabilitiesKey> m_publishedFilterKey;
    void requestPassbandState();

    [[nodiscard]] std::pair<int, int> currentPassbandHz() const;

    [[nodiscard]] bool passbandWidthIsCurrent() const;

    using ModeFilterReport = SliceDelta::ModeFilterReport;
    void publishPassband(ModeFilterReport report);

    [[nodiscard]] int activeTxBandwidthItem() const;

    void publishModeState(ModeFilterReport report = ModeFilterReport::ModeOnly);
    void publishModeList();
    void publishMeterDefs();
    void clearForwardPower();
    void updateSessionTxLowLatencyMode();
    void resetReceiveMeterLeases(bool active);
    void ensureReceiveMeterLeases();
    [[nodiscard]] bool shouldBatchTxTriplet(MeterId id) const noexcept;
    [[nodiscard]] bool txTripletComplete() const noexcept;
    void markTxTripletSettled(MeterId id);
    void stageTxTripletMeter(MeterId id, double value);
    void flushTxTripletBatch();
    void discardTxTripletBatch();
    bool refuseKeyingInReceiveOnlyMode();
    void sendUserCommand(const std::vector<std::uint8_t>& frame,
                         const std::optional<TxCoordinator::Command>& command = {},
                         std::optional<int> requiredTxReceiver = {});
    void applyKeying(bool key, const std::optional<TxCoordinator::Command>& command);
    void queueRead(const std::vector<std::uint8_t>& frame, const std::string& key,
                   IcomCivScheduler::Priority priority, qint64 notBeforeMs = 0,
                   std::vector<std::uint8_t> replyDataPrefix = {}, bool coalesce = true);
    void queueWrite(const std::vector<std::uint8_t>& frame, const std::string& key,
                    IcomCivScheduler::Priority priority, bool supersedes = true,
                    bool coalesce = true, const std::optional<TxCoordinator::Command>& command = {},
                    std::optional<int> requiredTxReceiver = {});
    void queueEmergencyWriteNoReply(const std::vector<std::uint8_t>& frame,
                                    const std::string& key);
    void pumpCiv(qint64 nowMs);
    void scheduleFrequencyRestore();
    [[nodiscard]] qint64 nowMs() const;
    [[nodiscard]] bool canScrubFrequency() const;
    [[nodiscard]] std::string semanticKey(std::span<const std::uint8_t> frame) const;
    [[nodiscard]] std::optional<std::vector<std::uint8_t>>
        confirmationFor(std::span<const std::uint8_t> frame) const;
    [[nodiscard]] QVariantMap schedulerDiagnostics(std::size_t traceLimit = 128,
                                                   bool withValues = true) const;
    void confirmState(const QString& key, const QVariant& value,
                      bool accepted = true);
    [[nodiscard]] QVariantMap stateFreshness(bool withValues = true) const;
    [[nodiscard]] QVariantList schedulerTransactionTrace(
        std::size_t limit = 32) const;
    [[nodiscard]] QVariantMap incidentSnapshot(const QString& kind,
                                               const QString& reason) const;
    void recordIncident(const QString& kind, const QString& reason);
    enum class SchedulerWaiterOutcome : std::uint8_t {
        Completed,
        TimedOut,
        Failed,
        Cancelled,
    };
    void serviceSchedulerWaiters(qint64 nowMs,
                                 std::optional<SchedulerWaiterOutcome> terminal = std::nullopt,
                                 std::optional<QVariantMap> diagnosticSnapshot = std::nullopt);
    void terminateScheduler(IcomCivScheduler::TerminalOutcome requestOutcome,
                            SchedulerWaiterOutcome waiterOutcome);
    void applyScopeStartup();
    void handleKeyerMemoryFrame(const CivFrame& frame);
    void sendConnectReadBurst();
    int queueMemorySnapshot(const MemoryProfile& profile, int selectedGroup);
    void processMemoryRefreshRetries();
    void finishMemoryRefresh(bool success);
    void finishMemoryRefreshWhenDrained(quint64 generation);
    void updateReadPipelineWidth();
    void publishExtendedRepeaterState();
    bool adoptCivIdentity(std::uint8_t address, std::uint8_t modelId);
    void publishModelControls();
    void publishPreampControls();
    void publishAttenuatorControls();
    void requestCivIdentity(std::uint64_t sessionGeneration);
    [[nodiscard]] int sliceId() const noexcept { return 0; }
    [[nodiscard]] QString panId() const { return QStringLiteral("0"); }

    bool hasDualReceivers() const;
    [[nodiscard]] bool dualTxReceiverReady() const;
    bool hasSelectedBandDualwatch() const;
    void pollSelectedBandRadio();
    bool selectedBandCommandAllowed(const CivFrame& frame, bool writing) const;
    bool validSelectedBandReply(const CivFrame& frame) const;
    std::optional<std::uint8_t> m_selectedBand;
    std::optional<std::uint8_t> m_confirmedScopeSource;
    bool m_ic7110RegionMismatchWarned = false;
    std::optional<bool> m_scopeEnabled;
    std::optional<bool> m_scopeOutputEnabled;
    bool m_mainModeConfirmed = false;
    struct MainVfoEdit {
        qint64 deadlineMs;
        std::optional<CivMode> mode;
        bool data = false;
        int filter = 0;
    };
    std::optional<MainVfoEdit> m_pendingMainVfoEdit;
    void requestMainVfoEdit(std::optional<CivMode> mode, bool data, int filter);
    bool refuseDeferredSubControl(int receiver);
    void initializeDualReceivers();
    void initialiseDualScopeMode(int receiver, ScopeMode reported);
    void sendDualConnectReadBurst();
    void pollDualReceivers();
    void handleDualTransceiveFrame(const CivFrame& frame);
    void queueDualTransceiveReads(bool frequency, bool mode, bool bothReceivers, qint64 now);
    void scheduleDualTransceiveTrailingRead(bool frequency, bool mode);
    void flushDualTransceiveTrailingRead();
    void applyDualReceiverFrequency(int receiver, std::uint64_t reported,
                                    bool fromAddressedReadback);
    void resetDualTransceiveState();
    void publishDualReceiverControls(int receiver);
    void warnScopeRejection(const ScopeDecoder& decoder);
    bool handleDualReceiverFrame(const CivFrame& frame);
    void publishDualReceiver(int receiver, ModeFilterReport report = ModeFilterReport::Snapshot);
    void pollDualAntennas(qint64 now);
    bool handleDualAntennaFrame(const CivFrame& frame);
    void publishDualAntenna(int receiver);
    ReceiveDispatch requestDualAntenna(int receiver, const QString& name, bool transmit);
    bool antennaWritesAllowed(qint64 now) const;
    bool antennaReceiverAllowed(std::optional<int> requiredTxReceiver) const;
    bool antennaSelectionAvailable(AntennaSelection selection) const;
    bool rxAntennaAvailable(std::uint8_t port) const;
    void syncDualTransmit();
    void refreshDpdForTxContext();
    void writeDualMode(int receiver, CivMode mode, std::uint8_t data, int filter,
                       bool completeRecall = false);
    std::vector<std::uint8_t> receiverCommand(const std::vector<std::uint8_t>& frame,
                                               std::uint8_t receiver = 0) const;
    void requestDualPassband(int receiver);
    void invalidateDualPassband(int receiver);
    bool handleDualPassband(const CivFrame& frame);
    std::optional<ModulationProfile> currentModulationProfile() const;
    void onDualAudio(const std::vector<float>& interleaved);
    void publishDualPan(int receiver);
    void settleDualPanLifecycle();
    void requestDualScopeWindow(int receiver, double centerHz, double widthHz);
    void flushDualScopeWindow(int receiver);
    bool restoreDualScopePresetsConfirmed();
    bool handleDualScopePreset(const CivFrame& frame);
    struct ScopeEdgeOnWire {
        ScopeEdgeWindow window;
        qint64 answeredByMs = 0;
    };
    static void noteSweepOnWire(std::vector<ScopeEdgeOnWire>& onWire, std::int64_t startHz,
                                std::int64_t endHz, std::int64_t toleranceHz, qint64 nowMs);
    [[nodiscard]] static bool earlierWriteOnWire(const std::vector<ScopeEdgeOnWire>& onWire,
                                                 const ScopeEdgeWindow& target);
    void noteScopeEdgeDispatched(const IcomCivScheduler::Dispatch& dispatch, qint64 nowMs);
    struct ReceiverState {
        std::uint64_t frequencyHz = 0;
        std::optional<std::uint64_t> commandedFrequencyHz;
        std::uint64_t freqReadDispatchedGen = 0;
        std::uint64_t lastTransceiveAppliedGen = 0;
        std::uint64_t lastProbeChangedEpoch = 0;
        CivMode mode = CivMode::Usb;
        std::uint8_t data = 0;
        int filter = 1;
        bool modeKnown = false;
        std::optional<AntennaSelection> antenna;
        std::optional<CivMode> pendingMode;
        std::array<int, 3> slotWidths{};
        int widthHz = 0;
        int pbtInner = kPbtCentreCode;
        int pbtOuter = kPbtCentreCode;
        qint64 nextPassbandReadMs = 0;
        int monitorPan = 50;
        bool monitorMute = false;
        ScopeDecoder scope{ScopeGeometry{}};
        ScopeCalibration calibration;
        std::int64_t centerHz = 0;
        std::int64_t spanHz = 0;
        ScopeMode scopeMode = ScopeMode::Centre;
        std::uint64_t scopeFrames = 0;
        qint64 lastScopeAtMs = 0;
        std::uint64_t audioFrames = 0;
        double audioRms = 0.0;
        bool visible = false;
        bool viewInitialized = false;
        bool scopeModeInitialized = false;
        int edgeSlot = 0;
        int borrowedSlot = 0;
        int originalSlot = 0;
        std::optional<ScopeEdgeWindow> windowTarget;
        int windowRange = 0;
        std::optional<double> pendingCenterHz;
        qint64 lastWindowWriteMs = -200;
        bool windowFlushScheduled = false;
        std::uint64_t windowEpoch = 0;
        qint64 windowHoldUntilMs = 0;
        std::vector<ScopeEdgeOnWire> edgesOnWire;
        qint64 blankSweepUntilMs = 0;
        std::optional<int> afGainPercent;
        int rfGainPercent = 0;
        int squelchPercent = 0;
        bool squelchOn = false;
        bool squelchOnAtZero = false;
        int preampStep = 0;
        int attenStep = 0;
        QString agcMode = QStringLiteral("med");
        int nrEnableConfirmed = -1;
        int nrLevelPercent = 0;
        int nbEnableConfirmed = -1;
        int nbLevelPercent = 0;
        int anfEnableConfirmed = -1;
        int mnEnableConfirmed = -1;
        int notchPosPercent = 50;
        std::optional<bool> repeaterToneOn;
        std::optional<bool> repeaterTsqlOn;
        QString basicTsqlRequestedMode;
        std::optional<double> repeaterToneHz;
        std::optional<double> repeaterRxToneHz;
        std::unique_ptr<Resampler> audio;
    };
    std::array<ReceiverState, 2> m_receivers;
    std::array<int, 4> m_antennaConnectorModes{{1, -1, -1, -1}};
    int m_rxAntennaConnectorMode = -1;
    std::optional<qint64> m_lastDualAntennaPoll;
    std::optional<qint64> m_lastAntennaSettingsPoll;
    bool m_dualInitialized = false;
    std::optional<bool> m_dualSplit;
    std::optional<int> m_dualRequestedTxReceiver;
    struct CwRoute {};
    std::shared_ptr<CwRoute> m_dualCwRoute;
    std::optional<std::uint64_t> m_dualTxFrequencyHz;
    std::array<int, 4> m_dualModInputs{{-1, -1, -1, -1}};
    std::optional<bool> m_dualWatch;
    int m_dualTxReceiver = 0;
    int m_dualFocus = 0;
    bool m_dualPanOpening = false;
    bool m_dualPanWatchRequested = false;
    bool m_dualPanClosing = false;
    bool m_dualWatchOwned = false;
    bool m_dualPanHasOpened = false;
    int m_dualMainMonitorPan = 0;
    std::uint64_t m_dualPaneEpoch = 0;
    using ScopePresetKey = std::pair<int, int>;
    std::map<ScopePresetKey, ScopeEdgeWindow> m_dualSavedPresets;
    std::map<ScopePresetKey, ScopeEdgeWindow> m_dualWrittenPresets;
    std::set<ScopePresetKey> m_dualPresetReads;
    std::map<ScopePresetKey, ScopeEdgeWindow> m_dualObservedPresets;
    std::map<ScopePresetKey, ScopeEdgeWindow> m_dualRestoreExpected;
    std::array<int, 2> m_dualRestoreSlots{};
    bool m_dualRestoring = false;
    int m_lanOutput = -1;
    static constexpr qint64 kLanOutputReadTimeoutMs = 5000;
    std::optional<qint64> m_lanOutputReadStartedAt;
    bool m_lanOutputUnknownWarned = false;
    std::optional<qint64> m_lastScopeRejectionWarningAt;

    std::unique_ptr<QThread> m_sessionThread;
    std::unique_ptr<IcomSession> m_session;
    using HostReply = std::function<void(const QHostInfo&)>;
    std::function<int(const QString&, HostReply)> m_lookupHost;
    std::function<void(int)> m_abortHostLookup;
    int m_pendingHostLookupId = -1;
    std::uint64_t m_sessionGeneration = 0;
    struct AntennaReplayPermit {
        std::uint64_t sequence = 0;
        std::optional<int> requiredTxReceiver;
        std::shared_ptr<std::atomic<bool>> allowed;
    };
    std::vector<AntennaReplayPermit> m_antennaReplayPermits;
    const IcomModel* m_model = nullptr;
    std::string m_ic7110Market;

    struct ConfirmedState {
        QVariant value;
        qint64 atMs = -1;
        std::uint64_t session = 0;
        std::uint64_t context = 0;
        bool pending = false;
        bool accepted = false;
    };
    QString m_diagnosticInstanceId;
    QMap<QString, ConfirmedState> m_confirmedState;
    std::uint64_t m_stateContext = 0;

    bool m_civAddressPinned = false;
    std::uint8_t m_civSeedAddress = 0;
    std::uint8_t m_civReported = 0;
    std::uint8_t m_civModelId = 0;
    bool m_civAmbiguous = false;
    bool m_civUnexpectedResponderWarned = false;
    int m_civDetectAttempts = 0;
    bool m_wakeOnConnect = false;
    bool m_waitingForWake = false;
    uint m_wakeModelId = 0;
    enum class StandbyPhase { Idle, ReadSetting, CheckReceive, ConfirmReceive, AwaitAck, Finishing };
    StandbyPhase m_standbyPhase = StandbyPhase::Idle;
    bool m_standbyPowerSent = false;
    QString m_standbyOutcome;
    struct PendingMemorySlot {
        int group = -1;
        int channel = 0;
        int attempts = 0;
        bool exhausted = false;
    };
    bool m_memoryRefreshActive = false;
    quint64 m_memoryRefreshGeneration = 0;
    QSet<int> m_memoryRefreshReplies;
    int m_memoryRefreshTotal = 0;
    std::unordered_map<std::string, PendingMemorySlot> m_memoryPendingSlots;
    std::uint64_t m_memoryLastEventId = 0;
    static constexpr int kMaxMemoryReadAttempts = 3;
    bool m_connectHydrating = false;
    qint64 m_connectHydrateUntilMs = 0;
    static constexpr qint64 kConnectHydrateMaxMs = 4000;
    QTimer* m_civPaceTimer = nullptr;
    QTimer* m_dualTransceiveTrailingTimer = nullptr;
    QTimer* m_civDetectTimer = nullptr;
    static constexpr int kCivDetectIntervalMs = 1000;
    // Covers slow CI-V serial-pipe readiness on fast WAN reconnects (~6 s on
    // IC-7851) and aligns with the 10-15 s normal command-readiness window.
    static constexpr int kCivDetectMaxAttempts = 15;
    static constexpr int kCivDetectWakeMaxAttempts = 20;
    bool m_scopeStarted = false;

    ScopeDecoder m_scope;
    ScopeCalibration m_scopeCal;
    MeterPoller m_meters;
    IcomCivScheduler m_civScheduler;
    QElapsedTimer m_clock;
    std::optional<qint64> m_nowMsForTest;

    std::unique_ptr<Resampler> m_rxResampler;
    std::unique_ptr<Resampler> m_txResampler;
    TxCoordinator::Context m_txAudioContext;
    TxCoordinator::Context m_tuneContext;
    TxAudioSource m_lastTxAudioSource = TxAudioSource::Microphone;
    int m_txResamplerFromHz = 0;
    int m_txResamplerToHz = 0;
    static constexpr int kRadioAudioRateHz  = 48000;
    static constexpr int kLowBandwidthAudioRateHz = 16000;
    int m_audioRateHz = kRadioAudioRateHz;
    static constexpr int kEngineAudioRateHz = 24000;

    QTimer* m_meterTimer = nullptr;
    QTimer* m_linkTimer = nullptr;
    QTimer* m_tuneTimer = nullptr;
    QTimer* m_txTripletFlushTimer = nullptr;

    struct PendingTxTriplet {
        std::optional<double> power;
        std::optional<double> swr;
        std::optional<double> alc;
        bool powerSettled = false;
        bool swrSettled = false;
        bool alcSettled = false;
        [[nodiscard]] bool empty() const noexcept
        {
            return !power && !swr && !alc;
        }
        void clear() noexcept
        {
            power.reset();
            swr.reset();
            alc.reset();
            powerSettled = false;
            swrSettled = false;
            alcSettled = false;
        }
    };
    static constexpr int kTxTripletFlushFallbackMs = 55;
    PendingTxTriplet m_txTripletPending;
    std::shared_ptr<ReceiveDataEpoch> m_receiveSessionEpoch;
    std::array<std::shared_ptr<ReceiveDataEpoch>, 9> m_meterDefinitionEpochs{};

    QString m_deviceName;
    QString m_memoryImportSource;
    std::uint64_t m_frequencyHz = 0;
    std::uint64_t m_tuneEpoch = 0;
    CivMode m_mode = CivMode::Usb;
    bool m_dataMode = false;
    bool m_connected = false;
    bool m_keyed = false;
    TxCoordinator::Operation m_lastTxOperation;
    bool m_transmitFrequencyCheck = false;
    bool m_xfcReleaseRequired = false;
    bool m_tunerStatusPending = false;
    bool m_tunerStartRefused = false;
    bool m_tunerCycleRunning = false; // the last status read was 02
    int m_tunerPollsToSkip = 0;
    std::optional<bool> m_pendingPttIntent;
    qint64 m_pendingPttAnchorMs = 0;
    qint64 m_pendingPttUntilMs = 0;
    bool m_pttIncidentReported = false;
    bool m_overflow = false;
    double m_vdVolts = 0.0;
    double m_idAmps = 0.0;
    int m_txPowerPercent = 0;
    std::int64_t m_lastPttPollMs = 0;
    static constexpr int kPttPollMs = 250;
    static constexpr int kPttFastKeyOnPollMs = 100;
    static constexpr int kPttFastKeyOnWindowMs = 1500;
    static constexpr int kPttFastKeyOffPollMs = 60;
    static constexpr int kPttFastKeyOffWindowMs = 300;
    static constexpr qint64 kInteractiveQuietWindowMs = 350;
    static constexpr qint64 kTxMoniTailMs = 400;
    static constexpr qint64 kTransceiveActiveWindowMs = 30'000;
    static constexpr int kTransceiveBackoffSeconds = 12;
    static constexpr qint64 kDualTransceiveMinIntervalMs = 50;
    static constexpr qint64 kDualTransceiveConfirmIntervalMs = 250;
    static constexpr qint64 kDualTransceiveTrailingMs = 80;
    static constexpr qint64 kDualTransceiveLockExpiryMs = 1500;
    static constexpr qint64 kDualTransceiveQuietMs = 250;
    static constexpr qint64 kDualTrackingHoldMs = 2000;
    static constexpr std::uint64_t kDualTransceiveMaxStepHz = 200'000;
    static constexpr std::size_t kDualRecentTransceiveMax = 64;
    qint64 m_txSpeakerMuteUntilMs = 0;
    bool m_monitorConfirmedOff = false;
    qint64 m_lastTransceiveAtMs = -1;
    std::optional<qint64> m_lastDualTransceiveFreqPollMs;
    std::optional<qint64> m_lastDualTransceiveModePollMs;
    std::optional<int> m_dualSelectedReceiver;
    std::optional<int> m_dualTransceiveReceiver;
    std::optional<qint64> m_dualTransceiveLastFreqAtMs;
    std::uint64_t m_dualTransceiveFreqGen = 0;
    std::uint64_t m_dualTransceiveProbeEpoch = 0;
    std::optional<qint64> m_dualTrackingDetectedUntilMs;
    bool m_dualTransceiveTrailingFreq = false;
    bool m_dualTransceiveTrailingMode = false;
    struct DualTransceiveSample {
        std::uint64_t gen = 0;
        std::uint64_t frequencyHz = 0;
    };
    std::deque<DualTransceiveSample> m_dualRecentTransceiveFreqs;
    std::optional<CivMode> m_pendingMode;
    bool m_pendingModeData = false;
    int m_dualControlPollPhase = 0;
    int m_nrEnableSent = -1;
    int m_nbEnableSent = -1;
    int m_anfEnableSent = -1;
    int m_mnEnableSent = -1;

    int m_filter = 1;

    int m_ifWidthHz = 0;

    CivMode m_ifWidthMode = CivMode::Usb;
    bool    m_ifWidthData = false;
    int     m_ifWidthSlot = 0;

    int m_pbtInner = kPbtCentreCode;
    int m_pbtOuter = kPbtCentreCode;

    int m_txBandwidthSlot = -1;
    int m_txFilterLowHz = 0;
    int m_txFilterHighHz = 0;

    int     m_rfGainPercent = 0;
    int     m_preampStep = 0;
    int     m_attenStep = 0;
    int     m_nrLevelPercent = 0;
    int     m_nbLevelPercent = 0;
    int     m_notchPosPercent = 50;
    int     m_squelchPercent = 0;
    bool    m_squelchOnAtZero = false;
    bool    m_squelchOn = false;
    int     m_micGainPercent = 0;
    int     m_compLevel = 0;
    bool    m_compEnable = false;
    bool    m_monitorOn = false;
    int     m_monitorLevelPercent = 0;
    QString m_agcMode = QStringLiteral("med");
    int     m_afGainPercent = 0;
    bool    m_voxOn = false;
    int     m_voxLevelPercent = 0;
    int     m_voxDelayMs = 0;
    int     m_voxEnableSent = -1;
    int     m_monitorSent = -1;
    bool    m_ritOn = false;
    bool    m_xitOn = false;
    int     m_ritOffsetHz = 0;
    std::optional<bool> m_repeaterToneOn;
    std::optional<bool> m_repeaterTsqlOn;
    QString m_basicTsqlRequestedMode;
    std::optional<double> m_repeaterToneHz;
    std::optional<icom::RepeaterOffsetDirection> m_repeaterOffsetDirection;
    bool m_duplexReadReportsShift{false};
    std::optional<int> m_repeaterOffsetHz;
    std::optional<std::uint8_t> m_repeaterAccess;
    std::optional<double> m_repeaterRxToneHz;
    std::optional<int> m_repeaterDtcsCode;
    std::optional<bool> m_repeaterDtcsTxReverse;
    std::optional<bool> m_repeaterDtcsRxReverse;
    std::optional<std::uint64_t> m_repeaterTxFrequencyHz;
    int     m_controlPollPhase = 0;
    // Ticks while keyed or tuning; RF power is read on every third.
    int m_txPowerPollPhase{0};
    bool    m_rxAntennaExternal = false;
    std::optional<bool> m_radioDialLocked;
    enum class DpdSupportState : std::uint8_t {
        Unknown,
        Confirmed,
        Unavailable,
    };
    DpdSupportState m_dpdSupport = DpdSupportState::Unknown;
    std::optional<bool> m_dpdEnabled;
    std::optional<bool> m_dpdRequested;
    qint64 m_dpdConfirmedAtMs = -1;
    struct DpdTxContext {
        std::uint64_t frequencyHz = 0;
        CivMode mode = CivMode::Usb;
        std::uint8_t data = 0;
        bool operator==(const DpdTxContext&) const = default;
    };
    std::optional<DpdTxContext> m_dpdTxContext;
    int     m_gpsSource = -1;
    bool    m_gpsPositionValid = false;
    IcomNtpAccess m_ntpAccess;

    bool m_tuning = false;
    int m_cwBreakInMode = 1;
    int m_preTuneTxPowerPercent = -1;
    TxCoordinator::Operation m_tuneOperation;
    double m_tunePhase = 0.0;
    static constexpr double kTuneToneHz = 1500.0;
    static constexpr int kTuneToneFrameMs = 20;
    static constexpr float kTuneToneAmplitude = 0.5f;

    struct ModInputWrite {
        enum class Kind { Setup, Manual, Restore };
        struct Permit {
            enum class State { Waiting, Sent, Revoked };
            std::atomic<State> state{State::Waiting};
            qint64 deadline = 0;

            [[nodiscard]] bool admit() noexcept;
            [[nodiscard]] State revoke() noexcept;
        };

        Kind kind;
        int value;
        std::string key;
        bool dispatched = false;
        bool awaitingAck = false;
        std::shared_ptr<Permit> permit{};
    };
    struct ModInputSlot {
        int currentValue = -1;
        std::optional<int> latchOriginalValue;
        bool autoAttempted = false;
        bool owned = false;
        std::optional<ModInputWrite> pending;
    };
    RadioSettingsScope m_settingsScope;
    bool m_autoModInputEnabled = true;
    std::optional<qint64> m_modIdleConfirmedAtMs;
    bool m_modRestoring = false;
    bool m_linkLostDuringRestore = false;
    QString m_unrestoredModWarning;   // repeated as the last disconnect message
    std::optional<int> m_modRestoreReadingSlot;
    std::optional<int> m_modRestoreCheckedSlot;
    std::array<ModInputSlot, 4> m_modSlots{};
    std::array<std::optional<int>, 4> m_modRestoreExpected{};
    QSet<int> m_modRestoreFailedSlots;
    static constexpr qint64 kModRestoreTimeoutMs = 4000;
    static constexpr qint64 kModRestorePttRepollMs = 100;
    static constexpr qint64 kModIdleFreshMs = 2000;

    int m_dataOffModInput = -1;
    int m_dataModInput    = -1;
    int m_usbModLevelPercent = -1;
    int m_accessoryModLevelPercent = -1;
    int m_networkModLevelPercent = -1;
    bool m_micGainReported = false;
    std::optional<bool> m_pcAudioEnabled;
    QString m_lastModInputWarning;
    [[nodiscard]] bool transmitterConfirmedIdle(qint64 now) const noexcept;
    [[nodiscard]] qint64 modIdleFreshMs() const noexcept;
    [[nodiscard]] bool autoModInputEligible(int slotIndex) const noexcept;
    [[nodiscard]] int modInputItemForSlot(const ModulationProfile& mod, int slotIndex) const noexcept;
    [[nodiscard]] QString modInputSlotName(int slotIndex) const;
    [[nodiscard]] static QString modInputChoiceName(const ModulationProfile& mod, int value);
    [[nodiscard]] QString modInputRecoveryHint() const;
    [[nodiscard]] bool hasOwnedModInputsToRestore() const noexcept;
    void resetModInputSessionState();
    void queueModInputWrite(ModInputSlot& slot, ModInputWrite::Kind kind, int item, int value);
    void refreshModInputWrites(qint64 now, bool cancelAll = false);
    [[nodiscard]] std::function<bool()> dispatchModInputWrite(const std::string& key, qint64 now);
    void maybeRunAutoModInputSetup();
    void handleModInputReply(int slotIndex, std::uint8_t reported,
                             IcomCivScheduler::Observation observation);
    void handleModInputAckOrRefusal(const std::string& completedKey, bool accepted);
    void queueNextModRestoreRead(qint64 now);
    void warnUnrestoredModInputs(const QString& reason, const QStringList& slotNames = {});
    bool restoreModInputsConfirmed();
    void emitFinalDisconnectStatus(const QString& outcome);
    void checkModInput();
    void publishPhoneModulationLevel();

    std::int64_t m_scopeCentreHz = 0;
    std::int64_t m_scopeSpanHz = 0;

    [[nodiscard]] bool scopeModesOffered() const;
    [[nodiscard]] bool scopeWindowIsEdgeDriven() const;
    [[nodiscard]] bool scopeViewUsesEdgeSlot() const;
    [[nodiscard]] std::span<const ScopeEdgeRange> scopeEdgeRanges() const;
    [[nodiscard]] std::optional<ScopeEdgeRange> scopeEdgeRangeAt(std::uint64_t hz) const;
    [[nodiscard]] std::optional<ScopeEdgeWindow> scopeShownWindow() const;
    [[nodiscard]] std::optional<ScopeEdgeRange> scopeShownRange() const;
    [[nodiscard]] bool subScopeOutsideRange(const ScopeEdgeRange& range) const;
    [[nodiscard]] std::uint64_t scopeVfoHz() const;
    [[nodiscard]] double scopeDragCentre(double requestedHz, double widthHz) const;
    [[nodiscard]] bool scopeModeChangeInFlight() const;
    void putBackScopeView();
    [[nodiscard]] int scopeEdgeSlot() const;
    void publishScopeModes();
    void noteSweepScopeMode(ScopeMode mode);
    void requestScopeEdgeWindow(double centreHz, double widthHz, const char* why,
                                std::optional<ScopeEdgeRange> range = std::nullopt);
    void flushScopeEdgeWrite();
    void applyPendingScopeCentre();
    void writeScopeEdgeWindow(int rangeNumber, const ScopeEdgeWindow& w);
    void handleScopeReply(const CivFrame& frame);
    void handleScopeRefusal(const std::string& key);
    void resetScopeEdgeState();
    void selectScopeEdgeSlot(IcomCivScheduler::Priority priority);
    void onScopeVfoMoved(std::uint64_t previousHz, std::uint64_t hz);
    void onScopeSelectorChanged(std::uint8_t selector);
    void noteCommandedTune(std::uint64_t hz);
    [[nodiscard]] bool wasCommandedTune(std::uint64_t hz) const;

    ScopeView m_scopeView = ScopeView::ScrollF;
    bool m_scopeInitPending = false;
    void initialiseScopeMode(ScopeMode reported);
    void queueScopeStartupReads();
    void publishReportedScopeMode();
    [[nodiscard]] PanZoomPlacement zoomPlacement() const;
    void publishZoomPlacement(bool force = false);
    std::optional<PanZoomPlacement> m_zoomPlacementPublished;
    std::optional<bool> m_viewHoldPublished;
    std::optional<ScopeMode> m_scopeReportedMode;
    int m_scopePublishedModeIndex = -2;
    qint64 m_scopeModeRequestedAtMs = 0;
    int m_scopeEdgeNumber = 0;
    std::int64_t m_scopeLowerHz = 0;
    std::int64_t m_scopeUpperHz = 0;
    std::optional<ScopeEdgeWindow> m_scopeEdgeTarget;
    std::optional<ScopeEdgeWindow> m_scopeEdgeWritten;
    int m_scopeEdgeTargetRange = 0;
    int m_scopeEdgeWrittenRange = 0;
    qint64 m_scopeEdgeHoldUntilMs = 0;
    std::vector<ScopeEdgeOnWire> m_scopeEdgesOnWire;
    std::optional<qint64> m_scopeLastEdgeWriteMs;
    qint64 m_scopeBlankSweepUntilMs = 0;
    QTimer* m_scopeEdgeWriteTimer = nullptr;
    bool m_scopeEnsureVfoVisible = false;
    bool m_scopeScrollRefused = false;
    std::uint8_t m_scopeSelector = 0;
    std::optional<qint64> m_scopeSelectorSeenAtMs;
    struct CommandedTune {
        std::uint64_t hz = 0;
        qint64 atMs = 0;
    };
    std::deque<CommandedTune> m_scopeRecentTunes;
    qint64 m_frequencyEchoAtMs = 0;
    std::optional<double> m_scopePendingCentreHz;

    struct CivTraceEntry {
        std::int64_t atMs = 0;
        bool outbound = false;
        bool routine = false;
        QString hex;
    };
    void traceCiv(bool outbound, std::span<const std::uint8_t> frame, bool routine = false);
    [[nodiscard]] QVariantList civTrace(bool includeRoutine) const;
    std::deque<CivTraceEntry> m_civTrace;
    static constexpr std::size_t kCivTraceMax = 200;

    QSet<QString> m_controlsSent;
    QSet<QString> m_controlsScheduled;
    QSet<QString> m_controlsSeen;
    QSet<QString> m_controlsValueKnown;
    quint64 m_framesObserved = 0;

    struct SchedulerWaiter {
        quint64 requestId = 0;
        qint64 deadlineMs = 0;
    };
    std::vector<SchedulerWaiter> m_schedulerWaiters;
    quint64 m_schedulerTimeoutsReported = 0;
    quint64 m_schedulerCancelledRequests = 0;
    quint64 m_schedulerFailedRequests = 0;
    bool m_civBacklogIncidentReported = false;

    QVariantMap m_lastIncident;
    quint64 m_incidentSequence = 0;
    qint64 m_connectedAtMs = 0;

    qint64  m_lastInboundCivAtMs = 0;
    QString m_lastOutboundCiv;
    QString m_lastOutboundCivKey;
    qint64  m_lastOutboundCivAtMs = 0;
    bool    m_civStallReported = false;
    qint64  m_civRecoveryStartedAtMs = 0;
    qint64  m_lastCivRecoveryAttemptAtMs = 0;
    int     m_civRecoveryAttempts = 0;
    static constexpr qint64 kCivStallMs = 5000;
    void noteControlSent(std::uint8_t cmd, std::uint8_t sub, bool hasSub);
    void noteControlScheduled(std::uint8_t cmd, std::uint8_t sub, bool hasSub);
    void noteControlSeen(std::uint8_t cmd, std::uint8_t sub, bool hasSub);
    LinkStats m_link;

    QString m_ax25PostResampleCapturePath;
    QByteArray m_ax25PostResampleCapturePcm;
    bool m_ax25PostResampleCaptureTruncated = false;
    void appendAx25PostResampleCapture(std::span<const float> mono);
    QVariantMap finishAx25PostResampleCapture();
    static constexpr qsizetype kAx25PostResampleCaptureMaxBytes =
        64 * 1024 * 1024;
};

}
