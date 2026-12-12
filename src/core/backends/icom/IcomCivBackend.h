#pragma once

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
#include <memory>
#include <map>
#include <set>
#include <utility>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/backends/IRadioBackend.h"
#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomCivScheduler.h"
#include "core/backends/icom/IcomMeters.h"
#include "core/backends/icom/IcomMemoryCodec.h"
#include "core/backends/icom/IcomControls.h"   // the control registry scrubDrive walks
#include "core/backends/icom/IcomModels.h"
#include "core/backends/icom/IcomNtpAccess.h"
#include "core/backends/icom/IcomScope.h"
#include "core/backends/icom/IcomSession.h"

class QThread;
class QTimer;

namespace AetherSDR {
// Lives in AetherSDR, not the global namespace — declaring it globally makes
// the member below an incomplete type that only fails at the point of use.
class Resampler;
}  // namespace AetherSDR

namespace AetherSDR::icom {

// The IRadioBackend implementor for Icom networked radios: translation from the
// transport/codec layers below into AetherSDR's neutral seam.
//   * The radio owns the modulator: hostModulates is false and submitTxAudio
//     ships PCM, not baseband IQ.
//   * No networked Icom emits IQ: hasDaxStreams is false.
//   * The radio persists its own frequency, mode and filter, so
//     clientSettingsDomains is EMPTY and this backend never pushes restored state.
class IcomCivBackend : public IRadioBackend {
    Q_OBJECT

public:
    // How the panadapter follows the VFO: a mirror of the radio's scope mode
    // (the radio owns and persists it). An operator pick here is written to
    // the radio; applyScopeStartup initialises Center to SCROLL-F.
    enum class ScopeView { ScrollF, Center, Fixed };
    explicit IcomCivBackend(QObject* parent = nullptr);
    ~IcomCivBackend() override;

    // ---- identity & capability ----
    [[nodiscard]] RadioCapabilities capabilities() const override;

    // TRUE. Demodulated audio arrives over the seam, not through a Flex
    // PanadapterStream — this is the gate the RX-audio wiring keys off.
    [[nodiscard]] bool ownsRxAudio() const override { return true; }

    // ---- lifecycle ----
    void connectRadio(const RadioConnectRequest& request) override;
    void disconnectRadio() override;
    void disconnectRadio(const RadioDisconnectRequest& request) override;
    void retireReceiveData() override;
    [[nodiscard]] bool isConnected() const override;

    // ---- intents DOWN ----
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
    // Legacy single-receiver tune offsets; high-end MAIN/SUB routing is deferred.
    void setSliceRitEnabled(int sliceId, bool on) override;
    void setSliceXitEnabled(int sliceId, bool on) override;
    void setSliceRitOffset(int sliceId, int hz) override;
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       TxAudioSource source,
                       const TxCoordinator::Context& context) override;
    int finishTxAudio(const TxCoordinator::Context& context) override;
    void invokeExtension(const QString& ns, const QString& verb, quint64 requestId,
                         const QVariant& arg = {}) override;

    // ---- diagnostics ----
    [[nodiscard]] HealthSnapshot healthSnapshot() const override;

    // controlMap() is the DECLARED truth: IcomControls.h joined with what this
    // backend has observed (read at connect, reply seen, sent this session).
    // Read-only and safe with no radio attached.
    // controlScrub() drives the seam for every settable control and verifies the
    // exact frame reached the wire or the scheduler, waiting for `civ scheduler` to
    // drain. `filter` narrows it to one id or plane. NEITHER KEYS THE TRANSMITTER:
    // ptt, tuner and power are excluded (two transmit, one can't be undone over WiFi).
    [[nodiscard]] QVariantList controlMap() const;
    [[nodiscard]] QVariantMap profileMap() const;
    [[nodiscard]] QVariantMap repeaterStateMap() const;
    [[nodiscard]] QVariantList meterMap() const;
    [[nodiscard]] QVariantMap controlScrub(const QString& filter);
    // Returns false when the row cannot be re-asserted safely — the scrub's
    // third outcome, distinct from linked and from broken.
    bool scrubDrive(const icom::ControlSpec& spec);
    [[nodiscard]] LinkStats linkStats() const override;

    // Which meters the UI is currently showing. Metering shares the CI-V stream
    // with tuning, so an unwatched meter's round trip is pure contention — see
    // MeterPoller. Public so the seam can drive it once a verb exists; until
    // then the backend polls a small default set.
    void setMeterVisible(MeterId id, bool visible);

