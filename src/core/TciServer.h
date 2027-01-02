#pragma once
#ifdef HAVE_WEBSOCKETS

#include "DaxTxAudioPermit.h"
#include "TciExtensionNotice.h"
#include "TciExtensionSet.h"
#include "TciProtocol.h"
#include "TciClient.h"
#include "TciLocalClient.h"
#include "TciAudioHeader.h"
#include "TciIoWorker.h"
#include <QThread>
#include "TciRoutingState.h"
#include "TciTrxMap.h"
#include "TciIqDecimator.h"
#include "IcomTciUnkeySettle.h"
#include "PcmFrame.h"
#include "TxCoordinator.h"
#include "core/backends/SliceLifecycleRequest.h"
#include "models/RadioSwrValidityFilter.h"

#include <QWebSocketProtocol>  // CloseCode for the m_rxClose test seam
#include <QObject>
#include <QPointer>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QSet>
#include <QString>
#include <QVariant>
#include <QVariantMap>
#include <QVector>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QWebSocketServer;
class QWebSocket;
class QTimer;

namespace AetherSDR {

class RadioModel;
class IRadioBackend;
class AudioEngine;
class SliceModel;
class PanadapterModel;
class Resampler;
class TciRxConverter;

// Read-only snapshot of one connected TCI client, surfaced to the Radio
// Setup → TCI tab. TCI has no client-identity handshake, so a client is
// only ever known by its network endpoint plus the stream subscriptions
// it has requested — plus, for a same-machine client, the OS's answer to
// "which local process owns that socket" (#5087), resolved best-effort
// after connect and empty until/unless it lands.
struct TciClientInfo {
    QString peerAddress;
    quint16 peerPort{0};
    QString processName;      // empty when unresolved or remote
    QString processExe;
    QString processVersion;   // empty when not discoverable
    bool    audio{false};
    int     audioReceiver{-1};   // -1 = all receivers
    bool    iq{false};
    bool    rxSensors{false};
    bool    txSensors{false};
    bool    hwSensors{false};
    // An in-process client (a CTR2 USB link) has no address; this names it.
    QString localLabel;
};

// TCI WebSocket server — exposes radio state and audio over the TCI protocol.
// Phase 1: text commands (VFO, mode, filter, TX, RIT/XIT, CW, spots)
// Phase 2: binary RX/TX audio streaming
//
// Threading: this controller and every model access stay on the model owner's
// thread. TciIoWorker owns the sockets, audio conversion and chrono on a
// dedicated thread. The worker never waits for the controller; diagnostics
// are cached and PCM ingress passes owning frames through a bounded mailbox.

class TciServer : public QObject {
    Q_OBJECT
    friend class TciServerReviewTest;
    friend class TciSliceLifecycleTestAccess;
    friend class TciRxAudioTest;
    friend class TciHostIqTest;
    friend class Hl2TciSignalingTest;
    friend class TxOperationIntegrationTestAccess;
    friend class HostCwTextTciTestAccess;
    friend class TciAntennaExtensionTest;
    friend class TciHwSensorsTestAccess;
    friend class TciExtensionSetTest;
    friend class TciHl2ExtensionTest;
    friend class TciTxPassbandExtensionTest;
    friend class TciRxGainExtensionTest;
    friend class TciSpanExtensionTest;
    friend class TciTxPowerExtensionTest;

public:
    explicit TciServer(RadioModel* model, QObject* parent = nullptr);
    ~TciServer() override;

    bool start(quint16 port = 50001);
    void stop();

    bool isRunning() const;
    std::shared_ptr<TciTextTrace> textMonitor() const { return m_io->textMonitor(); }
    quint16 port() const;
    int clientCount() const { return m_clientCount.load(std::memory_order_acquire); }

    // Automation-only diagnostics. This never changes protocol or radio state;
    // it projects the routing state machine and deferred work into JSON for the
    // local automation bridge's `tci routes` action.
    QJsonObject routingSnapshot() const;

    // Owner-thread projection of the live native receive route. Valid while
    // its revocation token is current, independently of listener state.
    TciRxBinding sliceRxBinding(int sliceId) const;

    // TCI receiver that receives this slice's DAX audio, or -1 without a route.
    int daxAudioReceiverForSlice(const SliceModel* slice) const;

    // Snapshot of all currently connected clients (endpoint + subscriptions).
    // Cheap to call; intended for the Radio Setup → TCI tab on demand and
    // whenever clientsChanged() fires.
    QVector<TciClientInfo> connectedClients() const;

    // An in-process client with no socket (RFC #7720): see TciLocalClient.
    // Only while the server is running; otherwise nullptr, with the reason in
    // *whyNot. The caller owns the result; deleting it disconnects the client.
    TciLocalClient* attachLocalClient(const QString& label, QString* whyNot = nullptr);

    void setAudioEngine(AudioEngine* audio);
    void setLineOutIncludeTx(bool enabled);
    bool lineOutIncludeTx() const { return m_lineOutIncludeTx; }
    void setLineOutPcAudioOffConsent(bool enabled);
    bool lineOutPcAudioOffConsent() const { return m_lineOutPcAudioOffConsent; }
    // "Allow TCI clients to change HL2 hardware", off by default: whether an
    // aethersdr_hl2_* set is accepted. Reads answer either way. Persisted in
    // the TciExtensions settings object.
    void setHl2HardwareChangesAllowed(bool allowed);
    bool hl2HardwareChangesAllowed() const { return m_hl2HardwareChangesAllowed; }
    // The application owns PC Audio preferences; refresh after its toggle.
    void updateLineOutCapture();
    // Thread-safe owning ingress, safe even if a source callback overlaps
    // controller destruction. The closure contains no controller pointer.
    std::function<void(int, const PcmFrame&)> daxPcmSink() const;

    // Broadcast a master-volume change to all connected TCI clients. Called
    // by MainWindow whenever the GUI master volume slider moves so remote
    // controllers (e.g. aether_pad) stay in sync. Idempotent — clients
    // re-applying the value they just sent is harmless.
    void broadcastMasterVolume(int pct);

    // Center lock for `rx_ctun_ex` (Thetis extension). It is MainWindow
    // state, so MainWindow hands in a setter and a query, both by slice id.
    void setCenterLockHandlers(std::function<void(int sliceId, bool locked)> set,
                               std::function<bool(int sliceId)> query);

