#pragma once

#include <functional>
#include <memory>
#include "FlexAntennaIqSource.h"
#include "FlexCwControls.h"
#include "FlexStatusIngress.h"
#include "FlexCommandSession.h"
#include <QHostAddress>
#include <QPointer>
#include <optional>
#include <utility>

#include <QMap>
#include <QSet>
#include <QString>

#include "core/backends/IRadioBackend.h"

class QThread;
class QVersionNumber;

namespace AetherSDR {

class FlexDesktopPd;
class FlexPdAudioTap;

// Reads FlexRadio's published release list. Forward-declared rather than
// included: this header is scanned above the radio seam, and the include
// belongs in the .cpp with the rest of the family's wire knowledge.
class FirmwareStager;

class RadioConnection;
class FlexLanSession;
class FlexWanSession;
class PanadapterStream;
class FlexReceiveData;
class FlexWaveformTransport;
class SpeakerFrameQueue;

// FlexBackend — the IRadioBackend for the SmartSDR / FlexRadio wire stack.
// Owns the RadioConnection and PanadapterStream and their two worker threads:
// created panStream thread first, connection thread second, and torn down in
// the #502 order (BlockingQueued stop → deleteLater → thread quit/wait).
// Owns LAN command dispatch and replies. WAN keeps its transport ownership
// while borrowing the same ledger implementation. Models supply typed policy
// and observe replies; they do not install production wire writers.
class FlexBackendTestAccess;

class FlexBackend : public IRadioBackend {
    Q_OBJECT
    friend class FlexCommandTestAccess;
    friend class FlexWanSessionTestAccess;
    friend class FlexReceiveDataTestAccess;

public:
    explicit FlexBackend(QObject* parent = nullptr);
    ~FlexBackend() override;
    bool ownsRxAudio() const override { return true; }
    void selectReceiveAudioStream(quint32 streamId) override;
    std::shared_ptr<TxAudioOutput> createTxAudioOutput() override;
    bool bindSpeakerPlayback(std::weak_ptr<SpeakerFrameQueue> playback) override;
    ReceiveDispatch requestAudioStream(const AudioStreamRequest& request,
                                       const AudioStreamCompletion& completion = {}) override;
    ReceiveDispatch requestGraphicEq(const GraphicEqRequest& request) override;

    // The owned wire objects, on their worker threads. Non-owning to callers;
    // valid for the backend's lifetime. RadioModel grabs these post-construction
    // and its connection()/panStream() getters delegate to them.
    RadioConnection*  connection() const { return m_connection; }
    DaxReceive* daxReceive() const override;
    PanadapterStream* panStream()  const { return m_panStream; }

    quint64 statusEpoch() const { return m_statusIngress.epoch(); }
    void retireStatusSession(quint64 epoch) { m_statusIngress.retire(epoch); }
    // Backend decoders and tests only. Model receivers use the typed signals.
    FlexStatusIngress* statusIngress() { return &m_statusIngress; }
    FlexCommandSession& commandSession();
    void setCommandSessionForTest(FlexCommandSession* session) { initializeCommands(); m_commandsForTest = session; }
    void setRadioStateWriteHold(qint64 untilUtcMs) override { m_profileWriteHoldUtcMs = untilUtcMs; }