    // The model this backend resolved from CI-V 0x19 0x00, or the conservative
    // fallback until the radio answers.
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
    // Focused access for the generation-gate regression test.  The test must
    // inject a frame carrying an obsolete session generation after the backend
    // has advanced to a replacement session; exercising only the public UDP
    // path cannot make that queued-delivery race deterministic.
    friend struct IcomCivBackendTestAccess;

    void sendDisconnectSafetyWrites(bool abortCw);
    void startSession(const IcomSession::Params& params, std::uint64_t sessionGeneration);
    void stopAndDestroySession();
    void cancelPendingHostLookup();
    void refreshAntennaReplayPermits(qint64 now);
    [[nodiscard]] bool shouldMuteTxSpeaker(qint64 now) const noexcept;
    [[nodiscard]] bool shouldUseCompositeSquelch() const noexcept;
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
    // The RF-power level write itself, bypassing setTxPower()'s TUNE handling.
    void writeTxPowerLevel(int percent);
    // Commanded PTT intent inside its confirmation window, radio truth
    // otherwise. See the definition for why neither alone is right.
    [[nodiscard]] bool txAudioGateOpen() const;
    void reassertPanPreampWireStep(int step);
    // Reads the other receive front-end stage after a preamp/ATT write; the
    // radio interlocks the two without reporting it.
    void queueFrontEndInterlockRead(const std::vector<std::uint8_t>& read);
    [[nodiscard]] bool tunerSupported() const;
    bool sendTunerCommandIfSupported(bool start, const TxCoordinator::Operation& operation,
                                     const TxCoordinator::Completion& completion);
    bool queueTunerReadIfSupported(std::uint8_t address,
                                   IcomCivScheduler::Priority priority);
    void publishCapabilities();
    // Publish WHAT THIS RADIO IS: the model name, and the band set that follows
    // from it. One call rather than two because they are the same answer — a
    // model whose name reached the UI while its bands did not is how an IC-705
    // ended up with a band menu that had no 2 m or 70 cm button on it (#5041).
    // Emitted from every point that resolves m_model, so the two cannot drift.
    void publishIdentity();
    // Publish the scope's dBm axis, derived from the SAME ScopeCalibration that
    // toDbm() decodes with. Call whenever anything it depends on changes — at
    // connect, and on every reference-level change.
    void publishScopeDbmRange();
    void startNtpAccess(qint64 now);
    void publishNtpAccessResult(std::uint8_t result);
    [[nodiscard]] bool expireNtpAccess(qint64 now);
    // The neutral mode string for whatever CivMode the radio is in, or an
    // empty string for a mode with no neutral equivalent (D-STAR).
    // Everything that reports a mode to the models needs this.
    QString currentNeutralMode() const;
    // The mode name the FILTER LADDER is keyed on. Differs from the neutral one
    // only where a radio mode has no neutral equivalent but does have its own
    // IF widths — RTTY today. See the definition.
    static std::string filterMode(CivMode mode, bool data);
    QString currentLadderMode() const;
    // Re-read the three things that define the passband — the IF width
    // (1A 03) and both Twin PBT positions (14 07 / 14 08).
    //
    // AFTER EVERY MODE AND SLOT CHANGE, not once at connect. All three are
    // stored PER MODE AND PER SLOT in the radio: FIL2 in CW and FIL2 in USB are
    // different widths with different PBT positions, and the radio swaps the
    // lot when the mode changes without announcing any of it. A width read once
    // at connect is correct until the operator's first mode change and silently
    // stale for the rest of the session.
    void requestPassbandState();

    // The passband to draw right now: the radio's own IF width and PBT pair
    // where it has reported them, and the slot ladder's factory default until
    // it has. Signed in SliceModel's convention.
    [[nodiscard]] std::pair<int, int> currentPassbandHz() const;

    // Is the width we hold an answer about the mode/DATA/slot we are in NOW?
    // False means m_ifWidthHz belongs to a context the operator has left, and
    // must not be drawn or trusted until 1A 03 answers again.
    [[nodiscard]] bool passbandWidthIsCurrent() const;

    // Emit ONLY the passband. See the definition — a width or PBT reply has
    // nothing to say about the mode, and saying it anyway republishes a stale
    // one during a front-panel mode change.
    void publishPassband();

    // Which 1A 05 item holds the transmit passband that is actually in circuit:
    // the SSB-DATA slot in a data mode, otherwise whichever of WIDE/MID/NAR
    // 16 58 last reported. Negative when the model has no TBW profile or the
    // radio has not told us which slot is live yet — the caller must then
    // decline the write rather than guess a slot and reshape the wrong one.
    [[nodiscard]] int activeTxBandwidthItem() const;