    // Whether the GUI shows these two slices as a split pair (the SPLIT
    // badge). It is MainWindow state: a split can have its TX slice on a pan
    // of its own (#7669), which looks like an independent receiver from here.
    // Unset (no GUI) = two slices on the same pan are a pair.
    void setGuiSplitPairQuery(std::function<bool(int rxSliceId, int txSliceId)> query);

    // TCI TX gain (0.0–1.0). Applied to outbound TX audio from WSJT-X/JTDX
    // before the radio.  Decoupled from DaxTxGain (#1627) — the DAX bridge
    // and TCI maintain independent gain settings.  Persists to TciTxGain.
    void setTxGain(float gain);
    float txGain() const { return m_txGain; }

    // TCI TX overflow handling.  After gain, samples whose magnitude
    // exceeds full-scale (±1.0) are handled per this mode:
    //   Clip     — saturating clamp to ±1.0 (legacy default, defensive)
    //   NaNGuard — pass-through; only zero NaN/Inf (preserves bit-exactness
    //              for legitimate digital-mode tones at the cost of letting
    //              malformed >1.0 clients through)
    //   Measure  — pure bypass; count clip events but never mutate samples
    // Persists to TciTxOverflowMode (0/1/2).
    enum class OverflowMode : int { Clip = 0, NaNGuard = 1, Measure = 2 };
    void setOverflowMode(int mode);
    int overflowMode() const { return static_cast<int>(m_overflowMode); }

    // Per-channel TCI RX attenuation, from silence through unity (0.0-1.0).
    // Independent of DAX bridge gain; channels 1-8 persist to TciRxGain<channel>.
    void setRxChannelGain(int channel, float gain);
    float rxChannelGain(int channel) const;

    // Wire slice signals for state change broadcasts
    void wireSlice(int trx, SliceModel* slice);

    // A command group of the opt-in extension set joins here, with the
    // capability that offers it. Enabled clients hear the new list at once.
    bool registerExtensionGroup(TciExtensionSet::Group group);
    void wireSpotModel();
    void notifySpotClicked(int spotIndex, SliceModel* slice = nullptr);
    void rearmDaxForProfileLoad();

public slots:
    // Independent typed receive routes. Slice metadata must match sliceId;
    // DAX remains the fixed 24 kHz stereo Auxiliary domain.
    void onSlicePcmReady(int sliceId, const PcmFrame& frame);
    void onDaxPcmReady(int channel, const PcmFrame& frame);
    void onIqDataReady(int channel, const QVector<float>& samples, int sampleRate);
    // IQ from a backend that has its own (HL2): native float32 I/Q pairs for
    // one slice, centred on its pan. See IRadioBackend::sliceIqFrameReady.
    void onSliceIqReady(int sliceId, const QByteArray& iqFloat32, int sampleRate);
    // Waterfall row from PanadapterStream — forwarded to spectrum_event subscribers
    void onWaterfallRowReady(quint32 streamId, const QVector<float>& binsDbm,
                             double lowMhz, double highMhz,
                             quint32 timecode, qint64 emittedNs);
    // RadioModel reports stream retirement across backend swaps. Resolve
    // the channel again before routing samples from its replacement.
    void onDaxStreamUnregistered(int channel, quint32 streamId);

signals:
    void lineOutIncludeTxChanged(bool enabled);
    void lineOutPcAudioOffConsentChanged(bool enabled);
    void hl2HardwareChangesAllowedChanged(bool allowed);
    void clientCountChanged(int count);
    void rxBindingsChanged();
    // Fired whenever the client list or any client's subscriptions change
    // (connect, disconnect, audio start/stop). The TCI tab repopulates on
    // this signal.
    void clientsChanged();
    // Raw TCI text traffic for the embedded monitor. direction is
    // "rx" (received from a client) or "tx" (broadcast to clients).
    // One emission per logical message. Binary audio/IQ frames are
    // never emitted; high-rate text broadcasts like rx_smeter ARE
    // emitted but can be muted per-command via the monitor's
    // suppression list to keep the stream readable.
    void tciMessage(const QString& direction, const QString& text);
    void rxLevel(int channel, float rms);  // 1-based channel, pre-fader RMS
    void txLevel(float rms);                // RMS of post-gain TCI TX audio
    // Emitted when a TCI client sends `volume:N;` (master volume SET).
    // MainWindow handles it by calling the same path as the title bar
    // master volume slider — m_audio->setRxVolume() (or lineout when PC
    // audio is off) plus persistence to AppSettings.
    void masterVolumeRequested(int pct);
    // An `aethersdr_rx_antenna` set names a listed port for this slice, even
    // the one in use: emitted before the set, as the RX antenna menus emit
    // flexRxAntennaSelected, so MainWindow releases a KiwiSDR virtual antenna.
    void rxAntennaSetByTci(int sliceId);
    // A client's cw_macros or cw_msg was refused because another client holds
    // TCI PTT (#8081). Once per run of refusals from that client, as keyer:
    // logs its refusal. Each client is named by its endpoint, plus its local
    // process when the OS named it, as the Network Diagnostics table shows it.
    void cwTextRefusedForTciPtt(const QString& refusedClient, const QString& pttClient);
    // A client asked to key with its own audio in a mode that sends only the PC
    // microphone. TCI has no reply that says why, so the operator is told.
    void clientAudioRefusedForMode(const QString& client, const QString& mode);

private:
    // Shared by network and in-process clients: per-client state, the init
    // burst and the first sync. The caller has set the client's sinks.
    void addClient(TciClient* ws);
    // An in-process client's text, handled as a network client's text frame.
    void deliverLocalText(TciClient* ws, const QString& text);
    class LocalClient;
    friend class LocalClient;

private slots:
    void onClientOpened(std::shared_ptr<TciClientLifetime> lifetime, QHostAddress address, quint16 endpointPort);
    void onClientDisconnected();
    void onTextMessage(const QString& msg);
    void onBinaryMessage(const QByteArray& data);
    void broadcastStatus();
    // Sends hw_sensors to each enabled client whose interval is due, then
    // re-arms m_hwSensorsTimer for the earliest next one. Parked (stopped)
    // while the radio is disconnected; the reconnect re-arms it.
    void serviceHwSensors();

private:
    struct ClientState;

    // tx_sensors goes out while this station's transmitter carries RF:
    // MOX/PTT, tune, or a key the radio reports, and only while this station
    // holds the transmitter.
    static bool txSensorsKeyed(RadioModel& model);

    // Controller-side cleanup plus a one-way barrier that destroys worker
    // sockets on their owning thread. Never asks the worker to access a model.
    void stopIo();

