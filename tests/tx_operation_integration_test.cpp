#include "FlexStatusTestSupport.h"
#include "FlexCommandTestSupport.h"
#include "FlexWanSessionTestSupport.h"
#include "FlexSliceStatusTestSupport.h"
#include "FlexRadioStatusTestSupport.h"
// Socket-free production-path tests. Only an injected transport recorder is
// used; no radio, peer, listener, discovery or transmitter is opened.
#include "core/backends/flex/FlexCwxStatus.h"
#include "core/backends/flex/FlexStatusIngress.h"
#include "TestSettingsProfile.h"
#include "TestEventLoop.h"
#include "TxTestAuthority.h"
#include "CwxControlTestFixture.h"
#include "models/RadioModel.h"
#include "models/TxController.h"
#include "core/TxGrantManager.h"
#include "core/SerialPortController.h"
#include "models/SliceModel.h"
#include "models/SwrSweepTarget.h"
#include "models/TunerModel.h"
#include "core/backends/TunerDelta.h"
#include "core/backends/DaxTxStream.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexCwControls.h"
#include "core/backends/flex/FlexPttWireSession.h"
#include "core/backends/flex/CommandParser.h"
#include "core/ClientQuindarTone.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/RigctlProtocol.h"
#include "core/SmartCatProtocol.h"
#include "core/AudioEngine.h"
#include "core/DaxTxAudioPermit.h"
#include "core/TciServer.h"
#include "core/backends/sim/SimBackend.h"
#include "core/LocalVoiceKeyerStore.h"
#include "core/VoiceKeyerSettings.h"
#include "core/TxOffDelaySettings.h"
#include "core/AppSettings.h"
#include "models/VoiceKeyer.h"
#include "models/VoiceKeyerController.h"
#ifdef HAVE_WEBSOCKETS
#include "core/TciAudioHeader.h"
#include "core/TciClient.h"
#include "core/TciIoWorker.h"
#include "core/TciKeepAlive.h"
#include "core/TciProtocol.h"
#endif

#include <QCoreApplication>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QEvent>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTimer>
#include <QThread>
#include <QtEndian>
#include <cstdio>
#include <algorithm>
#include <memory>
#include <limits>
#include <vector>

using namespace AetherSDR;

namespace AetherSDR {
class TxOperationIntegrationTestAccess {
public:
    static void clientStatus(RadioModel& radio, quint32 handle, bool localPtt, bool full)
    {
        observeRadioStatus(radio, QStringLiteral("client 0x%1%2").arg(handle, 0, 16)
            .arg(full ? QStringLiteral(" connected") : QString()), {{"local_ptt", localPtt ? "1" : "0"}});
    }
    static void connectInert(RadioConnection& connection)
    { connection.m_state.store(ConnectionState::Connected); }
    static void resetInert(RadioConnection& connection) { connection.resetSessionState(); }
    static void setClientIdentity(RadioConnection& connection, quint32 handle)
    {
        connection.m_handle.store(handle);
    }
    static unsigned activeTxActivities(const RadioModel& radio) { return radio.activeTxActivities(); }
    static void flexPrologue(FlexBackend& backend, const QString& version)
    {
        RadioConnection* connection = backend.connection();
        QMetaObject::invokeMethod(connection, [connection, version] {
            connection->resetSessionState();
            connection->m_state.store(ConnectionState::Connecting);
            connection->processLine(QStringLiteral("V") + version);
            connection->processLine(QStringLiteral("H12345678"));
        }, Qt::BlockingQueuedConnection);
    }
    static void serialPtt(SerialPortController& source, bool down, const TxCoordinator::Request& input = {})
    {
        source.publishPttInput(down, input);
    }
    static void serialClose(SerialPortController& source) { source.retireTxInputs(); }
#ifdef HAVE_WEBSOCKETS
    static void bindTciOwnershipIdentity(RadioModel& radio, RadioConnection* connection,
                                         quint32 handle = 0x12345678)
    {
        // Unopened connection, used only as the parser's local identity source.
        FlexCommandTestAccess::inject(radio, connection);
        if (connection) {
            connection->m_handle.store(handle);
        }
        radio.publishDaxTxOwnership();
    }
    static void observeTciDaxStream(RadioModel& radio, const DaxTxStreamDelta& delta)
    {
        // Test injection omits the production Flex decoder bindings. Supply both
        // audio identity and DAX-selection observations; decoding is tested separately.
        AudioStreamDelta audio;
        audio.streamId = delta.streamId;
        audio.kind = AudioStreamKind::DaxTransmit;
        audio.clientHandle = delta.clientHandle;
        audio.removed = delta.removed;
        audio.invalidOwner = delta.invalidOwner;
        radio.applyAudioStreamDelta(audio);
        radio.observeDaxTxStream(delta);
    }
    static void bindAudioEncoder(RadioModel& radio, FlexBackend& encoder)
    {
        FlexCommandTestAccess::bind(radio, encoder);
    }
    static std::function<void(int, const QString&)> takeDaxCreateReply(RadioModel& radio)
    {
        QCoreApplication::sendPostedEvents(FlexCommandTestAccess::wire(radio), QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(&FlexCommandTestAccess::session(radio), QEvent::MetaCall);
        return FlexCommandTestAccess::takeFirstReply(radio);
    }
    static bool tciPromotion(TciServer& server, int sliceId)
    {
        bool called = false;
        bool permitted = true;
        server.promoteTxSliceAndContinue(sliceId, [&](bool accepted) {
            called = true;
            permitted = accepted;
        });
        if (!called) {
            qFatal("TCI ownership test unexpectedly entered asynchronous promotion");
        }
        return permitted;
    }
    static void addTciClient(TciServer& server, TciClient& socket, RadioModel& radio)
    {
        TciServer::ClientState client;
        client.socket = &socket;
        client.txProducer = radio.registerTxProducer(&socket);
        server.m_clients.append(std::move(client));
    }
    // A client connected the way a real one is, its TciProtocol queries included.
    static void connectTciClient(TciServer& server, TciClient& socket) { server.addClient(&socket); }
    // What a client's audio_start:<receiver> declares.
    static void declareTciReceiver(TciServer& server, TciClient& socket, int receiver)
    {
        server.clientStateFor(&socket)->audioReceiver = receiver;
    }
    // A client whose text goes the production route: onTextMessage -> TciProtocol.
    static void addTciTextClient(TciServer& server, TciClient& socket, RadioModel& radio)
    {
        addTciClient(server, socket, radio);
        server.clientStateFor(&socket)->protocol =
            new TciProtocol(&radio, &server.m_routingState, &server.m_trxMap);
        QObject::connect(&socket, &TciClient::textMessageReceived, &server, &TciServer::onTextMessage);
        QObject::connect(&socket, &TciClient::disconnected, &server, &TciServer::onClientDisconnected);
    }
    static void tciText(TciClient& socket, const QString& text)
    {
        emit socket.textMessageReceived(text);
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::processEvents();
        }
    }
    static TxCoordinator::Request tciProducerRequest(TciServer& server, TciClient& socket)
    {
        return server.clientStateFor(&socket)->txProducer.request();
    }
    static void addNativeTciClient(TciServer& server, TciClient& socket, RadioModel& radio,
                                   bool activated = true, bool holdText = false)
    {
        addTciClient(server, socket, radio);
        TciServer::ClientState* state = server.clientStateFor(&socket);
        std::unique_ptr<TciProtocol> protocol = std::make_unique<TciProtocol>(
            &radio, &server.m_routingState, &server.m_trxMap);
        state->protocol = protocol.release(); // existing controller owns protocol teardown
        QObject::connect(&socket, &TciClient::textMessageReceived,
                         &server, &TciServer::onTextMessage);
        TciIoWorker::Client native;
        native.lifetime = socket.lifetime;
        native.activated = activated;
        native.textInFlight = holdText;
        if (activated) { native.producer = state->txProducer; }
        server.m_io->m_clients.insert(socket.id(), std::move(native));
    }
    static void nativeTciText(TciServer& server, TciClient& socket, const QString& text)
    {
        server.m_io->receiveText(socket.id(), text);
    }
    static qsizetype queuedNativeTciTexts(const TciServer& server, const TciClient& socket)
    {
        const auto client = server.m_io->m_clients.constFind(socket.id());
        return client == server.m_io->m_clients.cend() ? 0
            : static_cast<qsizetype>(client->texts.size());
    }
    static DaxTxAudioPermit queuedNativeTciPermit(const TciServer& server, const TciClient& socket)
    {
        const auto client = server.m_io->m_clients.constFind(socket.id());
        return client != server.m_io->m_clients.cend() && !client->texts.empty()
            ? client->texts.front().daxPermit : DaxTxAudioPermit::blocked();
    }
    static TxCoordinator::Request queuedNativeTciRequest(const TciServer& server, const TciClient& socket)
    {
        const auto client = server.m_io->m_clients.constFind(socket.id());
        return client != server.m_io->m_clients.cend() && !client->texts.empty()
            ? client->texts.front().input : TxCoordinator::Request{};
    }
    static void releaseNativeTciText(TciServer& server, TciClient& socket, bool activate)
    {
        if (activate) {
            server.m_io->activate(socket.id(), server.clientStateFor(&socket)->txProducer);
        } else {
            server.m_io->m_clients[socket.id()].textInFlight = false;
            server.m_io->dispatchText(socket.id());
        }
    }
    // The I/O worker captures the next text's request but holds it from the
    // model, as a busy event loop would.
    static void holdNativeTciText(TciServer& server, TciClient& socket)
    {
        server.m_io->m_clients[socket.id()].textInFlight = true;
    }
    static TxCoordinator::Request tciClientRequest(TciServer& server, TciClient& socket)
    { return server.clientStateFor(&socket)->pttRequest; }
    static TxCoordinator::Context tciMedia(const TciServer& server) { return server.m_tciTxContext; }
    static bool tciWantsAudio(const TciServer& server) { return server.m_tciPttWantsAudio; }
    static bool hasDeferredTciRequest(const TciServer& server) { return server.m_pendingTrxRequest.has_value(); }
    static bool deferredTciWantsAudio(const TciServer& server)
    { return server.m_pendingTrxRequest && server.m_pendingTrxRequest->wantsAudio; }
    static void tciRequest(TciServer& server, TciClient& socket, bool on, int receiver = 0)
    {
        server.handleTrxRequest(&socket, {receiver, on, QStringLiteral("tci")});
    }
    static void retireTciRequest(TciServer& server, TciClient& socket)
    {
        const TxCoordinator::Request held = server.clientStateFor(&socket)->pttRequest;
        server.retireTrxRequest(&socket, held);
    }
    static void tciSplit(TciServer& server, bool enabled)
    {
        server.m_routingState.setSplitRequested(enabled);
    }
    static void beginTciPromotion(TciServer& server, int sliceId,
                                  std::function<void(bool)> continuation)
    {
        server.promoteTxSliceAndContinue(sliceId, std::move(continuation));
    }
    static void discardTciInputs(TciServer& server, TciClient& socket)
    {
        server.clientStateFor(&socket)->txProducer.discardInputs();
    }
    static void invalidateTciProducer(TciServer& server, TciClient& socket)
    {
        server.clientStateFor(&socket)->txProducer.invalidate();
    }
    static void deferTciRoute(TciServer& server) { server.m_routeTransitionInFlight = true; }
    static void drainTciRoute(TciServer& server)
    {
        server.m_routeTransitionInFlight = false;
        server.drainDeferredRoutingAndPtt();
    }
    static void disconnectTciClient(TciServer& server, TciClient& socket)
    {
        server.clientStateFor(&socket)->txProducer.invalidate();
        server.abortTciPtt();
    }
    // Wire the binary tap exactly as acceptClient() does, so QObject::sender()
    // inside onBinaryMessage is the real socket. Calling the handler directly
    // would leave sender() null and silently retire the owner half of its gate.
    static void wireTciBinary(TciServer& server, TciClient& socket)
    {
        QObject::connect(&socket, &TciClient::binaryMessageReceived,
                         &server, &TciServer::onBinaryMessage);
    }
    static void sendTciBinary(TciClient& socket, const QByteArray& frame)
    {
        emit socket.binaryMessageReceived(frame);
    }
    // Incremented only for a frame that passed the ownership + header gates.
    static qint64 tciAudioBlocks(const TciServer& server) { return server.m_io->m_txAudioBlocks; }
    // Keepalive seams: an injected clock and a transport that never reports
    // the abort back, as a dead peer's socket may not.
    static void injectTciKeepAlive(TciServer& server, TciClient& socket, const qint64* now,
                                   int* pings, int* aborts)
    {
        TciIoWorker& io = *server.m_io;
        io.m_keepAliveNow = [now] { return *now; };
        io.m_keepAlivePing = [pings](quint64) { ++*pings; };
        io.m_keepAliveAbort = [aborts](quint64) { ++*aborts; };
        io.m_clients[socket.id()].keepAlive = TciKeepAlive(*now);
    }
    static void tciKeepAliveTick(TciServer& server) { server.m_io->checkKeepAlive(); }
    // The clock TCI 2.1 §3.5's 200 ms tune window is measured on.
    static void setTciTuneClock(TciServer& server, const qint64* now)
    {
        server.m_tuneNow = [now] { return *now; };
    }
    // TX audio straight into the IO worker, with the transmit holder and the
    // coordinator context set by hand: no listener, no socket.
    static void tciReceiveBinary(TciServer& server, quint64 client, const QByteArray& frame)
    {
        server.m_io->receiveBinary(client, frame);
    }
    static void setTciTxHolder(TciServer& server, quint64 client, const TxCoordinator::Context& context)
    {
        server.m_io->m_txClient = client;
        server.m_io->m_tciTxContext = context;
    }
    static QJsonObject tciTxAudio(const TciServer& server) { return server.m_io->txAudioSnapshot(); }
    // The worker's own close path: live goes false and the producer is
    // invalidated before the controller hears clientClosed.
    static void dropNativeTciClient(TciServer& server, TciClient& socket)
    {
        server.m_io->socketDisconnected(socket.id());
    }
    static void wireTciDisconnect(TciServer& server, TciClient& socket)
    {
        QObject::connect(&socket, &TciClient::disconnected, &server, &TciServer::onClientDisconnected);
    }
#endif
    static void transmitDelta(RadioModel& radio, const TransmitDelta& delta)
    {
        radio.applyBackendTransmitDelta(delta);
    }
    static bool cwxDrainArmed(const RadioModel& radio) { return radio.m_cwxDrainArmed; }
    static bool txSessionClosing(const RadioModel& radio) { return radio.m_txSessionClosing; }
    static qsizetype pendingReplies(const RadioModel& radio) { return FlexCommandTestAccess::pending(const_cast<RadioModel&>(radio)); }
    static TxCoordinator& coordinator(RadioModel& radio) { return radio.m_txCoordinator; }
    // Host transmit time-out (RFC #7021): injected clock, hand-emitted keyed edge.
    static void txTimeoutClock(RadioModel& radio, qint64* now)
    { radio.m_txTimeout.setClock([now] { return *now; }); }
    static void radioKeyedEdge(RadioModel& radio, bool on)
    {
        radio.m_radioTransmitting = on;
        emit radio.radioTransmittingChanged(on);
    }
    static void txTimeoutTick(RadioModel& radio) { radio.onTxTimeoutTick(); }
#ifdef HAVE_WEBSOCKETS
    // What abortTciPtt()'s 1250 ms fail-closed barrier does when it ends with
    // the radio idle: lift it and drain the deferred PTT input.
    static void endTciUnkeyBarrier(TciServer& server)
    {
        server.m_tciPttCancelPending = false;
        server.drainDeferredRoutingAndPtt();
    }
    static const TciClient* tciPttOwner(const TciServer& server) { return server.m_tciPttClient.data(); }
    static bool tciUnkeyBarrierArmed(const TciServer& server) { return server.m_tciPttCancelPending; }
    // An owed route finish waiting on its retry timer (#7589): until it runs,
    // every drain returns before replaying deferred PTT input. The timer is
    // made as TciServer makes it, so a real retry still drains.
    static void oweTciRouteRetry(TciServer& server)
    {
        server.m_owedRouteFinish = TciServer::OwedRouteFinish{};
        if (!server.m_owedRouteRetryTimer) {
            server.m_owedRouteRetryTimer = new QTimer(&server);
            server.m_owedRouteRetryTimer->setSingleShot(true);
            QObject::connect(server.m_owedRouteRetryTimer, &QTimer::timeout, &server,
                             &TciServer::drainDeferredRoutingAndPtt);
        }
        server.m_owedRouteRetryTimer->start(60000);
    }
    static void settleTciOwedRoute(TciServer& server)
    {
        if (!server.m_owedRouteRetryTimer) {
            qFatal("settleTciOwedRoute() called without oweTciRouteRetry() first");
        }
        server.m_owedRouteRetryTimer->stop();
        server.m_owedRouteFinish.reset();
        server.drainDeferredRoutingAndPtt();
    }
    static bool tciKeyUpHeldForRelease(const TciServer& server)
    { return server.m_pendingTrxRequest && server.m_pendingTrxRequest->heldForRelease; }
#endif
    static void stopEvidence(RadioModel& radio, const TxStopEvidence& evidence)
    {
        radio.acknowledgeIndependentTxStop(evidence);
    }
    static TxCoordinator::Intent moxIntent(const RadioModel& radio)
    {
        return radio.m_localTxIntents.value(RadioModel::TxActivity::Mox);
    }
    static TxCoordinator::Intent cwIntent(const RadioModel& radio, bool ptt)
    {
        return radio.m_localTxIntents.value(
            ptt ? RadioModel::TxActivity::CwPtt : RadioModel::TxActivity::CwKey);
    }
    static void finishIntent(RadioModel& radio, const TxCoordinator::Intent& intent)
    {
        radio.endLocalTxActivity(intent);
    }
    static void bindTxEncoder(RadioModel& radio, FlexBackend& encoder)
    {
        FlexCommandTestAccess::bind(radio, encoder);
    }
    static void bindCwxEncoder(RadioModel& radio, FlexBackend& encoder)
    {
        FlexCommandTestAccess::bind(radio, encoder);
    }
    static void injectTcp(RadioModel& radio, RadioConnection& connection, QStringList& commands);
    static void teardownWithPendingReply(RadioModel& radio, FlexCommandTestAccess::Reply callback)
    {
        FlexCommandTestAccess::insertReply(FlexCommandTestAccess::session(radio), 1234, std::move(callback));
        radio.teardownBackend();
    }
    static void insertPendingReply(RadioModel& radio, quint32 sequence,
                                   FlexCommandTestAccess::Reply callback)
    {
        FlexCommandTestAccess::insertReply(FlexCommandTestAccess::session(radio), sequence, std::move(callback));
    }
    static qsizetype pendingReplyCount(const RadioModel& radio)
    {
        return FlexCommandTestAccess::pending(const_cast<RadioModel&>(radio));
    }
    static void disconnect(RadioModel& radio)
    {
        radio.onDisconnected();
        FlexCommandTestAccess::session(radio).retire(QStringLiteral("Disconnected."));
    }
    static RadioConnection* connection(RadioModel& radio)
    {
        return FlexCommandTestAccess::wire(radio);
    }
    static quint32 firstPendingReplySequence(const RadioModel& radio)
    {
        return FlexCommandTestAccess::firstSequence(const_cast<RadioModel&>(radio));
    }
    static void primeInertSession(RadioModel& radio)
    {
        QMetaObject::invokeMethod(FlexCommandTestAccess::wire(radio), [connection = FlexCommandTestAccess::wire(radio)] {
            if (!connection->m_commandSinkForTest) {
                connection->m_commandSinkForTest = [](quint32, const QString&) {};
            }
        }, Qt::BlockingQueuedConnection);
        FlexCommandTestAccess::wire(radio)->m_state.store(ConnectionState::Connected);
        radio.m_txSessionClosing = false;
        radio.m_sessionCommands = SessionCommandGuard::create();
        FlexCommandTestAccess::establish(radio);
        FlexCommandTestAccess::session(radio);
    }
    static void beginMultiFlexProbe(RadioModel& radio)
    {
        primeInertSession(radio);
        radio.peekForMultiFlexConflictThen([] {});
    }
    static bool hasMultiFlexContinuation(const RadioModel& radio)
    {
        return static_cast<bool>(radio.m_multiFlexContinuation);
    }
    static void disconnectClientsThen(RadioModel& radio, const QList<quint32>& handles,
                                      std::function<void()> continuation)
    {
        primeInertSession(radio);
        radio.disconnectClientHandlesThen(handles, std::move(continuation));
    }
    static void primeGuiRegistration(RadioModel& radio, PanadapterStream& stream,
                                     QStringList& commands)
    {
        primeInertSession(radio);
        radio.m_family = QStringLiteral("flex");
        radio.m_panStream = &stream;
        FlexCommandTestAccess::wire(radio)->m_commandSinkForTest =
            [&commands](quint32, const QString& c) { commands << c; };
        radio.m_lastInfo.address = QHostAddress(QStringLiteral("192.168.1.100"));
        radio.m_intentionalDisconnect = false;
        radio.m_radioWakeActive = false;
        radio.registerAsGuiClient(QStringLiteral("00000000-0000-0000-0000-0000000000AA"));
        // onDisconnected() stops the stream with a BlockingQueuedConnection the
        // harness cannot service; detach it once the command is registered.
        radio.m_panStream = nullptr;
    }
    static void primeChainedStreamCommand(RadioModel& radio, QStringList& commands)
    {
        radio.m_family = QStringLiteral("flex");
        FlexCommandTestAccess::wire(radio)->m_commandSinkForTest =
            [&commands](quint32, const QString& c) { commands << c; };
        FlexCommandTestAccess::wire(radio)->m_state.store(ConnectionState::Connected);
        FlexCommandTestAccess::session(radio);
        FlexCommandTestAccess::wire(radio)->m_handle.store(0x71);
        FlexCommandTestAccess::establish(radio);
        AudioStreamDelta audio;
        audio.streamId = 0x12345678;
        audio.kind = AudioStreamKind::RemoteReceive;
        audio.clientHandle = 0x71;
        radio.applyAudioStreamDelta(audio);
        radio.m_rxAudio.streamId = audio.streamId;
        radio.createAudioStream();   // `stream remove` whose callback chains more sendCmds
    }
    static bool intentionalDisconnect(const RadioModel& radio) { return radio.m_intentionalDisconnect; }
    static bool reconnectArmed(const RadioModel& radio) { return radio.m_reconnectTimer.isActive(); }
    static void captureCwLifecycle(RadioModel& radio, QStringList& commands);
    static void closeTxAdmission(RadioModel& radio) { radio.resetTxOperations(); }
    static void setNetCwIdentity(RadioModel& radio, RadioConnection& connection, quint32 handle);
    static void resetNetCwClock(RadioModel& radio);
    static void injectNetCwTransport(RadioModel& radio, PanadapterStream& stream,
                                    std::function<void(const QByteArray&)> sink);

};
} // namespace AetherSDR

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
    failures += !condition;
}

class RecordingBackend final : public InertSessionBackend<IRadioBackend> {
public:
    RadioModel* radio{nullptr};
    std::unique_ptr<FlexBackend> cwxEncoder;
    RadioCapabilities caps;
    bool connected{false};
    QString cwRejection;
    using Writer = std::function<void(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&)>;
    Writer keyingWriter;
    Writer tuneWriter;
    Writer atuWriter;
    std::function<void(const TxCoordinator::Operation&, const TxCoordinator::StopRequest&)> stopWriter;
    std::function<void(const TxCoordinator::Operation&)> cwTextWriter;
    Writer cwTextQueueWriter;
    std::vector<RadioControlCompletion> selectionReplies;
    // Set by a test that checks where the retunes fall between the key edges.
    bool recordMoves{false};
    ReceiveControlPolicy policy{ReceiveControlPolicy::Optimistic};
    ReceiveControlPolicy receiveControlPolicy() const override { return policy; }
    ReceiveDispatch move(const char* name)
    {
        if (recordMoves) { *commands << QString::fromLatin1(name); }
        return ReceiveDispatch::Dispatched;
    }
    ReceiveDispatch requestSliceControl(int, const SliceControlRequest&) override { return move("control"); }
    ReceiveDispatch requestSlicePreset(int, const SlicePresetRequest&) override { return move("preset"); }
    ReceiveDispatch requestProfile(const ProfileRequest&, const RadioControlCompletion&,
                                   const RadioControlFence&) override { return move("profile"); }
    ReceiveDispatch requestMemory(const MemoryRequest&, const RadioControlCompletion&,
                                  const RadioControlFence&) override { return move("memory"); }
    ReceiveDispatch requestPanDisplay(const QString&, const QString&, const PanDisplayRequest&,
                                      const RadioControlCompletion&, const RadioControlFence&) override
    { return move("pan"); }
    ReceiveDispatch requestSliceRemove(int, const RadioControlCompletion&, const RadioControlFence&) override
    { return move("remove"); }
    bool requestReceiveTune(int, double, ReceiveTuneView) override
    {
        move("tune");
        return true;
    }
    std::function<ReceiveDispatch(const AudioStreamRequest&, const AudioStreamCompletion&)> audioWriter;
    ReceiveDispatch requestAudioStream(const AudioStreamRequest& request,
                                       const AudioStreamCompletion& completion) override
    {
        return audioWriter ? audioWriter(request, completion) : ReceiveDispatch::Unsupported;
    }
    ReceiveDispatch requestTxSlice(int, bool, const RadioControlCompletion& completion,
                                   const RadioControlFence& current) override
    {
        if (current && !current()) { return ReceiveDispatch::Unsupported; }
        move("tx-slice");
        selectionReplies.push_back(completion);
        return ReceiveDispatch::Dispatched;
    }
    QStringList* commands;
    explicit RecordingBackend(QStringList& record) : commands(&record)
    {
        caps.canTransmit = true;
        caps.hasRadioSideCwKeyer = true;
        caps.hasTuner = true;
    }
    QList<RadioControlCompletion> localPttReplies;
    ReceiveDispatch requestLocalPtt(const RadioControlCompletion& done, const RadioControlFence& current) override
    {
        if (!current()) { return ReceiveDispatch::Unsupported; }
        localPttReplies << done;
        return ReceiveDispatch::Dispatched;
    }
    std::unique_ptr<FlexCwControls> cwControls;
    ReceiveDispatch requestCwControl(const CwControlRequest& request, const TxCoordinator::Command& command) override
    {
        if (cwControls) { return cwControls->request(request, command); }
        if (request.kind == CwControlRequest::Kind::PttEnvelope) {
            return IRadioBackend::requestCwControl(request, command);
        }
        setCwKeying(request.down, request.breakIn, request.breakInDelayMs, command.operation, command.completion);
        return ReceiveDispatch::Dispatched;
    }
    void retireCwTransport() override { if (cwControls) { cwControls->retire(); } }
    int txAudioFrames{0};
    TxCoordinator::Context capturedTransmitContext() const { return transmitContext(); }
    void submitTxAudio(const QByteArray&, int, TxAudioSource,
                       const TxCoordinator::Context&) override { ++txAudioFrames; }
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities result = caps;
        if (radio && TxOperationIntegrationTestAccess::connection(*radio) && caps.hasRadioSideCwKeyer) {
            using Field = CwTextRequest::Field;
            result.cwTextControl = CwTextControl{{Field::Send, Field::SendMacro, Field::SaveMacro,
                Field::Speed, Field::Delay, Field::Qsk, Field::Erase, Field::Clear},
                CwTextControl::Completion::RadioCharacterIndex};
        }
        return result;
    }
    ReceiveDispatch requestCwTextControl(const CwTextRequest& request,
        const TxCoordinator::Command& command, const RadioControlFence& current,
        const CwTextCompletion& completion) override
    {
        if (!radio || !TxOperationIntegrationTestAccess::connection(*radio)) { return ReceiveDispatch::Unsupported; }
        if (!cwxEncoder) {
            cwxEncoder = std::make_unique<FlexBackend>();
            TxOperationIntegrationTestAccess::bindCwxEncoder(*radio, *cwxEncoder);
        }
        return cwxEncoder->requestCwTextControl(request, command, current, completion);
    }
    IndependentTxControl independentTxControl() const override { return {1}; }
    bool independentTxReady() const override { return connected; }
    void stopIndependentTx(const TxCoordinator::Operation& operation,
                           const TxCoordinator::StopRequest& request) override
    {
        if (stopWriter) {
            stopWriter(operation, request);
        }
    }
    bool isConnected() const override { return connected; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    FlexBackend* sliceEncoder{nullptr};
    void setSliceFrequency(int id, double hz) override
    {
        move("tune");
        if (sliceEncoder) { sliceEncoder->setSliceFrequency(id, hz); }
    }
    void setSliceMode(int id, const QString& mode) override
    {
        move("mode");
        if (sliceEncoder) { sliceEncoder->setSliceMode(id, mode); }
    }
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool on, const TxCoordinator::Operation& operation, const TxCoordinator::Completion& completion) override
    {
        *commands << (on ? "mox:on" : "mox:off");
        if (keyingWriter) {
            keyingWriter(on, operation, completion);
        }
    }
    void setTune(bool on, int, const TxCoordinator::Operation& operation, const TxCoordinator::Completion& completion) override
    {
        *commands << (on ? "tune:on" : "tune:off");
        if (tuneWriter) {
            tuneWriter(on, operation, completion);
        }
    }
    void setAtu(bool on, const TxCoordinator::Operation& operation, const TxCoordinator::Completion& completion) override
    {
        *commands << (on ? "atu:on" : "atu:off");
        if (atuWriter) {
            atuWriter(on, operation, completion);
        }
    }
    void setCwKeying(bool on, bool, int, const AetherSDR::TxCoordinator::Operation&, const AetherSDR::TxCoordinator::Completion&) override { *commands << (on ? "cw:on" : "cw:off"); }
    QString sendCwText(const QString& text, const TxCoordinator::Operation& operation,
                       const TxCoordinator::Completion& completion) override
    {
        *commands << "cwx:" + text;
        if (cwTextWriter) {
            cwTextWriter(operation);
        }
        if (cwTextQueueWriter) {
            cwTextQueueWriter(true, operation, completion);
        }
        return cwRejection;
    }
    void abortCwText(const TxCoordinator::Operation&, const TxCoordinator::Completion&) override { *commands << "cwx:abort"; }
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

} // namespace
namespace AetherSDR {
void TxOperationIntegrationTestAccess::injectTcp(RadioModel& radio, RadioConnection& connection, QStringList& commands)
{
    connection.m_state.store(ConnectionState::Connected);
    connection.m_commandSinkForTest = [&commands](quint32, const QString& command) { commands << command; };
    radio.m_family = QStringLiteral("flex");
    FlexCommandTestAccess::inject(radio, &connection);
    auto* backend = static_cast<RecordingBackend*>(radio.m_backend.get());
    if (!backend->cwControls) { backend->cwControls = std::make_unique<FlexCwControls>(nullptr); }
    backend->cwControls->setTxSink([&radio](const QString& command, const TxCoordinator::Command& fence) {
        return FlexCommandTestAccess::tx(radio, command, fence);
    });
}
void TxOperationIntegrationTestAccess::captureCwLifecycle(RadioModel& radio, QStringList& commands)
{
    auto& controls = *static_cast<RecordingBackend*>(radio.m_backend.get())->cwControls;
    controls.m_current = [&radio] { return !radio.m_txSessionClosing; };
    controls.setTxSink([&commands](const QString& command, const TxCoordinator::Command& fence) {
        const TxCoordinator::Dispatch dispatch = fence.beginDispatch(TxCoordinator::monotonicMs());
        if (dispatch) { commands << command; }
        return bool(dispatch);
    });
}
void TxOperationIntegrationTestAccess::setNetCwIdentity(RadioModel& radio, RadioConnection& connection, quint32 handle)
{
    connection.m_handle = handle;
    auto& controls = *static_cast<RecordingBackend*>(radio.m_backend.get())->cwControls;
    controls.m_handle = handle;
    controls.m_index = 37;
    controls.m_clockStartMs = -1;
}
void TxOperationIntegrationTestAccess::resetNetCwClock(RadioModel& radio)
{
    static_cast<RecordingBackend*>(radio.m_backend.get())->cwControls->m_clockStartMs = -1;
}
void TxOperationIntegrationTestAccess::injectNetCwTransport(RadioModel& radio, PanadapterStream& stream,
                                                          std::function<void(const QByteArray&)> sink)
{
    stream.m_packetSinkForTest = std::move(sink);
    radio.m_family = QStringLiteral("flex");
    radio.m_panStream = &stream;
    auto* backend = static_cast<RecordingBackend*>(radio.m_backend.get());
    if (!backend->cwControls) { backend->cwControls = std::make_unique<FlexCwControls>(&stream); }
    backend->cwControls->m_stream = &stream;
    backend->cwControls->m_streamId = 0x12345678;
    backend->cwControls->setTxSink([&radio](const QString& command, const TxCoordinator::Command& fence) {
        return FlexCommandTestAccess::tx(radio, command, fence);
    });
}
} // namespace AetherSDR
namespace {

struct Fixture {
    // Recorder outlives the RadioModel's backend and its shutdown cleanup.
    QStringList commands;
    RadioModel radio;
    RecordingBackend* backend;
    explicit Fixture(bool installSlice = true)
    {
        auto owned = std::make_unique<RecordingBackend>(commands);
        backend = owned.get();
        radio.setBackendForTest(std::move(owned), QStringLiteral("test"));
        backend->radio = &radio;
        if (installSlice) {
            installTxSlice();
        }
        backend->connected = true;
        radio.transmitModel().setTxModeGetter([] { return QStringLiteral("USB"); });
        commands.clear();
    }
    void installTxSlice()
    {
        if (!radio.automationApplySliceFixture(0, QStringLiteral("A")) || !radio.slice(0)) {
            qFatal("Could not install the disconnected slice fixture");
        }
        SliceDelta delta;
        delta.txSlice = true;
        delta.mode = QStringLiteral("USB");
        delta.panId = QStringLiteral("0x40000000");
        radio.slice(0)->applyChanges(delta);
    }
};

struct GrantedFixture : Fixture {
    static constexpr unsigned kMox = static_cast<unsigned>(TxCoordinator::Activity::Mox);
    TxCoordinator& coordinator{TxOperationIntegrationTestAccess::coordinator(radio)};
    // Qualification is injected for model/gate testing only. No production
    // backend, network transport or firmware evidence is involved.
    TxGrantManager grants{coordinator, [] { return kMox; }};
    TxGrantManager::Client a{grants.registerClient(QStringLiteral("verified-A"))};
    TxGrantManager::Client b{grants.registerClient(QStringLiteral("verified-B"))};
    TxGrantManager::Issuance ga{grants.issue(a, {10000, 20000, 20000, kMox})};
    TxGrantManager::Issuance gb{grants.issue(b, {10000, 20000, 20000, kMox})};

    GrantedFixture()
    {
        check(ga.accepted() && gb.accepted(), "model fixture has two injected independent grants");
    }
};

void interlockSourceReconciliation()
{
    // FlexLib 4.3.16 Radio.cs:8236-8261 defines these list shapes. Inject
    // status through the production parser/router; the transport only records.
    struct Case {
        QString source;
        bool hardware;
    };
    const Case cases[]{
        {QStringLiteral("MIC"), true}, {QStringLiteral("ACC"), true},
        {QStringLiteral("RCA"), true}, {QStringLiteral("MIC,VOX"), true},
        {QStringLiteral("VOX,MIC"), true}, {QStringLiteral("ACC,SW"), true},
        {QStringLiteral("SW,RCA"), true}, {QStringLiteral("TC2,MIC,DVK"), true},
        {QStringLiteral("VOX"), false}, {QStringLiteral("SW,VOX"), false},
        {QStringLiteral("SW"), false}, {QString(), false},
        {QStringLiteral("UNKNOWN"), false}, {QStringLiteral("MICROPHONE,RCAX"), false}};
    for (const Case& sample : cases) {
        for (bool voxEnabled : {false, true}) {
            QStringList wire;
            RadioConnection connection;
            bool audioGate = false;
            std::vector<bool> meterEdges;
            std::vector<bool> audioEdges;
            Fixture f;
            TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, wire);
            TxOperationIntegrationTestAccess::setClientIdentity(connection, 0x12345678);
            TransmitDelta delta;
            delta.voxEnable = voxEnabled;
            TxOperationIntegrationTestAccess::transmitDelta(f.radio, delta);
            QObject::connect(&f.radio, &RadioModel::txAudioGateChanged, &f.radio, [&](bool on) {
                audioGate = on;
                audioEdges.push_back(on);
            });
            QObject::connect(&f.radio.transmitModel(), &TransmitModel::transmittingChanged,
                             &f.radio, [&](bool on) { meterEdges.push_back(on); });
            const auto feed = [&](const QString& state, const QString& owner, bool includeSource = true) {
                const QString body = QStringLiteral("tx_client_handle=%1 state=%2%3 tx_allowed=1")
                    .arg(owner, state, includeSource ? QStringLiteral(" source=") + sample.source : QString());
                FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), CommandParser::parseKVs(body));
            };
            const QString ours = QStringLiteral("0x12345678");
            feed(QStringLiteral("PTT_REQUESTED"), ours);
            check(!f.radio.transmitModel().isTransmitting() && !audioGate,
                  "external source in pre-TX status cannot start local TX");
            feed(QStringLiteral("TRANSMITTING"), ours);
            const bool expected = sample.hardware || voxEnabled;
            check(f.radio.transmitModel().isTransmitting() == expected && audioGate == expected,
                  "production interlock reconciles both meter state and local audio gate");
            feed(QStringLiteral("TRANSMITTING"), ours, false);
            check(f.radio.transmitModel().isTransmitting() == expected && audioGate == expected,
                  "partial status retains exact latched source list without duplicate edges");
            check(meterEdges.size() == (expected ? 1u : 0u)
                      && audioEdges.size() == (expected ? 1u : 0u),
                  "repeated TX status publishes at most one meter/audio start edge");
            FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), {
                {QStringLiteral("state"), QStringLiteral("TRANSMITTING")},
                {QStringLiteral("source"), QStringLiteral("VOX")}});
            check(f.radio.transmitModel().isTransmitting() == voxEnabled && audioGate == voxEnabled,
                  "releasing hardware PTT to bare VOX retains only the existing VOX enable gate");
            FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), {
                {QStringLiteral("state"), QStringLiteral("TRANSMITTING")},
                {QStringLiteral("source"), QString()}});
            check(f.radio.transmitModel().isTransmitting() == voxEnabled && audioGate == voxEnabled,
                  "explicit empty source clears the latched hardware source during TX");
            feed(QStringLiteral("TRANSMITTING"), QStringLiteral("0x87654321"));
            check(!f.radio.transmitModel().isTransmitting() && !audioGate,
                  "another client forces both local meter and audio gate off");
            feed(QStringLiteral("TRANSMITTING"), QStringLiteral("0x00000000"));
            check(f.radio.transmitModel().isTransmitting() == expected && audioGate == expected,
                  "unclaimed transmitter preserves existing local-ownership convention");
            feed(QStringLiteral("TRANSMITTING"), ours);
            feed(QStringLiteral("READY"), ours);
            check(!f.radio.transmitModel().isTransmitting() && !audioGate,
                  "READY releases local meter and audio state even while VOX enabled");
            delta.voxEnable = false;
            TxOperationIntegrationTestAccess::transmitDelta(f.radio, delta);
            feed(QStringLiteral("TRANSMITTING"), ours, false);
            check(!f.radio.transmitModel().isTransmitting() && !audioGate,
                  "READY clears stale source list before a later source-less TX");
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            check(wire.isEmpty() && f.commands.isEmpty()
                      && !TxOperationIntegrationTestAccess::coordinator(f.radio).hasOwnership()
                      && !f.radio.transmitOperation().permitsDispatch(TxCoordinator::monotonicMs())
                      && TxOperationIntegrationTestAccess::activeTxActivities(f.radio) == 0,
                  "status reconciliation emits no commands and grants no TX operation or activity");
        }
    }
    bool audioGate = false;
    Fixture f;
    QObject::connect(&f.radio, &RadioModel::txAudioGateChanged, &f.radio,
                     [&](bool on) { audioGate = on; });
    const QMap<QString, QString> softwareTx{
        {QStringLiteral("tx_client_handle"), QStringLiteral("0x00000000")},
        {QStringLiteral("state"), QStringLiteral("TRANSMITTING")},
        {QStringLiteral("source"), QStringLiteral("SW")}};
    f.radio.setTransmit(true);
    FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), softwareTx);
    check(f.radio.transmitModel().isTransmitting() && audioGate
              && f.commands == QStringList{QStringLiteral("mox:on")},
          "explicit operator MOX still reconciles software TX without a duplicate key command");
    f.radio.setTransmit(false);
    FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), softwareTx);
    check(!f.radio.transmitModel().isTransmitting() && !audioGate
              && f.commands == QStringList({QStringLiteral("mox:on"), QStringLiteral("mox:off")}),
          "stale SW transmitting after explicit unkey cannot reopen local audio or restart TX");
}

void grantedModelBindingAndHandoff()
{
    GrantedFixture f;
    const TxGrantManager::Admission a = f.grants.acquire(f.a, f.ga.grant, 1, TxCoordinator::Activity::Mox);
    const TxController::Input input = TxController::fromGrantedPtt(&f.radio, a.input, a.operation);
    check(a.accepted() && input.valid() && f.commands.isEmpty(),
          "acquiring and wrapping a granted operation cannot key the backend");
    check(!TxController::fromGrantedPtt(&f.radio, a.input, {}).valid(),
          "granted wrapper requires the captured matching operation");
    Fixture otherRadio;
    check(!TxController::fromGrantedPtt(&otherRadio.radio, a.input, a.operation).valid(),
          "granted input cannot be wrapped for a different radio");
    const auto local = otherRadio.radio.localTxController()->capture(TxController::Activity::Mox);
    check(local.start() && !TxController::fromGrantedPtt(&otherRadio.radio, local.request(),
              otherRadio.radio.transmitOperation()).valid(),
          "desktop authority cannot be relabeled as an independent grant");

    check(input.start() && f.commands == QStringList{"mox:on"},
          "granted PTT traverses the production model preflight and typed keying seam");
    const TxCoordinator::Context backendMedia = f.backend->capturedTransmitContext();
    check(backendMedia.permitsDispatch(TxCoordinator::monotonicMs())
          && backendMedia.sameContext(input.media()),
          "backend-generated media carries the independent input rather than desktop authority");
    check(!input.derive().valid(), "an acquired grant input cannot manufacture a fresh program intent");
    check(f.grants.acquire(f.b, f.gb.grant, 1, TxCoordinator::Activity::Mox).refusal
              == TxCoordinator::Refusal::Busy,
          "another granted client cannot take the active model operation");
    f.commands.clear();
    check(f.grants.release(f.a, f.ga.grant, a.operation), "owner release requests production-model stop");
    check(f.commands.contains("mox:off") && !backendMedia.permitsDispatch(TxCoordinator::monotonicMs())
          && !input.start(), "release unkeys the model and fences retained input/media");
    emit f.backend->keyingStateConfirmed(false);
    check(f.grants.acquire(f.b, f.gb.grant, 2, TxCoordinator::Activity::Mox).refusal
              == TxCoordinator::Refusal::Recovering,
          "plain idle telemetry cannot authorize model handoff");
    // Only the test supplies this evidence. It does not qualify a real radio.
    check(f.coordinator.confirmStopped(f.coordinator.requestStopConfirmation(a.operation)),
          "injected matching stop evidence releases the model operation");
    const TxGrantManager::Admission b = f.grants.acquire(f.b, f.gb.grant, 3, TxCoordinator::Activity::Mox);
    const TxController::Input replacement = TxController::fromGrantedPtt(&f.radio, b.input, b.operation);
    check(b.accepted() && replacement.start(), "fresh B input starts after injected qualified handoff");
    f.commands.clear();
    input.stop();
    input.abort();
    f.grants.disconnectClient(f.a);
    check(f.commands.isEmpty() && replacement.valid() && replacement.media().permitsDispatch(TxCoordinator::monotonicMs()),
          "late A cleanup and disconnect cannot unkey or feed B's operation");
    const auto replacementMedia = replacement.media();
    f.grants.disconnectClient(f.b);
    check(f.commands.contains("mox:off") && !replacementMedia.permitsDispatch(TxCoordinator::monotonicMs()),
          "B disconnect synchronously fences its backend media and requests model unkey");
}

void flexSharedProtocolEligibility()
{
    FlexBackend backend;
    quint32 sequence = 100;
    backend.setIndependentTxSequenceProviderForTest([&sequence] { return ++sequence; });
    for (QStringView model : {u"FLEX-6300", u"FLEX-6400", u"FLEX-6400M", u"FLEX-6500",
             u"FLEX-6600", u"FLEX-6600M", u"FLEX-6700", u"FLEX-8400", u"FLEX-8400M",
             u"FLEX-8600", u"FLEX-8600M"}) {
        const QString name = model.toString();
        backend.setModelProvider([name] { return name; });
        for (const QString& version : {QStringLiteral("1.4.0.0"), QStringLiteral("1.4.9.123")}) {
            TxOperationIntegrationTestAccess::flexPrologue(backend, version);
            check(backend.independentTxControl().activities == static_cast<unsigned>(TxCoordinator::Activity::Mox),
                  "real Flex backend selects shared API support, not model or firmware build");
            check(!backend.independentTxReady(), "compatible API alone never certifies transmitter readiness");
        }
    }
    TxOperationIntegrationTestAccess::flexPrologue(backend, QStringLiteral("2.0.0.0"));
    check(backend.independentTxControl().activities == 0, "unknown TCP API has no independent backend TX activity");
    TxOperationIntegrationTestAccess::flexPrologue(backend, QStringLiteral("1.4.0.0"));
    backend.setIndependentTxSequenceProviderForTest({});
    check(backend.independentTxControl().activities == 0, "shared command sequence provider is still required");

    RadioModel radio;
    FlexWanSessionTestAccess::connect(radio);
    auto& wanBackend = *static_cast<FlexBackend*>(radio.backend());
    wanBackend.setIndependentTxSequenceProviderForTest([&sequence] { return ++sequence; });
    TxOperationIntegrationTestAccess::flexPrologue(wanBackend, QStringLiteral("1.4.0.0"));
    check(wanBackend.connection()->independentPttSupported(), "fixture retains an eligible LAN protocol snapshot");
    check(wanBackend.independentTxControl().activities == 0, "the active SmartLink transport has no independent TX activity");
}

void grantedModelWireStopIdentity()
{
    // Inject only the terminal writer. These raw observations were captured
    // from FLEX-6700 4.2.18.41174; no synthetic firmware/socket peer runs here.
    for (int scenario = 0; scenario < 6; ++scenario) {
        GrantedFixture f;
        QStringList writes;
        quint32 sequence = 100;
        quint32 keySequence = 0;
        quint32 stopSequence = 0;
        TxStopEvidence proof;
        FlexPttWireSession wire([&](quint32, const QString& command) {
            writes.append(command);
            return true;
        }, [&](const TxStopEvidence& evidence) { proof = evidence; });
        const auto feed = [&](QStringView line) {
            wire.observe(line, TxCoordinator::monotonicMs());
        };
        constexpr QStringView idle = u"S0|interlock tx_client_handle=0x00000000 state=READY reason= source= tx_allowed=1 amplifier=";
        wire.reset(1, 0x12345678);
        feed(idle);
        f.backend->keyingWriter = [&](bool on, const TxCoordinator::Operation& operation,
                                       const TxCoordinator::Completion& completion) {
            if (operation.independent()) {
                if (on) {
                    keySequence = ++sequence;
                    wire.key(keySequence, {operation, true, completion}, TxCoordinator::monotonicMs());
                } else {
                    completion.finish(); // qualified stop owns the wire unkey
                }
            } else {
                // Same fail-closed legacy-writer boundary as RadioConnection.
                const QString command = on ? QStringLiteral("xmit 1") : QStringLiteral("xmit 0");
                wire.otherCommand(command, TxCoordinator::monotonicMs());
                writes.append(command);
                completion.finish();
            }
        };
        f.backend->stopWriter = [&](const TxCoordinator::Operation& operation,
                                    const TxCoordinator::StopRequest& request) {
            stopSequence = ++sequence;
            wire.stop(stopSequence, operation, request, TxCoordinator::monotonicMs());
        };
        const auto detach = qScopeGuard([&] {
            f.backend->keyingWriter = {};
            f.backend->stopWriter = {};
        });
        const auto keyReadback = [&] {
            feed(QStringLiteral("R%1|0|").arg(keySequence));
            feed(u"S0|interlock tx_client_handle=0x12345678 state=PTT_REQUESTED reason= source=SW tx_allowed=1 amplifier=");
            feed(u"S0|interlock tx_client_handle=0x12345678 state=TRANSMITTING reason= source=SW tx_allowed=1 amplifier=");
        };
        const auto a = f.grants.acquire(f.a, f.ga.grant, 1, TxCoordinator::Activity::Mox);
        const auto input = TxController::fromGrantedPtt(&f.radio, a.input, a.operation);
        check(a.accepted() && input.start(), "granted model operation reaches injected terminal key writer");
        if (scenario != 1) {
            keyReadback();
        }
        if (scenario <= 1) {
            check(f.grants.release(f.a, f.ga.grant, a.operation), "explicit grant release starts model cleanup");
        } else if (scenario == 2) {
            input.stop();
        } else if (scenario == 3) {
            f.grants.disconnectClient(f.a);
        } else if (scenario == 4) {
            f.radio.emergencyTransmitStop();
        } else {
            f.coordinator.expire(TxCoordinator::monotonicMs() + 10000);
        }
        check(writes == QStringList{"xmit 1", "xmit 0"},
              "model cleanup retains independent identity and sends only the qualified unkey");
        if (scenario == 1) {
            keyReadback();
        }
        feed(QStringLiteral("R%1|0|").arg(stopSequence));
        feed(u"S0|interlock tx_client_handle=0x12345678 state=UNKEY_REQUESTED reason= source= tx_allowed=1 amplifier=");
        feed(u"S0|interlock tx_client_handle=0x12345678 state=READY reason= source= tx_allowed=1 amplifier=");
        check(!proof.valid() && f.coordinator.hasOwnership(), "owned READY cannot release model ownership");
        feed(idle);
        check(proof.valid(), "complete terminal stop trace produces original model stop evidence");
        // setBackendForTest deliberately skips production signal wiring;
        // inject into the same receiver, preserving its exact-token checks.
        TxOperationIntegrationTestAccess::stopEvidence(f.radio, proof);
        check(!f.coordinator.hasOwnership() && !f.coordinator.recovering(),
              "production model consumes qualified evidence after each cleanup route");
        const auto b = f.grants.acquire(f.b, f.gb.grant, 1, TxCoordinator::Activity::Mox);
        const auto replacement = TxController::fromGrantedPtt(&f.radio, b.input, b.operation);
        check(b.accepted() && replacement.start() && writes.size() == 3 && writes.last() == "xmit 1",
              "fresh client reaches terminal writer after complete model-to-wire handoff");
    }
}

void grantedModelPreflightAndCancellation()
{
    for (int scenario = 0; scenario < 5; ++scenario) {
        GrantedFixture f;
        const auto admission = f.grants.acquire(f.a, f.ga.grant, 1, TxCoordinator::Activity::Mox);
        const auto input = TxController::fromGrantedPtt(&f.radio, admission.input, admission.operation);
        if (scenario == 0) {
            f.backend->caps.canTransmit = false;
        } else if (scenario == 1) {
            f.backend->caps.receiveOnlyModes = {QStringLiteral("WFM")};
            SliceDelta mode;
            mode.mode = QStringLiteral("WFM");
            f.radio.slice(0)->applyChanges(mode);
        } else if (scenario == 2) {
            f.grants.disconnectClient(f.a);
        } else if (scenario == 3) {
            f.radio.setPanTransmitInhibited(QStringLiteral("0x40000000"), true,
                                            QStringLiteral("Injected receive-only panadapter"));
        } else {
            QObject::connect(&f.radio, &RadioModel::localTransmitEngaged, &f.radio, [&] {
                f.grants.disconnectClient(f.a);
            });
        }
        check(!input.start() && !f.commands.contains("mox:on"),
              "granted PTT cannot bypass capability, mode, disconnect, inhibit or reentrant-revocation checks");
        check(!input.valid() && !input.media().permitsDispatch(TxCoordinator::monotonicMs()),
              "a refused granted input is retired rather than retried when conditions change");
    }

    GrantedFixture f;
    const auto admission = f.grants.acquire(f.a, f.ga.grant, 1, TxCoordinator::Activity::Mox);
    const auto input = TxController::fromGrantedPtt(&f.radio, admission.input, admission.operation);
    bool accepted = true;
    QMetaObject::invokeMethod(&f.radio, [&] { accepted = input.start(); }, Qt::QueuedConnection);
    f.grants.disconnectClient(f.a);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(!accepted && !f.commands.contains("mox:on"),
          "disconnect before queued model dispatch cannot admit the captured granted input");
}

void grantedModelSessionAndActivityBoundaries()
{
    GrantedFixture f;
    const auto admission = f.grants.acquire(f.a, f.ga.grant, 1, TxCoordinator::Activity::Mox);
    const auto input = TxController::fromGrantedPtt(&f.radio, admission.input, admission.operation);
    check(input.start(), "granted operation keys before backend replacement");
    const TxCoordinator::Context oldMedia = f.backend->capturedTransmitContext();
    auto replacement = std::make_unique<RecordingBackend>(f.commands);
    f.backend = replacement.get();
    f.radio.setBackendForTest(std::move(replacement), QStringLiteral("replacement"));
    f.installTxSlice();
    f.backend->connected = true;
    f.commands.clear();
    check(!input.valid() && !input.start()
          && !TxController::fromGrantedPtt(&f.radio, admission.input, admission.operation).valid()
          && !oldMedia.permitsDispatch(TxCoordinator::monotonicMs())
          && !f.grants.acquire(f.a, f.ga.grant, 2, TxCoordinator::Activity::Mox).accepted(),
          "backend replacement cannot inherit a grant, input or backend media authority");
    const auto desktop = f.radio.localTxController()->capture(TxController::Activity::Mox);
    check(desktop.start(), "fresh desktop intent still works after independent session retirement");
    f.commands.clear();
    input.stop();
    input.abort();
    f.grants.disconnectClient(f.a);
    check(f.commands.isEmpty() && desktop.active(),
          "stale grant cleanup cannot cancel the replacement session's desktop operation");

    Fixture other;
    constexpr unsigned tune = static_cast<unsigned>(TxCoordinator::Activity::Tune);
    TxGrantManager grants(TxOperationIntegrationTestAccess::coordinator(other.radio), [] { return tune; });
    const auto client = grants.registerClient(QStringLiteral("verified-tune"));
    const auto issued = grants.issue(client, {10000, 20000, 20000, tune});
    const auto tuning = grants.acquire(client, issued.grant, 1, TxCoordinator::Activity::Tune);
    check(tuning.accepted()
          && !TxController::fromGrantedPtt(&other.radio, tuning.input, tuning.operation).valid()
          && other.commands.isEmpty(),
          "PTT wrapper cannot relabel another independently admitted activity");
}

void scopedWsprRoutes()
{
    Fixture f;
    f.backend->caps.takesTxAudioOverSeam = true;
    const auto producer = f.radio.registerTxProducer();
    const auto first = producer.request();
    const auto replacement = producer.request();
    TxCoordinator foreign({});
    const auto foreignProducer = foreign.registerProducer();
    check(!f.radio.prepareWsprTransmit(foreignProducer.request()),
          "another engine's input cannot borrow this radio's WSPR route");
    check(f.radio.prepareWsprTransmit(first) && f.radio.hasWsprTxStream(),
          "original WSPR program can prepare its seam audio route");
    check(!f.radio.prepareWsprTransmit(replacement), "another WSPR program cannot overwrite a borrowed route");
    f.radio.releaseWsprTransmit(replacement);
    check(f.radio.hasWsprTxStream(), "foreign WSPR cleanup leaves the original route armed");
    f.radio.releaseWsprTransmit(first);
    check(f.radio.prepareWsprTransmit(replacement), "replacement WSPR program can arm after original release");
    f.radio.releaseWsprTransmit(first);
    check(f.radio.hasWsprTxStream(), "late original WSPR release cannot unarm replacement");
    producer.discardInputs();
    f.radio.releaseWsprTransmit(replacement);
    check(!f.radio.hasWsprTxStream(), "cancelled WSPR input retains only its own route cleanup");
    check(!f.radio.prepareWsprTransmit(replacement), "cancelled WSPR input cannot re-arm the route");
}

void cwxCallbackLifetimes()
{
    for (int stage = 0; stage < 4; ++stage) {
        auto model = std::make_unique<CwxModel>();
        const QPointer<CwxModel> original(model.get());
        if (stage == 0) {
            model->setTransmissionAdmission([&] {
                model.reset();
                return CwxModel::TransmissionPermit([] { return true; });
            });
        } else if (stage == 1 || stage == 3) {
            QObject::connect(model.get(), &CwxModel::controlRequested, [&] { model.reset(); });
        } else {
            model->setTextSender([&](const QString&, int) { model.reset(); return true; });
        }
        if (stage == 3) { original->clearBuffer(); }
        else { original->send(QStringLiteral("+CQ TEST")); }
        check(!model, "CW admission, speed dispatch, text delivery and clear tolerate owner destruction");
    }
    auto fixture = std::make_unique<Fixture>();
    fixture->radio.transmitModel().setTxModeGetter([] { return QStringLiteral("CW"); });
    const auto producer = fixture->radio.registerTxProducer();
    const auto input = producer.request();
    fixture->radio.requestProducerCwx(input, QStringLiteral("CQ"), [&] { fixture.reset(); });
    check(!fixture && !input.valid(), "CW admitted callback may tear down the aggregate without later model access");
}

void perIntentCompletion()
{
    Fixture f;
    f.radio.setTransmit(true);
    const auto operation = f.radio.transmitOperation();
    const auto original = TxOperationIntegrationTestAccess::moxIntent(f.radio);
    f.radio.setTransmit(true);
    check(TxOperationIntegrationTestAccess::moxIntent(f.radio).sameIntent(original),
          "repeated production MOX intent does not accumulate hidden holds");
    bool replace = true;
    f.backend->keyingWriter = [&](bool on, const auto&, const auto&) {
        if (!on && replace) {
            replace = false;
            f.radio.setTransmit(true);
        }
    };
    f.radio.setTransmit(false);
    const auto replacement = TxOperationIntegrationTestAccess::moxIntent(f.radio);
    check(replacement.pending() && !replacement.sameIntent(original) && !original.pending(),
          "reentrant MOX reengagement has a new handle while old release retires");
    TxOperationIntegrationTestAccess::finishIntent(f.radio, original);
    check(replacement.pending() && operation.permitsDispatch(std::numeric_limits<qint64>::max()),
          "duplicate old producer release cannot end the reengaged operation");
    f.radio.setTransmit(false);
    check(!replacement.pending() && !operation.permitsDispatch(std::numeric_limits<qint64>::max()),
          "new producer release drains normally with no orphaned prior hold");

    f.radio.setTransmit(true);
    const auto shared = f.radio.transmitOperation();
    auto& coordinator = TxOperationIntegrationTestAccess::coordinator(f.radio);
    const auto additional = coordinator.beginIntent(shared, {}, TxCoordinator::Activity::Mox);
    f.radio.setTransmit(false);
    check(additional.pending() && shared.permitsDispatch(std::numeric_limits<qint64>::max()),
          "production MOX completion does not erase a second producer contribution");
    TxOperationIntegrationTestAccess::finishIntent(f.radio, additional);
    check(!shared.permitsDispatch(std::numeric_limits<qint64>::max()),
          "last captured producer completion ends only local intent");

    f.radio.setTransmit(true);
    const auto cwOperation = f.radio.transmitOperation();
    const auto olderCw = coordinator.beginIntent(cwOperation, {}, TxCoordinator::Activity::CwKey);
    check(coordinator.requestIntentEnd(olderCw), "earlier CW contribution enters local drain");
    const auto newerCw = coordinator.beginIntent(cwOperation, olderCw, TxCoordinator::Activity::CwKey);
    TxOperationIntegrationTestAccess::finishIntent(f.radio, newerCw);
    f.commands.clear();
    f.radio.transmitModel().startTune();
    check(!f.commands.contains(QStringLiteral("tune:on")) && !f.radio.transmitModel().isTuning(),
          "earlier draining CW keeps production TUNE interlock closed after a newer edge ends");
    TxOperationIntegrationTestAccess::finishIntent(f.radio, olderCw);
    f.radio.transmitModel().startTune();
    check(f.commands.contains(QStringLiteral("tune:on")),
          "TUNE becomes available after all local CW contributions drain");
    f.radio.transmitModel().stopTune();
    f.radio.setTransmit(false);
}

void sweepSessionAndTunerGuards()
{
    Fixture f;
    SliceModel* slice = f.radio.slice(0);
    const QString pan = slice->panId();
    TunerModel& tuner = f.radio.tunerModel();
    TunerDelta initial;
    initial.handle = QStringLiteral("0x0011");
    initial.operate = true;
    initial.bypass = false;
    tuner.applyChanges(initial);
    const SwrSweepTarget target = SwrSweepTarget::capture(f.radio, slice);
    check(target.selected(f.radio, pan), "sweep captures the current owned TX slice");
    SwrSweepTarget stale = target;
    ++stale.session.connectionGeneration;
    check(!stale.selected(f.radio, pan)
              && stale.afterStop(f.radio, 0, 350) == SwrSweepTarget::StopAction::SkipRestore,
          "a stale radio session cannot start or restore a sweep");
    tuner.setBypass(true);
    check(tuner.isBypass() && !target.bypassReady(tuner),
          "sweep refuses an optimistic BYPASS without a status reply");
    TunerDelta report;
    report.bypass = true;
    tuner.applyChanges(report);
    check(target.bypassReady(tuner), "sweep accepts the same tuner's BYPASS report");
    report.bypass = false;
    tuner.applyChanges(report);
    check(!target.bypassReady(tuner), "sweep stops on loss of bypass with radio metering");
    tuner.setOperate(false);
    const auto pendingStandby = SwrSweepTarget::capture(f.radio, slice);
    check(!pendingStandby.bypassReady(tuner),
          "an optimistic STANDBY cannot bypass the OPERATE guard");
    report.operate = false;
    tuner.applyChanges(report);
    check(pendingStandby.bypassReady(tuner), "a reported STANDBY requires no bypass");
    tuner.setHandle(QStringLiteral("0x0012"));
    report.operate = true;
    report.bypass = true;
    tuner.applyChanges(report);
    check(!target.bypassReady(tuner), "a replacement tuner cannot confirm or inherit a sweep");
    SliceDelta moved;
    moved.txSlice = false;
    slice->applyChanges(moved);
    check(!target.selected(f.radio, pan), "sweep rejects TX reassignment during confirmation");
    f.backend->connected = false;
    check(f.radio.automationRemoveSliceFixture(0), "retire the original sweep slice");
    f.installTxSlice();
    f.backend->connected = true;
    check(f.radio.slice(0) && f.radio.slice(0) != slice && !target.selected(f.radio, pan),
          "a replacement slice with the same ID cannot inherit the sweep");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(!target.slice && !target.selected(f.radio, pan), "a retired slice fails closed after deletion");
}

void sweepStopEvidence()
{
    {
        Fixture f;
        f.backend->caps.hasRadioPttReadback = true;
        f.radio.transmitModel().startTune();
        emit f.radio.radioTransmitConfirmed(false);
        const quint64 stop = f.radio.stopTuneForRestore();
        const SwrSweepTarget target = SwrSweepTarget::capture(f.radio, f.radio.slice(0));
        using StopAction = SwrSweepTarget::StopAction;
        check(target.afterStop(f.radio, stop, 350) == StopAction::Wait,
              "the minimum wait does not prove TUNE stopped");
        check(target.afterStop(f.radio, stop, 1800) == StopAction::SkipRestore,
              "a missing stop confirmation times out without restoring settings");
        check(stop && !f.radio.transmitModel().isTuning() && !f.radio.tuneStopConfirmed(stop),
              "optimistic tune-off and an earlier idle report cannot authorize restoration");
        emit f.radio.radioTransmitConfirmed(true);
        check(!f.radio.tuneStopConfirmed(stop), "keyed readback keeps the sweep restore pending");
        emit f.radio.radioTransmitConfirmed(false);
        check(target.afterStop(f.radio, stop, 349) == StopAction::Wait
                  && target.afterStop(f.radio, stop, 350) == StopAction::Restore,
              "fresh PTT-off readback allows restoration after the minimum wait");
        f.radio.transmitModel().startTune();
        check(!f.radio.tuneStopConfirmed(stop), "new TUNE retires the previous stop receipt");
        f.radio.transmitModel().stopTune();
    }
    {
        Fixture f;
        const auto interlock = [&](const QString& state) {
            FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), {{QStringLiteral("state"), state}});
        };
        interlock(QStringLiteral("READY"));
        f.radio.transmitModel().startTune();
        const quint64 stop = f.radio.stopTuneForRestore();
        check(stop && !f.radio.tuneStopConfirmed(stop), "stale interlock READY cannot confirm stop");
        interlock(QStringLiteral("UNKEY_REQUESTED"));
        check(!f.radio.tuneStopConfirmed(stop), "unkey requested is not settled receive");
        interlock(QStringLiteral("NOT_READY"));
        check(f.radio.tuneStopConfirmed(stop), "NOT_READY is settled receive and confirms the sweep stop");
        interlock(QStringLiteral("READY"));
        check(f.radio.tuneStopConfirmed(stop), "settled interlock READY confirms stop");
    }
    {
        Fixture f;
        TxCoordinator::Completion pending;
        f.backend->tuneWriter = [&](bool on, const auto&, const auto& completion) {
            if (!on) {
                pending = completion;
            }
        };
        f.radio.transmitModel().startTune();
        const quint64 stop = f.radio.stopTuneForRestore();
        check(stop && !f.radio.tuneStopConfirmed(stop), "command-only backend still has a queued stop");
        emit f.radio.radioTransmitConfirmed(false);
        check(!f.radio.tuneStopConfirmed(stop), "idle while the stop is still queued is stale");
        pending = {};
        check(!f.radio.tuneStopConfirmed(stop), "dropping a queued stop cannot prove radio idle");
        f.radio.transmitModel().startTune();
        const quint64 nextStop = f.radio.stopTuneForRestore();
        pending.finish();
        check(nextStop && !f.radio.tuneStopConfirmed(nextStop),
              "queue completion without a radio report cannot authorize sweep restoration");
        emit f.radio.radioTransmitConfirmed(false);
        check(f.radio.tuneStopConfirmed(nextStop), "idle after the stop leaves the queue is fresh");
    }
}

void primaryRoutes()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    tx.setMox(true);
    const TxCoordinator::Operation first = f.radio.transmitOperation();
    check(first.permitsDispatch(std::numeric_limits<qint64>::max()) && first.permitsCleanup(),
          "MOX acquires a live engine operation without a new operator timeout");
    tx.setMox(false);
    check(!first.permitsDispatch(std::numeric_limits<qint64>::max()), "explicit MOX release fences queued key-on");
    tx.startTune();
    tx.stopTune();
    tx.startTwoToneTune();
    tx.stopTune();
    tx.atuStart();
    tx.atuBypass();
    f.radio.sendCwKey(true);
    f.radio.sendCwKey(false);
    f.radio.sendCwPtt(true);
    f.radio.sendCwPtt(false);
    check(f.commands == QStringList({"mox:on", "mox:off", "tune:on", "tune:off",
          "tune:on", "tune:off", "atu:on", "atu:off", "cw:on", "cw:off", "mox:on", "mox:off"}),
          "every primary intent dispatches once through its typed backend verb");
    check(tx.metaObject()->indexOfSignal("commandReady(QString)") == -1,
          "keying has no parallel raw model signal");
}

void refusedStartsAndUnconditionalStops()
{
    Fixture f;
    f.backend->caps.canTransmit = false;
    TransmitModel& tx = f.radio.transmitModel();
    tx.setMox(true);
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.startTune();
    tx.startTwoToneTune();
    tx.atuStart();
    f.radio.setTransmit(true);
    f.radio.sendCwKey(true);
    f.radio.sendCwPaddle(true, false);
    f.radio.sendCwPtt(true);
    f.radio.sendCwKeyEdge(true);
    f.radio.cwxModel().send("CQ");
    f.radio.cwxModel().sendChar("E");
    f.radio.cwxModel().sendMacro(1);
    check(f.commands.isEmpty(), "RX-only backend refuses every primary start including CW/CWX");
    check(!tx.isTransmitting() && !tx.isTuning(), "refusal cannot leave optimistic TX or TUNE latched");
    tx.setMox(false);
    tx.stopTune();
    tx.atuBypass();
    f.radio.sendCwKey(false);
    f.radio.sendCwPtt(false);
    f.radio.cwxModel().clearBuffer();
    check(f.commands == QStringList({"mox:off", "tune:off", "atu:off", "cw:off", "mox:off", "cwx:abort"}),
          "key-up, bypass and clear remain available after capability loss");
}

void localCompletionDoesNotAuthorizeHandoff()
{
    Fixture f;
    TxCoordinator& coordinator = TxOperationIntegrationTestAccess::coordinator(f.radio);
    const TxCoordinator::Actor competitor = coordinator.registerActor({true, 0});
    f.radio.setTransmit(true);
    const TxCoordinator::Operation first = f.radio.transmitOperation();
    f.radio.setTransmit(false);
    check(!first.permitsDispatch(std::numeric_limits<qint64>::max()),
          "production MOX release fences dispatch after local completion");
    check(coordinator.acquire(competitor, std::numeric_limits<qint64>::max()).refusal
              == TxCoordinator::Refusal::Busy,
          "production completion cannot lend the radio to an independent actor");
    f.radio.setTransmit(true);
    const TxCoordinator::Operation second = f.radio.transmitOperation();
    check(!first.sameOperation(second) && second.permitsDispatch(std::numeric_limits<qint64>::max()),
          "normal desktop reengagement remains available without a new duration cap");
    check(!coordinator.acknowledgeStopped(first), "old local completion cannot acknowledge reengaged desktop TX");
    f.radio.setTransmit(false);
    // Uncorrelated radio RX status must not be upgraded into qualified handoff.
    TransmitDelta idle;
    idle.mox = false;
    idle.tune = false;
    TxOperationIntegrationTestAccess::transmitDelta(f.radio, idle);
    emit f.backend->keyingStateConfirmed(false);
    check(coordinator.acquire(competitor, std::numeric_limits<qint64>::max()).refusal
              == TxCoordinator::Refusal::Busy,
          "uncorrelated RX state does not release an unconfirmed owner");
    TxOperationIntegrationTestAccess::teardownWithPendingReply(f.radio, [](quint32, const QString&) {});
    check(!coordinator.recovering() && !second.permitsCleanup(),
          "production backend teardown acknowledges the retained owner and retires its generation");
    const TxCoordinator::Admission afterTeardown = coordinator.acquire(competitor, std::numeric_limits<qint64>::max());
    check(afterTeardown.accepted(), "transport teardown clears the old ownership barrier");
    check(coordinator.finishLocalIntent(afterTeardown.operation)
              && coordinator.acknowledgeStopped(afterTeardown.operation),
          "test-only admission is retired without dispatching keying");
}

void cwTuneMutualExclusion()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();

    tx.startTune();
    check(f.commands == QStringList({"tune:on"}) && tx.isTuning(),
          "TUNE starts through the coordinator before the CW exclusion applies");
    f.commands.clear();
    f.radio.sendCwKey(true, QStringLiteral("test-straight-key"));
    f.radio.sendCwKeyEdge(true, QStringLiteral("test-iambic-key"));
    f.radio.cwxModel().send(QStringLiteral("CQ"));
    check(f.commands.isEmpty(),
          "active TUNE refuses straight-key, iambic and CWX key-down intent");
    f.radio.sendCwKey(false, QStringLiteral("test-straight-key"));
    f.radio.sendCwKeyEdge(false, QStringLiteral("test-iambic-key"));
    check(f.commands == QStringList({"cw:off", "cw:off"}) && tx.isTuning(),
          "CW key-up cleanup remains available without ending the TUNE operation");
    tx.stopTune();

    f.commands.clear();
    f.radio.sendCwKey(true, QStringLiteral("test-straight-key"));
    tx.startTune();
    check(f.commands == QStringList({"cw:on"}) && !tx.isTuning(),
          "an active CW key operation refuses TUNE before optimistic state or dispatch");
    f.radio.sendCwKey(false, QStringLiteral("test-straight-key"));
    tx.startTune();
    check(f.commands == QStringList({"cw:on", "cw:off", "tune:on"}) && tx.isTuning(),
          "TUNE is re-admitted after the CW key operation releases");
    tx.stopTune();

    f.commands.clear();
    f.radio.setCwPaddleHeld(true);
    tx.startTune();
    check(f.commands.isEmpty() && !tx.isTuning(),
          "a held paddle refuses TUNE during the keyer's inter-element gap");
    f.radio.setCwPaddleHeld(false);
    tx.startTune();
    check(f.commands == QStringList({"tune:on"}) && tx.isTuning(),
          "releasing the paddle re-admits TUNE");
    tx.stopTune();
}

void delayedReleaseAndReplacement()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    TransmitModel::PttRelease release;
    int cancellations = 0;
    const QMetaObject::Connection cancelled = QObject::connect(&tx, &TransmitModel::pttReleaseCancelled,
        &f.radio, [&] { ++cancellations; });
    tx.setPttOffHook([&](TransmitModel::PttRelease captured) { release = captured; });
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    check(release.current() && f.commands == QStringList({"mox:on"}), "normal release waits for its tail");
    const TransmitModel::PttRelease old = release;
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    const qsizetype before = f.commands.size();
    old.release();
    check(!old.current() && f.commands.size() == before && tx.isTransmitting(),
          "old RADE-style completion cannot unkey a re-engaged transmission");
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    release.release();
    check(!tx.isTransmitting() && f.commands.back() == "mox:off", "current normal tail releases once");

    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    const TxCoordinator::Operation operation = f.radio.transmitOperation();
    auto replacement = std::make_unique<RecordingBackend>(f.commands);
    f.radio.setBackendForTest(std::move(replacement), QStringLiteral("replacement"));
    f.commands.clear();
    release.release();
    check(!operation.permitsCleanup() && !release.current() && f.commands.isEmpty(),
          "backend replacement fences old operation and delayed release before reuse");
    check(cancellations > 0, "replacement notifies immediate audio/tail cancellation independently of state edges");
    tx.clearPttOffHook();
    QObject::disconnect(cancelled);
}

void flexEncoding()
{
    TxTestAuthority authority;
    QStringList commands;
    FlexBackend backend;
    backend.setCommandSinkForTest([&](const QString& command) { commands << command; });
    backend.setKeying(true, authority.operation);
    backend.setTune(true, 10, authority.operation);
    backend.setAtu(true, authority.operation);
    check(commands.isEmpty(), "primary Flex keying never falls back to an unfenced generic sink");
    std::vector<bool> keying;
    backend.setTxCommandSinkForTest([&](const QString& command, const TxCoordinator::Command& fence) {
        commands << command;
        keying.push_back(fence.keying);
        return true;
    });
    backend.setKeying(true, authority.operation);
    backend.setKeying(false, authority.operation);
    backend.setTune(true, 10, authority.operation);
    backend.setTune(false, 10, authority.operation);
    backend.setAtu(true, authority.operation);
    backend.setAtu(false, authority.operation);
    backend.abortCwText(authority.operation);
    check(commands == QStringList({"xmit 1", "xmit 0", "transmit tune 1", "transmit tune 0", "atu start", "atu bypass", "cwx clear"}),
          "Flex seam preserves exact FlexLib 4.2.18 keying command forms");
    check(keying == std::vector<bool>({true, false, true, false, true, false, false}),
          "Flex encoder distinguishes keying from cleanup without claiming authority");
}

void queuedPrimaryKeying()
{
    for (int testCase = 0; testCase != 12; ++testCase) {
        const int kind = testCase / 4; // MOX, TUNE, ATU
        const int scenario = testCase % 4;
        // The terminal connection is inert: no init, connect or socket bind.
        // Flex encodes the commands; the existing injected backend supplies
        // the model's admission prerequisites without synthetic firmware.
        QStringList wire;
        RadioConnection connection;
        FlexBackend encoder;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, wire);
        TxOperationIntegrationTestAccess::bindTxEncoder(f.radio, encoder);
        f.backend->keyingWriter = [&encoder](bool on, const auto& operation, const auto& completion) {
            encoder.setKeying(on, operation, completion);
        };
        f.backend->tuneWriter = [&encoder](bool on, const auto& operation, const auto& completion) {
            encoder.setTune(on, 10, operation, completion);
        };
        f.backend->atuWriter = [&encoder](bool on, const auto& operation, const auto& completion) {
            encoder.setAtu(on, operation, completion);
        };
        const auto setKeying = [&](bool on) {
            if (kind == 0) {
                f.radio.setTransmit(on);
            } else if (kind == 1) {
                if (on) {
                    f.radio.transmitModel().startTune();
                } else {
                    f.radio.transmitModel().stopTune();
                }
            } else if (on) {
                f.radio.transmitModel().atuStart();
            } else {
                f.radio.transmitModel().atuBypass();
            }
        };
        const QString on = kind == 0 ? "xmit 1" : kind == 1 ? "transmit tune 1" : "atu start";
        const QString off = kind == 0 ? "xmit 0" : kind == 1 ? "transmit tune 0" : "atu bypass";
        if (scenario == 3) {
            setKeying(false); // old idle cleanup must not unkey a new owner
        }
        setKeying(true);
        const TxCoordinator::Operation operation = f.radio.transmitOperation();
        if (scenario == 0 || scenario == 2) {
            setKeying(false);
        }
        if (scenario == 1) {
            f.radio.forceDisconnect();
        } else if (scenario == 2) {
            setKeying(true);
        }
        QEventLoop loop;
        QTimer::singleShot(0, &loop, &QEventLoop::quit);
        loop.exec();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        if (scenario == 0) {
            check(wire == QStringList({on, off}),
                  "short normal primary TX preserves both queued edges");
            check(!operation.permitsDispatch(std::numeric_limits<qint64>::max()),
                  "normal completion follows the terminal cleanup queue barrier");
        } else if (scenario == 1) {
            check(!wire.contains(on), "reset cancels queued primary TX before the terminal writer");
        } else if (scenario == 2) {
            check(wire == QStringList({on, off, on})
                      && f.radio.transmitOperation().permitsDispatch(std::numeric_limits<qint64>::max()),
                  "old cleanup completion cannot finish a reengaged local TX intent");
        } else {
            check(wire == QStringList({on}), "idle cleanup cannot unkey the newly acquired operation");
        }
    }
}

void flexMoxReleaseDuringAtuCycle()
{
    for (const bool scoped : {false, true}) {
        QStringList wire;
        RadioConnection connection;
        FlexBackend encoder;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, wire);
        TxOperationIntegrationTestAccess::bindTxEncoder(f.radio, encoder);
        f.backend->keyingWriter = [&encoder](bool on, const auto& operation, const auto& completion) {
            encoder.setKeying(on, operation, completion);
        };
        f.backend->atuWriter = [&encoder](bool on, const auto& operation, const auto& completion) {
            encoder.setAtu(on, operation, completion);
        };
        const auto flush = [] {
            QEventLoop loop;
            QTimer::singleShot(0, &loop, &QEventLoop::quit);
            loop.exec();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        };
        const auto atuPending = [&f] {
            return (TxOperationIntegrationTestAccess::activeTxActivities(f.radio)
                    & static_cast<unsigned>(TxCoordinator::Activity::Atu)) != 0;
        };
        const TxCoordinator::Producer producer = f.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        const auto setMox = [&](bool on) {
            if (scoped) {
                f.radio.setProducerTransmit(request, on);
            } else {
                f.radio.setTransmit(on);
            }
            flush();
        };
        if (scoped) {
            check(f.radio.requestProducerAtu(producer.request(), true), "a producer starts the Flex ATU cycle");
        } else {
            f.radio.transmitModel().atuStart();
        }
        flush();
        TransmitDelta running;
        running.atuStatusRaw = QStringLiteral("TUNE_IN_PROGRESS");
        TxOperationIntegrationTestAccess::transmitDelta(f.radio, running);
        setMox(true);
        check(wire == QStringList({"atu start", "xmit 1"}) && atuPending(),
              "Flex MOX keys while its ATU cycle is still running");
        setMox(false);
        check(wire == QStringList({"atu start", "xmit 1", "xmit 0"}),
              "Flex MOX off during an ATU cycle reaches the wire once");
        check(atuPending(), "Flex MOX off leaves the ATU cycle for the radio to finish");
        if (scoped) {
            f.radio.transmitModel().setTransmitting(true);
            check(!f.radio.producerRequestHasWork(request),
                  "a released MOX request does not claim the ATU cycle's carrier");
            f.radio.transmitModel().setTransmitting(false);
        }
        TransmitDelta finished;
        finished.atuStatusRaw = QStringLiteral("TUNE_SUCCESSFUL");
        TxOperationIntegrationTestAccess::transmitDelta(f.radio, finished);
        flush();
        check(!atuPending() && wire.size() == 3, "Flex ATU completion ends the cycle without another command");
    }
}

// The client-side voice keyer on air when the radio disconnects (#6292
// review). The keyer's own unkey runs from connectionStateChanged(false), after
// resetTxOperations() has unbound its request, so that unkey finds nothing to
// release. What stops the transmission is the reset itself:
// TxCoordinator::reset() stops the active operation, whoever keyed it, so the
// backend is told to unkey the keyer's playback exactly as it is told to unkey
// the operator's own MOX. On LAN that queued `xmit 0` is then cancelled by the
// same reset's fence before the terminal writer, for both sources alike, so the
// wire is compared with the operator's MOX rather than asserted absolute.
// Real Flex encoder and fence; the TCP sink is inert.
void voiceKeyerDisconnectStopsLikeMox()
{
    const auto spin = [] {
        QEventLoop loop;
        QTimer::singleShot(10, &loop, &QEventLoop::quit);
        loop.exec();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    };
    struct Result { QStringList wire; QStringList backend; bool keyed{false}; bool idle{false}; };
    const auto run = [&spin](bool keyer) {
        Result r;
        RadioConnection connection;
        FlexBackend encoder;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, r.wire);
        TxOperationIntegrationTestAccess::bindTxEncoder(f.radio, encoder);
        f.backend->keyingWriter = [&encoder](bool on, const auto& operation, const auto& completion) {
            encoder.setKeying(on, operation, completion);
        };
        // Audio over the seam (no DAX stream to wait for); playback waits for
        // the radio's PTT echo, as on a Flex.
        f.backend->caps.takesTxAudioOverSeam = true;
        f.backend->caps.hasRadioPttReadback = true;
        AudioEngine audio;
        VoiceKeyerController controller(f.radio, &audio, nullptr);
        if (keyer) {
            controller.bound()->playbackStart(1);
        } else {
            f.radio.setTransmit(true);
        }
        for (int i = 0; i < 300 && !r.wire.contains(QStringLiteral("xmit 1")); ++i) {
            spin();
        }
        TransmitDelta echo;
        echo.mox = true;
        TxOperationIntegrationTestAccess::transmitDelta(f.radio, echo);
        spin();
        r.keyed = r.wire.contains(QStringLiteral("xmit 1"))
                  && (!keyer || controller.bound()->status() == VoiceKeyer::Playback);
        f.backend->connected = false;
        f.radio.forceDisconnect();
        TxOperationIntegrationTestAccess::disconnect(f.radio);
        spin();
        r.backend = f.commands;
        r.idle = controller.bound()->status() == VoiceKeyer::Idle;
        return r;
    };

    QString error;
    const int frames = LocalVoiceKeyerStore::kSampleRate * 3;   // 3 s
    QByteArray pcm(frames * LocalVoiceKeyerStore::kChannels * int(sizeof(qint16)), '\0');
    auto* sample = reinterpret_cast<qint16*>(pcm.data());
    for (int i = 0; i < frames * LocalVoiceKeyerStore::kChannels; ++i) {
        sample[i] = qint16((i / 24) % 2 ? 4000 : -4000);
    }
    LocalVoiceKeyerStore store(VoiceKeyerSettings::recordingsDir());
    check(store.writeSlot(1, pcm, error), "voice keyer slot fixture written");
    VoiceKeyerSettings::setSource(VoiceKeyerSourceSetting::Local);

    const Result keyer = run(true);
    const Result mox = run(false);
    const auto unkeyedAfterKey = [](const QStringList& backend) {
        return backend.lastIndexOf(QStringLiteral("mox:off")) > backend.indexOf(QStringLiteral("mox:on"))
               && backend.indexOf(QStringLiteral("mox:on")) >= 0;
    };
    check(keyer.keyed && mox.keyed, "voice keyer playback and operator MOX both keyed the radio");
    check(unkeyedAfterKey(keyer.backend),
          "a disconnect mid-playback tells the backend to unkey the voice keyer's transmission");
    check(keyer.wire == mox.wire,
          "a disconnect mid-playback leaves the wire exactly as it leaves the operator's own MOX");
    check(keyer.idle, "the voice keyer is idle after the disconnect");
    if (keyer.wire != mox.wire || !unkeyedAfterKey(keyer.backend)) {
        std::printf("  keyer wire=[%s] backend=[%s]\n  mox   wire=[%s] backend=[%s]\n",
                    qPrintable(keyer.wire.join(",")), qPrintable(keyer.backend.join(",")),
                    qPrintable(mox.wire.join(",")), qPrintable(mox.backend.join(",")));
    }
}

void teardownAdmission()
{
    for (bool initiallyActive : {false, true}) {
        Fixture f;
        TransmitModel& tx = f.radio.transmitModel();
        if (initiallyActive) {
            tx.setMox(true);
        }
        bool replied = false;
        TxCoordinator::Operation callbackOperation;
        TxOperationIntegrationTestAccess::teardownWithPendingReply(f.radio,
            [&](int code, const QString&) {
                replied = code != 0;
                f.commands.clear();
                tx.setMox(true);
                tx.startTune();
                tx.atuStart();
                f.radio.sendCwKey(true);
                f.radio.sendCwPtt(true);
                f.radio.cwxModel().send("CQ");
                callbackOperation = f.radio.transmitOperation();
                check(f.commands.isEmpty(),
                      "backend teardown reply cannot re-admit any primary key-on intent");
            });
        check(replied, "teardown still answers the pending command with failure");
        check(!callbackOperation.permitsDispatch(std::numeric_limits<qint64>::max()),
              "teardown cannot leave a live operation after its backend dies");
    }
}

void pendingCallbackDisconnectExpiry()
{
    RadioModel radio;
    RadioConnection* const connection = TxOperationIntegrationTestAccess::connection(radio);
    check(connection != nullptr, "default Flex backend exposes its production response connection");
    if (!connection) {
        return;
    }

    const auto deliverResponse = [&](quint32 sequence, int code, const QString& body) {
        const bool invoked = QMetaObject::invokeMethod(
            connection, "commandResponse", Qt::BlockingQueuedConnection,
            Q_ARG(quint32, sequence), Q_ARG(int, code), Q_ARG(QString, body));
        QCoreApplication::sendPostedEvents(&FlexCommandTestAccess::session(radio), QEvent::MetaCall);
        return invoked;
    };

    int expired = 0;
    int staleCompletions = 0;
    TxOperationIntegrationTestAccess::insertPendingReply(radio, 1234,
        [&](int code, const QString&) {
            if (code != 0) {
                ++expired;
            } else {
                ++staleCompletions;
            }
        });
    TxOperationIntegrationTestAccess::disconnect(radio);
    check(expired == 1 && TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 0,
          "disconnect expires every pending callback before reconnect");

    const bool staleResponseDelivered = deliverResponse(
        1234, 0, QStringLiteral("late reply"));
    check(staleResponseDelivered && expired == 1 && staleCompletions == 0,
          "a late same-sequence response cannot complete a disconnected session callback");

    TxOperationIntegrationTestAccess::disconnect(radio);
    check(expired == 1,
          "a repeated disconnect cannot expire the same callback twice");

    int responseCompletions = 0;
    TxOperationIntegrationTestAccess::insertPendingReply(radio, 1235,
        [&](int, const QString&) {
            ++responseCompletions;
            TxOperationIntegrationTestAccess::disconnect(radio);
        });
    const bool responseDelivered = deliverResponse(
        1235, 0, QStringLiteral("response triggers disconnect"));
    check(responseDelivered && responseCompletions == 1
              && TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 0,
          "response callback can disconnect without re-expiring itself");

    TxOperationIntegrationTestAccess::beginMultiFlexProbe(radio);
    const quint32 probeSequence = TxOperationIntegrationTestAccess::firstPendingReplySequence(radio);
    check(probeSequence != 0, "MultiFlex probe registers its first subscription callback");
    if (probeSequence != 0) {
        TxOperationIntegrationTestAccess::disconnect(radio);
        check(TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 0,
              "an expired MultiFlex subscription cannot enqueue its chained callback");
    }

    radio.setMultiFlexEnabled(true);
    TxOperationIntegrationTestAccess::beginMultiFlexProbe(radio);
    const quint32 radioSubscriptionSequence =
        TxOperationIntegrationTestAccess::firstPendingReplySequence(radio);
    check(radioSubscriptionSequence != 0,
          "MultiFlex probe registers its radio subscription before the client subscription");
    if (radioSubscriptionSequence != 0) {
        const bool radioSubscriptionDelivered = deliverResponse(
            radioSubscriptionSequence, 0, QStringLiteral("radio subscription accepted"));
        const quint32 clientSubscriptionSequence =
            TxOperationIntegrationTestAccess::firstPendingReplySequence(radio);
        check(radioSubscriptionDelivered && clientSubscriptionSequence != 0,
              "accepted radio subscription advances to the client subscription callback");
        if (clientSubscriptionSequence != 0) {
            TxOperationIntegrationTestAccess::disconnect(radio);
            check(TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 0
                      && !TxOperationIntegrationTestAccess::hasMultiFlexContinuation(radio),
                  "an expired client subscription drops the dead session's MultiFlex continuation");
        }
    }

    bool clientDisconnectContinuationRan = false;
    TxOperationIntegrationTestAccess::disconnectClientsThen(
        radio, {0x10, 0x11}, [&] { clientDisconnectContinuationRan = true; });
    check(TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 1,
          "client-disconnect sequence has one outstanding callback at a time");
    TxOperationIntegrationTestAccess::disconnect(radio);
    check(TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 0
              && !clientDisconnectContinuationRan,
          "disconnect expiration cannot advance the client-disconnect callback chain");
}


// A mid-handshake TCP drop is a network blip, not a radio rejection. Before
// #5653's review the disconnect-edge expiry answered the in-flight `client gui`
// callback with the terminal code, which that callback read as a refusal:
// m_intentionalDisconnect latched, the reconnect timer stopped, and the operator
// was told a GUI-client slot was taken. Auto-reconnect never fired again.
void guiRegistrationDropIsNotARejection()
{
    // Declared BEFORE `radio`: the command sink appends to it on the
    // RadioConnection thread, and only ~RadioModel's join of that thread
    // orders those writes before the list's destruction (TSan, #6156).
    QStringList commands;
    RadioModel radio;
    PanadapterStream stream;
    int registrationFailed = 0;
    int connectionErrors = 0;
    QObject::connect(&radio, &RadioModel::guiClientRegistrationFailed,
                     [&](const QString&) { ++registrationFailed; });
    QObject::connect(&radio, &RadioModel::connectionError,
                     [&](const QString&) { ++connectionErrors; });

    TxOperationIntegrationTestAccess::primeGuiRegistration(radio, stream, commands);
    check(TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 1,
          "client gui is in flight before the drop");

    TxOperationIntegrationTestAccess::disconnect(radio);

    check(registrationFailed == 0,
          "a transport drop is not reported as a GUI-client registration failure");
    check(connectionErrors == 0,
          "a transport drop raises no registration connectionError");
    check(!TxOperationIntegrationTestAccess::intentionalDisconnect(radio),
          "a transport drop is not latched as an intentional disconnect");
    check(TxOperationIntegrationTestAccess::reconnectArmed(radio),
          "auto-reconnect stays armed after a drop during GUI registration");
    check(TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 0,
          "the expired client gui callback is not left in the map");
}

// expirePendingCallbacks() drains the map, but hasCommandPlane() is only a
// pointer check -- so a drained callback that chains another sendCmd() used to
// land a fresh entry in the map just cleared, re-creating the leak being closed.
void expiringCallbackCannotRepopulateTheMap()
{
    QStringList commands;   // before `radio`, for the same reason as above
    RadioModel radio;
    TxOperationIntegrationTestAccess::primeChainedStreamCommand(radio, commands);
    check(TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 1,
          "the chaining stream command is in flight before the drop");

    TxOperationIntegrationTestAccess::disconnect(radio);

    check(TxOperationIntegrationTestAccess::pendingReplyCount(radio) == 0,
          "a callback chained from an expiring callback cannot repopulate the map");
}

void disconnectAdmission()
{
    for (bool force : {false, true}) {
        Fixture f;
        TransmitModel& tx = f.radio.transmitModel();
        tx.setPttOffHook([](TransmitModel::PttRelease) {});
        tx.requestPttOn(TransmitModel::PttSource::Mox);
        tx.requestPttOff(TransmitModel::PttSource::Mox);
        bool cancelled = false;
        const QMetaObject::Connection cancellation = QObject::connect(
            &tx, &TransmitModel::pttReleaseCancelled, &f.radio, [&] {
                cancelled = true;
                tx.atuStart();
            });
        f.commands.clear();
        if (force) {
            f.radio.forceDisconnect();
        } else {
            f.radio.disconnectFromRadio();
        }
        check(cancelled && !f.commands.contains("atu:on"),
              "disconnect closes admission before deferred-release cancellation observers run");
        QObject::disconnect(cancellation);
        tx.clearPttOffHook();
        f.commands.clear();
        // The recorder deliberately still reports connected: real transports
        // can take an event-loop turn or more to deliver their disconnect edge.
        tx.atuStart();
        f.radio.sendCwPtt(true);
        check(f.commands.isEmpty(), "no new TX intent is admitted during the disconnect gap");

        auto replacement = std::make_unique<RecordingBackend>(f.commands);
        replacement->connected = true;
        f.radio.setBackendForTest(std::move(replacement), QStringLiteral("replacement"));
        f.commands.clear();
        tx.atuStart();
        check(f.commands == QStringList({"atu:on"}),
              "a fully installed replacement can admit a fresh operation");
        tx.atuBypass();
    }
}

void reentrantIntents()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    int engaged = 0;
    QObject::connect(&f.radio, &RadioModel::localTransmitEngaged, &f.radio, [&] { ++engaged; });
    tx.setMox(true);
    bool restart = true;
    const QMetaObject::Connection connection = QObject::connect(&tx, &TransmitModel::transmittingChanged,
        &f.radio, [&](bool on) {
            if (!on && restart) {
                restart = false;
                tx.setMox(true);
            }
        });
    f.commands.clear();
    tx.setMox(false);
    check(f.commands == QStringList({"mox:on"}) && tx.isTransmitting() && engaged == 2,
          "reentrant key-on supersedes the old key-up without a stale off command");
    QObject::disconnect(connection);
    tx.setMox(false);

    tx.startTune();
    const QMetaObject::Connection tune = QObject::connect(&tx, &TransmitModel::tuneChanged,
        &f.radio, [&](bool on) { if (!on) { tx.startTune(); } });
    f.commands.clear();
    tx.stopTune();
    check(f.commands == QStringList({"tune:on"}) && tx.isTuning(),
          "a stale TUNE-off cannot stop a reentrant new TUNE intent");
    QObject::disconnect(tune);
    tx.stopTune();

    tx.setMox(true);
    const QMetaObject::Connection observedMox = QObject::connect(&f.radio, &RadioModel::radioTransmittingChanged,
        &f.radio, [&](bool on) { if (!on) { tx.setMox(true); } });
    tx.setMox(false);
    check(tx.isTransmitting() && f.radio.transmitOperation().permitsDispatch(std::numeric_limits<qint64>::max()),
          "command-edge observer re-engage retains the new MOX operation after old cleanup returns");
    QObject::disconnect(observedMox);
    tx.setMox(false);

    tx.startTune();
    const QMetaObject::Connection observedTune = QObject::connect(&f.radio, &RadioModel::radioTransmittingChanged,
        &f.radio, [&](bool on) { if (!on) { tx.startTune(); } });
    tx.stopTune();
    check(tx.isTuning() && f.radio.transmitOperation().permitsDispatch(std::numeric_limits<qint64>::max()),
          "command-edge observer re-engage retains the new TUNE operation after old cleanup returns");
    QObject::disconnect(observedTune);
    tx.stopTune();
}

void quindarNormalRelease()
{
    ClientQuindarTone tone;
    tone.prepare(24000.0);
    tone.setEnabled(true);
    tone.setDurationMs(100);
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    bool running = false;
    tx.setQuindarTone(&tone, [&] { return running; });
    for (auto source : {TransmitModel::PttSource::Mox, TransmitModel::PttSource::Cat,
                        TransmitModel::PttSource::Dax}) {
        running = source == TransmitModel::PttSource::Dax;
        tx.requestPttOn(source);
        check(!tx.isQuindarActive() && tone.phase() == ClientQuindarTone::Phase::Idle,
              "voice bypass skips intro");
        tx.requestPttOff(source);
        check(f.commands == QStringList({"mox:on", "mox:off"}), "bypass releases immediately");
        f.commands.clear();
    }
    running = true;
    tone.startOutro();
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    check(tx.isQuindarActive() && tone.phase() == ClientQuindarTone::Phase::Engaging,
          "stale outro cannot absorb a new key");
    QEventLoop shortOver;
    QTimer::singleShot(60, &shortOver, &QEventLoop::quit);
    shortOver.exec();
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    check(f.commands == QStringList({"mox:on"}), "duplicate PTT-off does not truncate Quindar outro");
    QEventLoop loop;
    QTimer::singleShot(65, &loop, &QEventLoop::quit);
    loop.exec();
    check(tx.isQuindarActive(), "intro timeout cannot extinguish an active outro");
    tx.setPttPreflight([](auto) { return QStringLiteral("blocked"); });
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.setPttPreflight({});
    QTimer::singleShot(115, &loop, &QEventLoop::quit);
    loop.exec();
    check(f.commands == QStringList({"mox:on", "mox:off"}) && !tx.isQuindarActive(),
          "Quindar normal tail releases exactly once");

    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    const qsizetype before = f.commands.size();
    QTimer::singleShot(180, &loop, &QEventLoop::quit);
    loop.exec();
    check(f.commands.size() == before && tx.isTransmitting(), "Quindar re-engage cancels old deferred unkey");
    tx.setMox(false);
}

void cwxCancellationFence()
{
    CwxModel cwx;
    int sends = 0;
    bool cleared = false;
    QObject::connect(&cwx, &CwxModel::controlRequested, &cwx, [&](const CwTextRequest& request) {
        if (!cleared && request.field == CwTextRequest::Field::Send) {
            cleared = true;
            cwx.clearBuffer();
        }
    });
    QObject::connect(&cwx, &CwxModel::transmissionRequested, &cwx,
                     [&](const QString&, int) { ++sends; });
    cwx.send("CQ +TEST DE CALL");
    check(cleared && sends == 0, "CWX cancellation fences remaining segments and local keyer delivery");
    const auto oldBatch = cwx.queuedTransmissionPermit();
    cwx.resetDrainWatch();
    check(!oldBatch() && cwx.queuedTransmissionPermit()(),
          "CWX reset invalidates worker-safe old batch permits only");
    CwxModel::TransmissionPermit destroyed;
    {
        CwxModel temporary;
        destroyed = temporary.queuedTransmissionPermit();
    }
    check(!destroyed(), "a queued CWX permit cannot outlive its producer");
}

void queuedCwxCancellation()
{
    {
        Fixture f;
        TxCoordinator::Operation queued;
        TxCoordinator::Completion completion;
        f.backend->cwTextQueueWriter = [&](bool, const TxCoordinator::Operation& operation,
                                           const TxCoordinator::Completion& delivered) {
            queued = operation;
            completion = delivered;
        };
        f.radio.setTransmit(true);
        const TxCoordinator::Operation mox = f.radio.transmitOperation();
        f.radio.cwxModel().send("OLD");
        check(queued.permitsDispatch(TxCoordinator::monotonicMs()),
              "typed CW sender retains the original batch during queue handoff");
        f.radio.cwxModel().clearBuffer();
        check(!queued.permitsDispatch(TxCoordinator::monotonicMs())
                  && mox.permitsDispatch(TxCoordinator::monotonicMs()),
              "typed backend CW cancellation is independent of a held MOX operation");
        completion.finish();
    }
    for (int scenario = 0; scenario != 3; ++scenario) {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
        f.radio.setTransmit(true);
        const TxCoordinator::Operation heldMox = f.radio.transmitOperation();
        f.radio.cwxModel().send("OLD +BATCH");
        if (scenario == 0) {
            f.radio.cwxModel().clearBuffer();
        } else if (scenario == 1) {
            f.radio.cwxModel().clearBuffer();
            f.radio.cwxModel().send("NEW");
        } else {
            f.radio.forceDisconnect();
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(tcp.filter("cwx send").size() == (scenario == 1 ? 1 : 0)
                  && (scenario != 1 || tcp.filter("cwx send").first().contains("NEW")),
              "clear/reset cancels queued CWX segments without borrowing a held MOX permit");
        check(TxOperationIntegrationTestAccess::pendingReplies(f.radio) == (scenario == 1 ? 1 : 0),
              "cancelled queued CWX retires its reply callback, leaving only replacement work");
        if (scenario != 2) {
            check(heldMox.sameOperation(f.radio.transmitOperation())
                      && heldMox.permitsDispatch(std::numeric_limits<qint64>::max()),
                  "CWX cancellation does not release the separately held MOX intent");
        }
    }
}

void cwxCompletionAndRefusal()
{
    {
        CwxModel cwx;
        int operationAdmissions = 0;
        cwx.setSendAvailability([] { return false; });
        cwx.setTransmissionAdmission([&] {
            ++operationAdmissions;
            return CwxModel::TransmissionPermit{[] { return true; }};
        });
        cwx.send(QStringLiteral("CQ"));
        cwx.sendChar(QStringLiteral("E"));
        cwx.sendMacro(1);
        check(operationAdmissions == 0,
              "CWX TUNE refusal happens before acquiring a coordinator operation");
    }
    {
        Fixture f;
        f.backend->caps.hasRadioSideCwKeyer = false;
        f.radio.cwxModel().send("CQ");
        check(f.commands.isEmpty() && !f.radio.transmitOperation().permitsCleanup(),
              "unsupported CWX refuses before acquiring an operation");
    }
    for (const bool reject : {false, true}) {
        Fixture f;
        if (reject) {
            f.backend->cwRejection = QStringLiteral("test rejection");
        }
        int notifications = 0;
        QObject::connect(&f.radio.cwxModel(), &CwxModel::transmissionRequested, &f.radio,
                         [&](const QString&, int) { ++notifications; });
        f.radio.cwxModel().send("CQ +TEST DE CALL");
        check(!f.radio.transmitOperation().permitsDispatch(std::numeric_limits<qint64>::max()),
              "radio-side CWX closes local dispatch after acceptance or rejection");
        check(reject ? notifications == 0 : notifications > 1,
              "rejected CWX neither announces sidetone nor sends later segments");
        if (!reject) {
            check(f.commands.filter("cwx:").size() == notifications,
                  "accepted CWX retains admission through every segment");
        }
    }
    {
        Fixture f;
        f.backend->caps.hasTuner = false;
        f.radio.transmitModel().atuStart();
        check(!f.commands.contains("atu:on")
                  && !f.radio.transmitOperation().permitsDispatch(std::numeric_limits<qint64>::max()),
              "tunerless ATU refuses before acquiring an operation");
    }
    for (const bool observedProgress : {false, true}) {
        Fixture f;
        f.radio.transmitModel().atuStart();
        const TxCoordinator::Operation operation = f.radio.transmitOperation();
        TransmitDelta delta;
        if (observedProgress) {
            delta.atuStatusRaw = QStringLiteral("TUNE_IN_PROGRESS");
            TxOperationIntegrationTestAccess::transmitDelta(f.radio, delta);
        }
        delta.atuStatusRaw = QStringLiteral("TUNE_SUCCESSFUL");
        TxOperationIntegrationTestAccess::transmitDelta(f.radio, delta);
        check(!operation.permitsDispatch(std::numeric_limits<qint64>::max()),
              "terminal ATU status completes local intent even if in-progress was missed");
    }
}

void cwxFailureAndSpeedRestore()
{
    for (const int failure : {0, 1, 2, 3}) {
        CwxModel cwx;
        int cancelled = 0;
        QObject::connect(&cwx, &CwxModel::transmissionCancelled, &cwx, [&] { ++cancelled; });
        const int epoch = cwx.drainEpoch();
        cwx.handleSendReply(FlexCwxControls::decodeReply(0, "10,1", 1), epoch, 3);
        cwx.handleSendReply(FlexCwxControls::decodeReply(failure == 0 ? 1 : 0,
                           failure == 1 ? "bad" : failure == 3 ? "2147483647,1" : "10,1", 1),
                           epoch, failure == 2 ? 0 : 3);
        check(cancelled == 1 && cwx.cwxEndIndex() == -1 && cwx.drainEpoch() != epoch,
              "rejected, malformed, empty or overflowing reply cancels the current CWX batch");
        cwx.handleSendReply({CwTextReply::Kind::Failed, -1, 0, 1}, epoch, 1);
        check(cancelled == 1, "stale rejected reply cannot cancel a replacement CWX batch");
    }
    CwxModel cwx;
    bool allowed = true;
    QStringList commands;
    cwx.setTransmissionAdmission([&] { return [&] { return allowed; }; });
    QObject::connect(&cwx, &CwxModel::controlRequested, &cwx, [&](const CwTextRequest& request) {
        commands << FlexCwxControls::encode(request);
        if (request.field == CwTextRequest::Field::Speed && request.value == 23) {
            allowed = false;
        }
    });
    cwx.send("+CQ");
    check(commands == QStringList({"cwx wpm 23", "cwx wpm 20"}),
          "cancelled expansion restores base WPM without sending more text");
}

void flexCwxLifecycle()
{
    QStringList tcp;
    RadioConnection connection;
    Fixture f;
    TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
    f.radio.cwxModel().sendMacro(1);
    check(f.radio.transmitOperation().permitsDispatch(std::numeric_limits<qint64>::max()),
          "unsynced Flex macro retains authority until terminal dispatch");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(!f.radio.transmitOperation().permitsDispatch(std::numeric_limits<qint64>::max()),
          "unsynced Flex macro closes local handoff without claiming a drain observation");
    check(tcp.contains("cwx macro send 1"), "unsynced macro preserves radio-side expansion");

    f.radio.cwxModel().send("CQ");
    const TxCoordinator::Operation operation = f.radio.transmitOperation();
    const int epoch = f.radio.cwxModel().drainEpoch();
    const auto queuedBatch = f.radio.cwxModel().queuedTransmissionPermit();
    check(TxOperationIntegrationTestAccess::cwxDrainArmed(f.radio)
              && operation.permitsDispatch(std::numeric_limits<qint64>::max()),
          "known Flex text keeps its operation until drain or failure");
    f.commands.clear();
    f.radio.transmitModel().startTune();
    check(f.commands.isEmpty() && !f.radio.transmitModel().isTuning(),
          "an in-flight Flex CWX batch refuses TUNE before coordinator re-entry");
    f.radio.cwxModel().handleSendReply({CwTextReply::Kind::Failed, -1, 0, 1}, epoch, 2);
    check(!TxOperationIntegrationTestAccess::cwxDrainArmed(f.radio)
              && !queuedBatch(),
          "Flex reply failure immediately disarms drain and fences the exact queued batch");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(!operation.permitsDispatch(std::numeric_limits<qint64>::max())
              && tcp.contains("cwx clear") && tcp.filter("cwx send").isEmpty(),
          "failed Flex batch completes after queued cleanup without writing cancelled text");
    f.radio.cwxModel().send("NEW");
    const TxCoordinator::Operation replacement = f.radio.transmitOperation();
    f.radio.cwxModel().handleSendReply({CwTextReply::Kind::Failed, -1, 0, 1}, epoch, 2);
    check(replacement.permitsDispatch(std::numeric_limits<qint64>::max())
              && TxOperationIntegrationTestAccess::cwxDrainArmed(f.radio),
          "old failed reply cannot release a replacement Flex CWX operation");
    f.radio.cwxModel().handleSendReply(FlexCwxControls::decodeReply(0, "10,1", 1), f.radio.cwxModel().drainEpoch(), 3);
    f.radio.cwxModel().sendMacro(2);
    check(!TxOperationIntegrationTestAccess::cwxDrainArmed(f.radio)
              && f.radio.cwxModel().cwxEndIndex() == -1,
          "unknown-length macro tail cannot be truncated by an earlier batch's drain index");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(tcp.filter("cwx send").size() == 1
              && tcp.filter("cwx send").first().contains("NEW")
              && tcp.contains("cwx macro send 2"),
          "abandoning an unknown-length drain watch preserves queued text and macro tail");
}

void queuedCwxConfiguration()
{
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
        f.radio.cwxModel().setSpeed(31);
        f.radio.cwxModel().setDelay(250);
        f.radio.cwxModel().setQsk(true);
        f.radio.cwxModel().saveMacro(0, "CQ%1");
        check(!TxOperationIntegrationTestAccess::coordinator(f.radio).hasOwnership(),
              "queued CWX configuration never acquires transmit ownership");
        f.radio.cwxModel().send("CQ%1");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(tcp == QStringList({"cwx wpm 31", "cwx delay 250", "cwx qsk_enabled 1",
                                  "cwx macro save 1 \"CQ%1\"", "cwx send \"CQ%1\" 1"}),
              "staged CWX configuration precedes text after same-turn TX admission");
    }
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
        f.radio.cwxModel().setSpeed(31);
        f.radio.cwxModel().setSpeed(35);
        f.radio.cwxModel().send("NEW");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(tcp == QStringList({"cwx wpm 35", "cwx send \"NEW\" 1"}),
              "a newer operator edit retires old speed without losing its staged replacement");
    }
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
        f.radio.cwxModel().setSpeed(31);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(tcp == QStringList({"cwx wpm 31"}),
              "first operator speed reaches the terminal before the replacement edit");
        f.radio.cwxModel().setSpeed(35);
        f.radio.cwxModel().applyStatusDelta(flexCwxStatus({{"wpm", "31"}}));
        check(f.radio.cwxModel().speed() == 35,
              "older operator WPM echo cannot overwrite the newer pending selection");
        f.radio.cwxModel().send("NEW");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(tcp == QStringList({"cwx wpm 31", "cwx wpm 35", "cwx send \"NEW\" 1"}),
              "delayed first-speed status cannot drop the replacement WPM before text");
        f.radio.cwxModel().applyStatusDelta(flexCwxStatus({{"wpm", "35"}}));
        f.radio.cwxModel().applyStatusDelta(flexCwxStatus({{"wpm", "33"}}));
        check(f.radio.cwxModel().speed() == 33,
              "uncorrelated radio WPM remains authoritative after operator echoes settle");
    }
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
        f.radio.cwxModel().setSpeed(31);
        f.radio.cwxModel().setDelay(250);
        f.radio.cwxModel().setQsk(true);
        f.radio.cwxModel().saveMacro(0, "OLD");
        f.radio.forceDisconnect();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(tcp.filter("cwx ").isEmpty(),
              "disconnect retires queued CWX configuration at the original terminal writer");
    }
    {
        Fixture f;
        f.backend->connected = false;
        f.radio.cwxModel().setSpeed(31);
        f.radio.cwxModel().setDelay(250);
        f.radio.cwxModel().setQsk(true);
        f.radio.cwxModel().saveMacro(0, "DRAFT");
        check(f.radio.cwxModel().speed() == 31 && f.radio.cwxModel().delay() == 250
                  && f.radio.cwxModel().qskOn() && f.radio.cwxModel().macro(0) == "DRAFT"
                  && f.commands.isEmpty()
                  && !TxOperationIntegrationTestAccess::coordinator(f.radio).hasOwnership(),
              "offline CWX settings remain local drafts without keying or claiming radio readback");
    }
}

void queuedCwxErase()
{
    for (const bool holdMox : {false, true}) {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
        if (holdMox) { f.radio.setTransmit(true); }
        const TxCoordinator::Operation mox = f.radio.transmitOperation();
        f.radio.cwxModel().sendChar("A");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        tcp.clear();
        f.radio.cwxModel().erase(1);
        f.radio.cwxModel().sendChar("B");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(tcp == QStringList({"cwx erase 1", "cwx send \"B\" 2"}),
              "live erase reaches the writer before replacement text with or without held MOX");
        if (holdMox) {
            check(mox.sameOperation(f.radio.transmitOperation())
                      && mox.permitsDispatch(std::numeric_limits<qint64>::max()),
                  "live erase does not release separately held MOX authority");
        }
    }
}

void overlappingCwContributions()
{
    for (const bool withUdp : {false, true}) {
        for (int route = 0; route != 3; ++route) {
            QStringList tcp;
            QList<QByteArray> udp;
            RadioConnection connection;
            PanadapterStream stream;
            Fixture f;
            TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
            if (withUdp) {
                TxOperationIntegrationTestAccess::injectNetCwTransport(f.radio, stream,
                    [&](const QByteArray& packet) { udp << packet; });
            }
            const auto send = [&](bool down) {
                if (route == 0) {
                    f.radio.sendCwKey(down);
                } else if (route == 1) {
                    f.radio.sendCwKeyEdge(down);
                } else {
                    f.radio.sendCwPtt(down);
                }
            };
            send(true);
            const auto operation = f.radio.transmitOperation();
            const auto first = TxOperationIntegrationTestAccess::cwIntent(f.radio, route == 2);
            send(false);
            send(true);
            const auto replacement = TxOperationIntegrationTestAccess::cwIntent(f.radio, route == 2);
            check(first.pending() && replacement.pending() && !first.sameIntent(replacement),
                  "queued CW reengagement retains distinct old and current contributions");
            QEventLoop loop;
            QTimer::singleShot(60, &loop, &QEventLoop::quit);
            loop.exec();
            check(!first.pending() && replacement.pending()
                      && operation.permitsDispatch(std::numeric_limits<qint64>::max()),
                  "old CW queue completion retires only its captured contribution");
            check(tcp.size() == 3 && (!withUdp || udp.size() == 12),
                  "reengagement preserves normal queued down/up/down transport delivery");
            send(false);
            QTimer::singleShot(60, &loop, &QEventLoop::quit);
            loop.exec();
            check(!replacement.pending() && !operation.permitsDispatch(std::numeric_limits<qint64>::max())
                      && tcp.size() == 4 && (!withUdp || udp.size() == 16),
                  "final CW release drains all contributions without an orphaned hold");
        }
    }
}

void disconnectDuringEnteredWrite()
{
    Fixture f;
    f.radio.setTransmit(true);
    const auto operation = f.radio.transmitOperation();
    auto dispatch = operation.beginDispatch(0, false);
    check(bool(dispatch), "disconnect fixture holds an entered terminal write");
    TxOperationIntegrationTestAccess::teardownWithPendingReply(f.radio, {});
    auto& coordinator = TxOperationIntegrationTestAccess::coordinator(f.radio);
    check(coordinator.recovering() && coordinator.hasInFlightDispatches(),
          "transport teardown retains recovery while an entered writer returns");
    dispatch = {};
    QEventLoop loop;
    QTimer::singleShot(30, &loop, &QEventLoop::quit);
    loop.exec();
    check(!coordinator.recovering() && !coordinator.hasInFlightDispatches(),
          "teardown acknowledgment completes after dispatch return without a permanent latch");
}

void localPttAuthoritativeOwnership()
{
    QStringList tcp;
    RadioConnection connection;
    Fixture f;
    TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
    TxOperationIntegrationTestAccess::setClientIdentity(connection, 0xAu);
    TxOperationIntegrationTestAccess::clientStatus(f.radio, 0xAu, false, true);
    f.radio.requestLocalPtt();
    check(f.backend->localPttReplies.size() == 1, "local PTT uses the typed request");
    f.backend->localPttReplies.last()({RadioControlReply::Kind::Accepted, 0, {}});
    check(!f.radio.clientInfoMap().value(0xAu).localPtt, "accepted reply does not invent ownership");
    TxOperationIntegrationTestAccess::clientStatus(f.radio, 0xAu, true, false);
    check(f.radio.clientInfoMap().value(0xAu).localPtt, "partial status confirms local PTT");
    f.radio.requestLocalPtt();
    TxOperationIntegrationTestAccess::clientStatus(f.radio, 0xAu, false, true);
    f.backend->localPttReplies.last()({RadioControlReply::Kind::Accepted, 0, {}});
    check(!f.radio.clientInfoMap().value(0xAu).localPtt, "newer full status wins over reply");
    f.radio.requestLocalPtt();
    TxOperationIntegrationTestAccess::setClientIdentity(connection, 0xBu);
    TxOperationIntegrationTestAccess::clientStatus(f.radio, 0xBu, false, true);
    f.backend->localPttReplies.last()({RadioControlReply::Kind::Accepted, 0, {}});
    check(!f.radio.clientInfoMap().value(0xBu).localPtt, "old handle reply cannot claim a new client");
    check(tcp.isEmpty() && !f.radio.transmitOperation().permitsDispatch(TxCoordinator::monotonicMs()),
          "PTT ownership never grants TX or writes keying");
}

void closingCwAdmissionRetainsCleanup()
{
    QList<QByteArray> packets;
    QStringList wire;
    PanadapterStream stream;
    Fixture f;
    TxOperationIntegrationTestAccess::injectNetCwTransport(f.radio, stream,
        [&](const QByteArray& packet) { packets << packet; });
    TxOperationIntegrationTestAccess::captureCwLifecycle(f.radio, wire);
    f.radio.sendCwKeyEdge(true);
    f.radio.sendCwPtt(true);
    TxOperationIntegrationTestAccess::closeTxAdmission(f.radio);
    check(wire.filter("cw key 0 ").size() == 1 && wire.filter("cw ptt 0 ").size() == 1,
          "session admission closes before original carrier and PTT cleanup reach synchronous writer");
    const qsizetype before = wire.size();
    f.radio.sendCwKeyEdge(true);
    f.radio.sendCwPtt(true);
    check(wire.size() == before, "closed admission refuses new carrier and PTT starts");
}

void queuedNetCwEdges()
{
    QList<QByteArray> packets;
    PanadapterStream stream;
    Fixture f;
    TxOperationIntegrationTestAccess::injectNetCwTransport(f.radio, stream,
        [&](const QByteArray& packet) { packets << packet; });
    f.radio.sendCwKeyEdge(true);
    const TxCoordinator::Operation operation = f.radio.transmitOperation();
    f.radio.sendCwKeyEdge(false);
    check(packets.isEmpty() && operation.permitsDispatch(std::numeric_limits<qint64>::max()),
          "normal CW key-up retains authority until already-queued edges have drained");
    QEventLoop loop;
    QTimer::singleShot(60, &loop, &QEventLoop::quit);
    loop.exec();
    int downs = 0;
    int ups = 0;
    for (const QByteArray& packet : packets) {
        downs += packet.mid(28).startsWith("cw key 1 ");
        ups += packet.mid(28).startsWith("cw key 0 ");
    }
    check(downs == 4 && ups == 4, "short CW element retains all four down/up copies through queued delivery");
    check(!operation.permitsDispatch(std::numeric_limits<qint64>::max()),
          "CW operation completes after the final queued key-up reaches the transport");

    packets.clear();
    f.radio.sendCwKeyEdge(true);
    f.radio.forceDisconnect();
    QTimer::singleShot(60, &loop, &QEventLoop::quit);
    loop.exec();
    check(packets.isEmpty(), "disconnect cancels even the first queued NetCW copy before transport dispatch");
}

// Official published FlexLib 4.3.16 ClientHandleHelper.cs:32-34 and
// Radio.cs:9907-9909,9938-9940: uint32 client handles use 0x + uppercase X8.
void netCwClientHandleEncoding()
{
    struct HandleCase { quint32 value; const char* encoded; };
    const HandleCase cases[] = {
        {0x00000000u, "0x00000000"},
        {0x0000000Au, "0x0000000A"},
        {0x0012ABCDu, "0x0012ABCD"},
        {0x1234ABCDu, "0x1234ABCD"},
        {0x80000001u, "0x80000001"},
        {0xFFFFFFFFu, "0xFFFFFFFF"},
    };
    for (const HandleCase& handle : cases) {
        for (const bool ptt : {false, true}) {
            QStringList tcp;
            QList<QByteArray> udp;
            RadioConnection connection;
            PanadapterStream stream;
            Fixture f;
            TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
            TxOperationIntegrationTestAccess::injectNetCwTransport(f.radio, stream,
                [&](const QByteArray& packet) { udp << packet; });
            TxOperationIntegrationTestAccess::setNetCwIdentity(f.radio, connection, handle.value);
            if (ptt) {
                f.radio.sendCwPtt(true);
            } else {
                f.radio.sendCwKeyEdge(true);
            }
            // Both edges start a fresh relative-time burst, giving a stable
            // timestamp without replacing the production command constructor.
            TxOperationIntegrationTestAccess::resetNetCwClock(f.radio);
            if (ptt) {
                f.radio.sendCwPtt(false);
            } else {
                f.radio.sendCwKeyEdge(false);
            }
            // Timer callbacks queue transport writes; wait for those writes,
            // rather than assuming an event-loop delay implies delivery.
            QElapsedTimer wait;
            wait.start();
            while ((tcp.size() < 2 || udp.size() < 8) && wait.elapsed() < 1000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(1);
            }
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            const QByteArray verb = ptt ? "cw ptt " : "cw key ";
            const QByteArray suffix = QByteArray(" client_handle=") + handle.encoded;
            const QByteArray down = verb + "1 time=0x0000 index=37" + suffix;
            const QByteArray up = verb + "0 time=0x0000 index=38" + suffix;
            check(tcp == QStringList{QString::fromLatin1(down), QString::fromLatin1(up)},
                  "NetCW TCP backstop preserves verb, edge, timestamp, index and full X8 handle");
            int downs = 0;
            int ups = 0;
            int previousCount = -1;
            for (const QByteArray& packet : udp) {
                const auto* raw = reinterpret_cast<const uchar*>(packet.constData());
                check(packet.size() >= 28 && packet.size() % 4 == 0,
                      "NetCW datagram retains its word-aligned VITA framing");
                if (packet.size() < 28) {
                    continue;
                }
                const quint32 header = qFromBigEndian<quint32>(raw);
                const int count = (header >> 16) & 0xFu;
                check((header & 0xFFF00000u) == 0x38D00000u
                          && (header & 0xFFFFu) * 4u == quint32(packet.size())
                          && qFromBigEndian<quint32>(raw + 4) == 0x12345678u
                          && qFromBigEndian<quint32>(raw + 8) == 0x00001C2Du
                          && qFromBigEndian<quint32>(raw + 12) == 0x534C03E3u
                          && packet.mid(16, 12) == QByteArray(12, '\0'),
                      "NetCW VITA header, stream id, class, size and timestamps remain unchanged");
                check(previousCount < 0 || count != previousCount,
                      "adjacent redundant NetCW copies retain distinct packet counts");
                previousCount = count;
                QByteArray payload = packet.mid(28);
                while (payload.endsWith('\0')) {
                    payload.chop(1);
                }
                check(payload == down || payload == up,
                      "production UDP payload preserves the complete command with X8 client handle");
                check(packet.size() == 28 + ((payload.size() + 3) & ~3),
                      "NetCW padding adds only the required null bytes");
                downs += payload == down;
                ups += payload == up;
            }
            check(downs == 4 && ups == 4 && udp.size() == 8,
                  "all four redundant copies of both edges match the TCP backstop");
            std::printf("NetCW capture: %s | %s\n", down.constData(), up.constData());
        }
    }
}

void queuedCwSessionAndTcpFences()
{
    {
        Fixture f;
        const auto when = std::chrono::steady_clock::now();
        f.radio.queueCwKeyEdge(true, "test", 0, 0, when);
        f.radio.queueCwKeyEdge(false, "test", 0, 0, when);
        f.radio.forceDisconnect();
        auto replacement = std::make_unique<RecordingBackend>(f.commands);
        f.radio.setBackendForTest(std::move(replacement), QStringLiteral("test"));
        f.radio.sendCwKeyEdge(true);
        const TxCoordinator::Operation fresh = f.radio.transmitOperation();
        const qsizetype before = f.commands.size();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(f.commands.size() == before && fresh.permitsDispatch(std::numeric_limits<qint64>::max()),
              "queued old-session iambic down/up cannot key or unkey a replacement operation");
        f.radio.queueCwKeyEdge(false, "test", 0, 0, std::chrono::steady_clock::now());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(f.commands.last() == "cw:off" && !fresh.permitsDispatch(std::numeric_limits<qint64>::max()),
              "fresh-session queued iambic release still reaches the backend");
    }
    for (const bool withUdp : {false, true}) {
        QStringList tcp;
        QList<QByteArray> udp;
        RadioConnection connection;
        PanadapterStream stream;
        Fixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
        if (withUdp) {
            TxOperationIntegrationTestAccess::injectNetCwTransport(f.radio, stream,
                [&](const QByteArray& packet) { udp << packet; });
        }
        f.radio.sendCwKeyEdge(true);
        const TxCoordinator::Operation operation = f.radio.transmitOperation();
        f.radio.sendCwKeyEdge(false);
        check(tcp.isEmpty() && operation.permitsDispatch(std::numeric_limits<qint64>::max()),
              "short NetCW element retains authority until queued TCP delivery");
        QEventLoop loop;
        QTimer::singleShot(60, &loop, &QEventLoop::quit);
        loop.exec();
        check(tcp.size() == 2 && tcp.first().contains(withUdp ? "cw key 1 " : "cw key immediate 1")
                  && tcp.last().contains(withUdp ? "cw key 0 " : "cw key immediate 0")
                  && !operation.permitsDispatch(std::numeric_limits<qint64>::max()),
              "TCP fallback/backstop delivers normal down/up and completes the matching operation");
        tcp.clear();
        udp.clear();
        f.radio.sendCwKeyEdge(true);
        f.radio.forceDisconnect();
        QTimer::singleShot(60, &loop, &QEventLoop::quit);
        loop.exec();
        check(tcp.filter("cw key").isEmpty() && udp.isEmpty(),
              "reset fences queued TCP fallback/backstop and UDP before their final writers");
    }
}
void scopedCompatibilityStop()
{
    Fixture f;
    f.radio.cwxModel().send("CQ");
    const TxCoordinator::Operation text = f.radio.transmitOperation();
    check(!text.permitsDispatch(std::numeric_limits<qint64>::max()) && text.permitsCleanup(),
          "radio-side text handoff retains only cleanup, not key-on authority");
    f.commands.clear();
    f.radio.requestTransmitStop(text);
    check(f.commands.contains("cwx:abort") && !f.commands.contains("atu:off"),
          "captured stop aborts a handed-off text tail without changing tuner configuration");
    f.radio.setTransmit(true);
    f.commands.clear();
    f.radio.requestTransmitStop(text);
    f.radio.requestTransmitStop({});
    check(f.commands.isEmpty(), "stale and empty stop handles cannot affect replacement TX");
}

void operatorCancelsCapturedInputs()
{
    Fixture f;
    const auto first = std::make_shared<TxController>(&f.radio);
    const auto second = std::make_shared<TxController>(&f.radio);
    const TxController::Input queued = second->capture(TxController::Activity::Tune);
    const TxController::Input mox = first->capture(TxController::Activity::Mox);
    check(mox.start(), "operator-cancel fixture admits scoped MOX");
    const TxController::Input other = second->capture(TxController::Activity::Mox);
    check(other.start(), "operator-cancel fixture admits another compatible producer");
    const TxCoordinator::Operation original = f.radio.transmitOperation();
    bool nestedAccepted = false;
    f.backend->keyingWriter = [&](bool on, const TxCoordinator::Operation&, const TxCoordinator::Completion&) {
        if (!on) {
            nestedAccepted = f.radio.localTxController()->capture(TxController::Activity::Mox).start();
        }
    };
    f.commands.clear();
    f.radio.cancelLocalTransmit();
    f.backend->keyingWriter = {};
    check(!nestedAccepted && f.commands.contains("mox:off") && !f.commands.contains("mox:on"),
          "operator cancel unkeys all scoped contributors before reentrant admission");
    check(!mox.valid() && !other.valid() && !queued.start()
              && !original.permitsDispatch(TxCoordinator::monotonicMs()),
          "operator cancel fences both admitted contributions and unadmitted queued inputs");
    const TxController::Input fresh = f.radio.localTxController()->capture(TxController::Activity::Mox);
    check(fresh.start(), "fresh operator intent may reengage after the local stop returns");
    f.commands.clear();
    mox.stop();
    other.stop();
    f.radio.requestTransmitStop(original);
    check(f.commands.isEmpty() && fresh.valid(), "old release callbacks cannot unkey fresh operator intent");
    fresh.stop();

    const auto idle = std::make_shared<TxController>(&f.radio);
    const TxController::Input pending = idle->capture(TxController::Activity::Mox);
    f.radio.cancelLocalTransmit();
    check(!pending.start(), "cancel while idle also discards pre-admission captured input");
}

void derivedInputsStayWithTheirProducer()
{
    Fixture f;
    const auto controller = std::make_shared<TxController>(&f.radio);
    const TxCoordinator::Request input = controller->capture(TxController::Activity::CwKey).request();
    const TxCoordinator::Request element = input.derive();
    check(element.valid() && !element.derive().valid(), "sequencer inputs have one bounded derivation level");
    check(f.radio.requestProducerCw(element, true) && controller->hasWork(),
          "derived CW admission remains visible to its original controller");
    const TxCoordinator::Context media = f.radio.captureTxMedia(element);
    f.commands.clear();
    controller->invalidate();
    check(f.commands.contains("cw:off") && !media.permitsDispatch(TxCoordinator::monotonicMs())
              && !input.derive().valid(),
          "producer invalidation unkeys its derived element and fences future elements");
    const auto fresh = std::make_shared<TxController>(&f.radio);
    const TxCoordinator::Request pending = fresh->capture(TxController::Activity::CwKey).request();
    const TxCoordinator::Request queued = pending.derive();
    f.radio.cancelLocalTransmit();
    f.commands.clear();
    check(!f.radio.requestProducerCw(queued, true) && f.commands.isEmpty(),
          "cancelled parent input cannot admit its previously derived queued element");
}

void queuedDerivedCwElements()
{
    QStringList tcp;
    RadioConnection connection;
    Fixture f;
    TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
    const TxCoordinator::Request input = f.radio.registerTxProducer().request();
    for (int i = 0; i != 2; ++i) {
        const TxCoordinator::Request element = input.derive();
        check(f.radio.requestProducerCw(element, true), "queued sequencer element admits its original request");
        (void)f.radio.requestProducerCw(element, false);
    }
    QEventLoop loop;
    QTimer::singleShot(60, &loop, &QEventLoop::quit);
    loop.exec();
    check(tcp.filter("cw key immediate 1").size() == 2 && tcp.filter("cw key immediate 0").size() == 2,
          "two normally released derived elements retain both queued down/up pairs");
}

void deviceCloseFencesOriginalInputs()
{
    Fixture f;
    const TxCoordinator::Producer device = f.radio.registerTxProducer();
    const TxCoordinator::Request queued = device.request();
    const TxCoordinator::Request held = device.request();
    check(f.radio.setProducerTransmit(held, true), "device input is admitted before close");
    const TxCoordinator::Context original = f.radio.captureTxMedia(held);
    device.discardInputs();
    check(device.valid() && !held.valid() && !queued.valid()
              && !original.permitsDispatch(TxCoordinator::monotonicMs()),
          "device close fences every captured input and media without destroying the reusable producer");
    f.radio.abortTxProducerInputs(device, TransmitModel::PttSource::Mox);
    check(f.commands.last() == "mox:off", "device close still releases original admitted PTT");
    const TxCoordinator::Request fresh = device.request();
    check(f.radio.setProducerTransmit(fresh, true), "fresh raw device input can start after close cleanup");
    f.commands.clear();
    (void)f.radio.setProducerTransmit(held, false);
    check(f.commands.isEmpty(), "old device key-up cannot stop a replacement input");
    f.radio.setProducerTransmit(fresh, false);
}

void compoundAndDeviceControllerScopes()
{
    Fixture f;
    const auto source = std::make_shared<TxController>(&f.radio);
    const auto held = source->capture(TxController::Activity::Mox);
    check(held.start(), "source hold starts before a compound pointer input");
    const auto abandoned = TxController::captureInputScope(source);
    check(abandoned && abandoned->sameController(source), "compound view retains its source identity");
    abandoned->invalidate();
    check(held.active() && held.valid(), "abandoned compound input cannot cancel an earlier source hold");
    held.stop();

    TxController::Input queued;
    {
        const auto scope = TxController::captureInputScope(source);
        queued = scope->capture(TxController::Activity::Mox);
    }
    check(queued.start(), "normal input-view destruction retains an admitted queued action");
    queued.stop();
    const auto cancelled = TxController::captureInputScope(source);
    f.radio.cancelLocalTransmit();
    check(!cancelled->capture(TxController::Activity::Mox).valid(),
          "second compound activation cannot remint after operator cancellation");

    QObject device;
    const auto native = TxController::forNativeDevice(&f.radio, &device);
    check(!native->capture(TxController::Activity::Mox).valid()
              && !TxController::captureInputScope(native),
          "device cannot capture authority at callback time without original raw input");
    const auto raw = native->captureRawInput();
    native->discardDeviceInputs();
    const auto stale = TxController::captureInputScope(native, raw);
    check(stale && !stale->capture(TxController::Activity::Mox).valid(),
          "device close before queued delivery rejects the old raw input");
    const auto fresh = TxController::captureInputScope(native, native->captureRawInput());
    const auto replacement = fresh->capture(TxController::Activity::Mox);
    check(replacement.start(), "new raw device input starts after close");
    stale->current(TxController::Activity::Mox).stop();
    check(replacement.active(), "old device epoch release cannot consume replacement hold");
    const auto foreign = std::make_shared<TxController>(&f.radio);
    check(!TxController::captureInputScope(foreign, native->captureRawInput()),
          "a raw input cannot be relabeled as a different controller");
    native->discardDeviceInputs();
    native->cleanupDeviceInputs();
    check(!replacement.active(), "device close cleans only original producer work");
}

void serialInputQueueLifetimes()
{
    Fixture f;
    SerialPortController source;
    const TxCoordinator::Producer producer = f.radio.registerTxProducer(&source);
    source.setTxProducer(producer);
    QObject::connect(&source, &SerialPortController::externalPttChanged, &f.radio,
        [&](bool down, const TxCoordinator::Request& input) {
            (void)f.radio.setProducerTransmit(input, down, TransmitModel::PttSource::Mox);
        }, Qt::QueuedConnection);
    QObject::connect(&source, &SerialPortController::txInputsCancelled, &f.radio, [&] {
        f.radio.abortTxProducerInputs(producer, TransmitModel::PttSource::Mox);
    }, Qt::QueuedConnection);
    const auto drain = [] { QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall); };
    TxOperationIntegrationTestAccess::serialPtt(source, true, producer.request());
    TxOperationIntegrationTestAccess::serialClose(source);
    drain();
    check(f.commands.isEmpty(), "serial close before queued delivery cannot admit an old press");
    TxOperationIntegrationTestAccess::serialPtt(source, true, producer.request());
    drain();
    check(f.commands.contains("mox:on"), "fresh serial input after device close captures a new request");
    TxOperationIntegrationTestAccess::serialPtt(source, false);
    drain();
    check(f.commands.last() == "mox:off", "serial key-up releases its original input across the queue");

    TxOperationIntegrationTestAccess::serialPtt(source, true, producer.request());
    f.radio.forceDisconnect();
    auto replacement = std::make_unique<RecordingBackend>(f.commands);
    f.radio.setBackendForTest(std::move(replacement), QStringLiteral("test"));
    f.commands.clear();
    drain();
    check(f.commands.isEmpty(), "serial press captured before reconnect cannot acquire in replacement session");
}

void waitMs(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

void txOffDelayHoldsPhoneRelease()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    tx.setTxOffDelayMs(100);

    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    check(f.commands == QStringList({"mox:on"}) && tx.txOffDelayPending() && tx.isTransmitting(),
          "TX off delay keeps the radio keyed after a phone-mode release");
    waitMs(180);
    check(f.commands == QStringList({"mox:on", "mox:off"}) && !tx.txOffDelayPending()
              && !tx.isTransmitting(),
          "TX off delay unkeys exactly once when it expires");

    f.commands.clear();
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    check(!tx.txOffDelayPending(), "re-keying inside the TX off delay drops the held unkey");
    waitMs(180);
    check(!f.commands.contains("mox:off") && tx.isTransmitting(),
          "a superseded TX off delay cannot unkey the continued transmission");
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    waitMs(180);
    check(f.commands.last() == "mox:off" && !tx.isTransmitting(),
          "the continued transmission still gets its own delayed release");

    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    f.radio.forceDisconnect();
    check(!tx.txOffDelayPending(), "disconnect cancels a pending TX off delay");
    const qsizetype afterDisconnect = f.commands.size();
    waitMs(180);
    check(f.commands.size() == afterDisconnect,
          "nothing is sent for a TX off delay canceled by disconnect");
}

void txOffDelayProducerCancellation()
{
    // Producer PTT (what the footswitch and TCI hardware PTT use) must hold the
    // unkey, and abort or a radio-reported TX end must not wait out the timer.
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    tx.setTxOffDelayMs(300);
    const TxCoordinator::Producer producer = f.radio.registerTxProducer();
    const TxCoordinator::Request request = producer.request();

    check(f.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox),
          "producer PTT keys");
    f.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
    waitMs(60);
    check(f.commands == QStringList({"mox:on"}) && tx.txOffDelayPending() && tx.isTransmitting(),
          "producer PTT release is held and the radio stays keyed (TX audio keeps flowing)");
    f.radio.abortProducerPtt(request, TransmitModel::PttSource::Mox);
    check(f.commands == QStringList({"mox:on", "mox:off"}) && !tx.txOffDelayPending()
              && !tx.isTransmitting(),
          "abort inside the hold unkeys at once and drops the timer");
    const qsizetype afterAbort = f.commands.size();
    waitMs(400);
    check(f.commands.size() == afterAbort, "an aborted hold never sends a second unkey");

    f.commands.clear();
    const TxCoordinator::Producer second = f.radio.registerTxProducer();
    const TxCoordinator::Request secondRequest = second.request();
    check(f.radio.requestProducerPttOn(secondRequest, TransmitModel::PttSource::Mox),
          "producer PTT keys again");
    f.radio.requestProducerPttOff(secondRequest, TransmitModel::PttSource::Mox);
    check(tx.txOffDelayPending(), "second release is held");
    tx.expireTxOffDelayNow();
    waitMs(60);
    check(!tx.txOffDelayPending() && f.commands.last() == "mox:off",
          "a radio-reported TX end completes the held release without waiting out the delay");
}

void useTxOffDelayMic(Fixture& f, const QString& mic)
{
    TransmitDelta delta;
    delta.micSelection = mic;
    TxOperationIntegrationTestAccess::transmitDelta(f.radio, delta);
}

void txOffDelayMicWindow()
{
    {
        Fixture f;
        TransmitModel& tx = f.radio.transmitModel();
        useTxOffDelayMic(f, QStringLiteral("BAL"));
        tx.setTxOffDelayMs(800);
        const TxCoordinator::Producer producer = f.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        check(f.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox),
              "the mic window case keys through the producer path");
        f.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
        waitMs(TxOffDelaySettings::kAudioWindowMs + 150);
        check(tx.txOffDelayPending() && f.commands == QStringList({"mox:on"}),
              "a radio-side mic stays keyed for the operator's delay, past the audio window");
        check(!tx.txOffDelayMicMuted(), "a radio-side mic hold never reports a client mute");
        waitMs(600);
        check(!tx.txOffDelayPending() && f.commands == QStringList({"mox:on", "mox:off"}),
              "a radio-side mic unkeys when the operator's delay ends");
    }
    {
        Fixture f;
        TransmitModel& tx = f.radio.transmitModel();
        useTxOffDelayMic(f, QStringLiteral("PC"));
        tx.setTxOffDelayMs(800);
        QList<bool> edges;
        QObject::connect(&tx, &TransmitModel::txOffDelayMicMuteChanged, &f.radio,
                         [&](bool muted) { edges.append(muted); });
        const TxCoordinator::Producer producer = f.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        check(f.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox),
              "the mic window case keys through the producer path");
        f.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
        check(!tx.txOffDelayMicMuted(), "a PC mic stays live at the start of the hold");
        waitMs(TxOffDelaySettings::kAudioWindowMs + 150);
        check(tx.txOffDelayMicMuted() && tx.txOffDelayPending()
                  && f.commands == QStringList({"mox:on"}),
              "a PC mic is muted after the audio window while the radio stays keyed");
        waitMs(600);
        check(!tx.txOffDelayMicMuted() && f.commands == QStringList({"mox:on", "mox:off"})
                  && edges == QList<bool>({true, false}),
              "the PC mic mute clears when the held release completes");
    }
    {
        Fixture f;
        TransmitModel& tx = f.radio.transmitModel();
        useTxOffDelayMic(f, QStringLiteral("PC"));
        tx.setTxOffDelayMs(5000);
        const TxCoordinator::Producer producer = f.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        check(f.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox),
              "the mic window case keys through the producer path");
        f.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
        waitMs(TxOffDelaySettings::kAudioWindowMs + 150);
        check(tx.txOffDelayMicMuted(), "the PC mic is muted before the re-key");
        const TxCoordinator::Producer second = f.radio.registerTxProducer();
        const TxCoordinator::Request again = second.request();
        check(f.radio.requestProducerPttOn(again, TransmitModel::PttSource::Mox),
              "the re-key is admitted during the hold");
        check(!tx.txOffDelayMicMuted() && !tx.txOffDelayPending()
                  && !f.commands.contains("mox:off"),
              "re-keying inside the hold gives the PC mic back at once");
        f.radio.requestProducerPttOff(again, TransmitModel::PttSource::Mox);
        TransmitDelta stopped;
        stopped.mox = false;
        TxOperationIntegrationTestAccess::transmitDelta(f.radio, stopped);
        waitMs(60);
        check(!tx.txOffDelayMicMuted() && !tx.txOffDelayPending(),
              "a radio-reported end of TX inside the audio window leaves no mute behind");
        waitMs(TxOffDelaySettings::kAudioWindowMs + 100);
        check(!tx.txOffDelayMicMuted(), "an ended hold cannot mute the PC mic later");
    }
    {
        Fixture f;
        TransmitModel& tx = f.radio.transmitModel();
        useTxOffDelayMic(f, QStringLiteral("PC"));
        tx.setTxOffDelayMs(TxOffDelaySettings::kAudioWindowMs - 100);
        bool muted = false;
        QObject::connect(&tx, &TransmitModel::txOffDelayMicMuteChanged, &f.radio,
                         [&](bool on) { muted = muted || on; });
        const TxCoordinator::Producer producer = f.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        check(f.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox),
              "the mic window case keys through the producer path");
        f.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
        waitMs(TxOffDelaySettings::kAudioWindowMs + 150);
        check(!muted && f.commands == QStringList({"mox:on", "mox:off"}),
              "a delay inside the audio window never mutes the PC mic");
    }
}

// Stages that run 200 ms behind the microphone,
// so that "at once" and "after the hold" cannot be confused.
struct TailFixture : Fixture {
    int tailMs{200};
    QList<bool> mutes;
    QList<QStringList> commandsAtMute;
    TransmitModel& tx{radio.transmitModel()};
    explicit TailFixture(ReceiveControlPolicy policy = ReceiveControlPolicy::Optimistic)
        : Fixture(false)
    {
        backend->policy = policy;
        backend->connected = false;  // fixture slices install only then
        installTxSlice();
        if (!radio.automationApplySliceFixture(1, QStringLiteral("B")) || !radio.slice(1)) {
            qFatal("Could not install the second slice");
        }
        backend->connected = true;
        useTxOffDelayMic(*this, QStringLiteral("PC"));
        tx.setTxOffDelayMs(0);
        tx.setVoiceTailGetter([this] { return tailMs; });
        QObject::connect(&tx, &TransmitModel::txOffDelayMicMuteChanged, &radio, [this](bool on) {
            mutes.append(on);
            commandsAtMute.append(commands);
        });
    }
    void over(TransmitModel::PttSource source = TransmitModel::PttSource::Mox)
    {
        tx.requestPttOn(source);
        tx.requestPttOff(source);
    }
    bool released() const { return commands == QStringList({"mox:on", "mox:off"}); }
    bool held() const { return commands == QStringList({"mox:on"}) && tx.txOffDelayPending(); }
};

void voiceTailHoldsTheRelease()
{
    {
        TailFixture f;
        f.over();
        check(f.held() && f.mutes == QList<bool>({true}),
              "voice tail: the release is held and the mic silent from its first moment");
        f.tx.requestPttOff(TransmitModel::PttSource::Mox);
        waitMs(120);
        check(f.held(), "voice tail: a duplicate release does not cut it short");
        waitMs(140);
        check(f.released() && !f.tx.isTransmitting() && f.mutes == QList<bool>({true, false}),
              "voice tail: one unkey, and the mic is given back");
        waitMs(250);
        check(f.released(), "voice tail: nothing follows the unkey");
    }
    {
        // Pressed again inside the hold: the same over, with a live mic.
        TailFixture f;
        ClientQuindarTone tone;
        tone.prepare(24000.0);
        tone.setEnabled(true);
        tone.setDurationMs(100);
        f.tx.setQuindarTone(&tone, [] { return true; });
        f.tx.requestPttOn(TransmitModel::PttSource::Mox);
        waitMs(130);  // the intro is over
        f.tx.requestPttOff(TransmitModel::PttSource::Mox);
        waitMs(50);
        check(f.tx.txOffDelayPending() && !f.tx.isQuindarActive(),
              "voice tail: the last word goes out before the Quindar outro");
        f.tx.requestPttOn(TransmitModel::PttSource::Mox);
        check(!f.tx.txOffDelayMicMuted() && !f.tx.txOffDelayPending() && !f.tx.isQuindarActive(),
              "voice tail: a second press gives the mic back at once, with no new intro");
        waitMs(300);
        check(!f.commands.contains("mox:off") && f.tx.isTransmitting(),
              "voice tail: the dropped hold never unkeys the continued over");
        f.tx.requestPttOff(TransmitModel::PttSource::Mox);
        waitMs(230);
        check(f.tx.isQuindarActive() && !f.commands.contains("mox:off"),
              "voice tail: then the outro");
        waitMs(140);
        check(f.commands.last() == "mox:off" && f.commands.count("mox:off") == 1,
              "voice tail: then one unkey");
        f.tx.setQuindarTone(nullptr);
    }
    {
        // With the operator's own delay: live for that long, then the tail.
        TailFixture f;
        f.tx.setTxOffDelayMs(150);
        f.over();
        check(!f.tx.txOffDelayMicMuted(), "voice tail: the operator's own delay keeps its live mic");
        waitMs(220);
        check(f.held() && f.tx.txOffDelayMicMuted(), "voice tail: silence follows it");
        waitMs(190);
        check(f.released(), "voice tail: the hold is the delay and the tail");
        // Past the audio window, that delay's own silence covers the tail.
        f.commands.clear();
        f.tx.setTxOffDelayMs(600);
        f.over();
        waitMs(540);
        check(f.held(), "voice tail: a longer delay is not cut");
        waitMs(120);
        check(f.released(), "voice tail: nor extended when it has room for the tail");
    }
    {
        TailFixture f;
        f.tailMs = 5000;
        f.over();
        waitMs(340);
        check(f.held(), "voice tail: the slowest stages get their whole delay");
        waitMs(120);
        check(f.released(), "voice tail: an absurd report is capped at 400 ms");
    }
}

void voiceTailScope()
{
    using Source = TransmitModel::PttSource;
    {
        TailFixture f;
        f.tailMs = 0;
        f.over();
        check(f.released() && f.mutes.isEmpty(), "voice tail: stage off or standing by, no hold");
    }
    for (const Source source : {Source::Dax, Source::Cat, Source::Wspr, Source::TciHardware}) {
        TailFixture f;
        f.over(source);
        check(f.released() && f.mutes.isEmpty(), "voice tail: DAX, CAT, WSPR and TCI are not held");
    }
    for (const char* mode : {"CW", "CWL", "DIGU", "DIGL", "RTTY", "DFM", "FDV", "RADE", "DSTR", ""}) {
        TailFixture f;
        f.tx.setTxModeGetter([mode] { return QString::fromLatin1(mode); });
        f.over();
        check(f.released() && f.mutes.isEmpty(), "voice tail: only voice modes are held");
    }
    for (const char* mode : {"USB", "LSB", "AM", "SAM", "FM", "NFM"}) {
        TailFixture f;
        f.tx.setTxModeGetter([mode] { return QString::fromLatin1(mode); });
        f.over();
        check(f.held(), "voice tail: every voice mode is held");
    }
    for (const char* mic : {"MIC", "BAL", "LINE", "ACC"}) {
        TailFixture f;
        useTxOffDelayMic(f, QString::fromLatin1(mic));
        f.over();
        check(f.released() && f.mutes.isEmpty(),
              "voice tail: a radio-side mic never passed through the stage");
    }
}

// Whatever ends the over ends the hold with it, on this turn of the event loop
// or the next, 200 ms early.
void voiceTailYieldsToEveryStop()
{
    using Access = TxOperationIntegrationTestAccess;
    qint64 now = 1000000;
    const auto stops = [&now](const char* name, const std::function<void(TailFixture&)>& stop) {
        TailFixture f;
        ClientQuindarTone tone;
        tone.prepare(24000.0);
        tone.setDurationMs(500);
        tone.setEnabled(true);  // its outro must not hold the key either
        f.tx.setQuindarTone(&tone, [] { return true; });
        Access::txTimeoutClock(f.radio, &now);
        const TxCoordinator::Producer producer = f.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        const bool on = f.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox);
        Access::radioKeyedEdge(f.radio, true);
        f.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
        const bool held = on && f.held();
        stop(f);
        waitMs(5);
        check(held && !f.tx.txOffDelayPending() && !f.tx.isTransmitting()
                  && !f.tx.isQuindarActive() && !f.tx.txOffDelayMicMuted()
                  && f.commands.contains("mox:off"),
              (std::string("voice tail: unkeyed at once by ") + name).c_str());
        const auto edges = [&f] { return f.commands.count("mox:on") + f.commands.count("mox:off"); };
        const qsizetype sent = edges();
        waitMs(260);
        check(f.commands.count("mox:on") == 1 && edges() == sent,
              (std::string("voice tail: nothing late after ") + name).c_str());
        f.tx.setQuindarTone(nullptr);
    };
    stops("an emergency stop", [](TailFixture& f) { f.radio.emergencyTransmitStop(); });
    stops("the transmit indicator's stop", [](TailFixture& f) { f.radio.cancelLocalTransmit(); });
    stops("a radio that reports receive", [](TailFixture& f) {
        TransmitDelta delta;
        delta.mox = false;
        Access::transmitDelta(f.radio, delta);
    });
    stops("a radio interlock", [](TailFixture& f) {
        FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), CommandParser::parseKVs(
            QStringLiteral("state=NOT_READY reason=CLIENT_TX_INHIBIT tx_allowed=0")));
    });
    stops("a transmit inhibit", [](TailFixture& f) {
        f.radio.setPanTransmitInhibited(QStringLiteral("0x40000000"), true, QStringLiteral("test"));
    });
    stops("a mode change", [](TailFixture& f) {
        SliceDelta delta;
        delta.mode = QStringLiteral("CW");
        f.radio.slice(0)->applyChanges(delta);
    });
    // Reported by the radio, as another client or its front panel moves it.
    stops("a retune within the band", [](TailFixture& f) {
        SliceDelta delta;
        delta.frequency = f.radio.slice(0)->frequency() + 0.005;
        f.radio.slice(0)->applyChanges(delta);
    });
    stops("another transmit antenna", [](TailFixture& f) {
        SliceDelta delta;
        delta.txAntenna = QStringLiteral("ANT2");
        f.radio.slice(0)->applyChanges(delta);
    });
    stops("XIT", [](TailFixture& f) {
        SliceDelta delta;
        delta.xitOn = true;
        delta.xitFreq = 500;
        f.radio.slice(0)->applyChanges(delta);
    });
    stops("a band change", [](TailFixture& f) {
        SliceDelta delta;
        delta.frequency = 7.150;
        f.radio.slice(0)->applyChanges(delta);
    });
    stops("moving transmit to another slice", [](TailFixture& f) {
        SliceDelta off;
        off.txSlice = false;
        f.radio.slice(0)->applyChanges(off);
        SliceDelta on;
        on.txSlice = true;
        f.radio.slice(1)->applyChanges(on);
    });
    stops("the transmit time-out", [&now](TailFixture& f) {
        now += 180000;
        Access::txTimeoutTick(f.radio);
        for (int i = 0; i != 6; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    });
    for (const bool exiting : {false, true}) {
        TailFixture f;
        f.over();
        const bool held = f.held();
        if (exiting) {
            f.radio.disconnectFromRadio();
        } else {
            f.radio.forceDisconnect();
        }
        check(held && !f.tx.txOffDelayPending() && !f.tx.isTransmitting()
                  && !f.tx.txOffDelayMicMuted() && f.commands.contains("mox:off"),
              "voice tail: a disconnect and leaving on exit send the unkey at once");
        const QStringList sent = f.commands;
        waitMs(260);
        check(f.commands == sent, "voice tail: nothing late after a disconnect");
    }
}

struct Retune {
    const char* name;
    std::function<void(TailFixture&)> change;
};

const std::vector<Retune>& retunes()
{
    static const std::vector<Retune> all{
        {"tune", [](TailFixture& f) { f.radio.slice(0)->setFrequency(7.150); }},
        {"tune", [](TailFixture& f) { f.radio.slice(0)->setFrequency(14.201); }},  // in the band
        {"tune", [](TailFixture& f) { f.radio.slice(0)->tuneAndRecenter(21.200); }},
        {"tune", [](TailFixture& f) {
            (void)f.radio.requestBackendSliceTune(0, {7.15e6, SliceTuneRequest::PanIntent::PreservePan});
        }},
        {"mode", [](TailFixture& f) { f.radio.slice(0)->setMode(QStringLiteral("CW")); }},
        {"tx-slice", [](TailFixture& f) { f.radio.slice(1)->setTxSlice(true); }},
        {"tx-slice", [](TailFixture& f) {
            f.radio.setPanTransmitInhibited(f.radio.slice(0)->panId(), true, QStringLiteral("test"));
        }},
        {"control", [](TailFixture& f) { f.radio.slice(0)->setXit(true, 500); }},
        {"preset", [](TailFixture& f) {
            SlicePresetRequest up;
            up.direction = QStringLiteral("up");
            up.offsetMhz = 0.6;
            (void)f.radio.requestSlicePreset(f.radio.slice(0), up);
        }},
        {"memory", [](TailFixture& f) { (void)f.radio.recallMemory(3, 0); }},
        {"pan", [](TailFixture& f) {
            (void)f.radio.requestPanBand(f.radio.slice(0)->panId(), QStringLiteral("40"));
        }},
        {"profile", [](TailFixture& f) {
            (void)f.radio.requestProfile({ProfileRequest::Kind::Global, ProfileRequest::Action::Load,
                                          QStringLiteral("Contest")}, &f.radio);
        }},
        {"remove", [](TailFixture& f) { (void)f.radio.removeSlice(0); }},
    };
    return all;
}

void prepareRetunes(TailFixture& f)
{
    SliceDelta start;
    start.frequency = 14.200;
    f.backend->caps.hasProfiles = true;
    f.backend->caps.persistsMemories = true;
    f.backend->caps.canApplyMemories = true;
    f.backend->caps.panDisplayControl = PanDisplayControl{{PanDisplayField::Band}, {}, {}};
    f.backend->caps.slicePresetControl = SlicePresetControl{{SlicePresetField::RepeaterOffset}};
    emit f.backend->panCenterBandwidthChanged(QStringLiteral("0x40000000"), 14.2, 0.2);
    start.panId = RadioModel::neutralPanIdStringForTest(0);
    MemoryDelta memory;
    memory.index = 3;
    memory.mode = QStringLiteral("LSB");
    emit f.backend->memoryChanged(memory);
    f.radio.slice(0)->applyChanges(start);
    f.commands.clear();
    f.backend->recordMoves = true;
}

// The unkey is out before the command that would move the transmitter. What is
// recorded is the order of the calls on the backend.
void voiceTailEndsBeforeARetune()
{
    for (const auto policy : {ReceiveControlPolicy::Optimistic, ReceiveControlPolicy::Confirmed}) {
        for (const Retune& retune : retunes()) {
            TailFixture f(policy);
            prepareRetunes(f);
            f.over();
            const bool held = f.held();
            retune.change(f);
            const QStringList expected{"mox:on", "mox:off", QString::fromLatin1(retune.name)};
            check(held && f.commands.mid(0, 3) == expected && f.commands.count("mox:off") == 1
                      && !f.tx.txOffDelayPending(),
                  (std::string("voice tail: unkeyed before the command of ") + retune.name).c_str());
        }
    }
    {
        TailFixture f(ReceiveControlPolicy::Confirmed);
        prepareRetunes(f);
        f.backend->caps.sliceFrequencyControl.authority = SliceFrequencyControl::Authority::Radio;
        f.backend->caps.sliceFrequencyControl.minimumHz = 100000;
        f.backend->caps.sliceFrequencyControl.maximumHz = 54000000;
        f.over();
        const bool tuned = f.radio.requestConfirmedReceiveTune(0, 14.201, IRadioBackend::ReceiveTuneView::Preserve);
        check(tuned && f.commands == QStringList({"mox:on", "mox:off", "tune"}),
              "voice tail: unkeyed before a confirmed tune");
    }
    {
        TailFixture f;
        prepareRetunes(f);
        f.over();
        f.radio.slice(1)->setFrequency(7.150);
        f.radio.slice(1)->setMode(QStringLiteral("CW"));
        check(f.commands == QStringList({"mox:on", "tune", "mode"}) && f.tx.txOffDelayPending(),
              "voice tail: a slice that does not transmit leaves the last word alone");
    }
    {
        // A Quindar outro would keep the key down past the command.
        TailFixture f;
        prepareRetunes(f);
        ClientQuindarTone tone;
        tone.prepare(24000.0);
        tone.setEnabled(true);
        tone.setDurationMs(100);
        f.tx.setQuindarTone(&tone, [] { return true; });
        f.over();
        f.radio.slice(0)->setMode(QStringLiteral("LSB"));
        check(f.commands == QStringList({"mox:on", "mox:off", "mode"}) && !f.tx.isQuindarActive(),
              "voice tail: no Quindar outro before a retune");
        f.tx.setQuindarTone(nullptr);
    }
    {
        // The operator's own delay with a tail on it: the same, at any point.
        TailFixture f;
        prepareRetunes(f);
        f.tx.setTxOffDelayMs(400);
        f.over();
        waitMs(50);
        f.radio.slice(0)->setMode(QStringLiteral("CW"));
        check(f.commands == QStringList({"mox:on", "mox:off", "mode"}) && !f.tx.txOffDelayMicMuted(),
              "voice tail: a delay that carries a tail ends before the retune too");
    }
    {
        // Through the Flex encoder and its command session, as written.
        QStringList wire;
        RadioConnection connection;
        FlexBackend encoder;
        TailFixture f;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, wire);
        TxOperationIntegrationTestAccess::bindTxEncoder(f.radio, encoder);
        f.backend->sliceEncoder = &encoder;
        f.backend->keyingWriter = [&encoder](bool on, const auto& operation, const auto& completion) {
            encoder.setKeying(on, operation, completion);
        };
        for (const bool mode : {true, false}) {
            f.over();
            if (mode) {
                f.radio.slice(0)->setMode(QStringLiteral("LSB"));
            } else {
                f.radio.slice(0)->setFrequency(7.150);
            }
            waitMs(20);
            const auto at = [&wire](const char* start) {
                return std::find_if(wire.cbegin(), wire.cend(), [start](const QString& c) {
                    return c.startsWith(QLatin1String(start));
                }) - wire.cbegin();
            };
            const qsizetype retune = at(mode ? "slice set 0 mode=" : "slice tune 0");
            check(at("xmit 1") < at("xmit 0") && at("xmit 0") < retune && retune < wire.size(),
                  "voice tail: on a Flex, xmit 0 is written before the retune");
            wire.clear();
        }
    }
}

// Another source keys while the release is held: the voice over is unkeyed
// first, as it would be without the stage, and nothing is left keyed.
void voiceTailMeetsAnotherKeyDown()
{
    using Source = TransmitModel::PttSource;
    struct Case {
        const char* name;
        std::function<void(TailFixture&, const TxCoordinator::Request&)> on, off;
        QStringList commands;
    };
    const auto ptt = [](Source source, bool on) {
        return [source, on](TailFixture& f, const TxCoordinator::Request& request) {
            if (on) {
                (void)f.radio.requestProducerPttOn(request, source);
            } else {
                f.radio.requestProducerPttOff(request, source);
            }
        };
    };
    const QStringList tune{"mox:on", "mox:off", "tune:on", "tune:off"};
    const QStringList atu{"mox:on", "mox:off", "atu:on", "atu:off"};
    const QStringList mox{"mox:on", "mox:off", "mox:on", "mox:off"};
    using Request = TxCoordinator::Request;
    const std::vector<Case> cases{
        {"TUNE", [](TailFixture& f, const Request&) { f.tx.startTune(); },
         [](TailFixture& f, const Request&) { f.tx.stopTune(); }, tune},
        {"TUNE of another source",
         [](TailFixture& f, const Request& r) { (void)f.radio.requestProducerTune(r, true); },
         [](TailFixture& f, const Request& r) { (void)f.radio.requestProducerTune(r, false); }, tune},
        {"ATU", [](TailFixture& f, const Request&) { f.tx.atuStart(); },
         [](TailFixture& f, const Request&) { f.tx.atuBypass(); }, atu},
        {"ATU of another source",
         [](TailFixture& f, const Request& r) { (void)f.radio.requestProducerAtu(r, true); },
         [](TailFixture& f, const Request& r) { (void)f.radio.requestProducerAtu(r, false); }, atu},
        {"DAX", ptt(Source::Dax, true), ptt(Source::Dax, false), mox},
        {"TCI", ptt(Source::TciHardware, true), ptt(Source::TciHardware, false), mox},
        // As rigctl, SmartCAT and TCI without a voice hold key it.
        {"CAT", [](TailFixture& f, const Request& r) { (void)f.radio.setProducerTransmit(r, true, Source::Cat); },
         [](TailFixture& f, const Request& r) { (void)f.radio.setProducerTransmit(r, false, Source::Cat); }, mox},
        {"direct TCI", [](TailFixture& f, const Request& r) { (void)f.radio.setProducerTransmit(r, true, Source::Dax); },
         [](TailFixture& f, const Request& r) { (void)f.radio.setProducerTransmit(r, false, Source::Dax); }, mox},
    };
    for (const Case& c : cases) {
        TailFixture f;
        f.backend->keyingWriter = [](bool, const auto&, const auto& completion) { completion.finish(); };
        f.over();
        const bool held = f.held();
        const TxCoordinator::Producer other = f.radio.registerTxProducer();
        const Request request = other.request();
        c.on(f, request);
        const bool started = f.commands == c.commands.mid(0, 3) && !f.tx.txOffDelayPending()
            && !f.tx.txOffDelayMicMuted();
        waitMs(260);
        const bool undisturbed = f.commands == c.commands.mid(0, 3);
        c.off(f, request);
        waitMs(30);
        check(held && started && undisturbed && f.commands == c.commands
                  && !f.tx.isTransmitting() && !f.tx.isTuning(),
              (std::string("voice tail: unkeyed first, then a whole over of ") + c.name).c_str());
    }
    {
        TailFixture f;
        QStringList wire;
        RadioConnection connection;
        TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, wire);
        TxOperationIntegrationTestAccess::setClientIdentity(connection, 0x12345678);
        const auto interlock = [&f](const char* owner) {
            FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), CommandParser::parseKVs(
                QStringLiteral("tx_client_handle=%1 state=TRANSMITTING source=SW tx_allowed=1")
                    .arg(QLatin1String(owner))));
        };
        f.tx.requestPttOn(Source::Mox);
        interlock("0x12345678");
        f.tx.requestPttOff(Source::Mox);
        const bool held = f.held();
        interlock("0x22222222");
        waitMs(5);
        check(held && f.released() && !f.tx.isTransmitting() && !f.tx.txOffDelayPending()
                  && !f.tx.txOffDelayMicMuted(),
              "voice tail: another client taking the transmitter ends it");
        waitMs(260);
        check(f.released(), "voice tail: and nothing keys after it");
    }
}

// The operator's TX off delay without a stage in the path, as it was before
// there was one: no change of target cuts it, and the Quindar outro follows,
// also when the radio ends the over. The expected sequences are those of the
// code without the stage.
void txOffDelayWithoutATailIsUnchanged()
{
    using Access = TxOperationIntegrationTestAccess;
    const auto run = [](const char* name, bool cut, const std::function<void(Fixture&)>& change,
                        const QStringList& expected) {
        Fixture f(false);
        f.backend->connected = false;
        f.installTxSlice();
        if (!f.radio.automationApplySliceFixture(1, QStringLiteral("B")) || !f.radio.slice(1)) {
            qFatal("Could not install the second slice");
        }
        f.backend->connected = true;
        useTxOffDelayMic(f, QStringLiteral("PC"));
        TransmitModel& tx = f.radio.transmitModel();
        ClientQuindarTone tone;
        tone.prepare(24000.0);
        tone.setDurationMs(100);
        tone.setEnabled(true);
        tx.setQuindarTone(&tone, [] { return true; });
        tx.setTxOffDelayMs(200);
        SliceDelta start;
        start.frequency = 14.200;
        f.radio.slice(0)->applyChanges(start);
        f.commands.clear();
        f.backend->recordMoves = true;
        const TxCoordinator::Producer producer = f.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        const bool on = f.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox);
        waitMs(130);  // the intro is over
        f.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
        change(f);
        waitMs(30);
        const bool early = on && tx.txOffDelayPending() != cut && tx.isQuindarActive() == cut
            && !f.commands.contains("mox:off");
        waitMs(cut ? 0 : 210);
        const bool outro = tx.isQuindarActive() && !f.commands.contains("mox:off");
        waitMs(150);
        check(early && outro && f.commands == expected && !tx.isQuindarActive(),
              (std::string("TX off delay without a tail, unchanged by ") + name).c_str());
        tx.setQuindarTone(nullptr);
    };
    run("nothing", false, [](Fixture&) {}, {"mox:on", "mox:off"});
    run("a band change", false, [](Fixture& f) { f.radio.slice(0)->setFrequency(7.150); },
        {"mox:on", "tune", "mox:off"});
    run("tuning", false, [](Fixture& f) { f.radio.slice(0)->setFrequency(14.201); },
        {"mox:on", "tune", "mox:off"});
    run("a mode change", false, [](Fixture& f) { f.radio.slice(0)->setMode(QStringLiteral("LSB")); },
        {"mox:on", "mode", "mox:off"});
    run("another transmit slice", false, [](Fixture& f) { f.radio.slice(1)->setTxSlice(true); },
        {"mox:on", "tx-slice", "mox:off"});
    run("a transmit inhibit", false, [](Fixture& f) {
        f.radio.setPanTransmitInhibited(QStringLiteral("0x40000000"), true, QStringLiteral("test"));
    }, {"mox:on", "tx-slice", "mox:off"});
    run("a radio that reports another band", false, [](Fixture& f) {
        SliceDelta delta;
        delta.frequency = 7.150;
        f.radio.slice(0)->applyChanges(delta);
    }, {"mox:on", "mox:off"});
    run("a radio that ends the over", true, [](Fixture& f) {
        TransmitDelta delta;
        delta.mox = false;
        Access::transmitDelta(f.radio, delta);
    }, {"mox:on", "mox:off"});
}

void txOffDelayRadioReportedStop()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    useTxOffDelayMic(f, QStringLiteral("PC"));
    tx.setTxOffDelayMs(5000);
    const TxCoordinator::Producer producer = f.radio.registerTxProducer();
    const TxCoordinator::Request request = producer.request();
    check(f.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox),
          "producer PTT keys for the backend readback case");
    f.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
    check(tx.txOffDelayPending(), "the release is held before any readback");

    TransmitDelta stillKeyed;
    stillKeyed.mox = true;
    TxOperationIntegrationTestAccess::transmitDelta(f.radio, stillKeyed);
    waitMs(30);
    check(tx.txOffDelayPending() && f.commands == QStringList({"mox:on"}),
          "a keyed backend readback leaves the hold running");

    TransmitDelta stopped;
    stopped.mox = false;
    TxOperationIntegrationTestAccess::transmitDelta(f.radio, stopped);
    waitMs(60);
    check(!tx.txOffDelayPending() && f.commands == QStringList({"mox:on", "mox:off"}),
          "a backend RX readback completes the held release without waiting out the delay");
}

void txOffDelayScope()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();

    tx.setTxOffDelayMs(0);
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    check(f.commands == QStringList({"mox:on", "mox:off"}) && !tx.txOffDelayPending(),
          "a zero TX off delay releases immediately");

    tx.setTxOffDelayMs(100);
    tx.setTxModeGetter([] { return QStringLiteral("CW"); });
    f.commands.clear();
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    check(f.commands == QStringList({"mox:on", "mox:off"}) && !tx.txOffDelayPending(),
          "CW is not held by the TX off delay");

    tx.setTxModeGetter([] { return QStringLiteral("DIGU"); });
    f.commands.clear();
    tx.requestPttOn(TransmitModel::PttSource::Mox);
    tx.requestPttOff(TransmitModel::PttSource::Mox);
    check(f.commands == QStringList({"mox:on", "mox:off"}) && !tx.txOffDelayPending(),
          "digital modes are not held by the TX off delay");

    tx.setTxModeGetter([] { return QStringLiteral("USB"); });
    f.commands.clear();
    tx.requestPttOn(TransmitModel::PttSource::Dax);
    tx.requestPttOff(TransmitModel::PttSource::Dax);
    check(f.commands == QStringList({"mox:on", "mox:off"}) && !tx.txOffDelayPending(),
          "DAX-sourced PTT is not held even on a phone mode");

    tx.setTxOffDelayMs(50000);
    check(tx.txOffDelayMs() == 2000, "TX off delay is capped at 2000 ms");
    tx.setTxOffDelayMs(-5);
    check(tx.txOffDelayMs() == 0, "a negative TX off delay reads as off");
}

void txOffDelaySettingsRoundTrip()
{
    auto& s = AppSettings::instance();
    s.remove(QStringLiteral("TxOffDelay"));
    check(TxOffDelaySettings::delayMs() == 0, "an absent TX off delay setting reads as off");
    TxOffDelaySettings::setDelayMs(250);
    check(TxOffDelaySettings::delayMs() == 250, "TX off delay setting round-trips");
    TxOffDelaySettings::setDelayMs(99999);
    check(TxOffDelaySettings::delayMs() == TxOffDelaySettings::kMaxMs,
          "writing an oversized TX off delay stores the cap");
    s.setValue(QStringLiteral("TxOffDelay"), QStringLiteral("{\"ms\":50000}"));
    check(TxOffDelaySettings::delayMs() == 0,
          "a hand-edited out-of-range TX off delay reads as off, not as a long hold");
    s.setValue(QStringLiteral("TxOffDelay"), QStringLiteral("{\"ms\":2001}"));
    check(TxOffDelaySettings::delayMs() == 0,
          "a stored TX off delay just above the 2000 ms maximum is refused on read");
    s.setValue(QStringLiteral("TxOffDelay"), QStringLiteral("{\"ms\":2000}"));
    check(TxOffDelaySettings::delayMs() == 2000,
          "a stored TX off delay at the 2000 ms maximum is accepted on read");
    s.setValue(QStringLiteral("TxOffDelay"), QStringLiteral("not json"));
    check(TxOffDelaySettings::delayMs() == 0, "a malformed TX off delay setting reads as off");
    s.remove(QStringLiteral("TxOffDelay"));
}

void serialFootswitchUsesProducerPttPaths()
{
    Fixture f;
    SerialPortController source;
    const TxCoordinator::Producer producer = f.radio.registerTxProducer(&source);
    source.setTxProducer(producer);
    f.radio.connectSerialPttInput(&source);
    const auto drain = [] { QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall); };
    TxOperationIntegrationTestAccess::serialPtt(source, true, producer.request());
    drain();
    check(f.commands == QStringList({"mox:on"}), "serial footswitch press keys");
    TxOperationIntegrationTestAccess::serialPtt(source, false);
    drain();
    check(f.commands == QStringList({"mox:on", "mox:off"}), "serial footswitch release unkeys once");
}

void serialFootswitchGetsTxOffDelay()
{
    Fixture f;
    f.radio.transmitModel().setTxOffDelayMs(100);
    SerialPortController source;
    const TxCoordinator::Producer producer = f.radio.registerTxProducer(&source);
    source.setTxProducer(producer);
    f.radio.connectSerialPttInput(&source);
    const auto drain = [] { QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall); };
    TxOperationIntegrationTestAccess::serialPtt(source, true, producer.request());
    drain();
    check(f.commands == QStringList({"mox:on"}), "serial footswitch press keys");
    TxOperationIntegrationTestAccess::serialPtt(source, false);
    drain();
    check(f.commands == QStringList({"mox:on"}) && f.radio.transmitModel().txOffDelayPending(),
          "serial footswitch release is held by the TX off delay");
    waitMs(180);
    check(f.commands == QStringList({"mox:on", "mox:off"}),
          "serial footswitch release unkeys once the TX off delay expires");
}

// Both test-injection entry points tear the old backend down, which closes
// admission for the dying session. Neither is followed by an onConnected()
// edge, so each has to drain the latch itself or every later TX intent in that
// test is silently refused and reads as a product bug.
void testInjectionReopensAdmission()
{
    {
        Fixture f;
        check(!TxOperationIntegrationTestAccess::txSessionClosing(f.radio),
              "setBackendForTest reopens admission after tearing the old backend down");
        f.radio.disconnectFromRadio();
        check(TxOperationIntegrationTestAccess::txSessionClosing(f.radio),
              "disconnect closes admission for the dying session");
        auto replacement = std::make_unique<RecordingBackend>(f.commands);
        replacement->connected = true;
        f.radio.setBackendForTest(std::move(replacement), QStringLiteral("replacement"));
        check(!TxOperationIntegrationTestAccess::txSessionClosing(f.radio),
              "a replacement injected after disconnect reopens admission");
    }
    {
        Fixture f;
        f.radio.disconnectFromRadio();
        check(f.radio.rebuildBackendForTest(QStringLiteral("flex"))
                  && !TxOperationIntegrationTestAccess::txSessionClosing(f.radio),
              "rebuildBackendForTest reopens admission like setBackendForTest");
    }
}
// RFC #7021 latch through the real producers (d274): a client that keeps
// asking to transmit after the time-out is refused every time, and only its
// own off followed by a new on keys again. The refused key's teardown, on
// whichever route the producer uses, is never a release.
void txTimeoutLatchThroughProducers()
{
    const auto drain = [] {
        for (int i = 0; i != 6; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    };
    const auto expire = [&drain](Fixture& f, qint64& now) {
        TxOperationIntegrationTestAccess::radioKeyedEdge(f.radio, true);
        now += 180000;
        TxOperationIntegrationTestAccess::txTimeoutTick(f.radio);
        drain();
        TxOperationIntegrationTestAccess::radioKeyedEdge(f.radio, false);
        drain();
    };
#ifdef HAVE_WEBSOCKETS
    // A refused re-send has armed the refusal barrier and is not deferred
    // behind it; end the barrier as its 1250 ms timer would.
    const auto endBarrier = [&drain](TciServer& server, const char* armed) {
        check(AetherTest::waitFor([&server] {
                  return TxOperationIntegrationTestAccess::tciUnkeyBarrierArmed(server)
                      && !TxOperationIntegrationTestAccess::hasDeferredTciRequest(server);
              }, 1400), armed);
        TxOperationIntegrationTestAccess::endTciUnkeyBarrier(server);
        drain();
        AetherTest::pumpFor(20);
    };
    // Wait for the key state to settle, for at most 1400 ms: long enough to
    // outlast a refusal barrier or a held key-up if one does arm.
    const auto settle = [](Fixture& f, const TciServer& server, bool keyed, const char* label) {
        check(AetherTest::waitFor([&] {
                  return f.radio.isRadioTransmitting() == keyed
                      && (!keyed || f.commands.contains("mox:on"))
                      && !TxOperationIntegrationTestAccess::tciUnkeyBarrierArmed(server)
                      && !TxOperationIntegrationTestAccess::hasDeferredTciRequest(server);
              }, 1400), label);
    };
    {
        Fixture f;
        TciClient socket;
        TciServer server(&f.radio);
        TxOperationIntegrationTestAccess::addTciClient(server, socket, f.radio);
        qint64 now = 1000000;
        TxOperationIntegrationTestAccess::txTimeoutClock(f.radio, &now);
        TxOperationIntegrationTestAccess::tciRequest(server, socket, true);
        drain();
        check(f.commands.contains("mox:on"), "TOT/TCI: the client keys through TciServer");
        expire(f, now);
        check(f.radio.txTimeoutLatched(), "TOT/TCI: the expiry latches while the client holds trx true");
        bool allRefused = true;
        for (int i = 0; i != 5; ++i) {
            f.commands.clear();
            TxOperationIntegrationTestAccess::tciRequest(server, socket, true);
            drain();
            TxOperationIntegrationTestAccess::endTciUnkeyBarrier(server);
            drain();
            allRefused = allRefused && !f.commands.contains("mox:on") && f.radio.txTimeoutLatched();
        }
        check(allRefused, "TOT/TCI: every re-sent trx true after the expiry is refused (d274)");
        TxOperationIntegrationTestAccess::tciRequest(server, socket, false);
        drain();
        check(!f.radio.txTimeoutLatched(), "TOT/TCI: the client's trx false releases the latch");
        f.commands.clear();
        TxOperationIntegrationTestAccess::endTciUnkeyBarrier(server);
        TxOperationIntegrationTestAccess::tciRequest(server, socket, true);
        drain();
        TxOperationIntegrationTestAccess::endTciUnkeyBarrier(server);
        drain();
        check(f.commands.contains("mox:on"), "TOT/TCI: a new trx true after the release keys again");
        TxOperationIntegrationTestAccess::tciRequest(server, socket, false);
        drain();
    }
    {
        // d276: through the native IO path, with TciServer's real 1250 ms
        // refusal barrier. Re-sends outpace the barrier, so one is still
        // deferred when the off arrives; the off must release the latch and
        // the deferred on must never key. Later barriers end through
        // endTciUnkeyBarrier(), as their timers would.
        Fixture f;
        TciClient socket;
        TciServer server(&f.radio);
        TxOperationIntegrationTestAccess::addNativeTciClient(server, socket, f.radio);
        qint64 now = 1000000;
        TxOperationIntegrationTestAccess::txTimeoutClock(f.radio, &now);
        const auto send = [&](const char* text) {
            TxOperationIntegrationTestAccess::nativeTciText(server, socket, QString::fromLatin1(text));
            drain();
            AetherTest::pumpFor(20);
        };
        send("trx:0,true;");
        check(f.commands.contains("mox:on"), "TOT/TCI native: the client keys through the IO path");
        expire(f, now);
        f.commands.clear();
        send("trx:0,true;");   // refused; arms the refusal barrier
        send("trx:0,true;");   // deferred behind the barrier
        AetherTest::pumpFor(400);
        send("trx:0,true;");   // still deferred
        check(f.radio.txTimeoutLatched() && !f.commands.contains("mox:on"),
              "TOT/TCI native: re-sends inside the barrier are held");
        send("trx:0,false;");
        check(!f.radio.txTimeoutLatched(),
              "TOT/TCI native: an off while a re-send is still deferred releases the latch (d276)");
        AetherTest::pumpFor(1400);   // the barrier ends and drains
        check(!f.commands.contains("mox:on"),
              "TOT/TCI native: the deferred re-send never keys after the off");
        send("trx:0,true;");
        settle(f, server, true, "TOT/TCI native: a new trx true after the off settles keyed");
        check(f.commands.contains("mox:on"), "TOT/TCI native: a new trx true after the off keys");
        send("trx:0,false;");
        settle(f, server, false, "TOT/TCI native: its trx false settles unkeyed, no barrier");

        // The d276 sequence: the last re-send was refused and retired, and the
        // barrier has ended, before the off arrives. The IO path carries no
        // request for an off, so only the client's producer can release it.
        send("trx:0,true;");
        expire(f, now);
        f.commands.clear();
        send("trx:0,true;");
        endBarrier(server, "TOT/TCI native: the first answered re-send arms the barrier, nothing deferred");
        send("trx:0,true;");
        endBarrier(server, "TOT/TCI native: the second answered re-send arms the barrier, nothing deferred");
        check(f.radio.txTimeoutLatched() && !f.commands.contains("mox:on"),
              "TOT/TCI native: each answered re-send is refused");
        send("trx:0,false;");
        check(!f.radio.txTimeoutLatched(),
              "TOT/TCI native: an off after the last re-send was answered releases the latch (d276)");
        settle(f, server, false, "TOT/TCI native: the released latch settles unkeyed, no barrier");
        send("trx:0,true;");
        settle(f, server, true, "TOT/TCI native: the next trx true settles keyed");
        check(f.commands.contains("mox:on"), "TOT/TCI native: and the next trx true keys");
        send("trx:0,false;");
    }
    {
        // oz457 on HL2 (4 of 11 expiries re-keyed): a repeat trx true captured
        // on the I/O path just before the stop is invalidated by it, refused
        // before admission and retired through retireTrxRequest(). That
        // teardown is not a release, so the client's next repeat is refused.
        Fixture f;
        TciClient socket;
        TciServer server(&f.radio);
        TxOperationIntegrationTestAccess::addNativeTciClient(server, socket, f.radio);
        qint64 now = 1000000;
        TxOperationIntegrationTestAccess::txTimeoutClock(f.radio, &now);
        const auto send = [&](const char* text) {
            TxOperationIntegrationTestAccess::nativeTciText(server, socket, QString::fromLatin1(text));
            drain();
            AetherTest::pumpFor(20);
        };
        send("trx:0,true;");
        check(f.commands.contains("mox:on"), "TOT/TCI captured: the client keys through the IO path");
        TxOperationIntegrationTestAccess::holdNativeTciText(server, socket);
        TxOperationIntegrationTestAccess::nativeTciText(server, socket, QStringLiteral("trx:0,true;"));
        check(TxOperationIntegrationTestAccess::queuedNativeTciRequest(server, socket).valid(),
              "TOT/TCI captured: the repeat is captured on the IO path, not yet promoted");
        expire(f, now);
        check(f.radio.txTimeoutLatched()
                  && !TxOperationIntegrationTestAccess::queuedNativeTciRequest(server, socket).valid(),
              "TOT/TCI captured: the time-out stop latches and invalidates the captured repeat");
        f.commands.clear();
        TxOperationIntegrationTestAccess::releaseNativeTciText(server, socket, false);
        drain();
        settle(f, server, false,
               "TOT/TCI captured: refused before admission, no barrier and nothing deferred");
        check(f.radio.txTimeoutLatched() && !f.commands.contains("mox:on"),
              "TOT/TCI captured: the stale repeat is refused and its retirement is not a release");
        send("trx:0,true;");
        endBarrier(server, "TOT/TCI captured: the next repeat arms the barrier, nothing deferred");
        check(f.radio.txTimeoutLatched() && !f.commands.contains("mox:on"),
              "TOT/TCI captured: the client's next repeated trx true is still refused");
        send("trx:0,false;");
        check(!f.radio.txTimeoutLatched(), "TOT/TCI captured: the client's trx false releases");
    }
#endif
    {
        Fixture f;
        qint64 now = 1000000;
        TxOperationIntegrationTestAccess::txTimeoutClock(f.radio, &now);
        RigctlProtocol cat(&f.radio);
        (void)cat.handleLine("T 1");
        drain();
        check(f.commands.contains("mox:on"), "TOT/rigctl: the client keys through its producer");
        expire(f, now);
        bool allRefused = f.radio.txTimeoutLatched();
        for (int i = 0; i != 5; ++i) {
            f.commands.clear();
            (void)cat.handleLine("T 1");
            drain();
            allRefused = allRefused && !f.commands.contains("mox:on") && f.radio.txTimeoutLatched();
        }
        check(allRefused, "TOT/rigctl: every re-sent T 1 after the expiry is refused");
        (void)cat.handleLine("T 0");
        drain();
        check(!f.radio.txTimeoutLatched(), "TOT/rigctl: T 0 releases the latch");
        f.commands.clear();
        (void)cat.handleLine("T 1");
        drain();
        check(f.commands.contains("mox:on"), "TOT/rigctl: a new T 1 after the release keys again");
        (void)cat.handleLine("T 0");
        drain();
        // A refused T 1 and its T 0 handled in one turn: the off still releases.
        (void)cat.handleLine("T 1");
        drain();
        expire(f, now);
        (void)cat.handleLine("T 1");
        (void)cat.handleLine("T 0");
        drain();
        check(!f.radio.txTimeoutLatched(), "TOT/rigctl: T 0 queued behind a refused T 1 releases");
        f.commands.clear();
        (void)cat.handleLine("T 1");
        drain();
        check(f.commands.contains("mox:on"), "TOT/rigctl: and the next T 1 keys");
        (void)cat.handleLine("T 0");
        drain();
    }
    {
        Fixture f;
        qint64 now = 1000000;
        TxOperationIntegrationTestAccess::txTimeoutClock(f.radio, &now);
        SmartCatProtocol cat(&f.radio);
        (void)cat.processCommand("TX");
        drain();
        check(f.commands.contains("mox:on"), "TOT/SmartCAT: the client keys through its producer");
        expire(f, now);
        bool allRefused = f.radio.txTimeoutLatched();
        for (int i = 0; i != 5; ++i) {
            f.commands.clear();
            (void)cat.processCommand("TX");
            drain();
            allRefused = allRefused && !f.commands.contains("mox:on") && f.radio.txTimeoutLatched();
        }
        check(allRefused, "TOT/SmartCAT: every re-sent TX after the expiry is refused");
        (void)cat.processCommand("RX");
        drain();
        check(!f.radio.txTimeoutLatched(), "TOT/SmartCAT: RX releases the latch");
        f.commands.clear();
        (void)cat.processCommand("TX");
        drain();
        check(f.commands.contains("mox:on"), "TOT/SmartCAT: a new TX after the release keys again");
        (void)cat.processCommand("RX");
        drain();
        (void)cat.processCommand("TX");
        drain();
        expire(f, now);
        (void)cat.processCommand("TX");   // refused
        (void)cat.processCommand("RX");   // same turn, same request
        drain();
        check(!f.radio.txTimeoutLatched(), "TOT/SmartCAT: RX right after a refused TX releases");
        f.commands.clear();
        (void)cat.processCommand("TX");
        drain();
        check(f.commands.contains("mox:on"), "TOT/SmartCAT: and the next TX keys");
        (void)cat.processCommand("RX");
        drain();
    }
    {
        // CWX is sent text with no off: a CAT client's send_morse during an
        // over must not hold the latch once the expiry stopped it.
        Fixture f;
        qint64 now = 1000000;
        TxOperationIntegrationTestAccess::txTimeoutClock(f.radio, &now);
        RigctlProtocol cat(&f.radio);
        (void)cat.handleLine("\\send_morse CQ CQ");
        drain();
        check(f.commands.filter(QRegularExpression(QStringLiteral("^cwx:(?!abort)"))).size() == 1,
              "TOT/rigctl CWX: send_morse is admitted through the client's producer");
        expire(f, now);
        f.commands.clear();
        const auto desktop = f.radio.localTxController()->capture(TxController::Activity::Mox);
        const bool latched = f.radio.txTimeoutLatched();
        check(!latched && desktop.start() && f.commands.contains("mox:on"),
              "TOT/rigctl CWX: after the expiry, radio idle, local MOX is admitted");
        desktop.stop();
        drain();
    }
}

void protocolProducerLifetimes()
{
    const auto drain = [] {
        // All transports are injected on this thread. Drain the real queued
        // hops (input -> engine -> writer -> completion), not a fake peer.
        for (int i = 0; i != 6; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    };
    QStringList wire;
    RadioConnection connection;
    FlexBackend encoder;
    Fixture f;
    TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, wire);
    TxOperationIntegrationTestAccess::bindTxEncoder(f.radio, encoder);
    f.backend->keyingWriter = [&encoder](bool on, const auto& operation, const auto& completion) {
        encoder.setKeying(on, operation, completion);
    };
    {
        RigctlProtocol abandoned(&f.radio);
        check(abandoned.handleLine("T 1") == "RPRT 0\n", "rigctl accepts a syntactically valid queued PTT request");
    }
    drain();
    check(wire.isEmpty(), "destroying the accepted CAT session fences its not-yet-admitted key-on");
    {
        SmartCatProtocol disconnected(&f.radio);
        (void)disconnected.processCommand("TX");
        disconnected.releasePtt();
        drain();
        check(!wire.contains("xmit 1"), "SmartCAT disconnect fences queued key-on before protocol destruction");
        wire.clear();
    }
    {
        RigctlProtocol first(&f.radio);
        RigctlProtocol second(&f.radio);
        (void)first.handleLine("T 1");
        (void)second.handleLine("T 1");
        drain();
        const auto operation = f.radio.transmitOperation();
        wire.clear();
        (void)first.handleLine("T 0");
        drain();
        check(wire.isEmpty() && operation.permitsDispatch(TxCoordinator::monotonicMs()),
              "one rigctl client's release leaves another client's contribution active");
        (void)first.handleLine("T 0");
        drain();
        check(wire.isEmpty(), "duplicate rigctl release cannot unkey another client");
        (void)second.handleLine("T 0");
        drain();
        check(wire == QStringList{"xmit 0"} && !operation.permitsDispatch(TxCoordinator::monotonicMs()),
              "last rigctl contribution releases once and completes after terminal delivery");
        wire.clear();
        (void)first.handleLine("T 1");
        (void)first.handleLine("T 0");
        drain();
        check(wire == QStringList({"xmit 1", "xmit 0"}),
              "producer-scoped short rigctl on/off retains both normal queued edges");
    }
    drain();
    wire.clear();
    {
        // K5PTB #5659: CatPort::onRigctlDisconnected deletes the protocol, and
        // before this branch the destructor released nothing — a rigctl client
        // that dropped mid-over left the radio keyed. The destructor release is
        // now the only thing that unkeys it, and nothing pinned that: with the
        // release removed every other TX suite still passes and the radio stays
        // keyed here.
        auto dropped = std::make_unique<RigctlProtocol>(&f.radio);
        (void)dropped->handleLine("T 1");
        drain();
        check(wire == QStringList{"xmit 1"} && f.radio.transmitModel().isTransmitting(),
              "rigctl client keys through its own producer");
        wire.clear();
        dropped.reset();  // the disconnect path: protocol destroyed mid-over
        drain();
        check(wire == QStringList{"xmit 0"} && !f.radio.transmitModel().isTransmitting(),
              "a rigctl client dropping mid-over releases its own PTT");
    }
    drain();
    wire.clear();
    {
        SmartCatProtocol remaining(&f.radio);
        {
            SmartCatProtocol departing(&f.radio);
            (void)departing.processCommand("TX");
            (void)remaining.processCommand("TX");
            drain();
            wire.clear();
        }
        drain();
        check(wire.isEmpty() && f.radio.transmitOperation().permitsDispatch(TxCoordinator::monotonicMs()),
              "SmartCAT session teardown cannot release the remaining client's PTT");
        (void)remaining.processCommand("RX");
        drain();
        check(wire == QStringList{"xmit 0"}, "SmartCAT release uses its own captured request");
    }
    drain();
}

void producerNormalTails()
{
    Fixture f;
    QObject owner;
    const TxCoordinator::Producer producer = f.radio.registerTxProducer(&owner);
    const TxCoordinator::Request first = producer.request();
    TransmitModel::PttRelease tail;
    f.radio.transmitModel().setPttOffHook([&tail](TransmitModel::PttRelease release) {
        tail = std::move(release);
    });
    check(f.radio.requestProducerPttOn(first, TransmitModel::PttSource::TciHardware),
          "scoped hardware PTT uses the normal preflight");
    const TxCoordinator::Context firstMedia = f.radio.captureTxMedia(first);
    f.radio.requestProducerPttOff(first, TransmitModel::PttSource::TciHardware);
    f.radio.requestProducerPttOff(first, TransmitModel::PttSource::TciHardware);
    check(tail.current() && firstMedia.permitsDispatch(TxCoordinator::monotonicMs())
              && f.commands == QStringList{"mox:on"},
          "scoped normal release retains media through one delayed tail");
    const TransmitModel::PttRelease staleTail = tail;
    const TxCoordinator::Request second = producer.request();
    check(f.radio.requestProducerPttOn(second, TransmitModel::PttSource::TciHardware),
          "fresh scoped request supersedes an in-flight normal tail");
    const TxCoordinator::Context secondMedia = f.radio.captureTxMedia(second);
    staleTail.release();
    check(!staleTail.current() && !firstMedia.permitsDispatch(TxCoordinator::monotonicMs())
              && secondMedia.permitsDispatch(TxCoordinator::monotonicMs())
              && f.commands == QStringList({"mox:on", "mox:on"}),
          "superseded tail retires only its original producer intent");
    f.radio.requestProducerPttOff(second, TransmitModel::PttSource::TciHardware);
    tail.release();
    tail.release();
    check(f.commands == QStringList({"mox:on", "mox:on", "mox:off"})
              && !secondMedia.permitsDispatch(TxCoordinator::monotonicMs()),
          "scoped tail completes exactly once and ends its media authority");

    const TxCoordinator::Request third = producer.request();
    const TxCoordinator::Request fourth = producer.request();
    check(f.radio.requestProducerPttOn(third, TransmitModel::PttSource::TciHardware)
              && f.radio.setProducerTransmit(fourth, true), "compatible contributors can overlap");
    f.commands.clear();
    f.radio.abortProducerPtt(third, TransmitModel::PttSource::TciHardware);
    f.radio.abortProducerPtt(third, TransmitModel::PttSource::TciHardware);
    check(f.commands.isEmpty()
              && f.radio.captureTxMedia(fourth).permitsDispatch(TxCoordinator::monotonicMs()),
          "teardown and late-edge retries cannot unkey another contributor");
    f.radio.setProducerTransmit(fourth, false);
}

// RADE holds the PTT-off hook for its end-of-over; a lost client must not wait
// for it (RFC #8112). A key retired while the client is live still does.
void lostTciClientSkipsPttOffHook()
{
    Fixture f;
    TciClient socket;
    TciServer server(&f.radio);
    TxOperationIntegrationTestAccess::addTciClient(server, socket, f.radio);
    int held = 0;
    TransmitModel::PttRelease tail;
    f.radio.transmitModel().setPttOffHook([&](TransmitModel::PttRelease release) {
        ++held;
        tail = std::move(release);
    });
    TxOperationIntegrationTestAccess::tciRequest(server, socket, true);
    QCoreApplication::processEvents();
    check(f.commands == QStringList{"mox:on"}, "TCI lost client: the client keys");
    // A repeated trx true that was already queued when the socket closed.
    socket.lifetime->live.store(false, std::memory_order_release);
    TxOperationIntegrationTestAccess::tciRequest(server, socket, true);
    check(held == 0 && f.commands == QStringList({"mox:on", "mox:off"}),
          "TCI lost client: a queued repeat unkeys at once, without the PTT-off hook");
    QCoreApplication::processEvents();

    Fixture g;
    TciClient other;
    TciServer second(&g.radio);
    TxOperationIntegrationTestAccess::addTciClient(second, other, g.radio);
    held = 0;
    g.radio.transmitModel().setPttOffHook([&](TransmitModel::PttRelease release) {
        ++held;
        tail = std::move(release);
    });
    TxOperationIntegrationTestAccess::tciRequest(second, other, true);
    QCoreApplication::processEvents();
    TxOperationIntegrationTestAccess::retireTciRequest(second, other);
    check(held == 1 && g.commands == QStringList{"mox:on"},
          "TCI live client: retiring its key still goes through the PTT-off hook");
    tail.release();
    QCoreApplication::processEvents();
}

void producerCwxQueue()
{
    Fixture f;
    const TxCoordinator::Producer producer = f.radio.registerTxProducer();
    const TxCoordinator::Request request = producer.request();
    TxCoordinator::Operation queued;
    TxCoordinator::Completion completion;
    f.backend->cwTextQueueWriter = [&](bool, const auto& operation, const auto& done) {
        queued = operation;
        completion = done;
    };
    check(f.radio.requestProducerCwx(request, QStringLiteral("TEST"))
              && queued.permitsDispatch(TxCoordinator::monotonicMs()),
          "scoped CW text retains its original producer through queued handoff");
    const qsizetype before = f.commands.size();
    const TxCoordinator::Request competitor = f.radio.registerTxProducer().request();
    check(!f.radio.requestProducerCwx(competitor, QStringLiteral("OTHER"))
              && !competitor.valid() && f.commands.size() == before,
          "another CW producer cannot replace or append to a live queue");
    completion.finish();
    check(!queued.permitsDispatch(TxCoordinator::monotonicMs()),
          "scoped CW handoff completes only after its terminal writer returns");
    f.radio.abortProducerCwx(request);
    const qsizetype stopped = f.commands.size();
    f.radio.abortProducerCwx(request);
    check(f.commands.last() == QStringLiteral("cwx:abort") && f.commands.size() == stopped,
          "scoped CW tail abort is available after local handoff and idempotent");
    const TxCoordinator::Request fresh = producer.request();
    check(f.radio.requestProducerCwx(fresh, QStringLiteral("NEXT")), "fresh CW input can start a new batch");
    const qsizetype replacement = f.commands.size();
    f.radio.abortProducerCwx(request);
    check(f.commands.size() == replacement && queued.permitsDispatch(TxCoordinator::monotonicMs()),
          "old CW abort cannot consume a replacement producer request");
    producer.invalidate();
    check(!queued.permitsDispatch(TxCoordinator::monotonicMs()),
          "producer teardown immediately fences queued CW before owner-thread cleanup");
    completion.finish();
}

void practiceCwxStaysOffTheAir()
{
    Fixture f;
    f.radio.cwxModel().setPracticeMode(true);
    const TxCoordinator::Request request = f.radio.registerTxProducer().request();
    QStringList played;
    QObject::connect(&f.radio.cwxModel(), &CwxModel::transmissionRequested,
                     [&](const QString& text, int) { played << text; });
    const qsizetype before = f.commands.size();
    int admitted = 0;
    check(f.radio.requestProducerCwx(request, QStringLiteral("TEST"), [&] { ++admitted; }),
          "practice reports a producer's CW text as handled");
    check(admitted == 1 && played == QStringList{QStringLiteral("TEST")},
          "practice runs the admitted callback once and plays the text locally");
    check(f.commands.size() == before,
          "practice sends no radio command and takes no TX activity through a producer");
    check(!f.radio.requestProducerCwx(request, {}, {}, 1) && f.commands.size() == before,
          "practice refuses a macro with no local text instead of asking the radio to send it");
    f.radio.cwxModel().setPracticeMode(false);
    check(f.radio.requestProducerCwx(request, QStringLiteral("LIVE")) && f.commands.size() > before,
          "leaving practice restores normal producer dispatch");
}

void nativeCwxUsesOperatorProducer()
{
    Fixture f;
    TxCoordinator::Operation queued;
    TxCoordinator::Completion completion;
    f.backend->cwTextQueueWriter = [&](bool, const auto& operation, const auto& done) {
        queued = operation;
        completion = done;
    };
    const auto controller = f.radio.localTxController();
    f.radio.cwxModel().send(QStringLiteral("CQ"));
    check(controller->hasWork() && queued.permitsDispatch(TxCoordinator::monotonicMs()),
          "native CW text is captured by the shared operator producer before backend queues");
    controller->invalidate();
    check(f.commands.contains("cwx:abort") && !queued.permitsDispatch(TxCoordinator::monotonicMs()),
          "operator producer teardown also fences native CW text and aborts its own queue");
    completion.finish();
}

void cwQueueDoesNotOwnManualPtt()
{
    for (const bool scoped : {false, true}) {
        Fixture f;
        const auto controller = std::make_shared<TxController>(&f.radio);
        const TxController::Input hold = controller->capture(TxController::Activity::Mox);
        if (scoped) {
            check(hold.start(), "scoped MOX is admitted before queued CW");
        } else {
            f.radio.setTransmit(true);
        }
        TxCoordinator::Operation text;
        TxCoordinator::Completion pending;
        f.backend->cwTextQueueWriter = [&](bool, const auto& operation, const auto& completion) {
            text = operation;
            pending = completion;
        };
        const TxCoordinator::Request cw = f.radio.registerTxProducer().request();
        check(f.radio.requestProducerCwx(cw, QStringLiteral("CQ")), "independent CW text queues over manual MOX");
        f.commands.clear();
        if (scoped) {
            hold.stop();
        } else {
            f.radio.setTransmit(false);
        }
        check(f.commands.contains("mox:off") && text.permitsDispatch(TxCoordinator::monotonicMs()),
              "pending CW text cannot swallow manual MOX release or lose its own queue authority");
        pending.finish();
        check(!text.permitsDispatch(TxCoordinator::monotonicMs()), "CW handoff drains without leaving a manual PTT intent");
    }
    Fixture f;
    f.radio.setTransmit(true);
    const auto controller = std::make_shared<TxController>(&f.radio);
    const TxController::Input hold = controller->capture(TxController::Activity::Mox);
    check(hold.start(), "scoped MOX joins legacy operator MOX");
    f.commands.clear();
    f.radio.setTransmit(false);
    check(f.commands.isEmpty() && hold.valid(), "ordinary legacy MOX release preserves another producer's hold");
    hold.stop();
    check(f.commands.contains("mox:off"), "last scoped MOX release reaches the backend");
}

void protocolCwxLifetimes()
{
    const auto drain = [] {
        for (int i = 0; i != 6; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    };
    QStringList wire;
    RadioConnection connection;
    Fixture f;
    TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, wire);
    {
        RigctlProtocol abandoned(&f.radio);
        check(abandoned.handleLine("b CQ") == "RPRT 0\n", "rigctl queues syntactically valid scoped Morse input");
    }
    drain();
    check(wire.filter("cwx send").isEmpty(), "CAT lifetime ends before queued Morse can be admitted");
    {
        SmartCatProtocol owner(&f.radio);
        RigctlProtocol unrelated(&f.radio);
        (void)owner.processCommand("KY CQ");
        drain();
        check(wire.filter("cwx send").size() == 1, "SmartCAT sends through the production scoped CW route");
        wire.clear();
        (void)unrelated.handleLine("\\stop_morse");
        drain();
        check(wire.isEmpty(), "another CAT client's stop_morse cannot clear the active producer's queue");
        owner.releasePtt();
        drain();
        check(wire.contains("cwx clear"), "SmartCAT disconnect aborts only its original CW queue");
    }
    drain();
}

void producerTuneAndAtu()
{
    {
        // A TCI client, a MIDI toggle or the SWR sweep stops TUNE with no
        // route. The backend's one tune latch drops every producer's carrier,
        // so the producer's contribution must end with it; otherwise the next
        // TUNE from anywhere but that producer is refused without a word.
        Fixture f;
        const TxCoordinator::Producer applet = f.radio.registerTxProducer();
        const TxCoordinator::Request owner = applet.request();
        check(f.radio.requestProducerTune(owner, true) && f.commands.contains("tune:on"),
              "fixture: a producer (the TX applet's path) starts TUNE");
        f.commands.clear();
        f.radio.transmitModel().stopTune();
        check(f.commands.contains("tune:off") && !f.radio.transmitModel().isTuning(),
              "an unrouted stop ends a producer's TUNE");
        check((TxOperationIntegrationTestAccess::activeTxActivities(f.radio)
               & static_cast<unsigned>(TxCoordinator::Activity::Tune)) == 0,
              "an unrouted stop leaves no TUNE contribution behind");
        // The applet's next press re-captures only if its Request went invalid;
        // reused, it would hand back the retired intent and never key again.
        check(!owner.valid(), "a Request whose TUNE was retired behind it is spent");
        f.commands.clear();
        f.radio.transmitModel().startTune();
        check(f.commands.contains("tune:on") && f.radio.transmitModel().isTuning(),
              "TUNE starts again after another caller stopped a producer's TUNE");
        f.radio.transmitModel().stopTune();
        f.commands.clear();
        f.radio.requestProducerTune(owner, false);
        check(!f.commands.contains("tune:off"),
              "the original producer's late release writes nothing");
        f.commands.clear();
        const TxCoordinator::Request fresh = applet.request();
        check(f.radio.requestProducerTune(fresh, true) && f.commands.contains("tune:on"),
              "the same producer starts TUNE again with a fresh request");
        f.radio.requestProducerTune(fresh, false);
    }
    {
        Fixture f;
        const TxCoordinator::Request request = f.radio.registerTxProducer().request();
        const TxCoordinator::Request competitor = f.radio.registerTxProducer().request();
        QObject::connect(&f.radio.transmitModel(), &TransmitModel::tuneChanged, &f.radio, [&](bool on) {
            if (on) {
                f.radio.requestProducerTune(competitor, true);
                f.radio.requestProducerTune(competitor, false);
            }
        });
        check(f.radio.requestProducerTune(request, true) && f.commands.contains("tune:on"),
              "a reentrant refused producer cannot invalidate another producer's TUNE start");
        f.radio.requestProducerTune(request, false);
    }
    for (const bool tuner : {false, true}) {
        Fixture f;
        const TxCoordinator::Producer producer = f.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        TxCoordinator::Operation queued;
        TxCoordinator::Completion completion;
        const RecordingBackend::Writer writer = [&](bool on, const auto& operation, const auto& done) {
            if (on) {
                queued = operation;
            } else {
                completion = done;
            }
        };
        f.backend->tuneWriter = writer;
        f.backend->atuWriter = writer;
        const auto drive = [&](bool on) {
            return tuner ? f.radio.requestProducerAtu(request, on)
                         : f.radio.requestProducerTune(request, on, true);
        };
        check(drive(true) && queued.permitsDispatch(TxCoordinator::monotonicMs()),
              "producer TUNE/ATU uses the typed engine route and original request");
        const qsizetype before = f.commands.size();
        const TxCoordinator::Request competitor = f.radio.registerTxProducer().request();
        check(!(tuner ? f.radio.requestProducerAtu(competitor, true)
                      : f.radio.requestProducerTune(competitor, true))
                  && !competitor.valid() && f.commands.size() == before,
              "another producer cannot replace a live singleton TUNE/ATU context");
        f.radio.setProducerTransmit(request, false);
        f.radio.abortProducerPtt(request, TransmitModel::PttSource::Mox);
        check(f.commands.size() == before && request.valid(),
              "a PTT release cannot consume a different activity's request");
        check(drive(false) && queued.permitsDispatch(TxCoordinator::monotonicMs()),
              "scoped TUNE/ATU keeps a short queued pulse alive through its own cleanup");
        const qsizetype released = f.commands.size();
        drive(false);
        check(f.commands.size() == released, "duplicate scoped TUNE/ATU release cannot write twice");
        completion.finish();
        check(!queued.permitsDispatch(TxCoordinator::monotonicMs()),
              "TUNE/ATU queue consumption ends only its original contribution");
    }
    {
        Fixture f;
        const TxCoordinator::Request request = f.radio.registerTxProducer().request();
        f.radio.requestProducerAtu(request, true);
        const TxCoordinator::Operation operation = f.radio.transmitOperation();
        TransmitDelta delta;
        delta.atuStatusRaw = QStringLiteral("TUNE_SUCCESSFUL");
        TxOperationIntegrationTestAccess::transmitDelta(f.radio, delta);
        check(!operation.permitsDispatch(TxCoordinator::monotonicMs()),
              "ATU terminal readback retires its original scoped contribution");
    }
    {
        Fixture f;
        const TxCoordinator::Request request = f.radio.registerTxProducer().request();
        f.radio.transmitModel().setPttPreflight([](TransmitModel::PttSource) {
            return QStringLiteral("test refusal");
        });
        check(!f.radio.requestProducerTune(request, true) && !request.valid() && f.commands.isEmpty(),
              "scoped TUNE preflight refusal closes input without dispatching or changing authority");
    }
}

#ifdef HAVE_WEBSOCKETS
struct DaxTciFixture {
    static constexpr quint32 kStream = 0x4a000001;
    QStringList wire;
    RadioConnection identity;
    FlexBackend audioEncoder;
    Fixture f{false};
    TciClient client;
    TciServer server{&f.radio};

    explicit DaxTciFixture(bool selected = true, const QString& mode = QStringLiteral("DIGU"),
                           bool activated = true, bool holdText = false, bool withStream = true)
    {
        f.backend->caps.hasDaxStreams = true;
        f.backend->caps.hasMultiClientSessions = true;
        f.backend->caps.audioStreamControl = audioEncoder.capabilities().audioStreamControl;
        f.backend->audioWriter = [this](const AudioStreamRequest& request, const AudioStreamCompletion& completion) {
            return audioEncoder.requestAudioStream(request, completion);
        };
        TxOperationIntegrationTestAccess::injectTcp(f.radio, identity, wire);
        TxOperationIntegrationTestAccess::bindAudioEncoder(f.radio, audioEncoder);
        TxOperationIntegrationTestAccess::bindTciOwnershipIdentity(f.radio, &identity);
        applyFlexSliceStatus(f.radio, 0, {
            {QStringLiteral("in_use"), QStringLiteral("1")},
            {QStringLiteral("client_handle"), QStringLiteral("0x12345678")}});
        SliceDelta sliceState;
        sliceState.inUse = true;
        sliceState.active = true;
        sliceState.txSlice = true;
        sliceState.mode = mode;
        sliceState.frequency = 14.2;
        sliceState.panId = QStringLiteral("0x40000000");
        if (SliceModel* slice = f.radio.slice(0)) { slice->applyChanges(sliceState); }
        if (withStream) { stream(selected); }
        TxOperationIntegrationTestAccess::addNativeTciClient(
            server, client, f.radio, activated, holdText);
        check(f.radio.slice(0) && f.radio.sliceOwnedByUs(0)
            && f.radio.daxTxStreamReady() == (withStream && selected),
              "TCI DAX fixture supplies confirmed local slice and synthetic stream status");
        f.commands.clear();
        wire.clear();
    }

    void stream(bool selected, quint32 id = kStream, quint32 owner = 0x12345678)
    {
        DaxTxStreamDelta delta;
        delta.streamId = id;
        delta.clientHandle = owner;
        delta.tx = selected;
        TxOperationIntegrationTestAccess::observeTciDaxStream(f.radio, delta);
    }
    void mode(const QString& value)
    {
        SliceDelta delta;
        delta.mode = value;
        if (SliceModel* slice = f.radio.slice(0)) { slice->applyChanges(delta); }
    }
    void txSlice(bool selected)
    {
        SliceDelta delta;
        delta.txSlice = selected;
        if (SliceModel* slice = f.radio.slice(0)) { slice->applyChanges(delta); }
    }
    void text(const QString& message)
    { TxOperationIntegrationTestAccess::nativeTciText(server, client, message); }
    void interlock(const QString& state)
    {
        FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), {
            {QStringLiteral("state"), state},
            {QStringLiteral("tx_client_handle"), QStringLiteral("0x12345678")}});
    }
};

void tciCreatesOnlyAnAbsentDaxStream()
{
    for (const bool selected : {false, true}) {
        for (const bool statusFirst : {false, true}) {
            DaxTciFixture f(true, QStringLiteral("USB"), true, false, false);
            QStringList notices;
            QObject::connect(&f.f.radio, &RadioModel::interlockNotificationRequested, &f.f.radio,
                [&](const QString& message, const QString&, const QString&) { notices << message; });
            const DaxTxAudioPermit absent = f.f.radio.daxTxAudioPermit();
            check(absent.allowsStreamCreation() && !absent.permits() && !absent.permitsStream(0),
                "an absent-stream snapshot permits allocation but cannot carry media");
            f.text(QStringLiteral("trx:0,true,tci;"));
            const auto create = TxOperationIntegrationTestAccess::takeDaxCreateReply(f.f.radio);
            check(create && f.wire.count(QStringLiteral("stream create type=dax_tx")) == 1
                && TxOperationIntegrationTestAccess::hasDeferredTciRequest(f.server)
                && !f.f.commands.contains(QStringLiteral("mox:on")),
                "the original TCI audio input creates exactly one missing stream before keying");
            f.text(QStringLiteral("trx:0,true,tci;"));
            check(f.wire.count(QStringLiteral("stream create type=dax_tx")) == 1,
                "repeated on during allocation does not duplicate creation");
            if (statusFirst) { f.stream(selected); }
            else if (create) { create(0, QStringLiteral("0x4a000001")); }
            check(!f.f.commands.contains(QStringLiteral("mox:on")),
                "neither stream allocation nor status alone authorizes TCI keying");
            if (statusFirst && create) { create(0, QStringLiteral("0x4a000001")); }
            else { f.stream(selected); }
            check(f.f.commands.contains(QStringLiteral("mox:on")) == selected
                && !TxOperationIntegrationTestAccess::hasDeferredTciRequest(f.server),
                "both ACK/status orders resume only an originally selected stream");
            check(!absent.allowsStreamCreation()
                && std::none_of(f.wire.cbegin(), f.wire.cend(), [](const QString& command) {
                    return command.startsWith(QStringLiteral("stream set "));
                }), "creation retires its input snapshot and never takes selection automatically");
            check(TxOperationIntegrationTestAccess::tciClientRequest(f.server, f.client).valid() == selected,
                "a deselected creation retires its original TCI request");
            std::printf("    %s, %s: notices=%lld\n", selected ? "selected" : "deselected",
                        statusFirst ? "status first" : "ACK first", static_cast<long long>(notices.size()));
            check(selected ? notices.isEmpty()
                           : notices.size() == 1 && notices.front().startsWith(QLatin1String("TCI"))
                                 && notices.front().contains(QLatin1String("DAX TX stream")),
                  selected ? "a stream created selected raises no refusal notice"
                  : statusFirst ? "a stream created deselected says why when its status beats the ACK (#4640)"
                                : "a stream created deselected says why when its ACK comes first (#4640)");
        }
    }
    DaxTciFixture existing(false);
    QStringList refusalNotices;
    QObject::connect(&existing.f.radio, &RadioModel::interlockNotificationRequested, &existing.f.radio,
        [&](const QString& message, const QString&, const QString&) { refusalNotices << message; });
    existing.text(QStringLiteral("trx:0,true,tci;"));
    check(existing.wire.isEmpty() && !existing.f.commands.contains(QStringLiteral("mox:on")),
        "a confirmed deselected stream is refused without creation or selection");
    std::printf("    TCI refusal notices=%lld \"%s\"\n", static_cast<long long>(refusalNotices.size()),
                refusalNotices.isEmpty() ? "" : qPrintable(refusalNotices.front()));
    check(refusalNotices.size() == 1 && refusalNotices.front().startsWith(QLatin1String("TCI"))
          && refusalNotices.front().contains(QLatin1String("DAX TX stream")),
        "that TCI refusal tells the operator the DAX TX stream is not selected (#4640)");
    DaxTciFixture invalid(true, QStringLiteral("DIGU"), true, false, false);
    invalid.text(QStringLiteral("trx:999,true,tci;"));
    check(invalid.wire.isEmpty() && !invalid.f.commands.contains(QStringLiteral("mox:on")),
        "an invalid receiver cannot allocate a stream as a side effect of refused PTT");
    DaxTciFixture released(true, QStringLiteral("DIGU"), true, false, false);
    released.text(QStringLiteral("trx:0,true,tci;"));
    const auto create = TxOperationIntegrationTestAccess::takeDaxCreateReply(released.f.radio);
    const TxCoordinator::Request original =
        TxOperationIntegrationTestAccess::tciClientRequest(released.server, released.client);
    released.stream(false);
    released.stream(true);
    if (create) { create(0, QStringLiteral("0x4a000001")); }
    check(!original.valid() && !released.f.commands.contains(QStringLiteral("mox:on")),
        "a deselected status before ACK permanently retires that input even if selection returns");
}

QStringList* g_daxRefusalLines = nullptr;
QtMessageHandler g_daxRefusalForward = nullptr;
void captureDaxRefusalLine(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (g_daxRefusalLines && qstrcmp(context.category, "aether.dax") == 0
        && message.contains(QLatin1String("DAX-audio key-up refused"))) {
        *g_daxRefusalLines << message;
    } else if (g_daxRefusalForward) {
        g_daxRefusalForward(type, context, message);
    }
}

// A client retrying a refused key-up in a loop logs one line per notice.
void tciDeselectedRefusalLogsPerNotice()
{
    constexpr qsizetype kRetries = 20;
    DaxTciFixture f(false);
    QStringList notices;
    QStringList replies;
    QStringList lines;
    QObject::connect(&f.f.radio, &RadioModel::interlockNotificationRequested, &f.f.radio,
        [&](const QString& message, const QString&, const QString&) { notices << message; });
    f.client.textSink = [&](const QString& message) {
        replies << message;
        return static_cast<qint64>(message.size());
    };
    g_daxRefusalLines = &lines;
    g_daxRefusalForward = qInstallMessageHandler(captureDaxRefusalLine);
    for (qsizetype i = 0; i < kRetries; ++i) { f.text(QStringLiteral("trx:0,true,tci;")); }
    qInstallMessageHandler(g_daxRefusalForward);
    g_daxRefusalForward = nullptr;
    g_daxRefusalLines = nullptr;
    f.client.textSink = {};
    std::printf("    %lld retries: refusals=%lld notices=%lld log lines=%lld\n",
                static_cast<long long>(kRetries),
                static_cast<long long>(replies.count(QStringLiteral("trx:0,false;"))),
                static_cast<long long>(notices.size()), static_cast<long long>(lines.size()));
    check(f.wire.isEmpty() && !f.f.commands.contains(QStringLiteral("mox:on"))
          && replies.count(QStringLiteral("trx:0,false;")) == kRetries,
        "every retry is still refused with trx:0,false and no radio command");
    check(!notices.isEmpty() && lines.size() == notices.size() && lines.size() < kRetries,
        "a retry loop logs one refusal line per notice, not one per request");
}

QStringList* g_txChainWarnings = nullptr;
QStringList* g_txChainInfos = nullptr;
QtMessageHandler g_txChainForward = nullptr;
void captureTxChainLine(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    const bool ours = qstrcmp(context.category, "aether.dax") == 0 || qstrcmp(context.category, "aether.cat") == 0;
    if (ours && type == QtWarningMsg && g_txChainWarnings) { *g_txChainWarnings << message; }
    else if (ours && type == QtInfoMsg && g_txChainInfos) { *g_txChainInfos << message; }
    else if (g_txChainForward) { g_txChainForward(type, context, message); }
}

// The refusal already warns once (#7646). The audio a client goes on sending
// after it is counted, and must not add a second warning for the same refusal.
void tciRefusedKeyUpAudioAddsNoSecondWarning()
{
    constexpr int kFrames = 50;
    DaxTciFixture f(false);
    TciAudioHeader header{};
    header.sampleRate = 48000;
    header.format = 3;
    header.length = 8;
    header.type = 2;
    header.channels = 2;
    QByteArray frame(reinterpret_cast<const char*>(&header), sizeof(header));
    frame.append(QByteArray(8 * static_cast<int>(sizeof(float)), '\0'));
    QStringList warnings;
    QStringList infos;
    g_txChainWarnings = &warnings;
    g_txChainInfos = &infos;
    g_txChainForward = qInstallMessageHandler(captureTxChainLine);
    // aether.cat shows warnings only by default; let its info line through.
    QLoggingCategory::setFilterRules(QStringLiteral("aether.cat.info=true"));
    f.text(QStringLiteral("trx:0,true,tci;"));
    for (int i = 0; i < kFrames; ++i) {
        TxOperationIntegrationTestAccess::tciReceiveBinary(f.server, f.client.id(), frame);
    }
    QLoggingCategory::setFilterRules(QString());
    qInstallMessageHandler(g_txChainForward);
    g_txChainForward = nullptr;
    g_txChainWarnings = g_txChainInfos = nullptr;
    const QJsonObject txAudio = TxOperationIntegrationTestAccess::tciTxAudio(f.server);
    std::printf("    refused key-up then %d frames: warnings=%lld infos=%lld not_tx_client=%d\n", kFrames,
                static_cast<long long>(warnings.size()), static_cast<long long>(infos.size()),
                txAudio.value("dropped").toObject().value("not_tx_client").toInt());
    for (const QString& line : warnings) { std::printf("      warning: %s\n", qPrintable(line)); }
    check(txAudio.value("dropped").toObject().value("not_tx_client").toInt() == kFrames
          && txAudio.value("frames_forwarded").toInt() == 0,
          "audio sent after a refused key-up is counted as not_tx_client");
    check(warnings.size() == 1 && warnings.front().contains(QLatin1String("DAX-audio key-up refused")),
          "the refusal is the only warning: the dropped audio adds none");
    check(infos.size() == 1 && infos.front().contains(QLatin1String("reason=not_tx_client")),
          "the dropped audio logs one informational line for the episode");
}

void tciDaxCreationKeepsOriginalRequest()
{
    for (int interruption = 0; interruption < 7; ++interruption) {
        DaxTciFixture f(true, QStringLiteral("DIGU"), true, false, false);
        f.text(QStringLiteral("trx:0,true,tci;"));
        const TxCoordinator::Request original =
            TxOperationIntegrationTestAccess::tciClientRequest(f.server, f.client);
        const auto create = TxOperationIntegrationTestAccess::takeDaxCreateReply(f.f.radio);
        check(create && original.valid(), "allocation retains the original unadmitted TCI input");
        if (interruption == 0) { f.text(QStringLiteral("trx:0,false;")); }
        else if (interruption == 1) {
            TxOperationIntegrationTestAccess::disconnectTciClient(f.server, f.client);
        } else if (interruption == 2) {
            if (create) { create(1, QStringLiteral("refused")); }
        } else if (interruption == 3) {
            if (create) { create(0, QStringLiteral("0x4a000001")); }
            f.stream(true, DaxTciFixture::kStream, 0x87654321);
        } else if (interruption == 4) {
            check(AetherTest::waitFor([&original] { return !original.valid(); }, 4000),
                "unconfirmed stream preparation retires its input within a bounded deadline");
        } else if (interruption == 5) {
            TxOperationIntegrationTestAccess::disconnect(f.f.radio);
        } else {
            applyFlexSliceStatus(f.f.radio, 0, {}, true);
        }
        if (interruption != 2 && interruption != 3 && create) {
            create(0, QStringLiteral("0x4a000001"));
        }
        f.stream(true);
        TxOperationIntegrationTestAccess::drainTciRoute(f.server);
        check(!original.valid() && !f.f.commands.contains(QStringLiteral("mox:on")),
            "off, disconnect, refusal, foreign identity, timeout or slice retirement cannot revive the original input");
        if (interruption != 1 && interruption != 5 && interruption != 6) {
            f.text(QStringLiteral("trx:0,true,tci;"));
            check(f.f.commands.contains(QStringLiteral("mox:on")),
                "a later explicit input can use a fresh confirmed route after failed preparation");
        }
    }
    DaxTciFixture queued(true, QStringLiteral("DIGU"), true, true);
    queued.text(QStringLiteral("trx:0,true,tci;"));
    DaxTxStreamDelta removed;
    removed.streamId = DaxTciFixture::kStream;
    removed.removed = true;
    TxOperationIntegrationTestAccess::observeTciDaxStream(queued.f.radio, removed);
    TxOperationIntegrationTestAccess::releaseNativeTciText(queued.server, queued.client, false);
    check(!queued.f.commands.contains(QStringLiteral("mox:on")) && queued.wire.isEmpty(),
        "an input captured against an existing stream cannot bootstrap after that stream disappears");

    DaxTciFixture reused(true, QStringLiteral("DIGU"), true, false, false);
    reused.text(QStringLiteral("trx:0,true,tci;"));
    const auto create = TxOperationIntegrationTestAccess::takeDaxCreateReply(reused.f.radio);
    if (create) { create(0, QStringLiteral("0x4a000001")); }
    TxOperationIntegrationTestAccess::observeTciDaxStream(reused.f.radio, removed);
    reused.stream(true);
    check(!reused.f.commands.contains(QStringLiteral("mox:on")),
        "retiring and reusing an allocated numeric ID cannot resume old preparation");

    DaxTciFixture shared(true, QStringLiteral("DIGU"), true, false, false);
    TciClient other;
    TxOperationIntegrationTestAccess::addNativeTciClient(shared.server, other, shared.f.radio);
    shared.text(QStringLiteral("trx:0,true,tci;"));
    const TxCoordinator::Request owner =
        TxOperationIntegrationTestAccess::tciClientRequest(shared.server, shared.client);
    const auto sharedCreate = TxOperationIntegrationTestAccess::takeDaxCreateReply(shared.f.radio);
    TxOperationIntegrationTestAccess::nativeTciText(shared.server, other, QStringLiteral("trx:0,true,tci;"));
    TxOperationIntegrationTestAccess::nativeTciText(shared.server, other, QStringLiteral("trx:0,true,mic;"));
    TxOperationIntegrationTestAccess::nativeTciText(shared.server, other, QStringLiteral("trx:0,false;"));
    check(owner.valid() && shared.wire.count(QStringLiteral("stream create type=dax_tx")) == 1,
        "another TCI client cannot replace or cancel the original allocation request");
    if (sharedCreate) { sharedCreate(0, QStringLiteral("0x4a000001")); }
    shared.stream(true);
    check(shared.f.commands.count(QStringLiteral("mox:on")) == 1
        && TxOperationIntegrationTestAccess::tciClientRequest(shared.server, shared.client).sameRequest(owner)
        && !TxOperationIntegrationTestAccess::tciClientRequest(shared.server, other).valid(),
        "only the original client resumes after shared stream preparation");
}

void daxSelectionRecoversAfterAnOver()
{
    DaxTciFixture f;
    f.interlock(QStringLiteral("READY"));
    f.text(QStringLiteral("trx:0,true,tci;"));
    const TxCoordinator::Operation over = f.f.radio.transmitOperation();
    check(!f.f.radio.daxTxOwnershipSnapshot().value(QStringLiteral("canRelease")).toBool(),
        "stream selection stays blocked while TCI is keyed");
    f.interlock(QStringLiteral("TRANSMITTING"));
    f.text(QStringLiteral("trx:0,false;"));
    check(f.f.radio.transmitOwnershipPending()
        && !f.f.radio.daxTxOwnershipSnapshot().value(QStringLiteral("canRelease")).toBool(),
        "local key-up alone cannot reuse a READY observation from before the over");
    for (const QString state : {QStringLiteral("PTT_REQUESTED"), QStringLiteral("UNKEY_REQUESTED")}) {
        f.interlock(state);
        check(!f.f.radio.daxTxOwnershipSnapshot().value(QStringLiteral("canRelease")).toBool(),
            "intermediate not-transmitting interlock states do not permit selection");
    }
    f.interlock(QStringLiteral("READY"));
    const QJsonObject idle = f.f.radio.daxTxOwnershipSnapshot();
    check(idle.value(QStringLiteral("canTake")).toBool() && idle.value(QStringLiteral("canRelease")).toBool()
        && f.f.radio.transmitOwnershipPending() && !over.permitsDispatch(TxCoordinator::monotonicMs()),
        "fresh settled RX enables non-keying selection while retaining unconfirmed TX ownership");
    TxCoordinator& coordinator = TxOperationIntegrationTestAccess::coordinator(f.f.radio);
    const TxCoordinator::Actor other = coordinator.registerActor({true, 0});
    check(!coordinator.acquire(other, TxCoordinator::monotonicMs()).accepted(),
        "settled RX for selection still cannot admit another TX actor");

    f.f.commands.clear();
    f.text(QStringLiteral("trx:0,true,tci;"));
    TxCoordinator::Completion terminal;
    f.f.backend->keyingWriter = [&](bool on, const TxCoordinator::Operation&,
                                     const TxCoordinator::Completion& completion) {
        if (!on) { terminal = completion; }
    };
    f.text(QStringLiteral("trx:0,false;"));
    f.interlock(QStringLiteral("READY"));
    check(!f.f.radio.daxTxOwnershipSnapshot().value(QStringLiteral("canRelease")).toBool(),
        "a fresh READY cannot bypass delayed local terminal cleanup");
    terminal.finish();
    check(f.f.radio.daxTxOwnershipSnapshot().value(QStringLiteral("canRelease")).toBool(),
        "selection becomes available once the original terminal cleanup drains");
}

void selectionAfterUnchangedPttReadback()
{
    for (const bool earlyUnkey : {false, true}) {
        DaxTciFixture f;
        RadioModel& radio = f.f.radio;
        f.f.backend->caps.hasRadioPttReadback = true;
        SliceDelta antennas;
        antennas.txAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
        antennas.txAntenna = QStringLiteral("ANT1");
        SliceModel* slice = radio.slice(0);
        slice->applyChanges(antennas);
        f.text(QStringLiteral("aethersdr_ext_enable:true;"));

        radio.setTransmit(true);
        if (earlyUnkey) {
            for (const bool keyed : {true, false}) {
                TransmitDelta delta;
                delta.mox = keyed;
                radio.applyBackendTransmitDeltaForTest(delta);
                radio.radioTransmitConfirmed(keyed);
            }
        }
        radio.setTransmit(false);
        check(radio.transmitOwnershipPending()
                  && !radio.daxTxOwnershipSnapshot().value("canRelease").toBool(),
              "DAX selection waits for fresh PTT readback after key-up");
        f.text(QStringLiteral("aethersdr_tx_antenna:0,ANT2;"));
        check(slice->txAntenna() == QStringLiteral("ANT1"),
              "TCI antenna selection waits for fresh PTT readback after key-up");

        radio.radioTransmitConfirmed(false);
        check(radio.transmitOwnershipPending()
                  && radio.daxTxOwnershipSnapshot().value("canRelease").toBool(),
              earlyUnkey ? "DAX selection recovers after early radio unkey"
                         : "DAX selection recovers when the key was never observed");
        f.text(QStringLiteral("aethersdr_tx_antenna:0,ANT2;"));
        check(slice->txAntenna() == QStringLiteral("ANT2"),
              earlyUnkey ? "TCI antenna selection recovers after early radio unkey"
                         : "TCI antenna selection recovers when the key was never observed");
    }
}

void tciTxAntennaSetAfterAnOver()
{
    DaxTciFixture f;
    QStringList rx;
    f.client.textSink = [&rx](const QString& text) {
        if (text.startsWith(QStringLiteral("aethersdr_"))) { rx << text.trimmed(); }
        return static_cast<qint64>(text.size());
    };
    f.f.backend->caps.canTransmit = true;
    SliceDelta lists;
    lists.txAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
    lists.txAntenna = QStringLiteral("ANT1");
    if (SliceModel* slice = f.f.radio.slice(0)) { slice->applyChanges(lists); }
    f.interlock(QStringLiteral("READY"));
    f.text(QStringLiteral("aethersdr_ext_enable:true;"));

    f.text(QStringLiteral("trx:0,true,tci;"));
    f.interlock(QStringLiteral("TRANSMITTING"));
    f.text(QStringLiteral("trx:0,false;"));
    f.interlock(QStringLiteral("READY"));
    rx.clear();
    f.text(QStringLiteral("aethersdr_tx_antenna:0,ANT2;"));
    check(f.f.radio.slice(0) && f.f.radio.slice(0)->txAntenna() == QStringLiteral("ANT2")
        && !rx.contains(QStringLiteral("aethersdr_tx_antenna:0,ANT1;")),
        "a TX-antenna set is accepted after a completed over on settled RX");
}

// The once-per-keyed-period notice re-arms when a TCI over has ended on
// settled RX, though the over's TX ownership is still unconfirmed.
void tciTxAntennaRefusalReArmsAfterAnOver()
{
    DaxTciFixture f;
    QStringList rx;
    f.client.textSink = [&rx](const QString& text) {
        if (text.startsWith(QStringLiteral("aethersdr_"))) { rx << text.trimmed(); }
        return static_cast<qint64>(text.size());
    };
    int warnings = 0;
    QObject::connect(&f.f.radio, &RadioModel::configurationWarning,
                     [&warnings](const QString&) { ++warnings; });
    f.f.backend->caps.canTransmit = true;
    SliceDelta lists;
    lists.txAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
    lists.txAntenna = QStringLiteral("ANT1");
    if (SliceModel* slice = f.f.radio.slice(0)) { slice->applyChanges(lists); }
    f.interlock(QStringLiteral("READY"));
    f.text(QStringLiteral("aethersdr_ext_enable:true;"));

    for (int over = 1; over <= 2; ++over) {
        f.text(QStringLiteral("trx:0,true,tci;"));
        f.interlock(QStringLiteral("TRANSMITTING"));
        rx.clear();
        f.text(QStringLiteral("aethersdr_tx_antenna:0,ANT2;"));
        f.text(QStringLiteral("aethersdr_tx_antenna:0,ANT2;"));
        check(f.f.radio.slice(0) && f.f.radio.slice(0)->txAntenna() == QStringLiteral("ANT1")
            && rx.count(QStringLiteral("aethersdr_tx_antenna:0,ANT1;")) == 2 && warnings == over,
            over == 1 ? "a TX-antenna set during a TCI over is refused and noticed once"
                      : "the next over's refusal is noticed again after settled RX");
        f.text(QStringLiteral("trx:0,false;"));
        f.interlock(QStringLiteral("READY"));
    }
    check(f.f.radio.transmitOwnershipPending(),
        "the notice re-armed while the over's TX ownership is still retained");
}

void tciNativeDaxInputKeepsCapturedGrant()
{
    for (const bool beforeActivation : {false, true}) {
        DaxTciFixture f(true, QStringLiteral("DIGU"), !beforeActivation, !beforeActivation);
        const DaxTxAudioPermit original = f.f.radio.daxTxAudioPermit();
        f.text(QStringLiteral("trx:0,true,tci;"));
        const TxCoordinator::Request queued =
            TxOperationIntegrationTestAccess::queuedNativeTciRequest(f.server, f.client);
        check(TxOperationIntegrationTestAccess::queuedNativeTciTexts(f.server, f.client) == 1
            && TxOperationIntegrationTestAccess::queuedNativeTciPermit(f.server, f.client).sameGrant(original)
            && queued.valid() == !beforeActivation && f.f.commands.isEmpty(),
            "native TCI enqueue pins the original grant before activation or controller delivery");
        f.stream(false);
        f.stream(true);
        check(!original.permits() && f.f.radio.daxTxStreamReady()
            && !f.f.radio.daxTxAudioPermit().sameGrant(original),
            "synthetic loss and retake establish a distinct live grant for the same stream ID");
        TxOperationIntegrationTestAccess::releaseNativeTciText(f.server, f.client, beforeActivation);
        check(!f.f.commands.contains(QStringLiteral("mox:on"))
            && !TxOperationIntegrationTestAccess::tciClientRequest(f.server, f.client).valid()
            && f.f.radio.daxTxOwnershipSnapshot().value(QStringLiteral("canTake")).toBool(),
            "old native or preactivation TCI input cannot borrow the replacement DAX grant");
        f.text(QStringLiteral("trx:0,true,tci;"));
        check(f.f.commands.contains(QStringLiteral("mox:on"))
            && TxOperationIntegrationTestAccess::tciMedia(f.server).permitsDispatch(TxCoordinator::monotonicMs()),
            "fresh native input after retake still keys and carries permitted DAX media");
    }
}

void tciDeferredDaxInputCannotSurviveRetake()
{
    DaxTciFixture f;
    TxOperationIntegrationTestAccess::deferTciRoute(f.server);
    f.text(QStringLiteral("trx:0,true,tci;"));
    const TxCoordinator::Request original =
        TxOperationIntegrationTestAccess::tciClientRequest(f.server, f.client);
    check(original.valid() && TxOperationIntegrationTestAccess::hasDeferredTciRequest(f.server)
        && TxOperationIntegrationTestAccess::deferredTciWantsAudio(f.server)
        && f.f.commands.isEmpty(), "DAX PTT retains its original input while routing is deferred");
    f.stream(false);
    check(!original.valid(), "DAX loss retires the original deferred request before route drainage");
    f.stream(true);
    TxOperationIntegrationTestAccess::drainTciRoute(f.server);
    check(!original.valid() && !TxOperationIntegrationTestAccess::hasDeferredTciRequest(f.server)
        && !f.f.commands.contains(QStringLiteral("mox:on")),
        "loss and retake retire deferred DAX input before route drainage can key it");
    f.text(QStringLiteral("trx:0,true,tci;"));
    check(f.f.commands.contains(QStringLiteral("mox:on")),
        "deferred-input retirement does not block a fresh explicit DAX request");
}

void tciPromotingDaxInputCannotSurviveRetake()
{
    DaxTciFixture f;
    f.txSlice(false);
    f.text(QStringLiteral("trx:0,true,tci;"));
    const RadioControlCompletion reply = f.f.backend->selectionReplies.empty()
        ? RadioControlCompletion{} : f.f.backend->selectionReplies.front();
    const TxCoordinator::Request original =
        TxOperationIntegrationTestAccess::tciClientRequest(f.server, f.client);
    check(reply && f.f.backend->selectionReplies.size() == 1
        && original.valid() && !f.f.commands.contains(QStringLiteral("mox:on")),
        "DAX PTT promotion waits on an injected typed reply without keying");
    f.stream(false);
    check(!original.valid(), "DAX loss retires the original promoting request before its reply");
    f.stream(true);
    f.txSlice(true);
    if (reply) {
        reply({RadioControlReply::Kind::Accepted, 0, {}});
    }
    check(!original.valid() && !f.f.commands.contains(QStringLiteral("mox:on"))
        && !f.server.routingSnapshot().value(QStringLiteral("routeTransitionInFlight")).toBool(),
        "successful promotion ACK after retake cannot renew the original DAX input");
    f.text(QStringLiteral("trx:0,true,tci;"));
    check(f.f.commands.contains(QStringLiteral("mox:on")),
        "fresh DAX input keys the promoted owned slice after the old callback is retired");
}

void tciDeferredAudioClassificationStaysOriginal()
{
    for (const bool originallyDigital : {false, true}) {
        DaxTciFixture f(originallyDigital,
            originallyDigital ? QStringLiteral("DIGU") : QStringLiteral("USB"));
        TxOperationIntegrationTestAccess::deferTciRoute(f.server);
        f.text(QStringLiteral("trx:0,true;"));
        check(TxOperationIntegrationTestAccess::hasDeferredTciRequest(f.server)
            && TxOperationIntegrationTestAccess::deferredTciWantsAudio(f.server) == originallyDigital,
            "an implicit TCI audio choice is classified before the first route deferral");
        f.mode(originallyDigital ? QStringLiteral("USB") : QStringLiteral("DIGU"));
        TxOperationIntegrationTestAccess::drainTciRoute(f.server);
        const TxCoordinator::Context media = TxOperationIntegrationTestAccess::tciMedia(f.server);
        check(f.f.commands.contains(QStringLiteral("mox:on"))
            && TxOperationIntegrationTestAccess::tciWantsAudio(f.server) == originallyDigital
            && media.permitsDispatch(TxCoordinator::monotonicMs()),
            "a later mode change cannot reclassify the deferred original TCI input");
        f.stream(false);
        check(media.permitsDispatch(TxCoordinator::monotonicMs()) == !originallyDigital,
            "only originally digital TCI media inherits DAX revocation after a deferred mode change");
    }
}

void tciRefusedInputCannotClassifyFreshRequest()
{
    for (const bool selected : {false, true}) {
        for (const bool refusedAudio : {false, true}) {
            DaxTciFixture f(selected, QStringLiteral("USB"));
            f.text(refusedAudio ? QStringLiteral("trx:999,true,tci;")
                                : QStringLiteral("trx:999,true,mic;"));
            check(!TxOperationIntegrationTestAccess::tciClientRequest(f.server, f.client).valid()
                && !f.f.commands.contains(QStringLiteral("mox:on")),
                "a definitive TCI refusal retires the captured request without keying");
            const bool freshAudio = !refusedAudio;
            f.text(freshAudio ? QStringLiteral("trx:0,true,tci;")
                              : QStringLiteral("trx:0,true,mic;"));
            const bool shouldKey = !freshAudio || selected;
            const bool keyed = f.f.commands.contains(QStringLiteral("mox:on"));
            check(keyed == shouldKey
                && (!keyed || TxOperationIntegrationTestAccess::tciWantsAudio(f.server) == freshAudio),
                "a fresh TCI input uses its own source classification and DAX selection grant");
            if (keyed) {
                check(TxOperationIntegrationTestAccess::tciMedia(f.server)
                        .permitsDispatch(TxCoordinator::monotonicMs()),
                    "a fresh admitted TCI request carries its own permitted media");
            }
        }
    }
}

void tciRefusedPromotionCannotClassifyFreshRequest()
{
    for (const bool selected : {false, true}) {
        for (const bool refusedAudio : {false, true}) {
            if (refusedAudio && !selected) { continue; }
            DaxTciFixture f(selected, QStringLiteral("USB"));
            f.txSlice(false);
            f.text(refusedAudio ? QStringLiteral("trx:0,true,tci;")
                                : QStringLiteral("trx:0,true,mic;"));
            const TxCoordinator::Request original =
                TxOperationIntegrationTestAccess::tciClientRequest(f.server, f.client);
            const RadioControlCompletion reply = f.f.backend->selectionReplies.empty()
                ? RadioControlCompletion{} : f.f.backend->selectionReplies.front();
            check(reply && original.valid(), "a TCI promotion retains its input while awaiting the reply");
            if (!reply) { continue; }
            reply({RadioControlReply::Kind::Refused, 1, QStringLiteral("refused")});
            check(!original.valid()
                && !TxOperationIntegrationTestAccess::tciClientRequest(f.server, f.client).valid()
                && !TxOperationIntegrationTestAccess::hasDeferredTciRequest(f.server)
                && !f.f.commands.contains(QStringLiteral("mox:on")),
                "a refused promotion retires the original TCI input without keying");
            f.txSlice(true);
            const bool freshAudio = !refusedAudio;
            f.text(freshAudio ? QStringLiteral("trx:0,true,tci;")
                              : QStringLiteral("trx:0,true,mic;"));
            const bool keyed = f.f.commands.contains(QStringLiteral("mox:on"));
            check(keyed == (!freshAudio || selected)
                && (!keyed || TxOperationIntegrationTestAccess::tciWantsAudio(f.server) == freshAudio),
                "a fresh input after a refused promotion rechecks its source and DAX grant");
        }
    }
}

void tciHardwareAndCwIgnoreDaxSelection()
{
    {
        DaxTciFixture f(false, QStringLiteral("USB"));
        f.text(QStringLiteral("trx:0,true,mic;"));
        const TxCoordinator::Context media = TxOperationIntegrationTestAccess::tciMedia(f.server);
        check(!f.f.radio.daxTxAudioPermit().permits()
            && f.f.commands.contains(QStringLiteral("mox:on"))
            && !TxOperationIntegrationTestAccess::tciWantsAudio(f.server)
            && media.permitsDispatch(TxCoordinator::monotonicMs()),
            "explicit TCI microphone PTT works while DAX selection is blocked");
        f.stream(true);
        f.stream(false);
        check(media.permitsDispatch(TxCoordinator::monotonicMs())
            && !f.f.commands.contains(QStringLiteral("mox:off")),
            "DAX grant revocation cannot cancel an independent microphone PTT request");
    }
    {
        Fixture f;
        f.backend->caps.hasDaxStreams = true;
        TciClient client;
        TciServer server(&f.radio);
        TxOperationIntegrationTestAccess::addNativeTciClient(server, client, f.radio);
        TxOperationIntegrationTestAccess::nativeTciText(server, client, QStringLiteral("cw_macros:0,CQ;"));
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
        check(!f.radio.daxTxAudioPermit().permits() && f.commands.contains(QStringLiteral("cwx:CQ"))
            && !f.commands.contains(QStringLiteral("mox:on")),
            "native TCI CW text reaches its existing keyer route without a DAX grant");
    }
}

// A logger's contest window: callsign corrections on every keystroke, then a
// message in the TCI 2.1 §3.2.2 long form. The corrections must key nothing
// and the message must key only its words.
void tciCwMsgFollowsTheSpec()
{
    Fixture f;
    TciClient client;
    TciServer server(&f.radio);
    TxOperationIntegrationTestAccess::addNativeTciClient(server, client, f.radio);
    const auto send = [&](const QString& line) {
        TxOperationIntegrationTestAccess::nativeTciText(server, client, line);
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    };
    for (const QString& line : {QStringLiteral("cw_msg:V;"), QStringLiteral("cw_msg:VU;"),
                                QStringLiteral("cw_msg:VU2;"), QStringLiteral("cw_msg:;")}) {
        send(line);
    }
    check(f.commands.filter(QStringLiteral("cwx:")).isEmpty() && !f.commands.contains(QStringLiteral("mox:on")),
          "cw_msg callsign corrections with no message key nothing");
    send(QStringLiteral("cw_msg:0,_,VU2TMP, 5NN22 ;"));
    check(f.commands.filter(QStringLiteral("cwx:")).filter(QRegularExpression(QStringLiteral("^cwx:(?!abort)")))
              == QStringList({QStringLiteral("cwx:VU2TMP 5NN22")}),
          "the long form keys prefix, callsign and suffix, not the receiver index or «_»");
    send(QStringLiteral("cw_msg:VU2TMQ;"));
    check(f.commands.filter(QRegularExpression(QStringLiteral("^cwx:(?!abort)"))).size() == 1,
          "a correction after the message is handed over keys nothing more");
    send(QStringLiteral("cw_msg:0,TU,RA6LH$2,599 004;"));
    const QStringList sent = f.commands.filter(QRegularExpression(QStringLiteral("^cwx:(?!abort)")));
    check(sent.size() == 2 && sent.last() == QStringLiteral("cwx:TU RA6LH RA6LH 599 004"),
          "«CALL$2» keys the callsign twice");
}

void flushCwCommands()
{
    // Worker delivery, model action, acknowledgment and any follow-up.
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }
}

void settleCwAdmission()
{
    flushCwCommands();
    // Allow several 10 ms retries after releasing a held write.
    QEventLoop loop;
    QTimer::singleShot(60, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
    flushCwCommands();
}

struct TciCwFixture {
    using Access = TxOperationIntegrationTestAccess;
    QStringList wire;
    RadioConnection connection;
    Fixture fixture;
    RadioModel& radio{fixture.radio};
    TciClient client;
    TciServer server{&radio};

    TciCwFixture()
    {
        Access::injectTcp(radio, connection, wire);
        Access::setClientIdentity(connection, 0x12345678);
        Access::addNativeTciClient(server, client, radio);
    }

    void post(const QString& text)
    {
        Access::nativeTciText(server, client, text);
    }

    void send(const QString& text)
    {
        post(text);
        flushCwCommands();
    }

    qsizetype messages() const
    {
        return wire.filter(QStringLiteral("cwx send")).filter(QStringLiteral("VU2NEW")).size();
    }
};

void tciQueuedCwMessageHonorsStop()
{
    using Access = TxOperationIntegrationTestAccess;
    enum class Action { None, Stop, EmergencyStop, Esc };
    const auto sends = [](Action action, bool holdInWorker) {
        TciCwFixture f;
        bool parsed = false;
        QObject::connect(&f.client, &TciClient::textMessageReceived, &f.server,
                         [&](const QString&) { parsed = true; });
        if (holdInWorker) {
            Access::holdNativeTciText(f.server, f.client);
        }
        QMetaObject::invokeMethod(&f.server, [&] {
            f.post(QStringLiteral("cw_msg:0,_,VU2NEW,5NN;"));
        }, Qt::QueuedConnection);
        QMetaObject::invokeMethod(&f.radio, [&] {
            check(parsed == !holdInWorker && f.messages() == 0, "message is at the selected queue boundary");
            if (action == Action::Stop) {
                f.radio.cancelLocalTransmit();
            } else if (action == Action::EmergencyStop) {
                f.radio.emergencyTransmitStop();
            } else if (action == Action::Esc) {
                f.radio.cwxModel().clearBuffer();
            }
            if (holdInWorker) {
                Access::releaseNativeTciText(f.server, f.client, false);
            }
        }, Qt::QueuedConnection);
        settleCwAdmission();
        return f.messages();
    };
    for (bool worker : {false, true}) {
        check(sends(Action::None, worker) == 1, "a fresh message reaches the writer once");
        check(sends(Action::Stop, worker) == 0, "Stop discards queued CW input");
        check(sends(Action::EmergencyStop, worker) == 0, "emergency Stop discards queued CW input");
        check(sends(Action::Esc, worker) == 0, "Esc discards queued CW input");
    }
}

void tciCwMessageRechecksAdmission()
{
    enum class Action { OwnStop, InterleavedStop, NestedClear, ReleaseInput, Overdue };
    const auto sends = [](Action action) {
        TciCwFixture f;
        f.send(QStringLiteral("cw_macros:0,CQ TEST;"));
        {
            TxCoordinator::Dispatch held = f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
            check(bool(held), "CW write held for admission");
            if (action == Action::NestedClear) {
                QObject::connect(&f.radio.cwxModel(), &CwxModel::transmissionCancelled, &f.server, [&] {
                    f.radio.cwxModel().clearBuffer();
                });
            } else {
                f.post(QStringLiteral("cw_macros_stop;"));
                if (action == Action::InterleavedStop) {
                    f.radio.cancelLocalTransmit();
                }
                flushCwCommands();
            }
            f.send(QStringLiteral("cw_msg:0,_,VU2NEW,5NN;"));
            check(f.messages() == 0, "the held write prevents immediate admission");
            if (action == Action::ReleaseInput) {
                f.send(QStringLiteral("trx:0,false;"));
            } else if (action == Action::Overdue) {
                // No events until after the write returns and the deadline has passed.
                QThread::msleep(2100);
            }
        }
        settleCwAdmission();
        return f.messages();
    };
    check(sends(Action::OwnStop) == 1, "a single own clear permits a timely retry");
    check(sends(Action::InterleavedStop) == 0, "the queued clear cannot adopt the operator's Stop");
    check(sends(Action::NestedClear) == 0, "an extra clear during replacement cancels the message");
    check(sends(Action::ReleaseInput) == 0, "a release revokes the input held by the retry");
    check(sends(Action::Overdue) == 0, "a stalled event loop cannot extend the admission deadline");
}

void tciCwMessageHonorsFrameOrder()
{
    TciCwFixture f;
    f.send(QStringLiteral("cw_macros:0,CQ TEST;"));
    {
        TxCoordinator::Dispatch held = f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
        f.send(QStringLiteral("cw_macros_stop;cw_msg:0,_,VU2NEW,5NN;"));
        check(bool(held) && f.messages() == 0, "same-frame replacement waits behind its own clear");
    }
    settleCwAdmission();
    check(f.messages() == 1 && f.wire.count(QStringLiteral("cwx clear")) == 1,
          "a preceding stop in the same frame permits one replacement");
    f.wire.clear();
    f.send(QStringLiteral("cw_msg:0,_,VU2NEW,5NN;cw_macros_stop;"));
    settleCwAdmission();
    check(f.messages() == 0, "a following stop in the same frame cancels the pending message");
}

void tciCwMessageReplacesThroughInterlockGap()
{
    TciCwFixture f;
    f.send(QStringLiteral("cw_macros:0,CQ TEST LONG;"));
    const auto status = [&](const QString& fields) {
        FlexStatusTestPeer::status(f.radio, QStringLiteral("interlock"), CommandParser::parseKVs(fields));
    };
    status(QStringLiteral("tx_client_handle=0x12345678 state=TRANSMITTING source=SW tx_allowed=1"));
    status(QStringLiteral("tx_client_handle=0x12345678 state=UNKEY_REQUESTED source= tx_allowed=1"));
    status(QStringLiteral("tx_client_handle=0x00000000 state=READY source= tx_allowed=1"));
    status(QStringLiteral("tx_client_handle=0x12345678 state=PTT_REQUESTED source=SW tx_allowed=1"));
    status(QStringLiteral("tx_client_handle=0x12345678 state=TRANSMITTING source=SW tx_allowed=1"));
    check(!f.radio.cwxActive() && f.wire.filter(QStringLiteral("cwx send")).size() == 1,
          "interlock cycled before the first batch drained");
    f.send(QStringLiteral("cw_msg:0,_,VU2NEW,5NN;"));
    settleCwAdmission();
    const qsizetype clear = f.wire.indexOf(QStringLiteral("cwx clear"));
    check(clear >= 0 && f.messages() == 1 && !f.wire.mid(clear + 1).filter(QStringLiteral("VU2NEW")).isEmpty(),
          "the sender's outstanding batch is cleared before replacement across an interlock gap");
}

// A cw_msg right behind its own client's stop or replacing clear: the stop's
// `cwx clear` is still being written, and a send in the same turn would be
// refused. The message must go out once the stop returns.
void tciCwMsgAfterAStopReachesTheFlexWire()
{
    QStringList tcp;
    RadioConnection connection;
    Fixture f;
    TxOperationIntegrationTestAccess::injectTcp(f.radio, connection, tcp);
    TciClient client;
    TciServer server(&f.radio);
    TxOperationIntegrationTestAccess::addNativeTciClient(server, client, f.radio);
    const auto send = [&](const QString& line) {
        TxOperationIntegrationTestAccess::nativeTciText(server, client, line);
        settleCwAdmission();
    };
    send(QStringLiteral("cw_macros:0,TEST VU2CPL TEST;"));
    check(tcp.filter(QStringLiteral("cwx send")).size() == 1, "the CQ macro reaches the radio");
    send(QStringLiteral("cw_macros_stop;"));
    send(QStringLiteral("cw_msg:0,_,VU2TST, 5NN22 ;"));
    const QStringList sends = tcp.filter(QStringLiteral("cwx send"));
    check(sends.size() == 2 && sends.last().contains(QStringLiteral("VU2TST"))
              && tcp.filter(QStringLiteral("cwx clear")).size() == 1,
          "a cw_msg after a stop sends at once and issues no second clear");
    tcp.clear();
    send(QStringLiteral("cw_macros:0,TEST VU2CPL TEST;"));
    send(QStringLiteral("cw_msg:0,TU,RA6LH,599 004;"));
    const int clear = tcp.indexOf(QStringLiteral("cwx clear"));
    const QStringList replaced = tcp.filter(QStringLiteral("cwx send"));
    check(clear >= 0 && replaced.size() == 2 && replaced.last().contains(QStringLiteral("RA6LH"))
              && tcp.indexOf(replaced.last()) > clear,
          "a cw_msg while a macro is queued clears it, then sends the message");

    const auto post = [&](const QString& line) {
        TxOperationIntegrationTestAccess::nativeTciText(server, client, line);
        flushCwCommands();
    };

    // The client's own cw_macros_stop, its `cwx clear` still being written
    // when the message arrives: the message waits, then is sent once.
    tcp.clear();
    send(QStringLiteral("cw_macros:0,CQ TEST;"));
    {
        TxCoordinator::Dispatch writing = f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
        check(bool(writing) && f.radio.transmitWritesInFlight(), "a transmit write is in flight");
        post(QStringLiteral("cw_macros_stop;"));
        post(QStringLiteral("cw_msg:0,_,VU2TST, 5NN22 ;"));
        check(tcp.filter(QStringLiteral("VU2TST")).isEmpty(),
              "behind its own client's stop the message waits and is not refused into nothing");
    }
    settleCwAdmission();
    check(tcp.filter(QStringLiteral("cwx send")).filter(QStringLiteral("VU2TST")).size() == 1,
          "once its own stop's write returns the waiting message is sent");

    // The client's own text replaced while a write is in flight.
    tcp.clear();
    send(QStringLiteral("cw_macros:0,CQ TEST;"));
    {
        TxCoordinator::Dispatch writing = f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
        check(bool(writing) && f.radio.transmitWritesInFlight(), "a transmit write is in flight");
        send(QStringLiteral("cw_msg:0,_,VU2WRT,5NN;"));
        check(tcp.filter(QStringLiteral("VU2WRT")).isEmpty(),
              "while a write is in flight the message waits");
    }
    settleCwAdmission();
    check(tcp.filter(QStringLiteral("cwx send")).filter(QStringLiteral("VU2WRT")).size() == 1,
          "once the write returns the waiting message is sent");

    // A stop this client did not cause: the message is not held for it.
    tcp.clear();
    send(QStringLiteral("cw_macros:0,CQ TEST;"));
    const TxCoordinator::Operation keyed = f.radio.transmitOperation();
    TxOperationIntegrationTestAccess::coordinator(f.radio).emergencyStop();
    check(f.radio.transmitRecovering(), "the stop leaves TX admission closed until it is acknowledged");
    send(QStringLiteral("cw_msg:0,_,VU2EMS,5NN;"));
    check(TxOperationIntegrationTestAccess::coordinator(f.radio).acknowledgeStopped(keyed),
          "the radio acknowledges the stop");
    settleCwAdmission();
    check(tcp.filter(QStringLiteral("VU2EMS")).isEmpty(),
          "a cw_msg behind an emergency stop it did not cause is refused, not held");

    // While a message waits behind its own stop, any other stop cancels it.
    // Each case: the client's own text, a write in flight, the replacing
    // cw_msg waits, then the cancel. Let the next retry observe the release.
    const auto cancelWhileWaiting = [&](const QString& call, auto cancel) {
        tcp.clear();
        send(QStringLiteral("cw_macros:0,CQ TEST;"));
        bool waited = false;
        {
            TxCoordinator::Dispatch writing =
                f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
            post(QStringLiteral("cw_msg:0,_,%1,5NN;").arg(call));
            waited = bool(writing) && tcp.filter(call).isEmpty();
            cancel();
        }
        settleCwAdmission();
        return waited && tcp.filter(call).isEmpty();
    };
    check(cancelWhileWaiting(QStringLiteral("VU2ESC"), [&] { f.radio.cwxModel().clearBuffer(); }),
          "an operator Esc in AetherSDR cancels a cw_msg still waiting for admission");
    check(cancelWhileWaiting(QStringLiteral("VU2OLD"), [&] { post(QStringLiteral("cw_macros_stop;")); }),
          "a cw_macros_stop cancels a message still waiting for the stop before it");

    // A stop that does not go through CWX cancels a waiting message too, even
    // when no CWX text is left to clear: only the stop count can.
    // The client's own CQ and stop come first, so its later stop is its own.
    tcp.clear();
    send(QStringLiteral("cw_macros:0,CQ TEST;"));
    send(QStringLiteral("cw_macros_stop;"));
    send(QStringLiteral("trx:0,true;"));
    const TxCoordinator::Operation stopped = f.radio.transmitOperation();
    bool emgWaited = false;
    {
        TxCoordinator::Dispatch writing = stopped.beginDispatch(TxCoordinator::monotonicMs());
        post(QStringLiteral("cw_macros_stop;"));
        post(QStringLiteral("cw_msg:0,_,VU2EMG,5NN;"));
        emgWaited = bool(writing) && !f.radio.cwxActive() && tcp.filter(QStringLiteral("VU2EMG")).isEmpty();
        const quint64 clearsBefore = f.radio.cwxModel().clearCount();
        f.radio.emergencyTransmitStop();
        check(f.radio.cwxModel().clearCount() == clearsBefore,
              "the emergency stop clears no CWX text, so only the stop count can cancel the message");
    }
    (void)TxOperationIntegrationTestAccess::coordinator(f.radio).acknowledgeStopped(stopped);
    settleCwAdmission();
    check(emgWaited && tcp.filter(QStringLiteral("VU2EMG")).isEmpty(),
          "an emergency stop cancels a cw_msg still waiting for admission");

    // After that stop a new message is the operator's new intent: it keys.
    tcp.clear();
    send(QStringLiteral("cw_msg:0,_,VU2NEW,5NN;"));
    check(tcp.filter(QStringLiteral("cwx send")).filter(QStringLiteral("VU2NEW")).size() == 1,
          "a cw_msg sent after the emergency stop still reaches the radio");
}

// A cw_msg waiting for admission waits under its client's own TX request, so
// the client closing ends it like any other text it sent (#6187). Another
// client closing does not.
void tciCwMsgWaitingEndsWithItsClient()
{
    using A = TxOperationIntegrationTestAccess;
    const auto connectClient = [](TciServer& server, RadioModel& radio) {
        QPointer<TciClient> client = new TciClient;   // onClientDisconnected deleteLater()s it
        A::addNativeTciClient(server, *client, radio);
        A::wireTciDisconnect(server, *client);
        return client;
    };
    // Each case: the sender's own cw_macros_stop with a write in flight, so
    // its cw_msg waits with no CWX text active and nothing for a disconnect
    // to clear (no cancel counter moves). `close` runs while it waits; the
    // write then returns before the next admission check.
    const auto waitThen = [&](auto close) {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        QPointer<TciClient> bystander = connectClient(server, f.radio);
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,CQ TEST;"));
        settleCwAdmission();
        bool waited = false;
        {
            TxCoordinator::Dispatch writing =
                f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
            A::nativeTciText(server, *sender, QStringLiteral("cw_macros_stop;"));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2BYE,5NN;"));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            waited = bool(writing) && !f.radio.cwxActive() && tcp.filter(QStringLiteral("VU2BYE")).isEmpty();
            close(server, sender, bystander);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
        settleCwAdmission();
        const bool sent = tcp.filter(QStringLiteral("cwx send")).filter(QStringLiteral("VU2BYE")).size() == 1;
        delete sender.data();
        delete bystander.data();
        return std::pair{waited, sent};
    };
    const auto bySender = waitThen([](TciServer& server, QPointer<TciClient>& sender, QPointer<TciClient>&) {
        A::dropNativeTciClient(server, *sender);
    });
    check(bySender.first, "fixture: the cw_msg waits behind its own stop, with no CWX text active");
    check(!bySender.second, "a cw_msg still waiting when its client closes is never sent");
    const auto byOther = waitThen([](TciServer& server, QPointer<TciClient>&, QPointer<TciClient>& bystander) {
        A::dropNativeTciClient(server, *bystander);
    });
    check(byOther.first && byOther.second,
          "another client closing leaves the waiting cw_msg alone, and it is sent");
}

// A cw_msg waits only behind its own client's stop or clear, and replaces
// only its own client's text. A newer message from the same client replaces
// one still waiting; a coordinator stop cancels it. Escapes are decoded in
// cw_macros text.
void tciCwMsgStaysInItsOwnLane()
{
    using A = TxOperationIntegrationTestAccess;
    const auto connectClient = [](TciServer& server, RadioModel& radio) {
        QPointer<TciClient> client = new TciClient;   // onClientDisconnected deleteLater()s it
        A::addNativeTciClient(server, *client, radio);
        A::wireTciDisconnect(server, *client);
        return client;
    };
    // R4: another client's TCI PTT keys, the operator's emergency stop ends
    // it, then this client's request arrives, then the stop is acknowledged.
    // Neither cw_macros nor cw_msg is held for a stop this client did not cause.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> keyer = connectClient(server, f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        A::nativeTciText(server, *keyer, QStringLiteral("trx:0,true;"));
        settleCwAdmission();
        const TxCoordinator::Operation keyed = f.radio.transmitOperation();
        f.radio.emergencyTransmitStop();
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,VU2MAC;"));
        flushCwCommands();
        A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2MSG,5NN;"));
        flushCwCommands();
        (void)A::coordinator(f.radio).acknowledgeStopped(keyed);
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).isEmpty(),
              "R4: behind another's emergency stop, cw_macros and cw_msg both send nothing");
        delete keyer.data();
        delete sender.data();
    }
    // X2: the operator's Stop ends another client's TCI PTT while a write is
    // still in flight; a cw_msg arrives during the write.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> keyer = connectClient(server, f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        A::nativeTciText(server, *keyer, QStringLiteral("trx:0,true;"));
        settleCwAdmission();
        const TxCoordinator::Operation keyed = f.radio.transmitOperation();
        {
            TxCoordinator::Dispatch writing = keyed.beginDispatch(TxCoordinator::monotonicMs());
            f.radio.cancelLocalTransmit();
            A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2X2,5NN;"));
            flushCwCommands();
        }
        (void)A::coordinator(f.radio).acknowledgeStopped(keyed);
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("VU2X2")).isEmpty(),
              "X2: a cw_msg arriving during the write of another's Stop is not held and sends nothing");
        delete keyer.data();
        delete sender.data();
    }
    // Same client, its own cw_macros_stop with the clear still being
    // written: the one case that waits, and it sends once.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,CQ TEST;"));
        settleCwAdmission();
        {
            TxCoordinator::Dispatch writing =
                f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
            A::nativeTciText(server, *sender, QStringLiteral("cw_macros_stop;"));
            flushCwCommands();
            A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2OWN,5NN;"));
            flushCwCommands();
            check(bool(writing) && tcp.filter(QStringLiteral("VU2OWN")).isEmpty(),
                  "fixture: behind its own stop the message waits");
        }
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).filter(QStringLiteral("VU2OWN")).size() == 1,
              "behind its own client's stop, the waiting cw_msg is sent once");
        delete sender.data();
    }
    // X1: the operator's CWX panel text is keying; a TCI cw_msg arrives. The
    // operator's text wins: no clear, and the message is not sent over it.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        f.radio.cwxModel().send(QStringLiteral("OPERATOR CQ"));
        settleCwAdmission();
        const bool operatorKeying = f.radio.cwxActive() && tcp.filter(QStringLiteral("cwx send")).size() == 1;
        tcp.clear();
        A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2MSG,5NN;"));
        settleCwAdmission();
        check(operatorKeying && tcp.filter(QStringLiteral("cwx clear")).isEmpty()
                  && tcp.filter(QStringLiteral("VU2MSG")).isEmpty(),
              "X1: a cw_msg neither clears nor replaces the operator's CWX text");
        delete sender.data();
    }
    // Another client's text is keying: a cw_msg does not replace it either.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> other = connectClient(server, f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        A::nativeTciText(server, *other, QStringLiteral("cw_macros:0,OTHER CQ;"));
        settleCwAdmission();
        const bool otherKeying = f.radio.cwxActive() && tcp.filter(QStringLiteral("OTHER")).size() == 1;
        tcp.clear();
        A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2MSG,5NN;"));
        settleCwAdmission();
        check(otherKeying && tcp.filter(QStringLiteral("cwx clear")).isEmpty()
                  && tcp.filter(QStringLiteral("VU2MSG")).isEmpty(),
              "a cw_msg neither clears nor replaces another client's CW text");
        delete other.data();
        delete sender.data();
    }
    // A newer cw_msg from the same client replaces its own one still waiting.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,CQ TEST;"));
        settleCwAdmission();
        {
            TxCoordinator::Dispatch writing =
                f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
            A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2OLD,5NN;"));
            flushCwCommands();
            A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2NEW,5NN;"));
            flushCwCommands();
        }
        settleCwAdmission();
        const QStringList sends = tcp.filter(QStringLiteral("cwx send"));
        check(sends.filter(QStringLiteral("VU2OLD")).isEmpty() && sends.filter(QStringLiteral("VU2NEW")).size() == 1,
              "a newer cw_msg replaces one still waiting; only the newer one is sent");
        delete sender.data();
    }
    // A coordinator stop with no CWX text left to clear cancels a message
    // waiting behind its own client's stop: only the stop count can. The
    // client's own CQ and stop come first, so its later stop is its own.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,CQ TEST;"));
        settleCwAdmission();
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros_stop;"));
        settleCwAdmission();
        A::nativeTciText(server, *sender, QStringLiteral("trx:0,true;"));
        settleCwAdmission();
        const TxCoordinator::Operation keyed = f.radio.transmitOperation();
        bool waited = false;
        {
            TxCoordinator::Dispatch writing = keyed.beginDispatch(TxCoordinator::monotonicMs());
            A::nativeTciText(server, *sender, QStringLiteral("cw_macros_stop;"));
            flushCwCommands();
            A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2COR,5NN;"));
            flushCwCommands();
            waited = bool(writing) && f.radio.transmitWritesInFlight() && !f.radio.cwxActive()
                && tcp.filter(QStringLiteral("VU2COR")).isEmpty();
            const quint64 clearsBefore = f.radio.cwxModel().clearCount();
            A::coordinator(f.radio).emergencyStop();
            check(f.radio.cwxModel().clearCount() == clearsBefore,
                  "the coordinator stop clears no CWX text, so only the stop count can cancel the message");
        }
        (void)A::coordinator(f.radio).acknowledgeStopped(keyed);
        settleCwAdmission();
        check(waited && tcp.filter(QStringLiteral("VU2COR")).isEmpty(),
              "a coordinator stop cancels a cw_msg waiting on an in-flight write");
        delete sender.data();
    }
    // Escapes are decoded in cw_macros text.
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        A::nativeTciText(server, *client, QStringLiteral("cw_macros:0,5NN~TU R^ 73*;"));
        settleCwAdmission();
        check(f.commands.contains(QStringLiteral("cwx:5NN,TU R: 73;")),
              "cw_macros text has ^ ~ * decoded to : , ;");
        delete client.data();
    }
}

// A cw_msg waits only behind a closure its own client made. A stop or clear
// made earlier by the operator, a safety path or another client is not
// waited through, even when this client then sends its own cw_macros_stop.
// Another client's stop alone never lets it wait, and a client whose own
// earlier text has ended does not replace the operator's text.
void tciCwMsgWaitsOnlyBehindItsOwnClosure()
{
    using A = TxOperationIntegrationTestAccess;
    const auto connectClient = [](TciServer& server, RadioModel& radio) {
        QPointer<TciClient> client = new TciClient;   // onClientDisconnected deleteLater()s it
        A::addNativeTciClient(server, *client, radio);
        A::wireTciDisconnect(server, *client);
        return client;
    };
    enum class Earlier {
        EmergencyStop, OperatorStop, OtherClientStop, OperatorEsc, OtherClientStopOnly, OtherStopsOwnText
    };
    // Sends of the sender's cw_msg after `earlier` closes admission.
    const auto sendsAfter = [&](Earlier earlier) {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> other = connectClient(server, f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        switch (earlier) {
        case Earlier::EmergencyStop:
        case Earlier::OperatorStop:
            A::nativeTciText(server, *other, QStringLiteral("trx:0,true;"));
            break;
        case Earlier::OtherClientStop:
        case Earlier::OtherStopsOwnText:
            A::nativeTciText(server, *other, QStringLiteral("cw_macros:0,OTHER CQ;"));
            break;
        case Earlier::OperatorEsc:
        case Earlier::OtherClientStopOnly:
            A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,CQ TEST;"));
            break;
        }
        settleCwAdmission();
        const TxCoordinator::Operation keyed = f.radio.transmitOperation();
        {
            TxCoordinator::Dispatch writing;
            if (earlier != Earlier::EmergencyStop) {
                writing = keyed.beginDispatch(TxCoordinator::monotonicMs());
            }
            switch (earlier) {
            case Earlier::EmergencyStop:
                f.radio.emergencyTransmitStop();
                break;
            case Earlier::OperatorStop:
                f.radio.cancelLocalTransmit();
                break;
            case Earlier::OtherClientStop:
            case Earlier::OtherClientStopOnly:
            case Earlier::OtherStopsOwnText:
                A::nativeTciText(server, *other, QStringLiteral("cw_macros_stop;"));
                flushCwCommands();
                break;
            case Earlier::OperatorEsc:
                f.radio.cwxModel().clearBuffer();
                break;
            }
            if (earlier == Earlier::OtherStopsOwnText) {
                check(bool(writing) && tcp.filter(QStringLiteral("OTHER")).size() == 1
                          && tcp.count(QStringLiteral("cwx clear")) == 1,
                      "the other client stopped its own text with a write in flight");
            } else if (earlier != Earlier::OtherClientStopOnly) {
                A::nativeTciText(server, *sender, QStringLiteral("cw_macros_stop;"));
                flushCwCommands();
            }
            A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2LATE,5NN;"));
            flushCwCommands();
        }
        (void)A::coordinator(f.radio).acknowledgeStopped(keyed);
        settleCwAdmission();
        const qsizetype sends = tcp.filter(QStringLiteral("cwx send")).filter(QStringLiteral("VU2LATE")).size();
        delete other.data();
        delete sender.data();
        return sends;
    };
    check(sendsAfter(Earlier::EmergencyStop) == 0,
          "an emergency stop, then the client's own cw_macros_stop: the cw_msg is not held through the emergency stop");
    check(sendsAfter(Earlier::OperatorStop) == 0,
          "the operator's Stop in flight, then the client's own cw_macros_stop: the cw_msg is not held through it");
    check(sendsAfter(Earlier::OtherClientStop) == 0,
          "another client's cw_macros_stop in flight, then this client's own: the cw_msg is not held through it");
    check(sendsAfter(Earlier::OperatorEsc) == 0,
          "the operator's Esc in flight, then the client's own cw_macros_stop: the cw_msg is not held through it");
    check(sendsAfter(Earlier::OtherClientStopOnly) == 0,
          "another client's cw_macros_stop in flight: this client's cw_msg is refused, not held");

    check(sendsAfter(Earlier::OtherStopsOwnText) == 0,
          "a verified stop grants a wait only to the client that stopped its own text");

    // This client's own text ran first, so its request is bound to a CWX
    // intent. The operator's Esc ends it and the operator's CWX text keys:
    // the cw_msg neither clears nor replaces the operator's text.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        A::injectTcp(f.radio, connection, tcp);
        TciServer server(&f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,CQ TEST;"));
        settleCwAdmission();
        const bool ownKeyed = tcp.filter(QStringLiteral("cwx send")).size() == 1;
        f.radio.cwxModel().clearBuffer();
        settleCwAdmission();
        f.radio.cwxModel().send(QStringLiteral("OPERATOR CQ"));
        settleCwAdmission();
        const bool operatorKeying = f.radio.cwxActive() && tcp.filter(QStringLiteral("OPERATOR")).size() == 1;
        tcp.clear();
        A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2MSG,5NN;"));
        settleCwAdmission();
        check(ownKeyed && operatorKeying && tcp.filter(QStringLiteral("cwx clear")).isEmpty()
                  && tcp.filter(QStringLiteral("VU2MSG")).isEmpty(),
              "after its own earlier text, a cw_msg neither clears nor replaces the operator's CWX text");
        delete sender.data();
    }
}

// The operator's F1 before its macro text has synced goes out as a radio-side
// macro with no character count, so its intent ends at hand-off while the
// radio may still be keying it. A client's text queued behind it does not
// make the keying text the client's own: its cw_msg does not clear the
// operator's macro.
void tciCwMsgLeavesAnUntrackedOperatorMacro()
{
    using A = TxOperationIntegrationTestAccess;
    QStringList tcp;
    RadioConnection connection;
    Fixture f;
    A::injectTcp(f.radio, connection, tcp);
    TciServer server(&f.radio);
    QPointer<TciClient> sender = new TciClient;
    A::addNativeTciClient(server, *sender, f.radio);
    A::wireTciDisconnect(server, *sender);
    f.radio.cwxModel().sendMacro(1);
    settleCwAdmission();
    const bool macroSent = tcp.contains(QStringLiteral("cwx macro send 1"));
    A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,TU;"));
    settleCwAdmission();
    const bool queued = tcp.filter(QStringLiteral("cwx send")).filter(QStringLiteral("TU")).size() == 1;
    tcp.clear();
    A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2P7,5NN;"));
    settleCwAdmission();
    check(macroSent && queued, "fixture: the unsynced F1 goes out as a radio-side macro and the client's text queues behind it");
    check(tcp.filter(QStringLiteral("cwx clear")).isEmpty(),
          "a cw_msg does not clear an operator's radio-side macro that may still be keying");
    delete sender.data();
}

// An own closure older than the 2 s window opens no wait.
void tciCwMsgOwnClosureExpires()
{
    using A = TxOperationIntegrationTestAccess;
    QStringList tcp;
    RadioConnection connection;
    Fixture f;
    A::injectTcp(f.radio, connection, tcp);
    TciServer server(&f.radio);
    QPointer<TciClient> sender = new TciClient;
    A::addNativeTciClient(server, *sender, f.radio);
    A::wireTciDisconnect(server, *sender);
    A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,CQ TEST;"));
    settleCwAdmission();
    bool writing = false;
    {
        // The client's own stop, its write still in flight after 2 s.
        TxCoordinator::Dispatch write = f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros_stop;"));
        flushCwCommands();
        QThread::msleep(2100);
        writing = bool(write) && f.radio.transmitWritesInFlight();
        A::nativeTciText(server, *sender, QStringLiteral("cw_msg:0,_,VU2OLD,5NN;"));
        flushCwCommands();
    }
    settleCwAdmission();
    check(writing && tcp.filter(QStringLiteral("VU2OLD")).isEmpty(),
          "an own stop older than 2 s opens no wait: the cw_msg is refused, not held");
    delete sender.data();
}

// TCI TX audio that arrives through the server's IO worker opens the
// tci_active window, so a DAX bridge block fed right after it yields (#7827).
// This pins TciServer::setAudioEngine()'s txPcmReady -> feedTciTxAudio wiring:
// routed to feedDaxTxAudio instead, the frame never opens the window.
void tciTxAudioThroughTheServerHoldsOffTheBridge()
{
    Fixture f;
    f.backend->caps.hostModulates = true;
    f.backend->caps.takesTxAudioOverSeam = true;
    AudioEngine audio;
    audio.setHostModulation(true);
    TciClient client;
    TciServer server(&f.radio);
    server.setAudioEngine(&audio);
    TxOperationIntegrationTestAccess::addNativeTciClient(server, client, f.radio);
    TxOperationIntegrationTestAccess::wireTciBinary(server, client);
    TxOperationIntegrationTestAccess::nativeTciText(server, client, QStringLiteral("trx:0,true,tci;"));
    TciAudioHeader header{};
    header.type = 2;
    header.format = 3;
    header.sampleRate = 48000;
    header.channels = 1;
    header.length = 1920;
    QByteArray frame(reinterpret_cast<const char*>(&header), sizeof(header));
    frame.append(QByteArray(1920 * static_cast<int>(sizeof(float)), '\0'));
    TxOperationIntegrationTestAccess::sendTciBinary(client, frame);
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }
    const auto tciActive = [&] {
        return audio.daxTxFeedDiagnostics().value("dropped").toObject().value("tci_active").toInt();
    };
    const int before = tciActive();
    audio.feedDaxTxAudio(QByteArray(128 * 2 * sizeof(float), '\0'),
                         TxOperationIntegrationTestAccess::tciMedia(server));
    check(TxOperationIntegrationTestAccess::tciAudioBlocks(server) > 0 && tciActive() == before + 1,
          "a TCI frame through the server holds the DAX bridge off as tci_active");
}

void tciHostModulationIgnoresDaxSelection()
{
    // Exercise the HL2 capability path with the existing injected seam;
    // no Metis transport or HL2 DSP instance is constructed.
    Fixture f;
    f.backend->caps.hostModulates = true;
    f.backend->caps.takesTxAudioOverSeam = true;
    AudioEngine audio;
    audio.setHostModulation(true);
    TciClient client;
    TciServer server(&f.radio);
    server.setAudioEngine(&audio);
    TxOperationIntegrationTestAccess::addNativeTciClient(server, client, f.radio);
    TxOperationIntegrationTestAccess::wireTciBinary(server, client);
    QObject::connect(&audio, &AudioEngine::txTransportPcmReady,
        [&](const QByteArray& pcm, TxAudioSource source, const TxCoordinator::Context& context) {
            if (context.beginDispatch(TxCoordinator::monotonicMs())) {
                f.backend->submitTxAudio(pcm, 24000, source, context);
            }
        });
    TxOperationIntegrationTestAccess::nativeTciText(server, client, QStringLiteral("trx:0,true,tci;"));
    check(!f.radio.daxTxAudioPermit().permits() && f.commands.contains(QStringLiteral("mox:on"))
        && TxOperationIntegrationTestAccess::tciWantsAudio(server)
        && TxOperationIntegrationTestAccess::tciMedia(server).permitsDispatch(TxCoordinator::monotonicMs()),
        "the host-modulating TCI audio path keys without a Flex DAX grant");
    TciAudioHeader header{};
    header.type = 2;
    header.format = 3;
    header.sampleRate = 48000;
    header.channels = 1;
    header.length = 1920;
    QByteArray frame(reinterpret_cast<const char*>(&header), sizeof(header));
    frame.append(QByteArray(1920 * static_cast<int>(sizeof(float)), '\0'));
    TxOperationIntegrationTestAccess::sendTciBinary(client, frame);
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }
    check(TxOperationIntegrationTestAccess::tciAudioBlocks(server) > 0 && f.backend->txAudioFrames > 0,
        "TCI worker PCM reaches host modulation and the injected audio seam despite blocked DAX selection");
}

void tciKeepAliveDeadlineUnkeysThroughTheDisconnectPath()
{
    // #5985: a PTT owner that goes silent is aborted at the keepalive window,
    // and the abort reaches TciServer::onClientDisconnected() -> abortTciPtt()
    // through the worker's clientClosed, with no socket and no peer. The
    // transport seam never reports the abort, so teardown cannot rest on it.
    Fixture f;
    QPointer<TciClient> client = new TciClient;   // onClientDisconnected deleteLater()s it
    TciServer server(&f.radio);
    TxOperationIntegrationTestAccess::addNativeTciClient(server, *client, f.radio);
    TxOperationIntegrationTestAccess::wireTciDisconnect(server, *client);
    qint64 now = 1000;
    int pings = 0;
    int aborts = 0;
    int edges = 0;
    QObject::connect(&f.radio, &RadioModel::radioTransmittingChanged, [&edges] { ++edges; });
    TxOperationIntegrationTestAccess::injectTciKeepAlive(server, *client, &now, &pings, &aborts);
    const qint64 lastHeard = now;
    for (; now < lastHeard + TciKeepAlive::kSilentDropWindowMs; now += TciKeepAlive::kPollMs) {
        TxOperationIntegrationTestAccess::tciKeepAliveTick(server);
    }
    check(pings == 1 && aborts == 0 && f.commands.isEmpty() && edges == 0,
          "an idle client gets one probe and nothing keys");

    TxOperationIntegrationTestAccess::nativeTciText(server, *client, QStringLiteral("trx:0,true;"));
    check(f.commands == QStringList({QStringLiteral("mox:on")}), "fixture: the TCI client owns PTT");
    // No re-seed: the trx text itself, through receiveText(), renews the deadline.
    const qint64 keyedAt = now;
    for (; now < keyedAt + TciKeepAlive::kSilentDropWindowMs; now += TciKeepAlive::kPollMs) {
        TxOperationIntegrationTestAccess::tciKeepAliveTick(server);
    }
    check(aborts == 0 && pings == 2 && f.commands == QStringList({QStringLiteral("mox:on")}),
          "the inbound trx renewed the deadline: one new probe, and the owner stays keyed");
    TxOperationIntegrationTestAccess::tciKeepAliveTick(server);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(aborts == 1 && f.commands == QStringList({QStringLiteral("mox:on"), QStringLiteral("mox:off")}),
          "at the window the transport is aborted and the owner's PTT is released");
    for (int i = 0; i < 30; ++i) {
        now += TciKeepAlive::kPollMs;
        TxOperationIntegrationTestAccess::tciKeepAliveTick(server);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(aborts == 1 && f.commands.count(QStringLiteral("mox:on")) == 1,
          "the expired client is not aborted twice and nothing re-keys");
    delete client.data();
}

void tciCwTextEndsWithItsClient()
{
    // #6187: a client that closes right after cw_macros_stop loses the stop,
    // and one that just vanishes never sends it. Either way its CW text must
    // end with it. Worker close path, no socket and no peer.
    const auto pump = [] {
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    };
    const auto connectClient = [](TciServer& server, RadioModel& radio) {
        QPointer<TciClient> client = new TciClient;   // onClientDisconnected deleteLater()s it
        TxOperationIntegrationTestAccess::addNativeTciClient(server, *client, radio);
        TxOperationIntegrationTestAccess::wireTciDisconnect(server, *client);
        return client;
    };
    using A = TxOperationIntegrationTestAccess;
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        A::nativeTciText(server, *client, QStringLiteral("cw_macros:0,CQ CQ CQ;"));
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:CQ CQ CQ")}), "fixture: the client's CW text went out");
        A::dropNativeTciClient(server, *client);
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:CQ CQ CQ"), QStringLiteral("cwx:abort")}),
              "a client that closes mid-message has its CW text stopped");
        delete client.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        A::nativeTciText(server, *client, QStringLiteral("cw_msg:0,_,CQ,;"));
        pump();
        A::dropNativeTciClient(server, *client);
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:CQ"), QStringLiteral("cwx:abort")}),
              "cw_msg text ends with its client too");
        delete client.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> sender = connectClient(server, f.radio);
        QPointer<TciClient> bystander = connectClient(server, f.radio);
        A::nativeTciText(server, *sender, QStringLiteral("cw_macros:0,TEST;"));
        pump();
        A::dropNativeTciClient(server, *bystander);
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:TEST")}),
              "another client closing leaves this client's CW text alone");
        A::dropNativeTciClient(server, *sender);
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:TEST"), QStringLiteral("cwx:abort")}),
              "and the sender closing stops it");
        delete sender.data();
        delete bystander.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        f.radio.cwxModel().send(QStringLiteral("OP"));
        check(f.commands == QStringList({QStringLiteral("cwx:OP")}), "fixture: the operator's own CW text went out");
        A::dropNativeTciClient(server, *client);
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:OP")}),
              "a client that sent no CW text does not stop the operator's when it closes");
        delete client.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        A::nativeTciText(server, *client, QStringLiteral("cw_macros:0,MINE;"));
        pump();
        f.radio.cwxModel().send(QStringLiteral("OP"));
        A::dropNativeTciClient(server, *client);
        pump();
        // The radio's one text buffer now holds the operator's text as well,
        // and a clear would take that with it. The model's rule, as for rigctld.
        check(f.commands == QStringList({QStringLiteral("cwx:MINE"), QStringLiteral("cwx:OP")}),
              "once the operator has added text of their own, a client closing does not clear the buffer");
        delete client.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        // The other order. The client is the latest sender, so its text is
        // stopped, and the radio's one buffer cannot give up the client's text
        // and keep the operator's: the earlier text goes with it.
        f.radio.cwxModel().send(QStringLiteral("OP"));
        A::nativeTciText(server, *client, QStringLiteral("cw_macros:0,MINE;"));
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:OP"), QStringLiteral("cwx:MINE")}),
              "fixture: the operator's text, then the client's, went out");
        A::dropNativeTciClient(server, *client);
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:OP"), QStringLiteral("cwx:MINE"), QStringLiteral("cwx:abort")}),
              "a client that sent the latest CW text clears the buffer when it closes, earlier operator text included");
        delete client.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> first = connectClient(server, f.radio);
        QPointer<TciClient> second = connectClient(server, f.radio);
        A::nativeTciText(server, *first, QStringLiteral("cw_macros:0,ONE;"));
        pump();
        A::nativeTciText(server, *second, QStringLiteral("cw_macros:0,TWO;"));
        pump();
        A::dropNativeTciClient(server, *first);
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:ONE"), QStringLiteral("cwx:TWO")}),
              "with two clients' text queued, the earlier sender closing leaves the buffer alone");
        A::dropNativeTciClient(server, *second);
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:ONE"), QStringLiteral("cwx:TWO"), QStringLiteral("cwx:abort")}),
              "and the later sender closing clears it");
        delete first.data();
        delete second.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        // Accepted, but the client is gone before the model is asked.
        A::nativeTciText(server, *client, QStringLiteral("cw_macros:0,LATE;"));
        A::dropNativeTciClient(server, *client);
        pump();
        check(f.commands.filter(QStringLiteral("cwx:LATE")).isEmpty(),
              "CW text from a client that has already closed is not sent");
        delete client.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        A::nativeTciText(server, *client, QStringLiteral("cw_macros:0,ONE;"));
        pump();
        A::nativeTciText(server, *client, QStringLiteral("cw_macros_stop;"));
        pump();
        check(f.commands == QStringList({QStringLiteral("cwx:ONE"), QStringLiteral("cwx:abort")}),
              "cw_macros_stop still stops the text");
        A::nativeTciText(server, *client, QStringLiteral("cw_macros:0,TWO;"));
        pump();
        check(f.commands.size() == 3 && f.commands.last() == QStringLiteral("cwx:TWO"),
              "and the client can send again after its stop");
        A::dropNativeTciClient(server, *client);
        pump();
        check(f.commands.size() == 4 && f.commands.last() == QStringLiteral("cwx:abort"),
              "the text sent after a stop ends with its client as well");
        delete client.data();
    }
    {
        Fixture f;
        TciServer server(&f.radio);
        QPointer<TciClient> client = connectClient(server, f.radio);
        A::nativeTciText(server, *client, QStringLiteral("trx:0,true;"));
        A::nativeTciText(server, *client, QStringLiteral("cw_macros:0,OVER;"));
        pump();
        // trx:false retires the client's captured inputs; the text is still in the radio.
        A::nativeTciText(server, *client, QStringLiteral("trx:0,false;"));
        pump();
        check(f.commands == QStringList({QStringLiteral("mox:on"), QStringLiteral("cwx:OVER"), QStringLiteral("mox:off")}),
              "fixture: trx:false ends the over and leaves the text in the radio");
        A::dropNativeTciClient(server, *client);
        pump();
        check(f.commands.size() == 4 && f.commands.last() == QStringLiteral("cwx:abort"),
              "text sent inside a trx over still ends with its client after trx:false");
        delete client.data();
    }
}

// #7812 follow-up: a key-up sent during the owner's own unkey is held until the
// unkey edge's drain replays it. An owed route retry (#7589) can hold that
// drain back, so the entry outlives the release. A new over keyed by the same
// client in that gap must take its place: the hold timer must not decline it
// mid-over, and the drain must not replay it once that over ends.
void tciNewOverSupersedesItsHeldKeyUp()
{
    using A = TxOperationIntegrationTestAccess;
    Fixture f;
    // The radio reports its own PTT, as a Flex does through interlock status:
    // the TX edges below come only from radioKeyedEdge(), so the radio can
    // stay keyed after the release, the window this test needs.
    f.backend->caps.hasRadioPttReadback = true;
    TciClient socket;
    QStringList replies;
    socket.textSink = [&replies](const QString& message) -> qint64 {
        replies.append(message.trimmed());
        return message.size();
    };
    TciServer server(&f.radio);
    A::addTciClient(server, socket, f.radio);
    const auto drain = [] {
        for (int i = 0; i != 6; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    };

    A::tciRequest(server, socket, true);
    drain();
    A::radioKeyedEdge(f.radio, true);
    drain();
    A::tciRequest(server, socket, false);     // release; the radio is still keyed
    drain();
    A::tciRequest(server, socket, true);      // held during the owner's own unkey
    drain();
    A::oweTciRouteRetry(server);
    A::radioKeyedEdge(f.radio, false);        // the unkey edge's drain is held back
    drain();
    check(A::tciKeyUpHeldForRelease(server),
          "held key-up: an owed route retry leaves it held after the release ends");

    f.commands.clear();
    replies.clear();
    A::tciRequest(server, socket, true);      // a new over by the same client
    drain();
    A::radioKeyedEdge(f.radio, true);
    drain();
    check(f.commands.contains(QStringLiteral("mox:on")) && !A::hasDeferredTciRequest(server),
          "held key-up: a new over by its client keys and takes the held entry's place");

    AetherTest::pumpFor(1500);                // past the hold limit
    check(!replies.contains(QStringLiteral("trx:0,false;"))
              && !f.commands.contains(QStringLiteral("mox:off")),
          "held key-up: the hold timer does not decline the new over");

    A::tciRequest(server, socket, false);
    drain();
    A::radioKeyedEdge(f.radio, false);
    drain();
    A::settleTciOwedRoute(server);
    drain();
    // A smoke check: the client's own trx:false clears its pending entry, so
    // this holds without the drop too. tciRadioEndedOverDoesNotReplayItsHeldKeyUp
    // pins the replay that matters.
    check(f.commands.count(QStringLiteral("mox:on")) == 1,
          "held key-up: the new over ends with one mox:on");
}

// The new over ends on the radio side (interlock, timeout, another station)
// inside the hold window, with no trx:false from the client. The held key-up it
// replaced must not be replayed by the drain that follows and key again.
void tciRadioEndedOverDoesNotReplayItsHeldKeyUp()
{
    using A = TxOperationIntegrationTestAccess;
    Fixture f;
    f.backend->caps.hasRadioPttReadback = true;
    TciClient socket;
    socket.textSink = [](const QString& message) -> qint64 { return message.size(); };
    TciServer server(&f.radio);
    A::addTciClient(server, socket, f.radio);
    const auto drain = [] {
        for (int i = 0; i != 6; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    };

    A::tciRequest(server, socket, true);
    drain();
    A::radioKeyedEdge(f.radio, true);
    drain();
    A::tciRequest(server, socket, false);
    drain();
    A::tciRequest(server, socket, true);      // held
    drain();
    A::oweTciRouteRetry(server);
    A::radioKeyedEdge(f.radio, false);        // the drain is held back
    drain();
    f.commands.clear();
    A::tciRequest(server, socket, true);      // a new over
    drain();
    A::radioKeyedEdge(f.radio, true);
    drain();
    A::radioKeyedEdge(f.radio, false);        // the radio ends it, well inside 1250 ms
    drain();
    A::settleTciOwedRoute(server);
    drain();
    check(f.commands.count(QStringLiteral("mox:on")) == 1 && !A::hasDeferredTciRequest(server),
          "held key-up: a radio-ended new over is not re-keyed by the held entry");
}

// A key-up for another receiver while the client's key-up is still held refuses
// both, after the release as during it: neither receiver keys with the request
// and audio source captured for the first.
void tciOtherReceiverAfterTheReleaseRefusesBoth()
{
    using A = TxOperationIntegrationTestAccess;
    Fixture f;
    f.backend->caps.hasRadioPttReadback = true;
    f.backend->connected = false;
    if (!f.radio.automationApplySliceFixture(1, QStringLiteral("B")) || !f.radio.slice(1)) {
        qFatal("Could not install the second slice fixture");
    }
    f.backend->connected = true;
    TciClient socket;
    QStringList replies;
    socket.textSink = [&replies](const QString& message) -> qint64 {
        replies.append(message.trimmed());
        return message.size();
    };
    TciServer server(&f.radio);
    A::addTciClient(server, socket, f.radio);
    const auto drain = [] {
        for (int i = 0; i != 6; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    };

    A::tciRequest(server, socket, true);
    drain();
    A::radioKeyedEdge(f.radio, true);
    drain();
    A::tciRequest(server, socket, false);
    drain();
    A::tciRequest(server, socket, true);      // held, receiver 0
    drain();
    A::oweTciRouteRetry(server);
    A::radioKeyedEdge(f.radio, false);
    drain();
    f.commands.clear();
    replies.clear();
    A::tciRequest(server, socket, true, 1);   // receiver 1, after the release
    drain();
    check(replies.contains(QStringLiteral("trx:0,false;"))
              && replies.contains(QStringLiteral("trx:1,false;"))
              && !f.commands.contains(QStringLiteral("mox:on"))
              && !A::hasDeferredTciRequest(server),
          "held key-up: another receiver's key-up after the release refuses both");
    A::settleTciOwedRoute(server);
    drain();
}

// A TCI key-up while the radio is keyed by something else (operator MOX here;
// VOX, tune, hardware PTT and another station reach the same branch) is not
// carried out (#7970). The operator's over carries on: nothing is sent to the
// radio, and the key-up is not replayed when it ends. TCI has no refusal
// reply, so the key-up is answered with the receiver's actual state: true
// when the over is on the receiver the client named, false when it is on
// another receiver.
void tciKeyUpWhileOperatorMoxIsKeyedIsNotCarriedOut()
{
    using A = TxOperationIntegrationTestAccess;
    // The client's audio_start receiver (-1: none) decides what its key-up
    // keys, not which number it is told is on the air: the over ends under the
    // number it was announced with, so `true` for another would never clear.
    const QList<std::pair<bool, int>> cases {{false, -1}, {true, -1}, {false, 1}, {true, 1}};
    for (const auto& [overOnAnotherReceiver, declaredReceiver] : cases) {
        const QString label = QStringLiteral("keyed elsewhere, over on receiver %1, audio_start %2: ")
                                  .arg(overOnAnotherReceiver ? 1 : 0)
                                  .arg(declaredReceiver);
        const QString answer = overOnAnotherReceiver ? QStringLiteral("trx:0,false;")
                                                     : QStringLiteral("trx:0,true;");
        Fixture f;
        f.backend->caps.hasRadioPttReadback = true;
        if (overOnAnotherReceiver) {
            f.backend->connected = false;
            if (!f.radio.automationApplySliceFixture(1, QStringLiteral("B")) || !f.radio.slice(1)) {
                qFatal("Could not install the second disconnected slice fixture");
            }
            f.backend->connected = true;
            SliceDelta notTx;
            notTx.txSlice = false;
            f.radio.slice(0)->applyChanges(notTx);
            SliceDelta tx;
            tx.txSlice = true;
            tx.mode = QStringLiteral("USB");
            tx.panId = QStringLiteral("0x40000000");
            f.radio.slice(1)->applyChanges(tx);
            f.commands.clear();
        }
        TciClient socket;
        QStringList replies;
        socket.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        TciServer server(&f.radio);
        A::connectTciClient(server, socket);
        A::declareTciReceiver(server, socket, declaredReceiver);
        const auto drain = [] {
            for (int i = 0; i != 6; ++i) {
                QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            }
        };

        TransmitModel& tx = f.radio.transmitModel();
        tx.setMox(true);
        drain();
        A::radioKeyedEdge(f.radio, true);
        drain();
        replies.clear();
        f.commands.clear();

        A::tciRequest(server, socket, true);
        drain();
        check(replies == QStringList{answer},
              qPrintable(label + QStringLiteral("a TCI key-up is answered with exactly one ") + answer));
        check(f.commands.isEmpty(),
              qPrintable(label + QStringLiteral("the key-up sends nothing to the radio")));
        check(!A::hasDeferredTciRequest(server),
              qPrintable(label + QStringLiteral("the key-up is not kept for later")));

        // #8234: a read, and a release of PTT the client doesn't hold, answered
        // whether the radio was transmitting, whichever receiver they named.
        const QString otherAnswer = overOnAnotherReceiver ? QStringLiteral("trx:1,true;")
                                                          : QStringLiteral("trx:1,false;");
        for (const auto& [request, expected] :
             {std::pair{QStringLiteral("trx:0;"), answer}, {QStringLiteral("trx:0,false;"), answer},
              {QStringLiteral("trx:1;"), otherAnswer}, {QStringLiteral("trx:1,false;"), otherAnswer}}) {
            replies.clear();
            A::tciText(socket, request);
            check(replies == QStringList{expected},
                  qPrintable(label + request + QStringLiteral(" is answered with ") + expected));
        }
        check(f.commands.isEmpty(),
              qPrintable(label + QStringLiteral("none of them sends anything to the radio")));

        replies.clear();
        tx.setMox(false);
        drain();
        A::radioKeyedEdge(f.radio, false);
        drain();
        check(replies.filter(QStringLiteral("trx:"))
                  == QStringList{QStringLiteral("trx:%1,false;").arg(overOnAnotherReceiver ? 1 : 0)},
              qPrintable(label + QStringLiteral("the end of the over names the receiver answered with true")));
        AetherTest::pumpFor(1500);
        drain();
        check(f.commands.count(QStringLiteral("mox:on")) == 0,
              qPrintable(label + QStringLiteral("the key-up is not replayed when the operator's over ends")));

        if (!overOnAnotherReceiver || declaredReceiver != 1) {
            continue;
        }
        // A client that declared receiver 1 keys it through trx:0 and leaves
        // mid-over. Everyone was told trx:0 is on the air, so that must end.
        QPointer<TciClient> leaving = new TciClient; // onClientDisconnected deleteLater()s it
        A::connectTciClient(server, *leaving);
        A::declareTciReceiver(server, *leaving, 1);
        replies.clear();
        A::tciRequest(server, *leaving, true);
        AetherTest::pumpFor(100);
        A::radioKeyedEdge(f.radio, true);
        drain();
        check(A::tciPttOwner(server) == leaving && replies.contains(QStringLiteral("trx:0,true;")),
              qPrintable(label + QStringLiteral("fixture: the leaving client is keyed as trx 0")));
        replies.clear();
        emit leaving->disconnected();
        drain();
        A::tciText(socket, QStringLiteral("trx:0;"));
        A::radioKeyedEdge(f.radio, false);
        drain();
        check(replies.filter(QStringLiteral("trx:"))
                  == QStringList({QStringLiteral("trx:0,true;"), QStringLiteral("trx:0,false;")}),
              qPrintable(label + QStringLiteral("trx 0 reads true until the over ends, and its end names trx 0")));
    }
}

void tciProducerLifetimes()
{
    // Drive the production server handler with disconnected WebSocket
    // objects. No listen(), connect(), socket peer, or radio transport.
    Fixture f;
    TciClient socket;
    TciServer server(&f.radio);
    TxOperationIntegrationTestAccess::addTciClient(server, socket, f.radio);
    TxOperationIntegrationTestAccess::deferTciRoute(server);
    TxOperationIntegrationTestAccess::tciRequest(server, socket, true);
    TxOperationIntegrationTestAccess::tciRequest(server, socket, false);
    TxOperationIntegrationTestAccess::drainTciRoute(server);
    check(f.commands.isEmpty(), "TCI off before deferred route completion cannot key later");
    TxOperationIntegrationTestAccess::tciRequest(server, socket, true);
    check(f.commands.contains("mox:on"), "fresh TCI request is admitted through its accepted session");
    const TxCoordinator::Producer other = f.radio.registerTxProducer();
    const TxCoordinator::Request otherRequest = other.request();
    check(f.radio.setProducerTransmit(otherRequest, true), "CAT-compatible contributor can join TCI operation");
    f.commands.clear();
    TxOperationIntegrationTestAccess::disconnectTciClient(server, socket);
    check(f.commands.isEmpty() && f.radio.captureTxMedia(otherRequest).permitsDispatch(TxCoordinator::monotonicMs()),
          "TCI teardown retains another producer's PTT and media authority");
    f.radio.setProducerTransmit(otherRequest, false);

    // K5PTB #5659: `sender() != m_tciPttClient` is the only thing keeping a
    // SECOND TCI client's binary audio off the owner's over. Removing the
    // whole gate passes every other TX suite, so nothing pinned it. The frame
    // below is well-formed, so a refusal can only come from ownership.
    Fixture g;
    TciClient owner;
    TciClient intruder;
    TciServer shared(&g.radio);
    TxOperationIntegrationTestAccess::addTciClient(shared, owner, g.radio);
    TxOperationIntegrationTestAccess::addTciClient(shared, intruder, g.radio);
    TxOperationIntegrationTestAccess::wireTciBinary(shared, owner);
    TxOperationIntegrationTestAccess::wireTciBinary(shared, intruder);
    TxOperationIntegrationTestAccess::tciRequest(shared, owner, true);
    check(g.commands.contains("mox:on"), "TCI owner keys before the audio-ownership check");

    TciAudioHeader header{};
    header.type = 2;        // TX_AUDIO_STREAM
    header.format = 3;      // float32
    header.sampleRate = 48000;
    header.channels = 1;
    // 1920 samples = 40 ms at 48 kHz. Long enough that the 48k->24k resampler
    // emits on the first block: a short frame produces no output and would
    // make the acceptance assertion below fail for the wrong reason.
    header.length = 1920;
    QByteArray frame(reinterpret_cast<const char*>(&header), sizeof(header));
    frame.append(QByteArray(1920 * static_cast<int>(sizeof(float)), '\0'));

    // NB: by this point the session is CONFIRMED, not merely requested —
    // onRadioTransmittingChanged() has already flipped m_tciPttRequestedOn to
    // false. That is the production state for all but the first few ms of an
    // over, and it is the state the acceptance assertion below pins.
    const qint64 beforeIntruder = TxOperationIntegrationTestAccess::tciAudioBlocks(shared);
    TxOperationIntegrationTestAccess::sendTciBinary(intruder, frame);
    QCoreApplication::processEvents();
    check(TxOperationIntegrationTestAccess::tciAudioBlocks(shared) == beforeIntruder,
          "a non-owner TCI client's audio never reaches the modulator");
    TxOperationIntegrationTestAccess::sendTciBinary(owner, frame);
    QCoreApplication::processEvents();
    check(TxOperationIntegrationTestAccess::tciAudioBlocks(shared) > beforeIntruder,
          "the owning TCI client's audio still reaches the modulator");
    g.commands.clear();
    TxOperationIntegrationTestAccess::discardTciInputs(shared, owner);
    TxOperationIntegrationTestAccess::tciRequest(shared, owner, false);
    check(g.commands.contains("mox:off"),
          "worker-side input revocation still permits owner-thread PTT cleanup");
}

// #5873: keyer: reached RadioModel::sendCwKey unbound, in the operator's own
// CwKey slot, so any TCI client's key-up released the operator's straight key.
void tciKeyerReleasesOnlyItsOwnKey()
{
    Fixture f;
    TciClient remote;
    TciClient other;
    TciServer server(&f.radio);
    TxOperationIntegrationTestAccess::addTciTextClient(server, remote, f.radio);
    TxOperationIntegrationTestAccess::addTciTextClient(server, other, f.radio);

    f.radio.sendCwKey(true, QStringLiteral("operator"));
    check(f.commands == QStringList({"cw:on"}), "fixture: the operator's straight key is down");
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,false;"));
    check(!f.commands.contains("cw:off"), "a TCI client's key-up never releases the operator's key");
    f.radio.sendCwKey(false, QStringLiteral("operator"));
    check(f.commands.contains("cw:off"), "the operator's own key-up still releases it");

    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,true;"));
    check(f.commands.contains("cw:on"), "a TCI client keys its own CW");
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("keyer:0,false;"));
    check(!f.commands.contains("cw:off"), "another TCI client's key-up never releases it");
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,false;"));
    check(f.commands.contains("cw:off"), "the client's own key-up releases it");

    // Both hold a key: neither client's key-up releases the other's.
    for (const bool remoteFirst : {true, false}) {
        TciClient& first = remoteFirst ? remote : other;
        TciClient& last = remoteFirst ? other : remote;
        TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,true;"));
        TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("keyer:0,true;"));
        f.commands.clear();
        TxOperationIntegrationTestAccess::tciText(first, QStringLiteral("keyer:0,false;"));
        check(!f.commands.contains("cw:off"), "with two TCI keys down, the first key-up releases only its own");
        TxOperationIntegrationTestAccess::tciText(last, QStringLiteral("keyer:0,false;"));
        check(f.commands.contains("cw:off"), "with two TCI keys down, the last key-up releases the key");
    }

    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,true;"));
    check(f.commands.contains("cw:on"), "fixture: the client keys again");
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,junk;"));
    check(f.commands.contains("cw:off"), "an unparseable state still means key up (fail closed)");

    // Captured at the input boundary, as trx: is: a key-down whose request is
    // revoked before the model applies it never keys.
    f.commands.clear();
    remote.ingressRequest = TxOperationIntegrationTestAccess::tciProducerRequest(server, remote);
    emit remote.textMessageReceived(QStringLiteral("keyer:0,true;"));
    remote.ingressRequest.reset();
    TxOperationIntegrationTestAccess::discardTciInputs(server, remote);
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    check(!f.commands.contains("cw:on"), "a key-down revoked before the model applies it never keys");

    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,true;"));
    check(f.commands.contains("cw:on"), "fixture: the client's key is down");
    f.commands.clear();
    f.radio.sendCwKey(false, QStringLiteral("operator"));
    check(f.commands.contains("cw:off"), "the operator's own key-up still takes the key up");
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,false;"));

    // On the heap: onClientDisconnected ends in deleteLater().
    auto* leaving = new TciClient;
    TxOperationIntegrationTestAccess::addTciTextClient(server, *leaving, f.radio);
    TxOperationIntegrationTestAccess::tciText(*leaving, QStringLiteral("keyer:0,true;"));
    check(f.commands.contains("cw:on"), "fixture: the leaving client's key is down");
    f.commands.clear();
    emit leaving->disconnected();
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    check(f.commands.contains("cw:off"), "a client that disconnects with its key down releases it");

    // A revoked request is still owed its key-up: the key is down on the radio
    // whether or not the client may keep keying (#6721 review).
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,true;"));
    check(f.commands.contains("cw:on"), "fixture: the client's key is down before its input is discarded");
    TxOperationIntegrationTestAccess::discardTciInputs(server, remote);
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,false;"));
    check(f.commands.contains("cw:off"), "a key-up after the client's inputs were discarded still lifts its key");

    // The I/O worker invalidates the producer before it reports the close.
    auto* dropped = new TciClient;
    TxOperationIntegrationTestAccess::addTciTextClient(server, *dropped, f.radio);
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(*dropped, QStringLiteral("keyer:0,true;"));
    check(f.commands.contains("cw:on"), "fixture: the dropped client's key is down");
    TxOperationIntegrationTestAccess::invalidateTciProducer(server, *dropped);
    f.commands.clear();
    emit dropped->disconnected();
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    check(f.commands.contains("cw:off"), "a disconnect after the producer was invalidated still releases the key");
}

// #6721 review: the Demo backend refuses every key edge, so a TCI key-down
// becomes a practice sidetone. The client that started it still owns it: only
// its own key-up or disconnect ends it, never another client's key-up.
void tciKeyerPracticeToneKeepsItsOwner()
{
    RadioModel radio;
    radio.setBackendForTest(std::make_unique<SimBackend>(), QStringLiteral("sim"));
    check(!radio.backendCapabilities().canTransmit, "fixture: the Demo backend cannot key");
    TransmitDelta practice;
    practice.txSliceMode = QStringLiteral("CW");
    practice.cwBreakIn = false;
    practice.cwSidetone = true;
    radio.transmitModel().applyChanges(practice);
    QList<bool> edges;
    QObject::connect(&radio, &RadioModel::cwKeyDownChanged, [&edges](bool down) { edges << down; });
    TciServer server(&radio);
    TciClient owner;
    TciClient other;
    TxOperationIntegrationTestAccess::addTciTextClient(server, owner, radio);
    TxOperationIntegrationTestAccess::addTciTextClient(server, other, radio);

    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("keyer:0,true;"));
    check(edges == QList<bool>({true}), "a declined TCI key-down sounds the practice sidetone");
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("keyer:0,false;"));
    check(edges == QList<bool>({true}), "another TCI client's key-up leaves the practice tone alone");
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("keyer:0,false;"));
    check(edges == QList<bool>({true, false}), "the owning client's key-up ends its practice tone");
    check(!radio.isRadioTransmitting(), "practice keying over TCI never transmits");

    // On the heap: onClientDisconnected ends in deleteLater().
    auto* leaving = new TciClient;
    TxOperationIntegrationTestAccess::addTciTextClient(server, *leaving, radio);
    edges.clear();
    TxOperationIntegrationTestAccess::tciText(*leaving, QStringLiteral("keyer:0,true;"));
    check(edges == QList<bool>({true}), "fixture: the leaving client's practice tone is on");
    emit leaving->disconnected();
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    check(edges == QList<bool>({true, false}), "a client that disconnects holding a practice tone ends it");
}

QStringList* g_keyerRefusalLines = nullptr;
QtMessageHandler g_keyerRefusalForward = nullptr;
void captureKeyerRefusalLine(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (g_keyerRefusalLines && qstrcmp(context.category, "aether.cat") == 0
        && message.contains(QLatin1String("keyer: key-down declined"))) {
        *g_keyerRefusalLines << message;
    } else if (g_keyerRefusalForward) {
        g_keyerRefusalForward(type, context, message);
    }
}

// TCI PTT has one owner; a keyer: key-down from another client is refused
// while it holds it, so it cannot key over the owner's elements. With no
// owner every client keys, and a refused client's key-up lifts nothing.
void tciKeyerRefusedWhileAnotherClientHoldsTciPtt()
{
    using AetherTest::pumpFor;
    Fixture f;
    TciClient owner;
    TciClient other;
    TciServer server(&f.radio);
    TxOperationIntegrationTestAccess::addTciTextClient(server, owner, f.radio);
    TxOperationIntegrationTestAccess::addTciTextClient(server, other, f.radio);
    const auto send = [](TciClient& c, const char* text) {
        TxOperationIntegrationTestAccess::tciText(c, QString::fromLatin1(text));
    };

    send(other, "keyer:0,true,0;");
    check(f.commands.contains("cw:on"), "with no TCI PTT owner any client's key-down keys");
    f.commands.clear();
    send(other, "keyer:0,false,0;");
    check(f.commands.contains("cw:off"), "fixture: that client's key-up lifts it");

    f.commands.clear();
    TxOperationIntegrationTestAccess::tciRequest(server, owner, true);
    check(f.commands.contains("mox:on")
              && TxOperationIntegrationTestAccess::tciPttOwner(server) == &owner,
          "fixture: one client holds TCI PTT");
    f.commands.clear();
    send(owner, "keyer:0,true,40;");
    check(f.commands.contains("cw:on"), "the TCI PTT owner keys its CW");
    send(owner, "keyer:0,false;");

    f.commands.clear();
    send(other, "keyer:0,true,0;");
    send(other, "keyer:0,true;");
    send(other, "keyer:0,true,40;");
    pumpFor(200);
    check(!f.commands.contains("cw:on"),
          "another client's key-down is refused while a client holds TCI PTT");
    send(other, "keyer:0,false,300;");
    check(!f.commands.contains("cw:off"), "the refused client's key-up lifts nothing");

    send(owner, "keyer:0,true;");
    check(f.commands.contains("cw:on"), "the owner keys after another client was refused");
    f.commands.clear();
    send(other, "keyer:0,true,0;");
    send(other, "keyer:0,false,300;");
    pumpFor(200);
    check(!f.commands.contains("cw:off"),
          "a refused client's press and release never lift the owner's held key");
    send(owner, "keyer:0,false;");
    check(f.commands.contains("cw:off"), "the owner's own key-up lifts its key");

    TxOperationIntegrationTestAccess::tciRequest(server, owner, false);
    check(TxOperationIntegrationTestAccess::tciPttOwner(server) == nullptr,
          "fixture: the owner released TCI PTT");
    f.commands.clear();
    send(other, "keyer:0,true,0;");
    check(f.commands.contains("cw:on"), "once no client holds TCI PTT the other client keys again");
    send(other, "keyer:0,false,0;");

    // keyer:'s refusal log runs as the cw text notice does (#8081): once per
    // run, and the run also ends when TCI PTT is released or granted.
    {
        Fixture g;
        TciClient first;
        TciClient second;
        TciServer logged(&g.radio);
        TxOperationIntegrationTestAccess::addTciTextClient(logged, first, g.radio);
        TxOperationIntegrationTestAccess::addTciTextClient(logged, second, g.radio);
        QStringList lines;
        g_keyerRefusalLines = &lines;
        g_keyerRefusalForward = qInstallMessageHandler(captureKeyerRefusalLine);
        TxOperationIntegrationTestAccess::tciRequest(logged, first, true);
        send(second, "keyer:0,true,0;");
        send(second, "keyer:0,true,0;");
        const qsizetype oneRun = lines.size();
        TxOperationIntegrationTestAccess::tciRequest(logged, first, false);
        TxOperationIntegrationTestAccess::tciRequest(logged, first, true);
        const bool regranted = TxOperationIntegrationTestAccess::tciPttOwner(logged) == &first;
        send(second, "keyer:0,true,0;");
        send(second, "keyer:0,true,0;");
        const qsizetype twoRuns = lines.size();
        qInstallMessageHandler(g_keyerRefusalForward);
        g_keyerRefusalForward = nullptr;
        g_keyerRefusalLines = nullptr;
        TxOperationIntegrationTestAccess::tciRequest(logged, first, false);
        check(oneRun == 1, "keyer: logs one refusal line per run");
        check(regranted, "fixture: the owner keys a new over");
        check(twoRuns == 2, "a keyer: refusal on a new over logs again, with no key-down passing between");
    }

    // A client whose element is already running when another client takes TCI
    // PTT cannot extend it: its next press is refused, not re-armed.
    {
        Fixture g;
        TciClient first;
        TciClient second;
        TciServer held(&g.radio);
        TxOperationIntegrationTestAccess::addTciTextClient(held, first, g.radio);
        TxOperationIntegrationTestAccess::addTciTextClient(held, second, g.radio);
        send(second, "keyer:0,true,150;");
        TxOperationIntegrationTestAccess::tciRequest(held, first, true);
        g.commands.clear();
        send(second, "keyer:0,true,4000;");
        check(AetherTest::waitFor([&g] { return g.commands.contains("cw:off"); }, 3000),
              "a refused press does not extend the element the client already has down");
    }
}

// cw_macros: and cw_msg: follow keyer:'s TCI PTT owner rule (#8081): while one
// client holds TCI PTT, another client's text is not sent. The owner is read
// when the text is sent, not when it is received.
void tciCwTextRefusedWhileAnotherClientHoldsTciPtt()
{
    using Access = TxOperationIntegrationTestAccess;
    const auto sent = [](const QStringList& commands) {
        return commands.filter(QRegularExpression(QStringLiteral("^cwx:(?!abort)")));
    };
    for (const QString& verb : {QStringLiteral("cw_macros:0,CQ TEST;"), QStringLiteral("cw_msg:0,_,CQ,TEST;")}) {
        const QString name = verb.section(QLatin1Char(':'), 0, 0);
        Fixture f;
        TciClient owner;
        TciClient other;
        TciServer server(&f.radio);
        Access::addTciTextClient(server, owner, f.radio);
        Access::addTciTextClient(server, other, f.radio);

        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: one client holds TCI PTT");
        f.commands.clear();
        Access::tciText(other, verb);
        settleCwAdmission();
        check(sent(f.commands).isEmpty(), qPrintable(name + " from another client is refused while a client holds TCI PTT"));

        Access::tciText(owner, verb);
        settleCwAdmission();
        check(sent(f.commands) == QStringList({QStringLiteral("cwx:CQ TEST")}), qPrintable(name + " from the TCI PTT owner is sent"));

        Access::tciRequest(server, owner, false);
        check(Access::tciPttOwner(server) == nullptr, "fixture: the owner released TCI PTT");
        f.commands.clear();
        Access::tciText(other, verb);
        settleCwAdmission();
        check(sent(f.commands) == QStringList({QStringLiteral("cwx:CQ TEST")}),
              qPrintable(name + " from the other client is sent once no client holds TCI PTT"));
    }
    // Received with no owner, sent after another client took TCI PTT: refused.
    for (const QString& verb : {QStringLiteral("cw_macros:0,CQ TEST;"), QStringLiteral("cw_msg:0,_,CQ,TEST;")}) {
        const QString name = verb.section(QLatin1Char(':'), 0, 0);
        Fixture f;
        TciClient owner;
        TciClient other;
        TciServer server(&f.radio);
        Access::addTciTextClient(server, owner, f.radio);
        Access::addTciTextClient(server, other, f.radio);
        emit other.textMessageReceived(verb);
        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: TCI PTT taken before the text is sent");
        settleCwAdmission();
        check(sent(f.commands).isEmpty(), qPrintable(name + " received before another client took TCI PTT is refused when sent"));
    }
    // A refused cw_msg sends nothing but still replaces: it clears the same
    // client's earlier text, so that text stops keying through the owner's over.
    // A refused cw_macros clears nothing.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        Access::injectTcp(f.radio, connection, tcp);
        TciClient owner;
        TciClient other;
        TciServer server(&f.radio);
        Access::addTciTextClient(server, owner, f.radio);
        Access::addTciTextClient(server, other, f.radio);
        Access::tciText(other, QStringLiteral("cw_macros:0,TEST VU2CPL TEST;"));
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).size() == 1, "fixture: the other client's macro reaches the radio");
        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: then a client takes TCI PTT");
        tcp.clear();
        Access::tciText(other, QStringLiteral("cw_macros:0,VU2MORE;"));
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).isEmpty() && tcp.filter(QStringLiteral("cwx clear")).isEmpty(),
              "a refused cw_macros sends nothing and clears nothing");
        Access::tciText(other, QStringLiteral("cw_msg:0,_,VU2NEW,5NN;"));
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).isEmpty(), "a refused cw_msg sends nothing");
        check(tcp.filter(QStringLiteral("cwx clear")).size() == 1,
              "a refused cw_msg clears that client's earlier text");
    }
    // A refused cw_msg clears nothing when the text keying is not its sender's.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        Access::injectTcp(f.radio, connection, tcp);
        TciClient owner;
        TciClient other;
        TciServer server(&f.radio);
        Access::addTciTextClient(server, owner, f.radio);
        Access::addTciTextClient(server, other, f.radio);
        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: a client holds TCI PTT");
        Access::tciText(owner, QStringLiteral("cw_macros:0,TEST OWNER TEST;"));
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).size() == 1, "fixture: the owner's macro reaches the radio");
        tcp.clear();
        Access::tciText(other, QStringLiteral("cw_msg:0,_,VU2NEW,5NN;"));
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).isEmpty() && tcp.filter(QStringLiteral("cwx clear")).isEmpty(),
              "a refused cw_msg never clears the TCI PTT owner's text");
    }
    // A cw_msg still waiting to retry is checked again: refused once another
    // client takes TCI PTT before its retry.
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        Access::injectTcp(f.radio, connection, tcp);
        TciClient owner;
        TciClient other;
        TciServer server(&f.radio);
        Access::addTciTextClient(server, owner, f.radio);
        Access::addTciTextClient(server, other, f.radio);
        Access::tciText(other, QStringLiteral("cw_macros:0,CQ TEST;"));
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).size() == 1, "fixture: the waiting client's macro reaches the radio");
        tcp.clear();
        {
            TxCoordinator::Dispatch writing = f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
            check(bool(writing) && f.radio.transmitWritesInFlight(), "fixture: a transmit write is in flight");
            Access::tciText(other, QStringLiteral("cw_msg:0,_,VU2RTY,5NN;"));
            check(tcp.filter(QStringLiteral("VU2RTY")).isEmpty(), "fixture: the cw_msg waits to retry");
        }
        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: another client takes TCI PTT before the retry");
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("VU2RTY")).isEmpty() && tcp.filter(QStringLiteral("cwx send")).isEmpty(),
              "a cw_msg waiting to retry is refused once another client takes TCI PTT");
        check(tcp.filter(QStringLiteral("cwx clear")).size() == 1,
              "the refused retry leaves the sender's earlier text cleared, by one clear");
    }
    // The operator notice: once per run of refusals, naming both clients.
    {
        Fixture f;
        TciClient owner;
        TciClient other;
        owner.address = QHostAddress(QStringLiteral("192.0.2.10"));
        owner.endpointPort = 50001;
        other.address = QHostAddress(QStringLiteral("192.0.2.20"));
        other.endpointPort = 50002;
        TciServer server(&f.radio);
        Access::addTciTextClient(server, owner, f.radio);
        Access::addTciTextClient(server, other, f.radio);
        QList<QStringList> notices;
        QObject::connect(&server, &TciServer::cwTextRefusedForTciPtt,
                         [&notices](const QString& refused, const QString& holder) {
            notices.append({refused, holder});
        });
        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: a client holds TCI PTT for the notice");
        Access::tciText(other, QStringLiteral("cw_macros:0,CQ TEST;"));
        settleCwAdmission();
        check(notices.size() == 1, "a refusal raises one operator notice");
        check(!notices.isEmpty() && notices.constFirst() == QStringList({QStringLiteral("192.0.2.20:50002"),
                                                                        QStringLiteral("192.0.2.10:50001")}),
              "the notice names the refused client and the client holding TCI PTT");
        Access::tciText(other, QStringLiteral("cw_macros:0,CQ AGAIN;"));
        Access::tciText(other, QStringLiteral("cw_msg:0,_,VU2NEW,5NN;"));
        settleCwAdmission();
        check(notices.size() == 1, "further refusals in the same run raise no further notice");
        Access::tciText(owner, QStringLiteral("cw_macros:0,OWNER;"));
        settleCwAdmission();
        check(notices.size() == 1, "the TCI PTT owner's own text raises no notice");
        Access::tciRequest(server, owner, false);
        Access::tciText(other, QStringLiteral("cw_macros:0,CQ FREE;"));
        settleCwAdmission();
        check(notices.size() == 1, "text sent with no TCI PTT owner raises no notice and ends the run");
        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: the client takes TCI PTT again");
        Access::tciText(other, QStringLiteral("cw_macros:0,CQ LATER;"));
        settleCwAdmission();
        check(notices.size() == 2, "a new run of refusals raises a new notice");
        // The run also ends when TCI PTT is released or granted (#8081), so a
        // client that only sends text, refused on every over, is noticed on
        // each new over without ever passing the check in between.
        Access::tciRequest(server, owner, false);
        check(Access::tciPttOwner(server) == nullptr, "fixture: the owner releases TCI PTT");
        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: the owner keys a new over");
        Access::tciText(other, QStringLiteral("cw_macros:0,CQ NEXT OVER;"));
        settleCwAdmission();
        check(notices.size() == 3, "a refusal on a new over raises a new notice, with no text sent between");
        Access::tciText(other, QStringLiteral("cw_msg:0,_,VU2NXT,5NN;"));
        settleCwAdmission();
        check(notices.size() == 3, "further refusals in that over raise no further notice");
    }
    // A refused retry clears text its sender sent while the cw_msg waited: the
    // refusal stops the sender's own text on every attempt, not only the first
    // (ruled for #8081: less keying through the owner's over).
    {
        QStringList tcp;
        RadioConnection connection;
        Fixture f;
        Access::injectTcp(f.radio, connection, tcp);
        TciClient owner;
        TciClient other;
        TciServer server(&f.radio);
        Access::addTciTextClient(server, owner, f.radio);
        Access::addTciTextClient(server, other, f.radio);
        Access::tciText(other, QStringLiteral("cw_macros:0,CQ TEST;"));
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).size() == 1, "fixture: the sender's first macro reaches the radio");
        tcp.clear();
        {
            TxCoordinator::Dispatch writing = f.radio.transmitOperation().beginDispatch(TxCoordinator::monotonicMs());
            check(bool(writing) && f.radio.transmitWritesInFlight(), "fixture: a transmit write is in flight for the late text");
            Access::tciText(other, QStringLiteral("cw_msg:0,_,VU2LAT,5NN;"));
        }
        flushCwCommands();
        const qsizetype firstClears = tcp.filter(QStringLiteral("cwx clear")).size();
        check(firstClears == 1 && tcp.filter(QStringLiteral("VU2LAT")).isEmpty(),
              "fixture: the cw_msg's first attempt cleared the earlier text and waits to retry");
        // Posted events only, no timers: the retry stays pending while the late
        // text is admitted and the owner then takes TCI PTT.
        emit other.textMessageReceived(QStringLiteral("cw_macros:0,LATE;"));
        QCoreApplication::sendPostedEvents();
        QCoreApplication::sendPostedEvents();
        Access::tciRequest(server, owner, true);
        check(Access::tciPttOwner(server) == &owner, "fixture: another client takes TCI PTT before the retry");
        settleCwAdmission();
        check(tcp.filter(QStringLiteral("cwx send")).size() == 1 && !tcp.filter(QStringLiteral("LATE")).isEmpty(),
              "fixture: the text sent while the cw_msg waited reached the radio");
        check(tcp.filter(QStringLiteral("VU2LAT")).isEmpty(), "the refused retry sends nothing");
        const qsizetype lateAt = tcp.indexOf(tcp.filter(QStringLiteral("LATE")).constFirst());
        bool clearedAfterLate = false;
        for (qsizetype i = lateAt + 1; i < tcp.size(); ++i) {
            clearedAfterLate = clearedAfterLate || tcp.at(i).contains(QLatin1String("cwx clear"));
        }
        check(clearedAfterLate && tcp.filter(QStringLiteral("cwx clear")).size() == firstClears + 1,
              "a refused retry clears the text its sender sent while the cw_msg waited");
    }
}

// CwKeyer sends each paddle element as keyer:0,true,<ms>; with no key-up.
// The duration ends the element: the key comes up after <ms> through the same
// owner path as the client's own key-up, and any later keyer command from that
// client replaces or cancels the pending release.
void tciKeyerDurationEndsTheElement()
{
    using AetherTest::pumpFor;
    using AetherTest::waitFor;
    {
        Fixture f;
        TciClient remote;
        TciServer server(&f.radio);
        TxOperationIntegrationTestAccess::addTciTextClient(server, remote, f.radio);
        TxOperationIntegrationTestAccess::tciText(remote, QStringLiteral("keyer:0,true,40;"));
        check(f.commands.contains("cw:on"), "a timed TCI key-down keys the CW");
        check(waitFor([&f] { return f.commands.contains("cw:off"); }, 3000),
              "a timed TCI key-down releases the key after its duration");
    }

    RadioModel radio;
    radio.setBackendForTest(std::make_unique<SimBackend>(), QStringLiteral("sim"));
    TransmitDelta practice;
    practice.txSliceMode = QStringLiteral("CW");
    practice.cwBreakIn = false;
    practice.cwSidetone = true;
    radio.transmitModel().applyChanges(practice);
    QList<bool> edges;
    QObject::connect(&radio, &RadioModel::cwKeyDownChanged, [&edges](bool down) { edges << down; });
    TciServer server(&radio);
    TciClient owner;
    TciClient other;
    TxOperationIntegrationTestAccess::addTciTextClient(server, owner, radio);
    TxOperationIntegrationTestAccess::addTciTextClient(server, other, radio);
    const auto send = [](TciClient& c, const char* text) {
        TxOperationIntegrationTestAccess::tciText(c, QString::fromLatin1(text));
    };

    send(owner, "keyer:0,true,40;");
    check(edges == QList<bool>({true}), "a timed element keys down");
    check(waitFor([&edges] { return edges.size() == 2; }, 3000)
              && edges == QList<bool>({true, false}),
          "a timed element comes up by itself after its duration");

    // A key-up before the timer fires releases now; the stale timer never
    // releases a later untimed key-down.
    edges.clear();
    send(owner, "keyer:0,true,150;");
    send(owner, "keyer:0,false;");
    send(owner, "keyer:0,true;");
    pumpFor(400);
    check(edges == QList<bool>({true, false, true}),
          "a key-up cancels the pending release; a later key-down outlives the old timer");
    send(owner, "keyer:0,false;");

    // An untimed key-down from the same client cancels the pending release.
    edges.clear();
    send(owner, "keyer:0,true,150;");
    send(owner, "keyer:0,true;");
    pumpFor(400);
    check(edges == QList<bool>({true}), "an untimed key-down cancels the pending timed release");
    send(owner, "keyer:0,false;");
    check(edges == QList<bool>({true, false}), "the client's own key-up still releases it");

    // A second timed key-down replaces the first one's release.
    edges.clear();
    send(owner, "keyer:0,true,40;");
    send(owner, "keyer:0,true,4000;");
    pumpFor(400);
    check(edges == QList<bool>({true}), "a later timed key-down replaces the pending release");
    send(owner, "keyer:0,false;");

    // Another client's timed element never ends, or starts, the owner's key.
    edges.clear();
    send(owner, "keyer:0,true;");
    send(other, "keyer:0,true,40;");
    pumpFor(400);
    check(edges == QList<bool>({true}), "another client's timed element leaves the owner's key alone");
    send(owner, "keyer:0,false;");
    check(edges == QList<bool>({true, false}), "fixture: the owner's key is up");

    // Zero is untimed, as before (the spec's own first press is keyer:0,true,0;).
    edges.clear();
    send(owner, "keyer:0,true,0;");
    pumpFor(300);
    check(edges == QList<bool>({true}), "a zero duration is an untimed key-down");
    send(owner, "keyer:0,false;");

    // Fail closed: a duration that cannot be honoured is a key-up, never a latch.
    edges.clear();
    send(owner, "keyer:0,true,abc;");
    const QString tooLong = QStringLiteral("keyer:0,true,%1;").arg(TciProtocol::kKeyerMaxDurationMs + 1);
    TxOperationIntegrationTestAccess::tciText(owner, tooLong);
    check(edges.isEmpty(), "an unparseable or over-long duration never keys down");
    send(owner, "keyer:0,true;");
    TxOperationIntegrationTestAccess::tciText(owner, tooLong);
    check(edges == QList<bool>({true, false}), "an over-long duration releases a held key");
    edges.clear();
    const QString longest = QStringLiteral("keyer:0,true,%1;").arg(TciProtocol::kKeyerMaxDurationMs);
    TxOperationIntegrationTestAccess::tciText(owner, longest);
    check(edges == QList<bool>({true}), "the longest allowed duration keys down");
    send(owner, "keyer:0,false;");
    // A negative duration is junk under either reading: a key-up, never a latch.
    edges.clear();
    send(owner, "keyer:0,true,-1;");
    check(edges.isEmpty(), "a negative duration never keys down");
    send(owner, "keyer:0,true;");
    send(owner, "keyer:0,true,-1;");
    check(edges == QList<bool>({true, false}), "a negative duration releases a held key");

    // A client is read as TCI 2.1 only from its first release that carries a
    // duration: a release without one leaves its presses timed.
    {
        auto* late = new TciClient; // the server deletes it on disconnect
        TxOperationIntegrationTestAccess::addTciTextClient(server, *late, radio);
        edges.clear();
        send(*late, "keyer:0,true,40;");
        send(*late, "keyer:0,false;");
        send(*late, "keyer:0,true,40;");
        check(waitFor([&edges] { return edges.size() == 4; }, 3000)
                  && edges == QList<bool>({true, false, true, false}),
              "a release without a duration leaves the client's presses timed");
        edges.clear();
        send(*late, "keyer:0,false,0;");
        send(*late, "keyer:0,true,40;");
        check(waitFor([&edges] { return edges.size() == 2; }, 3000)
                  && edges == QList<bool>({true, false}),
              "a release with a zero duration leaves the client's presses timed");
        edges.clear();
        send(*late, "keyer:0,false,40;");
        send(*late, "keyer:0,true,40;");
        pumpFor(300);
        check(edges == QList<bool>({true}),
              "after its first timed release a client's press duration is a pause, not a hold");
        send(*late, "keyer:0,true,-1;");
        check(edges == QList<bool>({true, false}),
              "a 2.1 client's negative duration still fails closed");
        emit late->disconnected();
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::processEvents();
        }
    }

    // TCI 2.1 (docs/specs/tci, KEYER): arg3 is the duration of the state the
    // event ends. On a press it is the pause before it, not how long to hold.
    // The spec's own sequence: press, release after 60 ms, press after a 60 ms
    // pause, then a dah held 180 ms.
    edges.clear();
    send(owner, "keyer:0,true,0;");
    pumpFor(60);
    send(owner, "keyer:0,false,60;");
    pumpFor(60);
    send(owner, "keyer:0,true,60;");
    pumpFor(150);
    check(edges == QList<bool>({true, false, true}),
          "spec 2.1: a press after a 60 ms pause stays down until the client's release");
    send(owner, "keyer:0,false,180;");
    check(edges.size() >= 3 && !edges.last(), "fixture: the client's release takes the key up");
    // A press after a pause of more than 5 s (between words or overs).
    edges.clear();
    send(owner, "keyer:0,true,6000;");
    check(edges == QList<bool>({true}), "spec 2.1: a press after a 6 s pause keys down");
    send(owner, "keyer:0,false,60;");
    // The 5000 ms bound is on a hold, not a pause: a 2.1 press after an hour
    // keys down and stays down until its release.
    edges.clear();
    send(owner, "keyer:0,true,3600000;");
    pumpFor(200);
    check(edges == QList<bool>({true}), "a 2.1 client's press after a pause over 5000 ms keys down and holds");
    send(owner, "keyer:0,false,200;");
    check(edges == QList<bool>({true, false}), "fixture: the 2.1 client's release takes the key up");
    // Another client keeps its own reading: its timed element still ends itself.
    edges.clear();
    send(other, "keyer:0,true,40;");
    check(waitFor([&edges] { return edges.size() == 2; }, 3000)
              && edges == QList<bool>({true, false}),
          "one client's 2.1 releases leave another client's presses timed");

    // A client that disconnects with a timed element pending releases it once.
    auto* leaving = new TciClient;
    TxOperationIntegrationTestAccess::addTciTextClient(server, *leaving, radio);
    edges.clear();
    send(*leaving, "keyer:0,true,150;");
    emit leaving->disconnected();
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    check(edges == QList<bool>({true, false}), "a disconnect releases a pending timed element");
    send(owner, "keyer:0,true;");
    pumpFor(400);
    check(edges == QList<bool>({true, false, true}),
          "the gone client's timer never releases another client's key");
    send(owner, "keyer:0,false;");
    check(!radio.isRadioTransmitting(), "practice keying over TCI never transmits");
}

// #5873: a TCI client's tune:<n>,false stopped any tune. A tune another live
// TCI client started is that client's to stop; the operator's own tune stays
// stoppable over TCI, because an AH-4 type controller stops an SDR-started
// tune and restarts it itself (#6200).
void tciTuneStopsOnlyWhatItMayStop()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    TciServer server(&f.radio);
    TciClient owner;
    TciClient other;
    QStringList toOther;
    other.textSink = [&toOther](const QString& m) {
        toOther << m.trimmed();
        return static_cast<qint64>(m.size());
    };
    qint64 now = 1000;
    TxOperationIntegrationTestAccess::setTciTuneClock(server, &now);
    TxOperationIntegrationTestAccess::addTciTextClient(server, owner, f.radio);
    TxOperationIntegrationTestAccess::addTciTextClient(server, other, f.radio);

    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    check(f.commands == QStringList({"tune:on"}) && tx.isTuning(), "fixture: a TCI client starts a tune");
    f.commands.clear();
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    toOther.clear();
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(tx.isTuning() && !f.commands.contains("tune:off"),
          "another TCI client's tune:false never stops a client's tune");
    check(toOther == QStringList({QStringLiteral("tune:0,true;")}),
          "the refused stop is answered, once, with the tune still on");
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,true;"));
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(tx.isTuning() && !f.commands.contains("tune:off"),
          "joining a client's tune gives no right to stop it");
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,junk;"));
    check(tx.isTuning(), "an unparseable stop from another client leaves it on too");
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,false;"));
    check(f.commands.contains("tune:off") && !tx.isTuning(), "the client's own tune:false stops its tune");

    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    tx.stopTune();
    check(f.commands == QStringList({"tune:on", "tune:off"}) && !tx.isTuning(),
          "the operator still stops a client's tune");
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    // The clock stands still from here on: every stop below falls inside the
    // owner's 200 ms window, so only stale ownership could refuse it.
    f.commands.clear();
    tx.startTune();
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(f.commands == QStringList({"tune:on", "tune:off"}) && !tx.isTuning(),
          "once a client's tune has ended, another client still stops the operator's (#6200)");
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }

    tx.setTuneAvailable(false);
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    tx.setTuneAvailable(true);
    f.commands.clear();
    tx.startTune();
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(f.commands == QStringList({"tune:on", "tune:off"}) && !tx.isTuning(),
          "a refused start gives its client no claim on the operator's next tune");
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }

    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(tx.isTuning(), "a repeated start keeps the tune its client's: another client still cannot stop it");
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,false;"));
    check(!f.commands.isEmpty() && f.commands.constLast() == "tune:off" && !tx.isTuning(),
          "a repeated start keeps the tune its client's to stop");

    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    owner.lifetime->live.store(false);   // closing: its disconnect is not handled yet
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    owner.lifetime->live.store(true);
    check(!tx.isTuning(), "another client's stop ends the tune of a client that is closing");
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }

    // TCI 2.1 §3.5: another client may take control 200 ms after the owner
    // started the tune. Both sides of the window are pinned.
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    check(tx.isTuning(), "fixture: a client's tune is on for the window checks");
    now += 199;
    toOther.clear();
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(tx.isTuning() && !f.commands.contains("tune:off"),
          "199 ms after the owner's start, another client's stop is refused");
    check(toOther == QStringList({QStringLiteral("tune:0,true;")}),
          "a stop refused inside the window is answered with the tune still on");
    now += 1;
    toOther.clear();
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(f.commands.contains("tune:off") && !tx.isTuning(),
          "200 ms after the owner's start, another client's stop applies (TCI 2.1 §3.5)");
    check(toOther.count(QStringLiteral("tune:0,false;")) == 1 && !toOther.contains(QStringLiteral("tune:0,true;")),
          "the accepted stop is broadcast, once, to the client that sent it");

    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    now += 150;
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    now += 49;
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(tx.isTuning(), "199 ms after the start, with a repeated start between, another client's stop is refused");
    now += 1;
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(f.commands.contains("tune:off") && !tx.isTuning(),
          "a repeated start does not restart the window: 200 ms after the start, another client's stop applies");
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    now += 1000;

    // On the heap: onClientDisconnected ends in deleteLater().
    auto* leaving = new TciClient;
    TxOperationIntegrationTestAccess::addTciTextClient(server, *leaving, f.radio);
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(*leaving, QStringLiteral("tune:0,true;"));
    TxOperationIntegrationTestAccess::tciText(other, QStringLiteral("tune:0,false;"));
    check(f.commands == QStringList({"tune:on"}) && tx.isTuning(),
          "fixture: the leaving client's tune is on and another client could not stop it");
    emit leaving->disconnected();
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
    }
    check(f.commands.contains("tune:off") && !tx.isTuning(),
          "a client that disconnects mid-tune stops the tune it started");

    f.commands.clear();
    TxOperationIntegrationTestAccess::tciText(owner, QStringLiteral("tune:0,true;"));
    check(tx.isTuning(), "fixture: a TCI tune is on before the server stops");
    server.stop();
    check(f.commands.contains("tune:off") && !tx.isTuning(), "stopping the TCI server stops a TCI client's tune");
}

void tciPermissionRequiresConfirmedOwnership()
{
    QStringList sent;
    Fixture f(false);
    f.backend->caps.hasMultiClientSessions = true;
    RadioConnection identity;
    TxOperationIntegrationTestAccess::bindTciOwnershipIdentity(f.radio, &identity, 0);
    const auto detachIdentity = qScopeGuard([&] {
        TxOperationIntegrationTestAccess::bindTciOwnershipIdentity(f.radio, nullptr);
    });
    TciServer server(&f.radio);
    TciClient client;
    TxOperationIntegrationTestAccess::addTciClient(server, client, f.radio);
    QObject::connect(&server, &TciServer::tciMessage,
                     [&sent](const QString& direction, const QString& text) {
        if (direction == QLatin1String("tx")) {
            sent.append(text.trimmed());
        }
    });
    const QMap<QString, QString> early{{QStringLiteral("in_use"), QStringLiteral("1")}};
    applyFlexSliceStatus(f.radio, 0, early);
    applyFlexSliceStatus(f.radio, 1, early);
    SliceDelta tx;
    tx.txSlice = true;
    tx.mode = QStringLiteral("USB");
    f.radio.emitBackendSliceChangedForTest(0, tx);
    f.radio.emitBackendSliceChangedForTest(1, tx);
    TciProtocol protocol(&f.radio);
    const QString init = protocol.generateInitBurst();
    check(f.radio.slice(0) && f.radio.slice(1)
              && init.contains(QStringLiteral("tx_enable:0,false;"))
              && init.contains(QStringLiteral("tx_enable:1,false;"))
              && !sent.contains(QStringLiteral("tx_enable:0,true;"))
              && !sent.contains(QStringLiteral("tx_enable:1,true;")),
          "early multi-client RX models never advertise TX permission");
    check(!TxOperationIntegrationTestAccess::tciPromotion(server, 0),
          "an unknown owner cannot bypass permission by requesting TX directly");
    for (const QString& owner : {QStringLiteral("0x0"), QStringLiteral("invalid")}) {
        applyFlexSliceStatus(f.radio, 0, {{QStringLiteral("client_handle"), owner}});
        check(!TciProtocol::transmitPermitted(&f.radio, f.radio.slice(0)),
              "zero or malformed ownership does not grant TX permission");
    }
    TxOperationIntegrationTestAccess::bindTciOwnershipIdentity(f.radio, &identity);
    sent.clear();
    applyFlexSliceStatus(f.radio, 0, {
        {QStringLiteral("client_handle"), QStringLiteral("0x12345678")}});
    check(sent.contains(QStringLiteral("tx_enable:0,true;"))
              && !sent.contains(QStringLiteral("tx_enable:1,true;"))
              && TxOperationIntegrationTestAccess::tciPromotion(server, 0),
          "local owner confirmation enables the existing bound receiver immediately");
    SliceDelta notTx;
    notTx.txSlice = false;
    f.radio.emitBackendSliceChangedForTest(1, notTx);
    f.commands.clear();
    TxOperationIntegrationTestAccess::tciSplit(server, true);
    TxOperationIntegrationTestAccess::tciRequest(server, client, true, 1);
    check(f.commands.isEmpty() && !f.radio.isRadioTransmitting(),
          "an unconfirmed RX receiver cannot key an owned TX slice through split routing");
    TxOperationIntegrationTestAccess::tciRequest(server, client, false, 1);
    TxOperationIntegrationTestAccess::tciSplit(server, false);
    sent.clear();
    applyFlexSliceStatus(f.radio, 1, {
        {QStringLiteral("client_handle"), QStringLiteral("0x87654321")}});
    check(!f.radio.slice(1) && f.radio.isSlotForeign(1)
              && sent.contains(QStringLiteral("tx_enable:1,false;"))
              && !TxOperationIntegrationTestAccess::tciPromotion(server, 1),
          "foreign owner settlement removes RX and explicitly denies TX");
    sent.clear();
    applyFlexSliceStatus(f.radio, 0, {
        {QStringLiteral("client_handle"), QStringLiteral("0x87654321")}});
    check(!f.radio.slice(0) && sent.contains(QStringLiteral("tx_enable:0,false;")),
          "a receiver transferred away loses permission before the close debounce");
    applyFlexSliceStatus(f.radio, 0, {
        {QStringLiteral("in_use"), QStringLiteral("1")},
        {QStringLiteral("client_handle"), QStringLiteral("0x12345678")}});
    check(TciProtocol::transmitPermitted(&f.radio, f.radio.slice(0)),
          "a transferred receiver can regain confirmed local ownership");
    f.backend->connected = false;
    emit f.radio.connectionStateChanged(false);
    f.radio.stageSessionModelsForReconnectForTest();
    f.backend->connected = true;
    emit f.radio.connectionStateChanged(true);
    sent.clear();
    f.radio.emitBackendSliceChangedForTest(0, tx);
    check(f.radio.slice(0) && !TciProtocol::transmitPermitted(&f.radio, f.radio.slice(0))
              && !sent.contains(QStringLiteral("tx_enable:0,true;"))
              && !TxOperationIntegrationTestAccess::tciPromotion(server, 0),
          "reconnect reclamation cannot reuse the old session's ownership proof");
    sent.clear();
    applyFlexSliceStatus(f.radio, 0, {
        {QStringLiteral("client_handle"), QStringLiteral("0x12345678")}});
    check(sent.contains(QStringLiteral("tx_enable:0,true;")),
          "fresh owner confirmation republishes permission after reconnect");
}

void tciPromotionRechecksPermissionAfterReply()
{
    Fixture f(false);
    f.backend->caps.hasMultiClientSessions = true;
    f.backend->caps.receiveOnlyModes = QStringList{QStringLiteral("WFM")};
    RadioConnection identity;
    TxOperationIntegrationTestAccess::injectTcp(f.radio, identity, f.commands);
    TxOperationIntegrationTestAccess::bindTciOwnershipIdentity(f.radio, &identity);
    const auto detachIdentity = qScopeGuard([&] {
        TxOperationIntegrationTestAccess::bindTciOwnershipIdentity(f.radio, nullptr);
    });
    bool replied = false;
    bool permitted = true;
    TciServer server(&f.radio);
    const QMap<QString, QString> ours{
        {QStringLiteral("in_use"), QStringLiteral("1")},
        {QStringLiteral("client_handle"), QStringLiteral("0x12345678")}};
    const auto begin = [&] {
        replied = false;
        permitted = true;
        TxOperationIntegrationTestAccess::beginTciPromotion(server, 0, [&](bool accepted) {
            replied = true;
            permitted = accepted;
        });
        check(!replied && !f.backend->selectionReplies.empty(),
              "owned receiver promotion waits for the injected command reply");
        return f.backend->selectionReplies.back();
    };
    applyFlexSliceStatus(f.radio, 0, ours);
    RadioControlCompletion reply = begin();
    applyFlexSliceStatus(f.radio, 0, {
        {QStringLiteral("client_handle"), QStringLiteral("0x87654321")}});
    reply({RadioControlReply::Kind::Accepted, 0, {}});
    check(replied && !permitted,
          "a successful promotion reply cannot key a receiver whose ownership changed");

    applyFlexSliceStatus(f.radio, 0, ours);
    reply = begin();
    SliceDelta mode;
    mode.mode = QStringLiteral("WFM");
    f.radio.emitBackendSliceChangedForTest(0, mode);
    reply({RadioControlReply::Kind::Accepted, 0, {}});
    check(replied && !permitted,
          "a successful promotion reply cannot key a newly receive-only mode");

    mode.mode = QStringLiteral("USB");
    f.radio.emitBackendSliceChangedForTest(0, mode);
    reply = begin();
    reply({RadioControlReply::Kind::Accepted, 0, {}});
    check(replied && permitted,
          "a successful promotion reply still accepts an owned transmit-capable receiver");
}
#endif
} // namespace

// ~RadioModel must unkey a held MOX, whether the model holds the last reference
// to its local TxController or a GUI copy (TxApplet) outlives it. This backend
// completes writes synchronously, so it sees exactly one mox:off; a queued
// transport can see a second, redundant one.
void teardownReleasesHeldMoxOnce()
{
    for (const bool copyOutlivesModel : {false, true}) {
        QStringList teardown;
        std::shared_ptr<TxController> outliving;
        {
            auto f = std::make_unique<Fixture>();
            std::shared_ptr<TxController> controller = f->radio.localTxController();
            (void)controller->capture(TxController::Activity::Mox).start();
            check(f->commands == QStringList{QStringLiteral("mox:on")},
                  "teardown fixture: the captured MOX keys once");
            if (copyOutlivesModel) {
                outliving = std::move(controller);
            }
            controller.reset();
            f->backend->commands = &teardown;
            f.reset();
        }
        outliving.reset();
        check(teardown == QStringList{QStringLiteral("mox:off")},
              copyOutlivesModel
                  ? "a MOX held through a controller copy that outlives the model unkeys once at teardown"
                  : "a MOX held through the model's own controller unkeys once at teardown");
    }
}

#ifdef HAVE_WEBSOCKETS
// TX audio that stops in the TCI IO worker, before AudioEngine, is counted by
// the gate that stopped it (#4640). The server is never started, so no socket
// is opened.
void tciTxAudioDropsAreCountedByReason()
{
    using Access = TxOperationIntegrationTestAccess;
    RadioModel model;
    TciServer server(&model);
    TciAudioHeader header{};
    header.sampleRate = 48000;
    header.format = 3;
    header.length = 8;
    header.type = 2;
    header.channels = 2;
    QByteArray frame(reinterpret_cast<const char*>(&header), sizeof(header));
    frame.append(QByteArray(8 * static_cast<int>(sizeof(float)), '\0'));
    const auto txAudio = [&] { return Access::tciTxAudio(server); };
    const auto dropped = [&](const char* reason) {
        return txAudio().value("dropped").toObject().value(QLatin1String(reason)).toInt();
    };
    const auto show = [&](const char* when) {
        std::printf("    %s: %s\n", when, QJsonDocument(txAudio()).toJson(QJsonDocument::Compact).constData());
    };
    check(txAudio().value("frames_in").toInt() == 0 && txAudio().value("last_drop").toString().isEmpty()
          && txAudio().value("last_outcome").toString() == QLatin1String("none"),
          "a TCI server that has seen no TX audio reports zero frames and no drop");

    Access::tciReceiveBinary(server, 42, frame);  // client 42 holds no transmit
    Access::tciReceiveBinary(server, 42, frame);
    show("sender does not hold transmit");
    check(txAudio().value("frames_in").toInt() == 2 && txAudio().value("frames_forwarded").toInt() == 0
          && dropped("not_tx_client") == 2
          && txAudio().value("last_drop").toString() == QLatin1String("not_tx_client")
          && txAudio().value("last_outcome").toString() == QLatin1String("dropped"),
          "TX audio from a client that does not hold transmit is counted as not_tx_client");

    // The client holds transmit, but the coordinator no longer admits its audio.
    Access::setTciTxHolder(server, 42, TxCoordinator::Context{});
    Access::tciReceiveBinary(server, 42, frame);
    show("transmit context closed");
    check(dropped("tx_context_closed") == 1
          && txAudio().value("last_drop").toString() == QLatin1String("tx_context_closed"),
          "TX audio the coordinator no longer admits is counted as tx_context_closed");

    // Admitted, but not a usable TX audio frame: too short, then the wrong type.
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    Access::setTciTxHolder(server, 42, coordinator.mediaContext(producer, operation));
    Access::tciReceiveBinary(server, 42, frame.left(8));
    header.type = 1;
    QByteArray rxTyped(reinterpret_cast<const char*>(&header), sizeof(header));
    rxTyped.append(QByteArray(8 * static_cast<int>(sizeof(float)), '\0'));
    Access::tciReceiveBinary(server, 42, rxTyped);
    show("malformed frames");
    check(dropped("malformed") == 2 && txAudio().value("last_drop").toString() == QLatin1String("malformed")
          && txAudio().value("frames_in").toInt() == 5,
          "a frame that is not usable TX audio is counted as malformed");

    // A good frame from the admitted client is forwarded, not dropped.
    Access::tciReceiveBinary(server, 42, frame);
    show("good frame from the transmit holder");
    check(txAudio().value("frames_forwarded").toInt() == 1 && dropped("malformed") == 2
          && txAudio().value("last_outcome").toString() == QLatin1String("forwarded"),
          "a good frame from the transmit holder is forwarded and is the last outcome");
    for (const QString& reason : txAudio().value("dropped").toObject().keys()) {
        check(dropped(qPrintable(reason)) >= 1, "every TCI drop reason was exercised");
    }
    Access::setTciTxHolder(server, 0, TxCoordinator::Context{});

    // The same counts are in `tci routes`, and AudioEngine carries them so one
    // read covers both layers.
    check(server.routingSnapshot().value("txAudio").toObject() == txAudio(),
          "tci routes publishes the same counts as txAudio");
    AudioEngine audio;
    server.setAudioEngine(&audio);
    const QJsonObject viaAudio = audio.daxTxFeedDiagnostics().value("tci").toObject();
    check(viaAudio.value("frames_in").toInt() == 6 && viaAudio.value("frames_forwarded").toInt() == 1,
          "AudioEngine's feed diagnostics carry the TCI layer's counts");
    server.setAudioEngine(nullptr);
}
#endif

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("tx-operation-integration"));
    if (!settings.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    interlockSourceReconciliation();
    sweepSessionAndTunerGuards();
    sweepStopEvidence();
    primaryRoutes();
    perIntentCompletion();
    overlappingCwContributions();
    disconnectDuringEnteredWrite();
    refusedStartsAndUnconditionalStops();
    localCompletionDoesNotAuthorizeHandoff();
    cwTuneMutualExclusion();
    delayedReleaseAndReplacement();
    flexEncoding();
    flexSharedProtocolEligibility();
    queuedPrimaryKeying();
    flexMoxReleaseDuringAtuCycle();
    voiceKeyerDisconnectStopsLikeMox();
    teardownAdmission();
    teardownReleasesHeldMoxOnce();
    pendingCallbackDisconnectExpiry();
    guiRegistrationDropIsNotARejection();
    expiringCallbackCannotRepopulateTheMap();
    disconnectAdmission();
    reentrantIntents();
    quindarNormalRelease();
    cwxCancellationFence();
    queuedCwxCancellation();
    cwxCompletionAndRefusal();
    cwxFailureAndSpeedRestore();
    flexCwxLifecycle();
    localPttAuthoritativeOwnership();
    closingCwAdmissionRetainsCleanup();
    queuedCwxConfiguration();
    queuedCwxErase();
    queuedNetCwEdges();
    netCwClientHandleEncoding();
    queuedCwSessionAndTcpFences();
    scopedCompatibilityStop();
    operatorCancelsCapturedInputs();
    derivedInputsStayWithTheirProducer();
    queuedDerivedCwElements();
    deviceCloseFencesOriginalInputs();
    compoundAndDeviceControllerScopes();
    scopedWsprRoutes();
    cwxCallbackLifetimes();
    serialInputQueueLifetimes();
    txOffDelayHoldsPhoneRelease();
    txOffDelayScope();
    txOffDelaySettingsRoundTrip();
    serialFootswitchUsesProducerPttPaths();
    serialFootswitchGetsTxOffDelay();
    txOffDelayProducerCancellation();
    txOffDelayRadioReportedStop();
    voiceTailHoldsTheRelease();
    voiceTailScope();
    voiceTailYieldsToEveryStop();
    voiceTailEndsBeforeARetune();
    voiceTailMeetsAnotherKeyDown();
    txOffDelayWithoutATailIsUnchanged();
    txOffDelayMicWindow();
    testInjectionReopensAdmission();
    grantedModelBindingAndHandoff();
    grantedModelWireStopIdentity();
    grantedModelPreflightAndCancellation();
    grantedModelSessionAndActivityBoundaries();
    protocolProducerLifetimes();
    txTimeoutLatchThroughProducers();
    producerNormalTails();
    lostTciClientSkipsPttOffHook();
    producerTuneAndAtu();
    producerCwxQueue();
    practiceCwxStaysOffTheAir();
    nativeCwxUsesOperatorProducer();
    cwQueueDoesNotOwnManualPtt();
    protocolCwxLifetimes();
#ifdef HAVE_WEBSOCKETS
    tciCreatesOnlyAnAbsentDaxStream();
    tciDeselectedRefusalLogsPerNotice();
    tciRefusedKeyUpAudioAddsNoSecondWarning();
    tciDaxCreationKeepsOriginalRequest();
    daxSelectionRecoversAfterAnOver();
    selectionAfterUnchangedPttReadback();
    tciTxAntennaSetAfterAnOver();
    tciTxAntennaRefusalReArmsAfterAnOver();
    tciNativeDaxInputKeepsCapturedGrant();
    tciDeferredDaxInputCannotSurviveRetake();
    tciPromotingDaxInputCannotSurviveRetake();
    tciDeferredAudioClassificationStaysOriginal();
    tciRefusedInputCannotClassifyFreshRequest();
    tciRefusedPromotionCannotClassifyFreshRequest();
    tciHardwareAndCwIgnoreDaxSelection();
    tciCwMsgFollowsTheSpec();
    tciQueuedCwMessageHonorsStop();
    tciCwMessageRechecksAdmission();
    tciCwMessageHonorsFrameOrder();
    tciCwMessageReplacesThroughInterlockGap();
    tciCwMsgAfterAStopReachesTheFlexWire();
    tciCwMsgWaitingEndsWithItsClient();
    tciCwMsgStaysInItsOwnLane();
    tciCwMsgWaitsOnlyBehindItsOwnClosure();
    tciCwMsgLeavesAnUntrackedOperatorMacro();
    tciCwMsgOwnClosureExpires();
    tciHostModulationIgnoresDaxSelection();
    tciTxAudioThroughTheServerHoldsOffTheBridge();
    tciProducerLifetimes();
    tciNewOverSupersedesItsHeldKeyUp();
    tciRadioEndedOverDoesNotReplayItsHeldKeyUp();
    tciOtherReceiverAfterTheReleaseRefusesBoth();
    tciKeyUpWhileOperatorMoxIsKeyedIsNotCarriedOut();
    tciKeyerReleasesOnlyItsOwnKey();
    tciKeyerPracticeToneKeepsItsOwner();
    tciKeyerDurationEndsTheElement();
    tciKeyerRefusedWhileAnotherClientHoldsTciPtt();
    tciCwTextRefusedWhileAnotherClientHoldsTciPtt();
    tciTuneStopsOnlyWhatItMayStop();
    tciKeepAliveDeadlineUnkeysThroughTheDisconnectPath();
    tciCwTextEndsWithItsClient();
    tciPermissionRequiresConfirmedOwnership();
    tciPromotionRechecksPermissionAfterReply();
    tciTxAudioDropsAreCountedByReason();
#endif
    return failures ? 1 : 0;
}