    // Publish the current mode, its passband and the filter ladder from
    // m_mode/m_dataMode/m_filter. SHARED, because the mode arrives on two
    // different commands — 01/04 carry mode and slot, 26 carries mode, DATA and
    // slot — and a 26 that did not republish would decode the DATA flag into a
    // mode indicator that never changed.
    void publishModeState();
    // Publish THIS MODEL's mode vocabulary onto the slice, so the mode combo
    // offers what the radio actually has instead of the compiled-in FlexRadio
    // list. Emitted on every model resolution, including the one that WITHDRAWS
    // an identity (the ambiguous-bus revert): an empty list is this backend's
    // honest answer for a radio it cannot characterise, and SliceModel carries
    // it. (What the combos do with an empty list is theirs to decide — they keep
    // their last one, #891 — but the model must not go on asserting a vocabulary
    // we have just stopped standing behind.)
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
    // The receive-only mode gate. True when the radio will not transmit in the
    // mode it is currently in, in which case the caller must NOT key. Warns and
    // puts the transmit indicator back where the radio is. See the definition.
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
    // Monotonic milliseconds since construction. THE clock for this backend:
    // every interval here (dispatch slot, reply timeout, poll period, stall
    // threshold, trace age) is measured against it, and none of them survives
    // a wall-clock step. See the constructor.
    [[nodiscard]] qint64 nowMs() const;
    [[nodiscard]] std::string semanticKey(std::span<const std::uint8_t> frame) const;
    [[nodiscard]] std::optional<std::vector<std::uint8_t>>
        confirmationFor(std::span<const std::uint8_t> frame) const;
    [[nodiscard]] QVariantMap schedulerDiagnostics(std::size_t traceLimit = 128,
                                                   bool withValues = true) const;
    void confirmState(const QString& key, const QVariant& value,
                      bool accepted = true);
    // `withValues` false omits the decoded field VALUES -- the operator's dial
    // frequency, mode, squelch, AGC and RF power -- keeping only status, age,
    // gatesReadiness and the semantic key. Anything that reaches the default
    // application log takes that form: IcomCivScheduler's payload-free rule
    // ("avoids placing frequencies, memories, or text payloads into the default
    // support log") is about the log, not only about the transaction ring, and
    // recordIncident() qCWarning-logs this whole snapshot (#5516 review).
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
    // The connect-edge read burst. A function so the unknown-model path can defer it
    // until the address is known and a retarget can re-issue it (the earlier reads
    // went to the wrong address). Do not re-pace or re-order it here; that belongs
    // to the scheduler work in RFC #4983.
    void sendConnectReadBurst();
    int queueMemorySnapshot(const MemoryProfile& profile, int selectedGroup);
    void processMemoryRefreshRetries();
    void finishMemoryRefresh(bool success);
    void finishMemoryRefreshWhenDrained(quint64 generation);
    void updateReadPipelineWidth();
    void publishExtendedRepeaterState();
    // Adopt (or refuse) the address the radio reported in its 0x19 0x00 reply.
    bool adoptCivIdentity(std::uint8_t address, std::uint8_t modelId);
    void publishModelControls();
    void publishPreampControls();
    void publishAttenuatorControls();
    void requestCivIdentity(std::uint64_t sessionGeneration);
    [[nodiscard]] int sliceId() const noexcept { return 0; }
    [[nodiscard]] QString panId() const { return QStringLiteral("0"); }

    bool hasDualReceivers() const;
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
    // While a compound 26 00 write is awaiting readback, retain only fields
    // edited again by the operator. Untouched fields come from the next reply.
    struct MainVfoEdit {
        qint64 deadlineMs;
        std::optional<CivMode> mode;
        bool data = false;
        int filter = 0;
    };
    std::optional<MainVfoEdit> m_pendingMainVfoEdit;
    void requestMainVfoEdit(std::optional<CivMode> mode, bool data, int filter);
    // SUB-addressed setters not yet supported on MAIN/SUB radios: warn and refuse.
    bool refuseDeferredSubControl(int receiver);
    void initializeDualReceivers();
    void sendDualConnectReadBurst();
    void pollDualReceivers();
    void publishDualReceiverControls(int receiver);
    void warnScopeRejection(const ScopeDecoder& decoder);
    bool handleDualReceiverFrame(const CivFrame& frame);
    void publishDualReceiver(int receiver);
    void pollDualAntennas(qint64 now);
    bool handleDualAntennaFrame(const CivFrame& frame);
    void publishDualAntenna(int receiver);
    ReceiveDispatch requestDualAntenna(int receiver, const QString& name, bool transmit);
    bool antennaWritesAllowed(qint64 now) const;
    bool antennaReceiverAllowed(std::optional<int> requiredTxReceiver) const;
    bool antennaSelectionAvailable(AntennaSelection selection) const;
    bool rxAntennaAvailable(std::uint8_t port) const;
    void syncDualTransmit();
    void writeDualMode(int receiver, CivMode mode, std::uint8_t data, int filter);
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
    struct ReceiverState {
        std::uint64_t frequencyHz = 0;
        std::optional<std::uint64_t> commandedFrequencyHz;
        CivMode mode = CivMode::Usb;
        std::uint8_t data = 0;
        int filter = 1;
        bool modeKnown = false;
        std::optional<AntennaSelection> antenna;
        bool modeWritePending = false;
        std::array<int, 3> slotWidths{};
        int widthHz = 0;
        int pbtInner = kPbtCentreCode;
        int pbtOuter = kPbtCentreCode;
        qint64 nextPassbandReadMs = 0;
        int monitorGain = 100;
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