    // Rate-limited drive:/tune_drive: relay (#4161). queue* is the signal
    // entry point; broadcast* does the de-duped send.
    void queuePowerBroadcast();
    void broadcastPower();

    void sendInitBurst(TciClient* client);
    // Diagnostic: log + send a text reply to one client (per-command echoes
    // bypass the central dispatch log, so route them here for visibility).
    void replyText(TciClient* ws, const QString& msg);
    void broadcastSpotClicked(const QString& callsign, long long frequencyHz,
                              int trx, int channel);
    void broadcastSliceFrequencies(SliceModel* slice);
    // Announce split_enable:0 when trx 0 enters or leaves split.
    void publishMainSplit();
    // Record a client's split request on the model so the GUI shows it. Queued
    // and coalesced: a request and its TX route settle in several steps.
    void scheduleClientSplitSync();
    void syncClientSplit();
    bool m_clientSplitSyncQueued{false};
    // The TX slice when it is trx 0's VFO B, else nullptr. A Flex has one TX
    // slice for the whole radio, so TX on another slice is not by itself a
    // split: it may be an independent receiver transmitting (#8213).
    SliceModel* mainVfoB() const;
    // The one definition of "trx 0 is in split", for broadcasts, init burst and GET.
    bool mainSplitActive() const;
    bool splitRequestedForMain() const;
    // Another receiver's split request is held: say nothing about trx 0's
    // split or VFO B until it ends (the routing state holds one request).
    bool mainSplitHeld() const;
    // Drops the split request `client` made; true when one was held.
    bool releaseSplitRequestOf(const TciClient* client);
    // Some connected client declared this slice as its audio receiver.
    bool sliceClaimedAsReceiver(const SliceModel* slice) const;
    void broadcastTxPermission(SliceModel* slice);
    void broadcastTxPermissions();
    void publishActiveTrx();
    QString activeSliceStateLine() const;
    void registerActiveSliceGroup();
    SliceModel* sliceForPanId(const QString& panId) const;
    void broadcast(const QString& msg);
    // The extension set's one gate: nothing reaches a client that has not
    // enabled it. Every extension line goes through sendExtensionText().
    void sendExtensionText(ClientState& client, const QString& msg);
    void broadcastExtension(const QString& msg);
    void advertiseExtensions(ClientState& client, bool onlyIfChanged);
    // Sends the list, with every state line, to each enabled client that
    // holds an older one. A group whose gate moves without capabilitiesChanged
    // calls this when it moves. True when every enabled client (at least one)
    // was behind and has now been sent it all, so a notice of the group's own
    // for the same change would repeat it; the groups' `resent` hooks run then.
    bool announceExtensionSet();
    void handleExtensionEnable(TciClient* ws, const QString& cmd);
    void handleExtensionCommand(TciClient* ws, const QString& cmd);
    // Extension group `hl2` (TciHl2Extension.h).
    void registerHl2Group();
    TciExtensionSet::Result handleHl2(const QString& name, const QStringList& args);
    bool hl2Offered() const;
    QStringList hl2StateLines();
    // hw.get, answered synchronously by the backend; nullopt if it did not.
    std::optional<QVariantMap> hl2Hardware();
    QString hl2FilterBoardLine();
    void bindHl2Backend();
    void onHl2ExtensionResult(quint64 requestId, const QVariant& result);
    void onHl2ExtensionError(quint64 requestId, const QString& reason);
    void onHl2ExtensionStatus(const QString& ns, const QString& kind, const QVariantMap& fields);
    void queueHl2FilterNotice();
    bool broadcastHl2FilterBoard();
    QString hl2SetRefusal() const;
    void warnHl2SetRefused(const QString& refusal);
    void onHl2TransmitStateChanged();
    // Applies the newest filter board set held in the rate window.
    void flushHl2Set();
    // Extension group `tx_filter_band` (TciTxPassbandExtension.h).
    void registerTxPassbandGroup();
    TciExtensionSet::Result handleTxPassband(const QStringList& args);
    bool txPassbandOffered() const;
    QString txPassbandStateLine() const;
    int extensionTxTrx() const;
    void queueTxPassbandNotice();
    bool broadcastTxPassband();
    // Extension groups `rx_rf_gain`, `rx_auto_rf_gain`, `rx_overload`
    // (TciRxGainExtension.h).
    void registerRxGainGroups();
    void wireRxGainPan(PanadapterModel* pan);
    void wireRxGainSlice(SliceModel* slice);
    bool rxGainOffered() const;
    bool rxAutoGainOffered() const;
    bool rxOverloadOffered() const;
    // The trx's pan, while it has a published dB range.
    PanadapterModel* rxGainPanForTrx(int trx) const;
    QList<int> rxGainTrxs() const;
    QStringList rxGainStateLines() const;
    TciExtensionSet::Result handleRxGain(const QString& name, const QStringList& args);
    TciExtensionSet::Result handleRxAutoGain(const QStringList& args);
    void queueRxGainNotice(const QString& panId, bool range);
    void queueRxGainTrxNotice(int trx);
    bool broadcastRxGain();
    bool broadcastRxAutoGain();
    bool broadcastRxOverload();
    bool anyExtensionClient() const;
    // Extension group `rx_span` (TciSpanExtension.h).
    void registerSpanGroup();
    void wireSpanSlice(SliceModel* slice);
    void wireSpanPan(PanadapterModel* pan);
    bool spanOffered() const;
    QString spanRatesLine() const;
    // The span of trx's pan in Hz, with the pan's limits (0 when unknown);
    // nullopt when trx has no live slice or its pan has no model.
    std::optional<qint64> spanForTrx(int trx, qint64* minHz = nullptr,
                                     qint64* maxHz = nullptr) const;
    QHash<int, qint64> currentSpans() const;
    QStringList spanStateLines() const;
    TciExtensionSet::Result handleSpan(const QString& name, const QStringList& args);
    void queueSpanNotice();
    bool broadcastSpan();
    void armSpanAnswerTimer();
    void broadcastBinary(const QByteArray& data);
    // Extension group `tx_power_max` (TciTxPowerExtension.h).
    struct TxPowerMax {
        int trx{-1};    // -1: not offered
        int watts{0};   // TransmitModel::maxPowerLevel()
        bool operator==(const TxPowerMax&) const = default;
    };
    void registerTxPowerMaxGroup();
    void wireTxPowerMaxSlice(SliceModel* slice);
    TxPowerMax currentTxPowerMax() const;
    bool txPowerMaxOffered() const;
    QString txPowerMaxLine(const TxPowerMax& state) const;
    TciExtensionSet::Result handleTxPowerMax(const QStringList& args);
    bool broadcastTxPowerMax();
    // Extension groups `rx_antenna` and `tx_antenna` (TciAntennaExtension.h).
    enum class AntennaLine { RxList, RxSelection, TxList, TxSelection };
    static constexpr int kAntennaLineKinds = 4;
    static_assert(static_cast<int>(AntennaLine::TxSelection) + 1 == kAntennaLineKinds);
    void registerAntennaGroups();
    void wireSliceAntennas(SliceModel* slice);
    TciExtensionSet::Result handleAntenna(bool tx, const QString& name,
                                          const QStringList& args);
    bool antennaOffered(bool tx) const;
    QStringList antennaWireList(bool tx, const SliceModel* slice) const;
    QStringList antennaStateLines(bool tx) const;
    QString antennaLine(AntennaLine kind, int trx) const;
    // Keyed, for the extension set's refusals: a transmit operation still
    // held (a finished over awaiting stop evidence is not, once fresh RX is
    // seen: RadioModel::transmitIdleForSelection()), the radio transmitting,
    // TransmitModel transmitting, tuning or in MOX, or a TCI key held. Unlike ReceiveControlGuard::checkTransmit() it
    // has no radio-confirmed idle term: in the HL2 transmit tail the backend
    // refuses (requestTxRoute).
    bool extensionKeyed() const;
    // Clears the refusal latch once nothing is keyed any more.
    // Unkeyed: the next keyed refusal (TX antenna, span) warns again.
    void rearmKeyedRefusals();
    // Every end of a TCI key goes through here, so the latch is re-armed.
    void clearTciPttClient();
    // A slice's list moved: a resend to every enabled client carries it,
    // else the one line is queued.
    void antennaListMoved(AntennaLine kind, SliceModel* slice);
    void queueAntennaNotice(AntennaLine kind, int trx);
    bool broadcastAntennas();
    SliceModel* sliceForTrx(int trx) const;
    // No first-slice fallback — for paths that key the radio (#4547).
    SliceModel* sliceForTrxStrict(int trx) const;
    // The receiver a client is actually operating: its declared audio_start
    // receiver when it has one, else the trx it put on the wire (#4547).
    int effectiveTrx(TciClient* client, int requestedTrx) const;
    // The trx number that is on the air, -1 in receive. It is the number
    // broadcastActualTxState() names, so a client told `true` for a number is
    // also told when that number's over ends (#8234). A `trx` line that answers
    // a client therefore compares with the number the client sent, without
    // effectiveTrx(), which decides only what a key-up keys.
    int onAirTrx() const;
    // The number a new over is announced with: the one its TCI PTT holder
    // sent, or else the TX slice's.
    int txStateTrx() const;
    // With a requester, slices that OTHER clients operate as their receiver
    // (declared audio_start receiver, the same signal effectiveTrx() reads)
    // are flagged so resolveVfoB() never adopts one as the requester's VFO B
    // (#5193). Without a requester no slice is flagged.
    QVector<TciSliceEndpoint> routingEndpoints(const TciClient* requester = nullptr) const;
    // Diagnostics helpers for the PTT routing decision log.
    static const char* txRouteOwnerName(TciRoutingState::TxRouteOwner owner);
    // "<sliceId>(trx<n>)", "<sliceId>(gone)" for a slice that is no longer
    // live, "none" for a negative id. The wire speaks trx and the router
    // speaks slice ids; the log has to state both or it cannot be read
    // against a client transcript.
    QString sliceTag(int sliceId) const;
    void handleVfoRequest(TciClient* client, const TciProtocol::VfoRequest& request);
    void handleSplitRequest(TciClient* client, const TciProtocol::SplitRequest& request);
    void handleTrxRequest(TciClient* client, const TciProtocol::TrxRequest& request);
    void handleTrxRequest(TciClient* client, const TciProtocol::TrxRequest& request,
                          const TxCoordinator::Request& txRequest, bool wantsAudio,
                          const DaxTxAudioPermit& daxPermit);
    void retireTrxRequest(TciClient* client, const TxCoordinator::Request& request);
    void holdKeyUpForRelease(TciClient* client, const TciProtocol::TrxRequest& request,
                             const TxCoordinator::Request& txRequest, bool wantsAudio,
                             const DaxTxAudioPermit& daxPermit);
    bool trxWantsAudio(TciClient* client, const TciProtocol::TrxRequest& request) const;
    // The slice a key-up for trx would transmit on now, or null.
    const SliceModel* pttSliceSnapshot(TciClient* client, int trx) const;
    void tuneSliceAndConfirm(
        TciClient* client, int trx, int channel, int sliceId, long long frequencyHz);
    void promoteTxSliceAndContinue(int sliceId, std::function<void(bool)> continuation);
    // As above, with the backend's reply passed up: a caller that must tell a
    // keyed refusal (RadioControlReply::kRefusedWhileKeyed) from any other.
    void promoteTxSliceWithReply(int sliceId,
                                 std::function<void(bool, const RadioControlReply&)> continuation);
    void reapCreatedVfoBSlice(int sliceId);
    void createTxSliceForVfoB(TciClient* client,
        const TciProtocol::VfoRequest& request,
        SliceModel* rxSlice,
        const QString& routeConfirmation = {},
        bool splitOnly = false);
    void reportVfoBRouteFailure(TciClient* client,
        const TciProtocol::VfoRequest& request,
        const QString& reason,
        bool rejectSplit);
    // True when the connected backend runs the modulator/demodulator in this
    // process (HL2) instead of inside the radio — hence has no DAX data plane.
    bool hostModulatingBackend() const;
    void prepareTxAudio();
    void startTxChrono(TciClient* client, int trx);
    void notePttRequest(const TciProtocol::TrxRequest& request);
    void notePttOutcome(const QString& outcome);
    void beginIcomUnkeySettle();
    void finishIcomUnkeySettle(quint64 generation);
    void stopTxChrono();
    void requestTciPttOff();
    void abortTciPtt();
    quint64 beginRouteTransition();
    void finishRouteTransition(quint64 generation);
    void drainDeferredRoutingAndPtt();
    void onRadioTransmittingChanged(bool transmitting);
    void onRadioTransmitConfirmed(bool transmitting);
    void broadcastActualTxState(bool transmitting);
    void handleTuneRequest(TciClient* client, const TciProtocol::TuneRequest& request);
    // cw_msg / cw_macros text goes out under the client's own TX request.
    void handleCwTextSend(TciClient* client, const TciProtocol::CwTextSend& request);
    // Records this client's cw_macros_stop as its own closure, once its
    // queued clear has run, when nothing else stopped or cleared before it.
    void noteCwMacrosStop(TciClient* client);
    // Records the stop and clear counts as this client's CW text is admitted.
    void noteCwTextAdmitted(TciClient* client, TciCwCounts before);
    // True while the CW text keying was sent by this client.
    bool cwxTextFromClient(TciClient* client);
    // TCI PTT has one owner (#8081): true when another client holds it, so
    // this client's cw_macros or cw_msg must not be sent. A refusal is logged,
    // and noticed to the operator, once per run of refusals from the client;
    // the next text from it that passes this check ends the run, and so does
    // TCI PTT being granted or released.
    bool refuseCwTextForTciPtt(TciClient* client, const QString& verb);
    // TCI PTT was granted or released: every client's refusal run ends, for
    // keyer: logging and the cw text notice alike, so a new over that refuses
    // a client logs and notices it afresh.
    void endTciPttRefusalRuns();
    // How the operator sees a client named: its endpoint, plus its process.
    QString clientDisplayName(const TciClient* client) const;
    // Stops the CW text this client sent and no one else's (#6187).
    void abortTciCwText(ClientState& client);
    // Reuse the active batch or bind the input captured before queueing.
    std::optional<TxCoordinator::Request> cwTextRequestFor(TciClient* client,
                                                           const TxCoordinator::Request& input);
    struct PendingCwMsg {
        QString text;
        TxCoordinator::Request input;
        TciCwCounts counts;
        quint64 generation;
        qint64 deadlineMs;
    };
    void sendCwMsgWhenAdmitted(QPointer<TciClient> client, PendingCwMsg message, bool firstAttempt);
    void handleKeyerRequest(TciClient* client, const TciProtocol::KeyerRequest& request);
    void scheduleTuneBroadcast();
    void broadcastTuneState();
    void stopTciOwnedTune();
    void teardownTciRoute();
    QJsonObject txChronoStallSnapshot() const;
    ClientState* clientStateFor(TciClient* socket);
    void noteClientTextTx(TciClient* socket, const QString& message);
    void sendClientText(TciClient* socket, const QString& message);
    void noteClientSocketError(TciClient* socket, int error);
    void releaseTciKeyer(ClientState& state);
    void armTciKeyerRelease(TciClient* client, ClientState& state, int durationMs);
    QJsonObject disconnectSnapshot(const ClientState& client,
                                   const TciClient* socket) const;