    // Test-only encoding/transport injection. Production routes are installed
    // internally and share the session's sequence allocator and reply ledger.
    using CommandReply = std::function<void(int, const QString&)>;
    using AudioCommandSink = std::function<bool(const QString&, CommandReply, const AudioControlGuard&)>;
    void setAudioCommandSinkForTest(AudioCommandSink sink);
    void setCommandSinkForTest(std::function<bool(const QString&, CommandReply)> sink);
    // Encoding-only observers cannot dispatch requests that need a radio reply.
    void setCommandSinkForTest(std::function<void(const QString&)> sink);
    void setDaxTxClientHandleProviderForTest(std::function<quint32()> provider);
    // The writer must recheck this guard immediately before writing LAN/WAN
    // text; the generic command sink cannot dispatch an ownership mutation.
    void setDaxTxCommandSinkForTest(
        std::function<bool(const QString&, CommandReply, const DaxTxRequestGuard&)> sink);
    // The same funnel for a write whose caller waits on the radio's answer
    // (TransmitControlRequest::answerTicket). The sink reports the reply code;
    // with none installed, such a request goes out unanswered.
    using AnsweredCommandSink =
        std::function<void(const QString&, std::function<void(bool applied)>)>;
    void setAnsweredCommandSinkForTest(AnsweredCommandSink sink) { m_answeredSink = std::move(sink); }
    bool answersTransmitControl() const override { return bool(m_answeredSink); }
    // Configuration writes share LAN/WAN sequencing and report actual dispatch.
    using SessionCommandSink = std::function<bool(const QString&, const SessionCommandGuard&,
                                                   const RadioControlCompletion&)>;
    void setSessionCommandSinkForTest(SessionCommandSink sink) { m_sessionSink = std::move(sink); }
    ReceiveDispatch requestSessionControl(const SessionControlRequest& request,
        const SessionCommandGuard& guard, const SessionControlCompletion& completion = {}) override;
    void setSetupCommandSinkForTest(std::function<bool(const QString&, const RadioSetupCompletion&)> sink);
    // Transverter and USB cable writes carry the entity they were aimed at, so
    // the final write can refuse one that was removed or replaced meanwhile.
    using SetupEntitySink = std::function<bool(const QString&, const RadioSetupCompletion&,
                                               const std::shared_ptr<SetupStatusLifetime>&)>;
    void setSetupEntityCommandSinkForTest(SetupEntitySink sink) { m_setupEntitySink = std::move(sink); }
    using TransferCommandSink = std::function<bool(const QString&, const FileTransferGuard&,
                                                    const RadioControlCompletion&)>;
    void setTransferCommandSinkForTest(TransferCommandSink sink) { m_transferSink = std::move(sink); }
    ReceiveDispatch requestWaveform(const WaveformRequest&, const RadioControlCompletion&,
        const FileTransferGuard&, const RadioControlFence&) override;
    ReceiveDispatch requestFileTransfer(const FileTransferRequest&, const FileTransferCompletion&,
        const FileTransferGuard&, const RadioControlFence&) override;
    using AdministrationCommandSink = std::function<bool(const QString&,
        const RadioControlCompletion&, const RadioControlFence&, const std::function<void()>&)>;
    void setAdministrationCommandSinkForTest(AdministrationCommandSink sink)
    { m_administrationSink = std::move(sink); }
    ReceiveDispatch requestRadioReboot(const RadioControlCompletion& completion,
        const RadioControlFence& current, const std::function<void()>& written) override;
    ReceiveDispatch requestCwAutoTune(int sliceId, CwAutoTuneAction action,
        const RadioControlCompletion& completion, const RadioControlFence& current) override;
    void requestTuneOutputSuppression(int bandId, bool suppressed, quint64 requestId) override;
    void setCwControlSinkForTest(FlexCwControls::ControlSink sink);
    ReceiveDispatch requestCwControl(const CwControlRequest& request,
        const TxCoordinator::Command& command) override;
    void prepareCwTransport(quint32 handle, const RadioControlFence& current) override;
    void retireCwTransport() override;
    ReceiveDispatch requestLocalPtt(const RadioControlCompletion& completion,
                                    const RadioControlFence& current) override;
    // Primary keying verbs use an operation-fenced writer, never the generic
    // command sink. The bool distinguishes key-on from cleanup, not authority.
    // Trusted engine composition supplies the original operation at dispatch.
    void setTxCommandSinkForTest(std::function<bool(const QString&, const TxCoordinator::Command&)> sink);
    using RepliedTxSink = std::function<bool(const QString&, const TxCoordinator::Command&, CommandReply)>;
    void setRepliedTxSinkForTest(RepliedTxSink sink) { m_repliedTxSink = std::move(sink); }
    using ServiceCommandSink = std::function<bool(const QString&, const RadioControlFence&, CommandReply)>;
    void setServiceCommandSinkForTest(ServiceCommandSink sink) { m_serviceCommandSink = std::move(sink); }
    // Queue admission and radio reply are separate. Replies run on the owner
    // thread; current is an immutable worker-safe fence at the terminal writer.
    using CwxCommandSink = std::function<bool(const QString&, const TxCoordinator::Command&,
                                             const RadioControlFence&, CommandReply)>;
    void setCwxCommandSinkForTest(CwxCommandSink sink) { m_cwxSink = std::move(sink); }
    // Operator configuration has a session/edit fence, never a TX generation.
    using CwxConfigurationSink = std::function<bool(const QString&, const RadioControlFence&)>;
    void setCwxConfigurationSinkForTest(CwxConfigurationSink sink) { m_cwxConfigurationSink = std::move(sink); }
    ReceiveDispatch requestCwTextControl(const CwTextRequest& request,
        const TxCoordinator::Command& command, const RadioControlFence& current,
        const CwTextCompletion& completion = {}) override;
    // Encoding-only slice injection; production uses the common command route.
    void setSliceCommandSinkForTest(std::function<void(const QString&)> sink);
    // Live model-string source for capabilities(). Call on the main thread,
    // where RadioModel lives — capabilities() is not thread-safe (no off-thread
    // caller exists yet; this documents the assumption).
    void setModelProvider(std::function<QString()> provider);
    void setFirmwareVersionProvider(std::function<QString()> provider);
    void refreshFirmwareCapabilities();
    void setAutoAgcThresholdLicenseProvider(std::function<bool()> provider);
    void setDspResetLicenseProvider(std::function<std::optional<bool>()> provider);
    void setIndependentTxSequenceProviderForTest(std::function<quint32()> sequence);
    TxRoutingPolicy txRoutingPolicy() const override
    {
        return {TxRoutingPolicy::StateSource::Interlock, TxRoutingPolicy::TimeoutScope::LocalClient,
                TxRoutingPolicy::DaxSelection::ClientStream};
    }
    IndependentTxControl independentTxControl() const override;
    bool independentTxReady() const override;
    void stopIndependentTx(const TxCoordinator::Operation& operation,
                           const TxCoordinator::StopRequest& request) override;