    // ---- Confirmation provenance (the `stateFreshness` diagnostic) ----------
    //
    // What the RADIO last told us about a tracked value, and when. Separate from
    // the published state above precisely because publication is optimistic in
    // places and this is not: only a decoded receive frame lands here.
    struct ConfirmedState {
        QVariant value;
        qint64 atMs = -1;
        std::uint64_t session = 0;   // cleared with the session generation
        std::uint64_t context = 0;   // bumped by frequency/mode/VFO changes
        bool pending = false;        // a write is out; intent is not evidence
        // Whether the frame that set this was NOT SUPERSEDED by a newer
        // semantic generation. Unmatched (unsolicited, or a reply slower than
        // the scheduler's wait) counts as accepted; only Stale does not. Only
        // the PTT path can record a Stale one -- a stale frame agreeing with a
        // pending intent falls through the intent branch -- and an unkey proof
        // must be able to tell the two apart. See confirmState().
        bool accepted = false;
    };
    // A fresh UUID per backend instance, so a reader can tell a reconnect in the
    // same process from a continuation of the same observation stream.
    QString m_diagnosticInstanceId;
    QMap<QString, ConfirmedState> m_confirmedState;
    std::uint64_t m_stateContext = 0;

    // ---- CI-V address resolution (see IcomSettings::CivSelection) ------------
    //
    // The operator's choice sets WHO WE TALK TO. The 0x19 0x00 reply says WHAT
    // IT IS. Keeping those apart is what lets a typed address select a device on
    // a shared bus while the radio stays authoritative about its own identity.

    // A typed hex address: a device selection, so the wire must not retarget it.
    // A picked model is NOT pinned — it is a shortcut for an address.
    bool m_civAddressPinned = false;
    // The address the session opened with, before CI-V identifies a destination.
    std::uint8_t m_civSeedAddress = 0;
    // The address adopted from a 0x19 0x00 reply this session, 0 if none yet.
    std::uint8_t m_civReported = 0;
    std::uint8_t m_civModelId = 0;
    // Two DIFFERENT addresses answered. Adopt neither — on a bus fronted by
    // Icom's own RS-BA1 server the second responder may be a rotator or an amp,
    // and picking either at random mis-decodes the rest of the session.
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
    // Bounded identity discovery; ordinary polling waits for an actual reply.
    QTimer* m_civDetectTimer = nullptr;
    static constexpr int kCivDetectIntervalMs = 1000;
    // Covers slow CI-V serial-pipe readiness on fast WAN reconnects (~6 s on
    // IC-7851) and aligns with the 10-15 s normal command-readiness window.
    static constexpr int kCivDetectMaxAttempts = 15;
    static constexpr int kCivDetectWakeMaxAttempts = 20;
    // applyScopeStartup() now has two callers — the connect edge and a late
    // model resolution — and the radio only needs telling once.
    bool m_scopeStarted = false;

    ScopeDecoder m_scope;
    ScopeCalibration m_scopeCal;
    MeterPoller m_meters;
    IcomCivScheduler m_civScheduler;
    QElapsedTimer m_clock;