    // Build a TCI binary audio frame (64-byte header + float32 samples)
    static QByteArray buildAudioFrame(int receiver, int type,
                                      int sampleRate, int channels,
                                      const float* samples, int sampleCount);

    struct ClientState {
        TxCoordinator::Producer txProducer;
        TxCoordinator::Request pttRequest;
        // CW text this client sent. The last one takes new text; an older one
        // stays only while its text is still going out (a trx:false in between
        // retires the request without stopping the text). Ended entries are
        // pruned only when the client next sends text; until then they are
        // harmless, because RadioModel::cwxTextFrom() matches a request only
        // while its intent is still the current CWX intent.
        QList<TxCoordinator::Request> cwTextRequests;
        // A later cw_msg or cw_macros_stop from this client supersedes
        // its queued message, even before the queued clear runs.
        quint64 cwMsgGeneration{0};
        // Stop and clear counts when this client's own CW text was last
        // admitted, or after its last own closure. A cw_macros_stop or a
        // replacing clear is this client's own only when the counts still
        // match as it starts: a stop or clear made before it by anyone else
        // moved them.
        std::optional<TciCwCounts> cwTextCounts;
        // Stop and clear counts right after this client's own closure, and
        // when. A cw_msg waits for admission only while nothing else has
        // stopped or cleared since.
        struct CwClosure {
            TciCwCounts counts;
            qint64 atMs{0};
        };
        std::optional<CwClosure> ownCwClosure;
        // The key-down's request, held until its key-up: keyer: (#5873).
        // keyerHeld, not keyerRequest.valid(): a revoked request still owes its key-up.
        TxCoordinator::Request keyerRequest;
        bool keyerHeld{false};
        // Bumped by every keyer command and release: a timed element's
        // release fires only while it is still the latest.
        quint64 keyerReleaseGeneration{0};
        // A key-down refused for another client's TCI PTT has been logged.
        bool keyerRefusalLogged{false};
        // CW text refused for another client's TCI PTT has been logged and
        // noticed to the operator.
        bool cwTextRefusalNoticed{false};
        DaxTxAudioPermit pttDaxPermit{DaxTxAudioPermit::blocked()};
        bool pttWantsAudio{false};
        std::optional<DaxTxAudioPermit> ingressDaxPermit;
        QPointer<TciClient> socket;
        TciProtocol* protocol{nullptr};
        QString      processName;        // #5087 — see TciClientInfo
        QString      processExe;
        QString      processVersion;
        bool         audioEnabled{false};   // client sent AUDIO_START
        int          audioReceiver{-1};     // -1 = all receivers, otherwise TCI TRX
        int          audioSampleRate{48000}; // requested output rate (48kHz for WSJT-X compat)
        int          audioChannels{2};       // 1=mono, 2=stereo
        int          audioFormat{3};         // 0=int16, 3=float32
        quint64 rxGeneration{0};
        QSet<int> lineOutReceivers;
        quint64 lineOutGeneration{0};
        bool         rxSensorsEnabled{false};
        bool         txSensorsEnabled{false};
        bool         hwSensorsEnabled{false};
        int          hwSensorsIntervalMs{TciProtocol::kHwSensorsDefaultIntervalMs};
        qint64       hwSensorsDueAtMs{-1};   // m_tciPttTelemetryClock time
        bool         extensionsEnabled{false};  // sent aethersdr_ext_enable:true
        QString      extensionsAdvertised;      // last aethersdr_ext: line sent
        // TCI IQ subscriptions are per client AND per receiver. SDC can open
        // several skimmers over one WebSocket by sending iq_start for each
        // receiver; a single scalar silently replaced the previous receiver
        // and left its radio-side DAX IQ stream orphaned.
        QSet<int>    iqReceivers;             // TCI TRX indexes (0..3)
        bool         spectrumEnabled{false}; // client sent spectrum_event:on;
        // Payload-free lifecycle telemetry retained across disconnect. Command
        // names are stored without their arguments, so diagnostics can identify
        // the failing TCI layer without retaining frequencies or operator text.
        qint64       connectedAtMs{-1};
        qint64       lastTextRxAtMs{-1};
        qint64       lastTextTxAtMs{-1};
        qint64       lastSocketErrorAtMs{-1};
        QString      lastRxCommand;
        QString      lastTxCommand;
        int          lastSocketError{-1};
        QString      lastSocketErrorString;
    };
    static TciCwCounts cwCountsOf(RadioModel& model);