    // The capacity THIS radio declared in its discovery packet, as opposed to the
    // model-table estimate (#5594 item 3). Pushed from RadioModel, which owns
    // discovery. A value <= 0 means "not reported" and keeps the model-table
    // estimate. Emits capabilitiesChanged() when a value changes, since the
    // descriptor is what the control protocol serializes.
    void setRadioReportedCapacity(int maxSlices, int maxPanadapters) override;

    // ---- IRadioBackend ----
    RadioCapabilities capabilities() const override;
    void onRadioSessionEstablished() override;
    void syncReceiveDisplays(const ReceiveDisplays& desired) override;
    SpectrumDecodeScale setReceiveRange(quint32 id, float low, float high, bool waitForEcho) override;
    void cancelReceiveRange(quint32 id) override;
    void setReceiveHeight(quint32 id, int pixels) override;
    void setReceiveBufferBytes(int bytes) override;
    void setReceiveConcealment(bool enabled) override;
    std::optional<ReceiveStreamDiagnostics> receiveStreamDiagnostics() const override;
    void resetReceiveOrphans() override;
    std::optional<ReceiveTelemetry> receiveTelemetry() const override { return m_receiveTelemetry; }
    void retireReceiveData() override;
    void connectRadio(const RadioConnectRequest& request) override;
    void disconnectRadio() override;
    void disconnectRadio(const RadioDisconnectRequest& request) override;
    std::optional<ConnectionSession> connectionSession() const override;
    bool connectionClosing() const override;
    void decideConnectionCertificate(quint64 attempt, bool accept) override;
    bool hasCommandPlane() const override { return true; }
    ReceiverTopology receiverTopology() const override
    {
        return {ReceiverTopology::Capacity::RadioReports, ReceiverTopology::PanIds::Published,
                ReceiverTopology::SliceCreation::Observation, ReceiverTopology::Identity::ChassisReport,
                ReceiverTopology::Pacing::Radio};
    }
    bool acceptsClosedRegistration(quint64 epoch) const override;
    void registerReceiveTransport(const SessionCommandGuard&, const RadioControlCompletion&) override;
    QVector<AudioStreamDiagnostics> audioStreamDiagnostics() const override;
    void resetAudioStreamDiagnostics() override;
    ReceiveTransportResult startReceiveTransport(bool rebind = false) override;
    bool isConnected() const override;
    ReceiveDispatch requestRadioNickname(const QString& nickname,
                                         NicknameCompletion completion = {}) override;
    ReceiveDispatch requestSliceControl(int sliceId, const SliceControlRequest& request) override;
    ReceiveDispatch requestSliceCreate(const SliceCreateRequest& request,
                                       const SliceCreateCompletion& completion = {},
                                       const RadioControlFence& current = {}) override;
    ReceiveDispatch requestSliceRemove(int sliceId, const RadioControlCompletion& completion = {},
                                       const RadioControlFence& current = {}) override;
    ReceiveDispatch requestTxSlice(int sliceId, bool enabled,
                                   const RadioControlCompletion& completion = {},
                                   const RadioControlFence& current = {}) override;
    ReceiveDispatch requestFullDuplex(bool enabled, const RadioControlCompletion& completion = {},
                                      const RadioControlFence& current = {}) override;
    ReceiveDispatch requestSliceInventoryRefresh(const RadioControlCompletion& completion = {},
                                                 const RadioControlFence& current = {}) override;
    ReceiveDispatch requestTransmitControl(const TransmitControlRequest& request,
        TunePowerContext context = TunePowerContext::Deferred) override;
    ReceiveDispatch requestDaxTxOwnership(const DaxTxOwnershipRequest& request,
                                         DaxTxOwnershipCompletion completion = {}) override;
    ReceiveDispatch requestRadioSetup(const RadioSetupRequest& request,
                                      const RadioSetupCompletion& completion = {},
                                      const RadioControlFence& current = {}) override;
    ReceiveDispatch requestTxBand(const TxBandRequest& request,
                                  const RadioSetupCompletion& completion = {},
                                  const RadioControlFence& current = {}) override;
    ReceiveDispatch requestDvk(const DvkRequest& request, const TransmitServiceCompletion& completion,
                               const TxCoordinator::Command& fence = {},
                               const RadioControlFence& current = {}) override;
    ReceiveDispatch requestNavtex(const NavtexRequest& request, const TransmitServiceCompletion& completion,
                                  const TxCoordinator::Command& fence) override;
    ReceiveDispatch requestSpot(const SpotRequest& request, const QString& panId = {}) override;
    ReceiveDispatch requestPanControl(const QString& panId, const PanControlRequest& request) override;
    ReceiveDispatch requestSlicePreset(int sliceId, const SlicePresetRequest& request) override;
    ReceiveDispatch requestPanDisplay(const QString& panId, const QString& waterfallId,
        const PanDisplayRequest& request, const RadioControlCompletion& completion = {},
        const RadioControlFence& current = {}) override;
    ReceiveDispatch requestAntennaIq(const AntennaIqRequest& request,
                                     const AntennaIqCompletion& completion) override;
    ReceiveDispatch retuneAntennaIq(double centerMhz) override;
    void releaseAntennaIq() override;
    ReceiveDispatch showAntennaIq(const QString& panId, const QString& waterfallId) override;
    ReceiveDispatch requestPanLifecycle(const PanLifecycleRequest& request,
        const PanLifecycleCompletion& completion = {}, const RadioControlFence& current = {}) override;
    ReceiveDispatch requestProfile(const ProfileRequest& request,
                                   const RadioControlCompletion& completion = {},
                                   const RadioControlFence& current = {}) override;
    ReceiveDispatch requestMemory(const MemoryRequest& request,
                                  const RadioControlCompletion& completion = {},
                                  const RadioControlFence& current = {}) override;
    ReceiveDispatch requestWaveformEnv(const WaveformEnvRequest& request,
                                       const RadioControlCompletion& completion = {},
                                       const RadioControlFence& current = {}) override;
    ReceiveDispatch requestWaveformSession(const WaveformSessionRequest& request,
                                           const RadioControlCompletion& completion = {},
                                           const RadioControlFence& current = {}) override;
    void submitWaveformAudio(const QString& name, WaveformAudioPath path,
                             const std::vector<float>& mono) override;
    ReceiveDispatch requestPredistortion(const PredistortionRequest& request) override;
    void submitPredistortionFeedback(std::span<const float> iq, double fullScale, bool gap) override;
    // Where a hosted waveform's streams go, without a connected radio.
    void setWaveformRadioAddressForTest(const QHostAddress& address)
    { m_waveformRadioAddressForTest = address; }
    void setWaveformContestTimingForTest(int settleMs, int attemptScalePercent)
    { m_waveformContestTimingForTest = {settleMs, attemptScalePercent}; }
    ReceiveDispatch requestNtpSource(const NtpSourceRequest& request,
                                     const RadioControlCompletion& completion = {},
                                     const RadioControlFence& current = {}) override;
    ReceiveDispatch requestUsbCable(const UsbCableRequest& request) override;
    ReceiveDispatch requestUsbCableWrite(const QString& serial, const QByteArray& bytes) override;
    ReceiveDispatch requestTransverter(const TransverterRequest& request,
                                       const RadioSetupCompletion& completion = {}) override;
    void requestSliceTune(int sliceId, const SliceTuneRequest& request) override;
    void requestSliceFilter(int sliceId, const SliceFilterRequest& request) override;
    void requestSliceAgc(int sliceId, const SliceAgcRequest& request) override;
    ReceiveDispatch requestSliceAgcThresholdMode(int sliceId, AgcThresholdMode mode) override;
    ReceiveDispatch requestSliceDsp(int sliceId, const SliceDspRequest& request) override;
    ReceiveDispatch requestDspParameterReset(int sliceId, DspParameterResetTarget target,
                                             const RadioControlFence& current = {},
                                             const RadioControlCompletion& completion = {}) override;
    ReceiveDispatch requestDspParameter(int sliceId, const DspParameterRequest& request,
                                        const RadioControlFence& current = {},
                                        const RadioControlCompletion& completion = {},
                                        const std::optional<SessionCommandGuard>& editGuard = std::nullopt) override;
    ReceiveDispatch requestSliceAudio(int sliceId, const SliceAudioRequest& request) override;
    ReceiveDispatch requestSliceSquelch(int sliceId, const SliceSquelchRequest& request) override;
    ReceiveDispatch requestSliceRxAntenna(int sliceId, const QString& antenna) override;
    ReceiveDispatch requestSliceLock(int sliceId, bool locked) override;
    void setSliceFrequency(int sliceId, double hz) override;
    void setSliceMode(int sliceId, const QString& mode) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    void setPanCenter(const QString& panId, double hz,
                      PanCenterIntent intent) override;
    void createNotch(double centerHz, double widthHz) override;
    void setNotch(int notchId, const AetherSDR::NotchDelta& delta) override;
    void removeNotch(int notchId) override;
    void setNotchesEnabled(bool on) override;
    ReceiveDispatch requestDigitalVoice(const DigitalVoiceRequest&, const RadioControlFence&,
                                        const RadioControlCompletion&) override;
    void setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setAtu(bool start, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void abortCwText(const TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void invokeExtension(const QString& ns, const QString& verb,
                         quint64 requestId, const QVariant& arg = {}) override;

    // ---- status decode (aetherd RFC 2.3) ----

    // Drop the cached amp/tuner encode handles (#4198). Called on radio
    // disconnect/reset, where RadioModel clears the model-side presence outside
    // the decode path — without this the stale handle could survive a reconnect
    // to a *different* radio and be used to build a bogus relay command.
    // Relay one ingress radio/client report, then any capability revision a
    // model-name change causes.
    void acceptRadioStatus(const RadioStatusObservation& observation);
    void clearExtensionHandles();

signals:
    void clientHandleReceived();
    void radioMessageReceived(const QString& text, AetherSDR::MessageSeverity severity);
    void tuneOutputAvailabilityChanged();
    // The radio's report on a firmware image (Flex-only; RadioModel relays it).
    void fileUpdateReported(const AetherSDR::FirmwareUpdateStatus& status);
    // A band's TX settings (Flex-only; RadioModel keeps the table).
    void txBandChanged(const AetherSDR::TxBandDelta& delta);
    // A stream's status facts (Flex-only; the model's stream rules read them).
    void streamStatusObserved(const AetherSDR::StreamStatusDelta& delta);
    // A radio spot's status (Flex-only; SpotModel keeps the spots).
    void spotStatusObserved(const AetherSDR::SpotStatusDelta& delta);
    // The radio's graphic EQ status (Flex-only; EqualizerModel applies it).
    void graphicEqStatusObserved(const AetherSDR::GraphicEqStatus& status);
    // The radio's waveform status (Flex-only; FlexWaveformModel applies it).
    void waveformStatusObserved(const AetherSDR::WaveformStatusDelta& status);
    // An ATU status for a tuner whose handle the radio has not named yet
    // (Flex-only); RadioModel applies it only while a tuner is present.
    void unaddressedTunerStatus(const AetherSDR::TunerDelta& delta);
    // The radio's interlock status (Flex-only; RadioModel owns TX ownership).
    void interlockStatusObserved(const AetherSDR::InterlockStatusDelta& delta);

private:
    void initializeCommands();
    void initializeDesktopPd();
    void lendRadioToDesktopPd();
    [[nodiscard]] bool desktopPdEngaged() const;
    FlexDesktopPd* m_desktopPd{nullptr};                 // owned; null where it is not built
    std::shared_ptr<FlexPdAudioTap> m_desktopPdAudio;
    // Close the hosted waveform, if any: unregister it, release its streams and
    // report Closed (unless `report` is false, for the destructor).
    void closeWaveformSession(const QString& reason, bool report = true);
    QPointer<FlexWaveformTransport> m_waveformSession;  // owned; at most one
    QString m_waveformSessionName;
    RadioControlCompletion m_waveformOpenCompletion;     // until Opened or Failed
    QHostAddress m_waveformRadioAddressForTest;
    std::optional<std::pair<int, int>> m_waveformContestTimingForTest;
    bool dispatchCommand(const QString& command, const FlexCommandSession::Options& options,
                         FlexCommandSession::Completion completion);
    bool dispatchControl(const QString& command, const RadioControlCompletion& completion,
                         const FlexCommandSession::Options& options = {},
                         RadioControlReply::Kind refusal = RadioControlReply::Kind::Failed);
    bool dispatchWire(const QString& command, CommandReply reply = {},
                      const FlexCommandSession::Options& options = {});
    bool m_wanMode{false};
    QPointer<FlexCommandSession> m_commandsForTest;
    qint64 m_profileWriteHoldUtcMs{0};
    SetupEntitySink m_setupEntitySink;
    quint64 m_radioModelRevision{0};
    void send(const QString& cmd);
    void sendTx(const QString& cmd, const TxCoordinator::Command& command);
    void sendSlice(const QString& cmd);   // guarded slice path (§6)
    void sendSliceTune(int sliceId, const SliceTuneRequest& request);

    void initializeReceiveData();
    void drainReceiveData(quint64 generation);
    std::shared_ptr<SpeakerFrameQueue> m_speaker;
    std::shared_ptr<FlexReceiveData> m_receiveData;
    void registerReceivePort(const SessionCommandGuard&, const RadioControlCompletion&, bool retry);
    void resetReceiveObservations();
    quint64 m_receiveBinding{0};
    ReceiveTelemetry m_receiveTelemetry;
    std::unique_ptr<FlexCwControls> m_cwControls;
    FlexStatusIngress m_statusIngress;
    FlexAntennaIqSource m_antennaIq{this};
    // How each panadapter and waterfall is set up, as sent or reported, for
    // the second antenna's picture.
    void noteDisplayLook(const QString& id, const QString& fields);
    void noteDisplayLook(const DisplayObservation& observation);
    QHash<QString, QMap<QString, QString>> m_displayLooks;
    std::unique_ptr<FlexLanSession> m_lanSession;
    std::unique_ptr<FlexWanSession> m_wanSession;
    RadioConnection*  m_connection{nullptr};    // owned; lives on m_connThread
    QThread*          m_connThread{nullptr};    // owned (this-parented)
    PanadapterStream* m_panStream{nullptr};     // owned; lives on m_networkThread
    QThread*          m_networkThread{nullptr}; // owned (this-parented)
    std::function<bool(const QString&, CommandReply)> m_sink;
    std::function<bool(const QString&, const RadioControlFence&, CommandReply,
                       const std::optional<SessionCommandGuard>&)> m_dspCommandSink;
    quint64 m_commandSinkGeneration{0};
    TransferCommandSink m_transferSink;
    AudioCommandSink m_audioSink;
    std::function<bool(const QString&, CommandReply, const DaxTxRequestGuard&)> m_daxTxSink;
    std::function<quint32()> m_daxTxClientHandleProvider;
    quint64 m_daxTxSession{0};
    AnsweredCommandSink m_answeredSink;
    std::function<bool(const QString&, const RadioSetupCompletion&)> m_setupSink;
    // As m_setupSink, waiting NtpSourceRequest::kListTimeoutMs for the reply.
    std::function<bool(const QString&, const RadioSetupCompletion&)> m_ntpListSink;
    SessionCommandSink m_sessionSink;
    AdministrationCommandSink m_administrationSink;
    quint64 m_nicknameSession{0};
    quint64 m_nicknameRequest{0};
    quint64 m_nicknameAppliedRequest{0};
    quint64 m_tuneOutputSession = 0;
    QMap<int, quint64> m_tuneOutputRequests;
    QSet<int> m_tuneOutputKnownBands;
    std::function<bool(const QString&, const TxCoordinator::Command&)> m_txSink;
    RepliedTxSink m_repliedTxSink;
    ServiceCommandSink m_serviceCommandSink;
    CwxCommandSink m_cwxSink;
    CwxConfigurationSink m_cwxConfigurationSink;
    std::function<void(const QString&)> m_sliceSink;
    std::function<QString()> m_modelProvider;
    bool firmwareAtLeast(const QVersionNumber& minimum) const;
    int nrsLevelMaximum() const;
    int m_announcedNrsLevelMaximum = 100;
    bool m_announcedCwProfiles = false;
    std::function<QString()> m_firmwareVersionProvider;
    std::function<bool()> m_autoAgcThresholdLicenseProvider;
    std::function<std::optional<bool>()> m_dspResetLicenseProvider;
    std::function<quint32()> m_sequenceProvider;

    // Radio-declared capacity (#5594 item 3), 0 until the radio says. Cleared by
    // clearExtensionHandles() on disconnect so a different radio cannot inherit
    // the previous one's limits.
    int m_reportedMaxSlices{0};
    int m_reportedMaxPanadapters{0};

    // The model name the last capabilitiesChanged() announcement described
    // (#5594, M1). Flex's whole capability table is derived from the model name
    // — capabilitiesFor(caps.model) seeds maxSlices, the DSP tier and the rest —
    // and that name arrives in a `radio ...` status AFTER the connect edge, so
    // without this the descriptor silently changed with nothing announcing it.
    // Held here rather than compared through m_modelProvider so the guard does
    // not depend on radioChanged being delivered synchronously.
    // Cleared by clearExtensionHandles() on disconnect: a reconnect to a
    // DIFFERENT radio must announce again.
    QString m_announcedModel;

    // Lets a test drive a completed lookup without a network peer; the schema
    // re-read in applyPublishedReleases() cannot be pinned any other way.
    friend class FlexBackendTestAccess;

    // The newest SmartSDR release FlexRadio publishes, empty until known.
    // Reported through capabilities() so the status bar can say whether the
    // connected radio is behind without any code above the seam knowing where
    // SmartSDR releases are listed.
    //
    // ASKED ONLY ON CONNECT TO A FLEX. flexradio.com is contacted when this
    // backend reaches a radio — never at launch, never for a station that
    // connects to something else, never for one that only opens the app. A
    // SUCCESSFUL answer is cached in AppSettings as one family-wide feature
    // document, so for a day a disconnect and reconnect, a switch between
    // radios, and a later launch all reuse it instead of asking.
    //
    // What this does NOT bound: a failed lookup writes nothing, so no window
    // starts and every later connect asks again until one succeeds. And a
    // cached answer older than a day is still adopted (and drawn) while the
    // refresh runs, and stays if that refresh fails — so an offline station
    // keeps showing its last verdict, however old.
    QMap<int, QString> m_publishedReleases;
    FirmwareStager* m_firmwareVersions{nullptr};
    bool m_firmwareLookupInFlight{false};

    // Records a completed lookup: caches it under the schema read at that
    // moment, and publishes it if it changed. Split out of the completion
    // lambda so a test can drive it without a live HTTP peer.
    void applyPublishedReleases(const QMap<int, QString>& releases);

    // Loads the cached published releases, and looks them up again only if that
    // cache is missing or stale. Driven by onRadioSessionEstablished(), so it
    // covers a SmartLink session as well as a LAN one.
    void refreshPublishedFirmwareVersion();

    // The family-wide AppSettings feature document holding that cache.
    static constexpr const char* kPublishedFirmwareFeature = "publishedFirmware";
    static constexpr int kPublishedFirmwareSchema = 2;
};

}  // namespace AetherSDR