    // 48 kHz mono from the radio -> 24 kHz interleaved stereo for the engine.
    //
    // BOTH halves of that conversion are load-bearing and neither is optional:
    // the seam's per-slice audio contract is interleaved stereo float32 at
    // 24 kHz (Hl2RxDsp::audioReady says so in its signature, and TciServer's
    // resampler is constructed with a 24000 source rate). Feeding it 48 kHz
    // mono plays back an octave low in one ear, which through TCI means WSJT-X
    // decodes nothing and the spectrum looks half as wide as it is.
    std::unique_ptr<Resampler> m_rxResampler;
    // The mirror of m_rxResampler: the engine's transmit tap runs at 24 kHz and
    // this radio's audio stream at 48. Keyed by source rate so a change in the
    // engine's rate rebuilds it rather than silently resampling from the wrong
    // ratio.
    std::unique_ptr<Resampler> m_txResampler;
    TxCoordinator::Context m_txAudioContext;
    TxCoordinator::Context m_tuneContext;
    TxAudioSource m_lastTxAudioSource = TxAudioSource::Microphone;
    int m_txResamplerFromHz = 0;
    int m_txResamplerToHz = 0;
    // The DEFAULT audio rate, not the only one. 48 kHz 16-bit mono LPCM is
    // 768 kbps in each direction — about 1.5 Mbps of uncompressed UDP for a
    // duplex session, which saturates a marginal 2.4 GHz link and starves the
    // CI-V stream sharing it. `m_audioRateHz` is what the session actually
    // negotiated; everything that resamples must use that, not this.
    static constexpr int kRadioAudioRateHz  = 48000;
    // What a low-bandwidth session asks for. SSB is a 3 kHz passband and FT8 is
    // a single tone, so 16 kHz costs nothing audible and is a THIRD of the
    // traffic. Not lower: 8 kHz starts to audibly dull SSB.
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
    // Bumped by every operator tune. A deferred frequency re-assert captures
    // it and fires only if no newer tune arrived in the one-turn gap, so a
    // correction for a refused write cannot stomp a later successful one.
    std::uint64_t m_tuneEpoch = 0;
    CivMode m_mode = CivMode::Usb;
    bool m_dataMode = false;
    bool m_connected = false;
    bool m_keyed = false;
    TxCoordinator::Operation m_lastTxOperation;
    bool m_transmitFrequencyCheck = false;
    // Set before an XFC ON enters the scheduler and cleared only by radio
    // readback of OFF (or completed teardown). Capability may change while a
    // command is in flight, but the obligation to release the radio may not.
    bool m_xfcReleaseRequired = false;
    std::optional<bool> m_pendingPttIntent;
    qint64 m_pendingPttAnchorMs = 0;
    qint64 m_pendingPttUntilMs = 0;
    bool m_pttIncidentReported = false;
    bool m_overflow = false;
    double m_vdVolts = 0.0;
    double m_idAmps = 0.0;
    int m_txPowerPercent = 0;
    // Keying can originate at the radio's own PTT, so transmit state is POLLED
    // rather than inferred from our own commands. Slow: it only has to notice a
    // transmission, and it shares the CI-V stream with tuning.
    std::int64_t m_lastPttPollMs = 0;
    static constexpr int kPttPollMs = 250;
    static constexpr int kPttIdlePollMs = 550;
    static constexpr int kPttTxPollMs = 250;
    static constexpr int kPttFastKeyOnPollMs = 100;
    static constexpr int kPttFastKeyOnWindowMs = 1500;
    static constexpr int kPttFastKeyOffPollMs = 60;
    static constexpr int kPttFastKeyOffWindowMs = 300;
    static constexpr qint64 kInteractiveQuietWindowMs = 350;
    static constexpr qint64 kTxMoniTailMs = 400;
    static constexpr qint64 kTransceiveActiveWindowMs = 30'000;
    static constexpr int kTransceiveBackoffSeconds = 12;
    static constexpr qint64 kDualTransceiveMinIntervalMs = 100;
    qint64 m_txSpeakerMuteUntilMs = 0;
    bool m_monitorConfirmedOff = false;
    qint64 m_lastTransceiveAtMs = -1;
    qint64 m_lastDualTransceivePollMs = 0;
    std::optional<CivMode> m_pendingMode;
    int m_dualControlPollPhase = 0;
    // Last enable state actually SENT per radio-side DSP function, so a level change
    // does not re-send the enable (which would put e.g. 16 40 00 then 16 40 01 on the
    // wire — a brief real disable). -1 = unknown, 0 = off, 1 = on.
    int m_nrEnableSent = -1;
    int m_nbEnableSent = -1;
    int m_anfEnableSent = -1;
    int m_mnEnableSent = -1;

    // Which of the three IF filter slots the radio is in (1 = FIL1, the
    // widest). Decoded from the SECOND byte of the mode reply, which this
    // backend used to discard — it is the only way to know, because an
    // IC-705 cannot report a passband in Hz. Kept across mode changes so
    // visiting another mode does not silently reset a narrow filter.
    int m_filter = 1;