    // TCI IQ subscription plumbing. A receiver's IQ comes from the DAX IQ
    // channel bound to that receiver's *pan*, not from trx+1 directly: on a
    // FLEX `daxiq_channel` is a Panadapter property and the pan↔channel
    // binding is 1:1 in both directions, so two receivers whose slices share
    // a panadapter necessarily share one channel (measured on a FLEX-6700,
    // firmware V1.4.0.0 — binding a channel to a second pan makes the radio
    // push `daxiq_channel=0` to the first). Since those two receivers also see
    // the same spectrum, one stream legitimately serves both; the frames are
    // stamped with each subscriber's own receiver index on the way out.
    int  iqChannelForTrx(int trx) const;   // 0 when the receiver has no channel
    bool iqChannelInUse(int channel) const;
    bool startIqForClient(ClientState& client, int trx);
    void stopIqForClient(ClientState& client, int trx);
    bool ensureIqStream(int trx);
    void releaseIqStreamIfUnused(int trx);
    void releaseIqChannel(int channel);
    void bindDaxReceive();
    bool ownsIqChannel(int channel) const;
    QHash<int, quint64> m_iqRevisions;
    QMetaObject::Connection m_daxPcm;
    QMetaObject::Connection m_daxIq;
    void reconcileIqStreams();
    void releaseAllIqStreams();
    void resetIqStreamBookkeeping();
    int  achievedIqSampleRate() const;
    int  effectiveIqSampleRate() const;
    int  hostIqOutputRate() const;
    void announceEffectiveIqSampleRate();
    // Host IQ (no DAX IQ plane): the backend's tap per slice, kept equal to
    // the slices the subscribed receivers resolve to. keepSliceId is one being
    // armed whose client has not recorded the receiver yet.
    bool armHostIq(int trx);
    void reconcileHostIqTaps(int keepSliceId = -1);

    void syncClient(const ClientState& client);
    void syncLineOutClient(const ClientState& client);
    bool m_lineOutIncludeTx{false};
    bool m_lineOutPcAudioOffConsent{false};
    bool m_hl2HardwareChangesAllowed{false};
    bool m_lineOutCaptureWanted{false};
    TciClient* clientById(quint64 id) const;
    void resetClientRx(ClientState& client);
    void refreshRxBindings();
    void retireAllRxRoutes();
    void retireSliceRx(int sliceId);
    QHash<quint64, TciRxBinding> m_rxBindings;
    QHash<quint64, QPointer<SliceModel>> m_rxBindingOwners;
    struct PcmIngress {
        QMutex mutex;
        TciIoWorker* worker{nullptr};
    };
    std::shared_ptr<PcmIngress> m_pcmIngress = std::make_shared<PcmIngress>();
    std::unique_ptr<TciIoWorker> m_io;
    std::unique_ptr<QThread> m_ioThread;

    void resolvePeerProcess(TciClient* ws);   // #5087, off-thread lookup
    void ensureDaxForTci();
    // First DAX channel no slice of ours and no reserved slot holds; 0 if none.
    static int freeDaxChannelForTci(const RadioModel& model);
    void releaseDaxForTci();
    void scheduleDaxRelease();   // debounced releaseDaxForTci — cancel on reconnect
    void cancelDaxRelease();