    // The width the selected slot actually holds, in Hz, from 1A 03. ZERO MEANS
    // UNKNOWN: fall back to the slot ladder; when set, the radio's answer wins.
    // FM/DV/WFM have no settable width and stay zero.
    int m_ifWidthHz = 0;

    // The mode, DATA flag and slot in force when 1A 03 answered. The radio holds a
    // separate width per combination, so a width is valid only for its context.
    // Stamped where the reply is decoded, not inferred from m_mode/m_filter changes,
    // because setters move those optimistically before the write goes out.
    CivMode m_ifWidthMode = CivMode::Usb;
    bool    m_ifWidthData = false;
    int     m_ifWidthSlot = 0;

    // Twin PBT, 0..255 with 128 centred. Together they slide the passband;
    // apart they narrow it from the inside. Defaulting to centre means a radio
    // that has not answered yet draws an unshifted window rather than a window
    // shoved to one end.
    int m_pbtInner = kPbtCentreCode;
    int m_pbtOuter = kPbtCentreCode;

    // TRANSMIT passband. m_txBandwidthSlot is what 16 58 reported — 0 WIDE,
    // 1 MID, 2 NAR, -1 not yet known — and decides WHICH stored slot a
    // setTxFilter() write reshapes. The Hz pair is the last one READ BACK from
    // the radio, so what the Phone applet shows is the passband the transmitter
    // has rather than the one that was asked for.
    int m_txBandwidthSlot = -1;
    int m_txFilterLowHz = 0;
    int m_txFilterHighHz = 0;

    // LAST INTENT PER CONTROL — what we most recently asked the radio for, in
    // the seam's own units. Not a cache of the radio's state: it is what
    // `controls.scrub` re-asserts, so a linkage check can drive every control
    // without moving any of them. A radio that disagrees corrects these through
    // the ordinary decode path.
    int     m_rfGainPercent = 0;
    int     m_preampStep = 0;
    int     m_attenStep = 0;
    int     m_nrLevelPercent = 0;
    int     m_nbLevelPercent = 0;
    int     m_notchPosPercent = 50;
    int     m_squelchPercent = 0;
    // Our last 14 03 write was "on" at threshold 0. Icom has no squelch
    // enable, so only this tells that write's own 0 readback from an Off.
    bool    m_squelchOnAtZero = false;
    // The on/off the last 14 03 readback published; the controls scrub
    // re-asserts exactly this rather than re-deriving it.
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
    // -1 = unknown, 0 = off, 1 = on. The dedupe pattern m_nrEnableSent
    // documents: a set is answered with a bare FB, so re-sending an
    // unchanged enable is pure traffic on a stream metering already shares.
    int     m_voxEnableSent = -1;
    int     m_monitorSent = -1;
    bool    m_ritOn = false;
    bool    m_xitOn = false;
    int     m_ritOffsetHz = 0;
    std::optional<bool> m_repeaterToneOn;
    std::optional<bool> m_repeaterTsqlOn;
    QString m_basicTsqlRequestedMode;
    std::optional<double> m_repeaterToneHz;
    bool m_squelchOpen = false;
    std::optional<icom::RepeaterOffsetDirection> m_repeaterOffsetDirection;
    std::optional<int> m_repeaterOffsetHz;
    std::optional<std::uint8_t> m_repeaterAccess;
    std::optional<double> m_repeaterRxToneHz;
    std::optional<int> m_repeaterDtcsCode;
    std::optional<bool> m_repeaterDtcsTxReverse;
    std::optional<bool> m_repeaterDtcsRxReverse;
    std::optional<std::uint64_t> m_repeaterTxFrequencyHz;
    int     m_controlPollPhase = 0;
    bool    m_rxAntennaExternal = false;
    std::optional<bool> m_radioDialLocked;
    // IC-705 GPS state. Source is 00 off, 01 internal receiver, 03 manual;
    // -1 means the radio has not answered yet. NTP access is a short-lived
    // operation polled until the radio reports success or failure.
    int     m_gpsSource = -1;
    bool    m_gpsPositionValid = false;
    IcomNtpAccess m_ntpAccess;