    QPointer<RadioModel> m_model;  // QPointer auto-clears when RadioModel is destroyed (#2385)
    AudioEngine*      m_audio{nullptr};
    std::atomic<bool>    m_running{false};
    std::atomic<quint16> m_boundPort{0};
    std::atomic<int>     m_clientCount{0};
    QList<ClientState> m_clients;
    QHash<int, int>   m_tciDaxSlices;   // slice IDs where we auto-assigned DAX (#1331)
    int               m_activeTrx{-1};  // TRX holding GUI focus; -1 = not yet observed (#4160)
    // The focused slice by identity. trx is positional and shifts when an
    // earlier slice is removed, so the pointer is what survives renumbering;
    // QPointer clears if the slice is destroyed (#4160).
    QPointer<SliceModel> m_activeSlice;
    QString           m_activeLetter;   // focused slice's display letter (#4160)
    QMap<int, int>     m_channelTrx;            // DAX channel → last-resolved TCI TRX (routing cache, #3669)
    QHash<int, QPointer<SliceModel>> m_channelSlice; // live cache identity
    // DAX IQ channels created by TCI. A channel the DAX IQ applet already owns
    // is never taken over: `iq_start` is refused rather than retargeting the
    // operator's pan and rate behind their back. Ownership, in-flight create
    // and pending removal are three separate facts — conflating them wedged a
    // receiver whose create was lost or which outlived a stop()/start() cycle.
    QSet<int>          m_tciIqChannels;      // 1-based channels TCI created
    QHash<QString,int> m_iqPanChannel;       // panId → TCI-owned DAX IQ channel
    int                m_announcedIqSampleRate{48000};
    int                m_iqSampleRate{48000};// shared requested rate, all TCI receivers
    QSet<int>          m_hostIqSlices;       // slices whose backend IQ tap TCI holds on
    int                m_hostIqRate{0};      // rate of the last host IQ frame, 0 = none yet
    // Host IQ arrives at the radio's rate (its pan span); each tapped slice
    // is brought down to the requested m_iqSampleRate before it is sent.
    QHash<int, TciIqDecimator> m_hostIqDecimators;   // sliceId → its decimator
    std::vector<float> m_hostIqOut;                  // reused output buffer
    QHash<QString, long long> m_lastDdsCenterHz; // panId → last broadcast dds center, gates zoom-only re-emits (#3910)
    TciRoutingState m_routingState;
    // The client whose split_enable:<trx>,true is held; cleared when it leaves.
    TciClient* m_splitRequestClient{nullptr};
    // #4567: stable sliceId→trx receiver bindings. Acquired on sliceAdded,
    // released 500 ms after a genuine slice close (recreates reclaim their
    // number), cleared on disconnect. Injected into every TciProtocol.
    TciTrxMap m_trxMap;
    TciExtensionSet m_extensions;
    // The client whose extension command is being handled, for a group whose
    // answer arrives later (aethersdr_hl2_ioboard_status).
    QPointer<TciClient> m_extensionRequester;
    // Extension set, HL2 group. Request ids in their own decade (0x07..), so
    // they cannot answer or be answered by the setup page's or the bridge's.
    quint64           m_hl2NextRequestId{0x0700000000000000ull};
    QPointer<IRadioBackend> m_hl2Backend;
    QList<QMetaObject::Connection> m_hl2Connections;
    QHash<quint64, QPointer<TciClient>> m_hl2IoBoardPending;
    std::unique_ptr<TciExtensionNotice> m_hl2FilterNotice;
    // Filter board and HPF the enabled clients were last sent (state lines or
    // a hw status); a notice is queued when a status moves them.
    std::optional<QPair<int, bool>> m_hl2LastFilter;
    // A filter board set waiting for the rate window, newest wins, and who
    // asked; refusal warnings already shown in this transmit state.
    QTimer*           m_hl2SetRateTimer{nullptr};
    std::optional<QVariantMap> m_hl2SetPending;
    QPointer<TciClient> m_hl2SetRequester;
    QSet<QString>     m_hl2RefusalWarned;
    // Receive gain group notices: the trxs whose range or gain line is due.
    QSet<int> m_rxGainRangeDue;
    QSet<int> m_rxGainDue;
    std::unique_ptr<TciExtensionNotice> m_rxGainNotice;
    std::unique_ptr<TciExtensionNotice> m_rxAutoGainNotice;
    std::unique_ptr<TciExtensionNotice> m_rxOverloadNotice;
    std::function<void(int, bool)> m_centerLockSet;
    std::function<bool(int)> m_centerLockQuery;
    std::function<bool(int, int)> m_guiSplitPairQuery;
    // #6352: the newest removal per slice id. A close timer that finds a newer
    // removal of the same id belongs to an earlier absence and stands down.
    QHash<int, quint64> m_closeGeneration;
    struct PendingVfoBCreate
    {
        QPointer<TciClient> client;
        TciProtocol::VfoRequest request;
        int rxSliceId { -1 };
        QString routeConfirmation;
        bool splitOnly { false };
        quint64 transitionGeneration { 0 };
        quint64 ticket { 0 };
        QPointer<SliceModel> rxIdentity;
        RadioControlSession session{};
    };
    std::optional<PendingVfoBCreate> m_pendingVfoBCreate;
    QHash<int, CreatedSliceReceipt> m_createdVfoBSlices;
    struct CreatedVfoBPan {
        QPointer<SliceModel> slice;
        QPointer<PanadapterModel> pan;
        RadioControlSession session{};
    };
    QHash<int, CreatedVfoBPan> m_createdVfoBPans;
    // #7589: TCI's own teardown of a created VFO-B route (client gone, or
    // split:false) whose TX move back to VFO A was refused because the radio
    // was keyed. The route stays bound TciCreated while it is owed; the finish
    // (TX to VFO A, reap, held confirmation) runs at the head of
    // drainDeferredRoutingAndPtt(), once isRadioTransmitting() is false and
    // before any deferred route command.
    struct OwedRouteFinish {
        int rxSliceId{-1};
        int createdSliceId{-1};
        QPointer<SliceModel> rx;
        QPointer<SliceModel> created;
        RadioControlSession session{};
        int trx{0};
        std::optional<QString> confirmation;   // a held split:false
    };
    std::optional<OwedRouteFinish> m_owedRouteFinish;
    QTimer* m_owedRouteRetryTimer{nullptr};
    int m_owedRouteRetries{0};
    void oweRouteFinish(const OwedRouteFinish& owed);
    void startOwedRouteFinish();
    void dropOwedRoute();
    void giveUpOwedRoute();
    void claimOwedRoute(int txSliceId, bool reassertsSplit = false);
    struct PendingTrxRequest
    {
        QPointer<TciClient> client;
        TciProtocol::TrxRequest request;
        TxCoordinator::Request txRequest;
        bool wantsAudio{false};
        DaxTxAudioPermit daxPermit{DaxTxAudioPermit::blocked()};
        bool waitingForDax{false};
        bool heldForRelease{false};
        QDeadlineTimer releaseDeadline{QDeadlineTimer::Forever};
    };
    void queuePendingTrxRequest(PendingTrxRequest next);
    // Refuses the pending key-up, held for an unkey or queued, with
    // trx:<n>,false; and retires its request.
    void declinePendingKeyUp(const char* reason);
    std::optional<PendingTrxRequest> m_pendingTrxRequest;
    quint64 m_heldKeyUpGeneration{0};
    struct PendingRouteCommand
    {
        enum class Kind {
            Vfo,
            Split,
        };
        Kind kind { Kind::Vfo };
        QPointer<TciClient> client;
        TciProtocol::VfoRequest vfo;
        TciProtocol::SplitRequest split;
    };
    QList<PendingRouteCommand> m_pendingRouteCommands;
    bool m_routeTransitionInFlight { false };
    quint64 m_routeTransitionGeneration { 0 };
    QString m_lastRouteError;
    QTimer*           m_meterTimer{nullptr};  // 200ms status broadcast
    QTimer*           m_hwSensorsTimer{nullptr};  // single-shot, per-client intervals
    QTimer*           m_daxReleaseTimer{nullptr}; // debounced DAX RX teardown
    // Rate limiter for drive:/tune_drive: (#4161). A power-slider drag steps
    // the value ~40 times a second and each step is a separate radio command,
    // so relaying every one floods remote clients. Leading edge is sent
    // immediately (a client's own SET still echoes promptly); further changes
    // inside the window collapse to one trailing send of the latest value.
    QTimer*           m_powerRateTimer{nullptr};
    bool              m_drivePending{false};      // rfPowerChanged since last flush
    bool              m_tuneDrivePending{false};  // tunePowerChanged since last flush
    int               m_lastDriveSent{-1};
    int               m_lastTuneDriveSent{-1};
    // Last rx_record:/rx_play: value announced per "name:trx", so a model
    // change that only confirms a SET's echo is not announced twice.
    QHash<QString, bool> m_announcedRecordPlay;
    // Records the line's value; true when it differs from the last announced.
    bool noteRecordPlayAnnounced(const QString& line);
    // Last resolved TX-slice trx, used to label drive:/tune_drive: when a
    // band-change slice recreation momentarily leaves no slice marked TX.
    int               m_lastTxTrx{0};
    // Extension set, TX passband notice: posted, then rate-limited.
    std::unique_ptr<TciExtensionNotice> m_txPassbandNotice;
    // Extension set, antenna notices: per line kind, the trx numbers pending.
    std::array<QSet<int>, kAntennaLineKinds> m_antennaPending;
    std::unique_ptr<TciExtensionNotice> m_antennaNotice;
    // A refused keyed TX-antenna set warns once per keyed period; cleared on unkey.
    bool              m_txAntennaRefusalWarned{false};
    // The same for a refused keyed span set, where span is the sample rate.
    bool              m_spanRefusalWarned{false};
    // Extension set, span notice. The last values sent to enabled clients, so
    // a notice carries what moved; a dispatched set owes its trx a line even
    // when the radio kept the span it had.
    std::unique_ptr<TciExtensionNotice> m_spanNotice;
    // Extension set, transmit ceiling: the last state sent to enabled clients,
    // kept with none enabled too.
    std::unique_ptr<TciExtensionNotice> m_txPowerMaxNotice;
    TxPowerMax        m_txPowerMaxAnnounced;
    QTimer*           m_spanAnswerTimer{nullptr};  // the nearest owed deadline
    QHash<int, qint64> m_spanAnnounced;
    QString           m_spanRatesAnnounced;
    // A dispatched set, per trx: the pan it waits on, the span and centre then,
    // and its own deadline. Only a report after the dispatch can answer it.
    struct SpanAnswer {
        QString panId;
        qint64  spanHz{0};
        double  centerMhz{0.0};
        bool    reported{false};
        QDeadlineTimer deadline;
    };
    QHash<int, SpanAnswer> m_spanAnswerOwed;
    // Last split_enable:0 state publishMainSplit() settled on (-1 = none yet).
    int               m_announcedSplit{-1};
    TciClient*       m_txChronoClient{nullptr};
    QPointer<TciClient> m_tciPttClient;
    TxCoordinator::Request m_tciPttRequest;
    TxCoordinator::Context m_tciTxContext;
    int m_tciPttTrx { 0 };
    bool m_tciPttWantsAudio { false };
    bool m_tciPttRequestedOn { false };
    bool m_tciPttConfirmedOn { false };
    bool m_tciPttCancelPending { false };
    // The owner has released a confirmed over and the radio has not reported
    // the unkey yet. A key-up from the owner in this window is held, not
    // answered from the still-keyed state.
    bool m_tciPttReleasing { false };
    quint64 m_tciPttGeneration { 0 };
    // Icom publishes an optimistic local unkey edge before CI-V readback. Hold
    // the TCI presentation in a short bounded settle window, but complete it
    // only from the backend's accepted CI-V PTT-off confirmation. No reply
    // retains ownership and republishes keyed at expiry.
    bool m_tciPttUnkeyReported { false };
    IcomTciUnkeySettle m_icomUnkeySettle;
    quint64 m_tciPttUnkeySettleCount { 0 };
    quint64 m_tciPttSuppressedRekeyCount { 0 };
    quint64 m_tciPttUnkeySettleTimeoutCount { 0 };
    // Payload-free TCI ingress/confirmation telemetry. These counters make
    // `tci routes` answer whether a WSJT-X key request reached this process,
    // survived routing/preflight, and was confirmed by radio-authoritative
    // state without enabling the full TCI wire trace.
    QElapsedTimer m_tciPttTelemetryClock;
    quint64 m_tciPttRequestCount { 0 };
    quint64 m_tciPttOnRequestCount { 0 };
    quint64 m_tciPttOffRequestCount { 0 };
    quint64 m_tciPttAcceptedOnCount { 0 };
    quint64 m_tciPttConfirmedOnCount { 0 };
    quint64 m_tciPttConfirmationTimeoutCount { 0 };
    qint64 m_tciPttLastRequestAtMs { -1 };
    qint64 m_tciPttLastAcceptedAtMs { -1 };
    qint64 m_tciPttLastConfirmedAtMs { -1 };
    qint64 m_tciPttLastOutcomeAtMs { -1 };
    bool m_tciPttLastRequestedOn { false };
    QString m_tciPttLastOutcome { QStringLiteral("none") };
    QJsonObject m_lastDisconnect;
    qint64 m_lastDisconnectAtMs { -1 };
    bool m_txAudioPrepared { false };
    // The engine's DAX TX mode as prepareTxAudio() found it, handed back by
    // stopTxChrono() (#7737).
    bool m_daxTxModeBeforeTxAudio { false };
    // daxTxModeWrites() just after TCI set the mode: a different count at the
    // end of the over means a newer writer (a TX slice mode change) owns it.
    quint64 m_daxTxModeWritesAtPrepare { 0 };
    bool              m_txUseRadioRoute{true};
    float             m_txGain{1.0f};
    OverflowMode      m_overflowMode{OverflowMode::Clip};
    float             m_rxChannelGain[8]{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    bool m_lastRadioTx { false };
    // The trx last broadcast as transmitting, -1 once its end was broadcast.
    int m_announcedTrx { -1 };
    bool m_lastTuneSent { false };   // tune state as last broadcast (#3327)
    QPointer<TciClient> m_tuneClient;  // the TCI client whose request started the tune
    int m_tuneClientTrx { 0 };
    // TCI 2.1 §3.5: another client may stop the owner's tune once 200 ms have
    // passed after the client started it. Monotonic; a test seam.
    static constexpr qint64 kTuneClientHoldMs = 200;
    qint64 m_tuneClientChangedAtMs { 0 };
    std::function<qint64()> m_tuneNow { [] { return TxCoordinator::monotonicMs(); } };
    bool m_tuneBroadcastQueued { false };
    QList<QPair<QPointer<TciClient>, int>> m_tuneRequesters;  // owed an answer
    float             m_cachedSLevel[8]{-130,-130,-130,-130,-130,-130,-130,-130};
    float             m_cachedFwdPower{0};
    float             m_cachedSwr{1.0f};
    // tx_sensors' SWR goes through the same validity gate as the S-meter (see
    // the txMetersChanged hookup); reset on every un-key edge. The sentinel
    // value for a confirmed below-unity reading is TCI's own: the S-meter
    // pegs at its scale end (3), TCI reports 10.
    static constexpr float kTciMaximumSwr = 10.0f;
    RadioSwrValidityFilter m_txSwrFilter;
    QElapsedTimer     m_txSwrClock;
    float             m_cachedMicLevel{-50.0f};
    float             m_cachedAlc{0.0f};       // SW-ALC peak, dBFS
};

} // namespace AetherSDR

#endif // HAVE_WEBSOCKETS