    // TUNE composes its own carrier: the radio modulates from the audio WE send
    // (MOD Input = WLAN), so keying SSB with silence produces no carrier. A 20 ms
    // radio-rate producer runs while TUNE is active, independent of mic capture
    // (PC Audio may be disabled); 20 ms frames match the RS-BA1 packetizer.
    bool m_tuning = false;
    // Last non-off value reported by 16 47. The shared UI is still boolean,
    // so remembering 01 vs 02 is what lets OFF -> ON restore Full rather than
    // silently demoting it to Semi.
    int m_cwBreakInMode = 1;
    // The operator's RF power while TUNE holds the drive register; the unkey
    // writes it back. setTxPower() during TUNE updates this, not the register.
    int m_preTuneTxPowerPercent = -1;
    TxCoordinator::Operation m_tuneOperation;   // the TUNE carrier's admission
    double m_tunePhase = 0.0;
    static constexpr double kTuneToneHz = 1500.0;
    static constexpr int kTuneToneFrameMs = 20;
    // -6 dBFS. Loud enough for a tuner to read instantly, short of the clipping
    // that would splatter a carrier the operator is deliberately leaving up.
    static constexpr float kTuneToneAmplitude = 0.5f;

    // The radio's MOD Input selection, as last reported (-1 = not yet read).
    // The radio modulates from ONE source per mode class; unless it is WLAN,
    // network audio is discarded and it transmits mic audio or nothing, with
    // no protocol error.
    int m_dataOffModInput = -1;   // SSB / CW / AM / FM
    int m_dataModInput    = -1;   // data modes (FT8 and friends)
    int m_usbModLevelPercent = -1;
    int m_accessoryModLevelPercent = -1;
    int m_networkModLevelPercent = -1;
    bool m_micGainReported = false;
    std::optional<bool> m_pcAudioEnabled;
    // WHAT THE OPERATOR HAD, so "off" can put it back instead of guessing.
    //
    // DATA OFF MOD is a four- (IC-705) or six-valued (IC-7300MK2) enum the
    // RADIO persists; PC Audio is a two-state button. Writing a fixed MIC on
    // "off" therefore destroys a USB / ACC / MIC+USB selection the operator
    // set on the front panel and never gets it back. Latched from the readback
    // the instant before this client's FIRST write of the session, so the
    // value put back is the radio's own, not one we invented.
    std::optional<int> m_dataOffModRestore;
    QString m_lastModInputWarning;
    void checkModInput();
    void publishPhoneModulationLevel();

    // Scope geometry the RADIO last reported from its own sweeps; zoom steps
    // and centre requests reason against it. Zero = no sweep yet, so neither
    // pan intent acts.
    std::int64_t m_scopeCentreHz = 0;
    std::int64_t m_scopeSpanHz = 0;

    // Fixed / SCROLL-F: the window is one of the radio's stored edge presets
    // (27 1E), selected per range by an edge number (27 16), so a scroll or a
    // zoom is a throttled edge write to the slot AetherSDR owns.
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
    // Our own mode write is still inside its grace window (its sweeps lag it).
    [[nodiscard]] bool scopeModeChangeInFlight() const;
    // Re-assert the radio's own window on the pan (a refused centre or zoom).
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
    // Set by applyScopeStartup until the first reported mode has been seen.
    bool m_scopeInitPending = false;
    void initialiseScopeMode(ScopeMode reported);
    void queueScopeStartupReads();
    void publishReportedScopeMode();
    // Where a band/segment zoom can go in the current mode; mirrors exactly
    // what setPanCenter()/setPanBandwidth() honor there.
    [[nodiscard]] PanZoomPlacement zoomPlacement() const;
    void publishZoomPlacement(bool force = false);
    std::optional<PanZoomPlacement> m_zoomPlacementPublished;
    std::optional<bool> m_viewHoldPublished;
    // The mode the radio last reported (sweep or 27 14 read).
    std::optional<ScopeMode> m_scopeReportedMode;
    int m_scopePublishedModeIndex = -2;   // -2 = nothing published yet
    qint64 m_scopeModeRequestedAtMs = 0;
    // 27 16 slot the radio is showing, as last selected or read; 0 = unknown.
    int m_scopeEdgeNumber = 0;
    // The window the last sweep covered.
    std::int64_t m_scopeLowerHz = 0;
    std::int64_t m_scopeUpperHz = 0;
    // The window a gesture wants, already legal; sweeps are remapped into it
    // until one arrives with its edges or the hold expires.
    std::optional<ScopeEdgeWindow> m_scopeEdgeTarget;
    std::optional<ScopeEdgeWindow> m_scopeEdgeWritten;
    int m_scopeEdgeTargetRange = 0;
    int m_scopeEdgeWrittenRange = 0;
    qint64 m_scopeEdgeHoldUntilMs = 0;
    std::optional<qint64> m_scopeLastEdgeWriteMs;   // nullopt = none this session
    qint64 m_scopeBlankSweepUntilMs = 0;
    QTimer* m_scopeEdgeWriteTimer = nullptr;
    // Set when our slot comes into view; the first sweep decides whether the
    // stored window needs moving to hold the VFO.
    bool m_scopeEnsureVfoVisible = false;
    // The radio answered FA to SCROLL-F or slot 4 (old firmware).
    bool m_scopeScrollRefused = false;
    // 27 00 byte 1: the scope the radio streams (IC-9700 MAIN 00 / SUB 01).
    std::uint8_t m_scopeSelector = 0;
    // When a sweep of m_scopeSelector's scope last arrived.
    std::optional<qint64> m_scopeSelectorSeenAtMs;
    struct CommandedTune {
        std::uint64_t hz = 0;
        qint64 atMs = 0;
    };
    std::deque<CommandedTune> m_scopeRecentTunes;
    qint64 m_frequencyEchoAtMs = 0;   // when the radio last reported the VFO
    // A range-change centre waiting one event-loop turn for its tune.
    std::optional<double> m_scopePendingCentreHz;

    // A short ring of recent CI-V frames, both directions: a wire-format diagnosis
    // needs one frame and its FB/FA reply, readable at any time through one verb
    // without relaunching (each relaunch costs a single-client session timeout).
    // Scope sweeps (~500 bytes at 30 Hz) are excluded; onCivFrame returns on them
    // before the recorder.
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

    // Which control ids this session has actually SENT and RECEIVED, keyed by
    // the registry's id. Observed truth rather than declared: a row the table
    // claims is wired but that has never been seen on the wire is exactly the
    // half-wired state the table exists to expose.
    QSet<QString> m_controlsSent;
    // Exact set commands admitted by the scheduler. A scrub runs
    // synchronously while CI-V dispatch/reply is intentionally asynchronous,
    // so admission and physical dispatch must be reported separately.
    QSet<QString> m_controlsScheduled;
    QSet<QString> m_controlsSeen;
    // Rows whose scrub mirror holds a REAL value — the radio answered for it,
    // or we commanded it. Deliberately NOT m_controlsSent, which controlScrub()
    // clears per row to detect the wire and so cannot carry "we set this
    // earlier". Without this set the scrub re-asserts a construction default as
    // if it were the operator's setting; see the guard at the top of
    // scrubDrive().
    QSet<QString> m_controlsValueKnown;
    // Every inbound non-sweep frame, matched or not. Distinguishes a silent
    // radio from a registry that matches nothing.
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

    // Last structured incident survives a dropped session so support can read
    // it after the sockets are gone. It is replaced only by a newer incident
    // or a successfully connected new session.
    QVariantMap m_lastIncident;
    quint64 m_incidentSequence = 0;
    qint64 m_connectedAtMs = 0;

    // CI-V stall detection. The transport can be healthy while the command
    // plane is dead — see onLinkTick — so these track the command plane alone.
    qint64  m_lastInboundCivAtMs = 0;
    QString m_lastOutboundCiv;      // the last frame we sent, as hex
    QString m_lastOutboundCivKey;   // payload-free semantic transaction id
    qint64  m_lastOutboundCivAtMs = 0;
    bool    m_civStallReported = false;
    qint64  m_civRecoveryStartedAtMs = 0;
    qint64  m_lastCivRecoveryAttemptAtMs = 0;
    int     m_civRecoveryAttempts = 0;
    // Long enough that a quiet moment is not an alarm — the slowest poll here is
    // 1 s and a user-command guard can defer it — short enough that an operator
    // has not yet had time to wonder why the S-meter stopped.
    static constexpr qint64 kCivStallMs = 5000;
    // Note the id for a frame we are about to send or have just decoded.
    void noteControlSent(std::uint8_t cmd, std::uint8_t sub, bool hasSub);
    void noteControlScheduled(std::uint8_t cmd, std::uint8_t sub, bool hasSub);
    void noteControlSeen(std::uint8_t cmd, std::uint8_t sub, bool hasSub);
    LinkStats m_link;

    // Armed only by AetherModem's explicit Capture 3m action. One buffer covers
    // one modem transmission and contains the exact mono float PCM handed to
    // IcomSession after rate conversion, immediately before RS-BA1 framing.
    QString m_ax25PostResampleCapturePath;
    QByteArray m_ax25PostResampleCapturePcm;
    bool m_ax25PostResampleCaptureTruncated = false;
    void appendAx25PostResampleCapture(std::span<const float> mono);
    QVariantMap finishAx25PostResampleCapture();
    static constexpr qsizetype kAx25PostResampleCaptureMaxBytes =
        64 * 1024 * 1024;
};

}  // namespace AetherSDR::icom
