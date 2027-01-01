// TCI signaling on a backend that has neither a Flex command plane nor a DAX
// data plane (Hermes-Lite 2), which is what WSJT-X needs to work.
//
// Three separate silent failures made TCI useless on such a radio. Each was
// silent in its own way -- the WebSocket stayed up, the handshake completed,
// and WSJT-X showed a connected rig throughout:
//
//   TX confirmation  TciServer treats RadioModel::radioTransmittingChanged as
//                    the authoritative "the radio really keyed" edge and gives
//                    up 1250 ms after a TCI key request that never sees one.
//                    That signal is decoded from Flex `interlock` status, so on
//                    an HL2 it never arrived: every WSJT-X transmission was
//                    unkeyed a second and a quarter in, mid-tone.
//
//   TX audio         AudioEngine::feedDaxTxAudio returned immediately unless a
//                    Flex TX stream id was set. A host-modulating backend has
//                    none and never will -- its modulator is local -- so every
//                    TCI audio frame was dropped and the radio transmitted
//                    silence while reporting a perfectly normal transmit.
//
//   Command plane    Anything routed through sendCmdPublic() (the VFO tune) is
//                    swallowed, AND its completion callback never runs, so
//                    WSJT-X's 2 s vfo-echo timeout expired on every band hop.
//
// These assertions pin the seam, not the symptom: a future backend that reports
// hostModulates or a non-Flex family inherits the same guarantees.

#include "TestSettingsProfile.h"
#include "core/AudioEngine.h"
#include "core/backends/flex/FlexTxAudio.h"
#include "core/LogManager.h"
#include "core/backends/ReceiveCommand.h"
#include "core/backends/RestoredRadioState.h"
#include "core/backends/TransmitDelta.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/RadioDiscovery.h"
#include "core/TciProtocol.h"
#include "core/TciServer.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QSignalSpy>
#ifdef HAVE_WEBSOCKETS
#include "core/TciClient.h"
#endif

#include <cstdio>
#include <memory>

namespace AetherSDR {

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++g_failures; }
}

static RadioInfo hl2Info()
{
    RadioInfo i;
    i.family  = QStringLiteral("hl2");
    i.serial  = QStringLiteral("00:1C:C0:00:00:01");
    i.address = QHostAddress(QStringLiteral("192.0.2.1"));   // TEST-NET-1, unroutable
    i.port    = 1024;
    return i;
}

static RadioInfo flexInfo()
{
    RadioInfo i;
    i.family  = QStringLiteral("flex");
    i.serial  = QStringLiteral("1234-5678-9012-3456");
    i.address = QHostAddress(QStringLiteral("192.0.2.2"));
    i.port    = 4992;
    return i;
}

namespace hl2 {
struct MetisClientTestAccess {
    static void setStreaming(MetisClient& client) { client.m_running = true; }
};
// Reuses an existing friend rather than adding a production test hook.
struct Hl2TxGateTestAccess {
    // Link state only; no Metis client is started. Typed model controls
    // dispatch only while the radio is up.
    static void setConnected(Hl2Backend& backend, bool connected)
    {
        backend.m_connected = connected;
    }
    // A running session without a socket: a keyed radio has one, and the
    // backend refuses a key without it.
    static void startSession(Hl2Backend& backend)
    {
        QMetaObject::invokeMethod(backend.m_metis, [metis = backend.m_metis] {
            MetisClientTestAccess::setStreaming(*metis);
        }, Qt::BlockingQueuedConnection);
    }
};
}  // namespace hl2

// The TX-signaling contract is independent of connection establishment. Use
// the production backend seam without opening a Metis transport; the client is
// only marked as streaming, because a key needs a running session.
static void prepareTxFixture(RadioModel& model)
{
    model.setBackendForTest(std::make_unique<hl2::Hl2Backend>(), QStringLiteral("hl2"));
    hl2::Hl2TxGateTestAccess::startSession(*static_cast<hl2::Hl2Backend*>(model.backend()));
    if (!model.automationApplySliceFixture(0, QStringLiteral("A")) || !model.slice(0)) {
        qFatal("Could not install the TX slice fixture");
    }
    SliceDelta delta;
    delta.txSlice = true;
    delta.mode = QStringLiteral("USB");
    model.slice(0)->applyChanges(delta);
}

// Grants access to the private predicate that gates every DAX arrangement in
// TciServer. Declared as a friend in TciServer.h.
//
// Guarded because TciServer.h is `#pragma once` followed immediately by
// `#ifdef HAVE_WEBSOCKETS`, so it expands to NOTHING in a build configured
// without Qt6WebSockets — naming TciServer out here failed to compile such a
// build entirely. Everything else in this file (the transmit edge, the command
// plane, host-modulated TX audio, the per-mode passband) is WebSocket-free and
// deliberately still runs there.
#ifdef HAVE_WEBSOCKETS
class Hl2TciSignalingTest {
public:
    static bool hostModulating(TciServer& server) {
        return server.hostModulatingBackend();
    }

    // The route-transition latch and the deferral queue it feeds. A transition
    // that is opened and never closed is the failure mode under test, and it is
    // invisible from outside: the socket stays up and the handshake still works.
    static bool routeTransitionInFlight(TciServer& s) {
        return s.m_routeTransitionInFlight;
    }
    static bool hasPendingTrx(TciServer& s) { return s.m_pendingTrxRequest.has_value(); }
    static bool splitRequested(TciServer& s) { return s.m_routingState.splitRequested(); }

    // The running flag alone: attachLocalClient() needs a running server, and
    // starting one would open its listening socket.
    static void setRunning(TciServer& s, bool on) { s.m_running.store(on); }

    static void trx(TciServer& s, TciClient* c, const TciProtocol::TrxRequest& r) {
        s.handleTrxRequest(c, r);
    }

    // Registers a client the way onClientOpened() does, minus the I/O worker:
    // text the client sends reaches the production onTextMessage(), and the
    // server owns (and deletes) the protocol, as it does in production.
    static void attach(TciServer& s, TciClient* c, RadioModel& model) {
        TciServer::ClientState cs;
        cs.socket = c;
        cs.protocol = new TciProtocol(&model, &s.m_routingState, &s.m_trxMap);
        s.m_clients.append(cs);
        QObject::connect(c, &TciClient::textMessageReceived, &s, &TciServer::onTextMessage);
        QObject::connect(c, &TciClient::disconnected, &s, &TciServer::onClientDisconnected);
    }
    static QString initBurst(TciServer& s) {
        return s.m_clients.isEmpty() ? QString() : s.m_clients.first().protocol->generateInitBurst();
    }

    // The VFO-B route builder itself. Driven directly rather than through
    // handleSplitRequest()/handleVfoRequest(), because those resolve their RX
    // slice via TciProtocol::resolveSliceForTrx(), which returns null on a model
    // that is not connected to real hardware — every assertion below it would
    // then pass without the code under test ever running.
    static void createVfoB(TciServer& s, TciClient* c,
                           const TciProtocol::VfoRequest& r, SliceModel* rx,
                           const QString& routeConfirmation, bool splitOnly) {
        s.createTxSliceForVfoB(c, r, rx, routeConfirmation, splitOnly);
    }
    static void setSplitRequested(TciServer& s, bool on) {
        s.m_routingState.setSplitRequested(on);
    }
    static bool pendingVfoBCreate(TciServer& s) {
        return s.m_pendingVfoBCreate.has_value();
    }

    // Runs promoteTxSliceAndContinue and reports whether the continuation ran at
    // all — the distinction that matters, since a continuation that never runs
    // strands its caller's route transition rather than failing it.
    static void promote(TciServer& s, int sliceId, bool* answered, bool* selected) {
        *answered = false;
        *selected = false;
        s.promoteTxSliceAndContinue(sliceId, [answered, selected](bool ok) {
            *answered = true;
            *selected = ok;
        });
    }
};
#endif

// ── The raw-TX edge TciServer waits on ────────────────────────────────────
static void testTransmitEdgeIsPublished()
{
    RadioModel model;
    prepareTxFixture(model);

    QSignalSpy edges(&model, &RadioModel::radioTransmittingChanged);

    // Exactly the call TciServer::handleTrxRequest makes for a WSJT-X key.
    // The injected model has the explicit prerequisites to reach the seam.
    model.setTransmit(true, TransmitModel::PttSource::Dax);
    check(edges.size() == 1, "HL2 key publishes one radioTransmittingChanged");
    check(!edges.isEmpty() && edges.first().first().toBool(),
          "HL2 key publishes radioTransmittingChanged(true)");
    check(model.isRadioTransmitting(), "HL2 key leaves isRadioTransmitting() true");

    // Idempotent: a repeat request is not a new edge, or clients would see a
    // fresh transmit session for every duplicate WSJT-X trx:true.
    model.setTransmit(true, TransmitModel::PttSource::Dax);
    check(edges.size() == 1, "a repeated HL2 key does not republish the edge");

    model.setTransmit(false, TransmitModel::PttSource::Dax);
    check(edges.size() == 2, "HL2 unkey publishes a second edge");
    check(edges.size() == 2 && !edges.at(1).first().toBool(),
          "HL2 unkey publishes radioTransmittingChanged(false)");
    check(!model.isRadioTransmitting(), "HL2 unkey leaves isRadioTransmitting() false");
}

// The MOX button and the PTT coordinator key through moxCommandIssued, NOT
// through setTransmit(). A fix applied to only one of the two leaves a TCI
// client blind to operator-initiated transmits -- which is the shape of bug
// that passes every bridge test and fails on the real button.
static void testMoxPathPublishesTheSameEdge()
{
    RadioModel model;
    prepareTxFixture(model);

    QSignalSpy edges(&model, &RadioModel::radioTransmittingChanged);

    model.transmitModel().setMox(true);
    check(edges.size() == 1 && edges.first().first().toBool(),
          "HL2 MOX-on publishes radioTransmittingChanged(true)");

    model.transmitModel().setMox(false);
    check(edges.size() == 2 && !edges.at(1).first().toBool(),
          "HL2 MOX-off publishes radioTransmittingChanged(false)");
}

// TUNE is the third keying path, and the one a fix applied to the other two
// silently misses. Hl2Backend::setTune() calls setKeying(), so a tune carrier
// IS a transmission — and TciServer's "already transmitting" guard reads
// isRadioTransmitting(), so leaving this edge unpublished let a TCI client key
// on top of a live tune carrier and drop the key out from under it on unkey.
static void testTunePathPublishesTheSameEdge()
{
    RadioModel model;
    prepareTxFixture(model);

    QSignalSpy edges(&model, &RadioModel::radioTransmittingChanged);

    // TCI/DAX-initiated tune is a real path (see TransmitModel::startTune).
    model.transmitModel().startTune(TransmitModel::PttSource::Dax);
    check(edges.size() == 1 && edges.first().first().toBool(),
          "HL2 TUNE-on publishes radioTransmittingChanged(true)");
    check(model.isRadioTransmitting(),
          "a tune carrier counts as the radio transmitting");

    model.transmitModel().stopTune();
    check(edges.size() == 2 && !edges.at(1).first().toBool(),
          "HL2 TUNE-off publishes radioTransmittingChanged(false)");
    check(!model.isRadioTransmitting(), "tune release clears the TX state");
}

// On Flex the edge is decoded from `interlock` status. A second publisher here
// would race the authoritative one and could report TX before the radio agreed.
static void testFlexEdgeStaysInterlockOwned()
{
    RadioModel model;
    model.connectToRadio(flexInfo());

    QSignalSpy edges(&model, &RadioModel::radioTransmittingChanged);
    QSignalSpy moxCommands(&model.transmitModel(), &TransmitModel::moxCommandIssued);
    model.setTransmit(true, TransmitModel::PttSource::Dax);
    model.transmitModel().noteActivePttSource(TransmitModel::PttSource::Dax);
    model.transmitModel().setMox(true);
    model.transmitModel().startTune(TransmitModel::PttSource::Dax);
    check(edges.isEmpty(),
          "Flex publishes no raw-TX edge from a command; interlock owns it");
    check(moxCommands.size() == 1,
          "Flex MOX assertion reaches command dispatch, not a preflight refusal");
}

#ifdef HAVE_WEBSOCKETS
// ── TUNE is visible to TCI clients (#3327) ────────────────────────────────
//
// A TCI tuner controller (ICOM AH-4 type) keys its tuner on `tune:` and stops
// the carrier with `tune:0,false`, repeating it until the server confirms.
struct TuneWire {
    RadioModel model;
    // Heap, unparented: onClientDisconnected() deleteLater()s it, as it would
    // a real socket's client.
    QPointer<TciClient> client{new TciClient};
    std::unique_ptr<TciServer> server;
    QStringList broadcasts;    // tx→all, in wire order
    QStringList toClient;      // everything the client received
    TuneWire() {
        prepareTxFixture(model);
        server = std::make_unique<TciServer>(&model);
        client->textSink = [this](const QString& m) {
            toClient << m.trimmed();
            return static_cast<qint64>(m.size());
        };
        Hl2TciSignalingTest::attach(*server, client, model);
        QObject::connect(server.get(), &TciServer::tciMessage,
                         [this](const QString& dir, const QString& m) {
            if (dir == QLatin1String("tx")) { broadcasts << m.trimmed(); }
        });
    }
    ~TuneWire() {
        server.reset();
        delete client.data();
    }
    void post(const QString& text) { emit client->textMessageReceived(text); }
    void send(const QString& text) {
        post(text);
        settle();
    }
    void disconnect() {
        emit client->disconnected();
        settle();
    }
    static void settle() {
        for (int i = 0; i < 5; ++i) { QCoreApplication::processEvents(); }
    }
    void clear() { broadcasts.clear(); toClient.clear(); }
};

// tune: follows the trx: edge of the carrier the same press keyed. An AH-4
// type controller that sees TUNE with no carrier reported asserts START into
// a carrier that is already up, and the AH-4 then acknowledges without tuning.
static void testLocalTuneIsBroadcastAfterTheCarrier()
{
    TuneWire w;
    w.model.transmitModel().startTune();
    TuneWire::settle();
    const int tuneOn = w.broadcasts.indexOf(QStringLiteral("tune:0,true;"));
    const int trxOn = w.broadcasts.indexOf(QStringLiteral("trx:0,true;"));
    check(tuneOn >= 0, "an operator TUNE press is broadcast as tune:0,true");
    check(trxOn >= 0, "fixture: the tune carrier is broadcast as trx:0,true");
    check(tuneOn >= 0 && trxOn < tuneOn, "tune:0,true goes out after trx:0,true");
    check(w.broadcasts.count(QStringLiteral("tune:0,true;")) == 1,
          "one tune press is one tune:true edge");
    check(Hl2TciSignalingTest::initBurst(*w.server).contains(QStringLiteral("tune:0,true;")),
          "a client joining mid-tune learns it from the init burst");

    w.clear();
    w.model.transmitModel().stopTune();
    TuneWire::settle();
    const int tuneOff = w.broadcasts.indexOf(QStringLiteral("tune:0,false;"));
    const int trxOff = w.broadcasts.indexOf(QStringLiteral("trx:0,false;"));
    check(tuneOff >= 0, "releasing TUNE is broadcast as tune:0,false");
    check(tuneOff >= 0 && trxOff >= 0 && trxOff < tuneOff, "tune:0,false goes out after trx:0,false");
    check(Hl2TciSignalingTest::initBurst(*w.server).contains(QStringLiteral("tune:0,false;")),
          "the init burst reports an idle tune");
}

// A tune the radio reports (Flex `transmit tune=1`, e.g. TUNE pressed in
// another client) arrives as status with no trx: edge of its own, so the
// tune edge has to be published from the model, not ride on a trx: edge.
static void testRadioReportedTuneIsBroadcast()
{
    // No connectToRadio(): a default model already speaks the Flex command
    // plane, and a failed connect resets TX state, racing the tune under test.
    RadioModel model;
    TciServer server(&model);
    QStringList broadcasts;
    QObject::connect(&server, &TciServer::tciMessage,
                     [&broadcasts](const QString& dir, const QString& m) {
        if (dir == QLatin1String("tx")) { broadcasts << m.trimmed(); }
    });
    TransmitDelta on;
    on.tune = true;
    model.transmitModel().applyChanges(on);
    TuneWire::settle();
    check(broadcasts.filter(QStringLiteral("trx:")).isEmpty(),
          "fixture: a status-only tune carries no trx: edge");
    check(broadcasts.filter(QStringLiteral("tune:")) == QStringList{QStringLiteral("tune:0,true;")},
          "a radio-reported tune is broadcast as tune:0,true");
    TransmitDelta off;
    off.tune = false;
    model.transmitModel().applyChanges(off);
    TuneWire::settle();
    check(broadcasts.filter(QStringLiteral("tune:")).value(1) == QStringLiteral("tune:0,false;"),
          "a radio-reported tune release is broadcast as tune:0,false");
}

// The controller's carrier-first sequence (HB9DUT, documented for Thetis):
// it sees the carrier before TUNE, stops the tune, asserts START itself and
// restarts it over TCI. Each step must be honoured and confirmed.
static void testCarrierFirstControllerRestartsTheTune()
{
    TuneWire w;
    w.model.transmitModel().startTune();
    TuneWire::settle();
    check(w.toClient.indexOf(QStringLiteral("trx:0,true;"))
              < w.toClient.indexOf(QStringLiteral("tune:0,true;")),
          "the controller learns of the carrier before the tune");
    w.clear();
    w.send(QStringLiteral("tune:0,false;"));
    check(!w.model.transmitModel().isTuning()
              && w.toClient.contains(QStringLiteral("trx:0,false;"))
              && w.toClient.contains(QStringLiteral("tune:0,false;")),
          "the controller's stop ends the carrier and is confirmed");
    w.clear();
    w.send(QStringLiteral("tune:0,true;"));
    check(w.model.transmitModel().isTuning()
              && w.toClient.contains(QStringLiteral("tune:0,true;")),
          "the controller's restart keys the tune and is confirmed");
    w.send(QStringLiteral("tune:0,false;"));
}

// RFC #7720: an in-process client (a CTR2 USB link carrying TCI) is a client
// like any other, and what it keys ends with it (Principle VI).
static void testInProcessClientKeyDiesWithIt()
{
    for (int scenario = 0; scenario != 2; ++scenario) {
        RadioModel model;
        prepareTxFixture(model);
        auto server = std::make_unique<TciServer>(&model);
        QString why;
        check(server->attachLocalClient(QStringLiteral("CTR2-Max"), &why) == nullptr
                  && !why.isEmpty(),
              "no in-process client while the TCI server is off, and the reason is given");
        Hl2TciSignalingTest::setRunning(*server, true);
        QPointer<TciLocalClient> usb = server->attachLocalClient(QStringLiteral("CTR2-Max"), &why);
        check(usb, "an in-process client attaches while the server runs");
        if (!usb) { return; }
        QStringList received;
        QString closedReason;
        QObject::connect(usb, &TciLocalClient::textReceived,
                         [&received](const QString& t) { received << t; });
        QObject::connect(usb, &TciLocalClient::closed,
                         [&closedReason](const QString& r) { closedReason = r; });
        TuneWire::settle();
        check(received.isEmpty(), "nothing reaches it before start()");
        usb->start();
        check(received.join(QString()).contains(QStringLiteral("protocol:"))
                  && received.join(QString()).contains(QStringLiteral("ready;")),
              "start() delivers the init burst held since attaching");
        const QVector<TciClientInfo> clients = server->connectedClients();
        check(clients.size() == 1 && clients[0].localLabel == QStringLiteral("CTR2-Max"),
              "it is listed by its label");
        check(usb->sendText(QStringLiteral("tune:0,true;")), "its text is accepted");
        TuneWire::settle();
        check(model.transmitModel().isTuning(), "fixture: the in-process client's tune keys");
        if (scenario == 0) {
            delete usb.data();
            TuneWire::settle();
            check(!model.transmitModel().isTuning(),
                  "deleting the in-process client stops the tune it started");
            check(server->connectedClients().isEmpty(), "and removes the client");
        } else {
            server->stop();
            // stop() deleteLater()s its clients; their deletion tells this one.
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            TuneWire::settle();
            check(!model.transmitModel().isTuning(), "stopping the server stops its tune");
            check(!closedReason.isEmpty(), "the in-process client is told the session ended");
            check(!usb || !usb->sendText(QStringLiteral("tune:0,true;")),
                  "and it can send nothing more");
            delete usb.data();
        }
        Hl2TciSignalingTest::setRunning(*server, false);
    }
}

// The same for a PTT key (trx). An in-process client's key has no I/O-worker
// ingress request: the server takes its own producer's request, as for any
// client whose text it did not get from the worker. (A CW key, `keyer`, is
// released by the same disconnect path, releaseTciKeyer(); this HL2 fixture
// declines a remote CW key, so it cannot show one held.)
static void testInProcessClientTrxDiesWithIt()
{
    RadioModel model;
    prepareTxFixture(model);
    auto server = std::make_unique<TciServer>(&model);
    Hl2TciSignalingTest::setRunning(*server, true);
    QPointer<TciLocalClient> usb = server->attachLocalClient(QStringLiteral("CTR2-Max"));
    check(usb, "fixture: an in-process client attaches");
    if (!usb) { return; }
    usb->start();
    usb->sendText(QStringLiteral("trx:0,true;"));
    TuneWire::settle();
    check(model.transmitModel().isTransmitting() || model.isRadioTransmitting(),
          "fixture: the in-process client's trx keys");
    delete usb.data();
    TuneWire::settle();
    check(!model.transmitModel().isTransmitting() && !model.isRadioTransmitting(),
          "deleting the in-process client releases its trx key");
    Hl2TciSignalingTest::setRunning(*server, false);
}

// The label comes from the device's USB descriptor strings, and the attach and
// detach lines are emitted .noquote(): a line break in it must not start a
// forged record in the log (#5087).
static QStringList g_catLog;
static void captureCatLog(QtMsgType, const QMessageLogContext& ctx, const QString& msg)
{
    if (ctx.category && qstrcmp(ctx.category, "aether.cat") == 0) {
        g_catLog << msg;
    }
}

static void testInProcessLabelIsEscapedInTheLog()
{
    RadioModel model;
    prepareTxFixture(model);
    auto server = std::make_unique<TciServer>(&model);
    Hl2TciSignalingTest::setRunning(*server, true);
    QLoggingCategory::setFilterRules(QStringLiteral("aether.cat.info=true"));
    g_catLog.clear();
    const QtMessageHandler previous = qInstallMessageHandler(captureCatLog);
    QPointer<TciLocalClient> usb = server->attachLocalClient(
        QStringLiteral("CTR2 \"x\"\r\nTciServer: forged"));
    const bool attached = !usb.isNull();
    if (attached) {
        delete usb.data();
        TuneWire::settle();
    }
    qInstallMessageHandler(previous);
    QLoggingCategory::setFilterRules(QString());
    Hl2TciSignalingTest::setRunning(*server, false);
    check(attached, "fixture: an in-process client attaches");
    QStringList lines;
    for (const QString& m : std::as_const(g_catLog)) {
        if (m.contains(QStringLiteral("in-process client"))) {
            lines << m;
        }
    }
    check(lines.size() == 2, "fixture: the attach and detach lines are logged");
    for (const QString& m : std::as_const(lines)) {
        check(!m.contains(QLatin1Char('\n')) && !m.contains(QLatin1Char('\r')),
              "a line break in the label does not reach the log");
        check(m.contains(QStringLiteral("\\x0d\\x0aTciServer: forged"))
                  && m.contains(QStringLiteral("CTR2 \\\"x\\\"")),
              "the label is logged escaped");
    }
}

// A TCI-started tune has no TxCoordinator producer: nothing but this server
// can end it when its client goes away (Principle VI).
static void testTciTuneDiesWithItsClient()
{
    {
        TuneWire w;
        w.send(QStringLiteral("tune:0,true;"));
        check(w.model.transmitModel().isTuning(), "fixture: the TCI tune is up");
        w.disconnect();
        check(!w.model.transmitModel().isTuning(),
              "the requester's disconnect stops the tune it started");
        check(w.broadcasts.contains(QStringLiteral("tune:0,false;")),
              "that stop is broadcast");
    }
    {
        TuneWire w;
        w.post(QStringLiteral("tune:0,true;"));   // still queued...
        w.disconnect();                           // ...when the client drops
        check(!w.model.transmitModel().isTuning(),
              "a start whose client is gone before it runs keys nothing");
    }
    {
        TuneWire w;
        w.send(QStringLiteral("tune:0,true;"));
        w.server.reset();
        check(!w.model.transmitModel().isTuning(),
              "server teardown stops a tune a TCI client started");
    }
    {
        TuneWire w;
        w.model.transmitModel().startTune();
        TuneWire::settle();
        w.send(QStringLiteral("tune:0,true;"));   // joins a running tune
        w.disconnect();
        check(w.model.transmitModel().isTuning(),
              "a client leaving does not stop the operator's own tune");
        w.model.transmitModel().stopTune();
    }
}

static void testTciTuneRequestIsConfirmed()
{
    TuneWire w;
    w.send(QStringLiteral("tune:0,true;"));
    check(w.model.transmitModel().isTuning(), "tune:0,true over TCI starts the tune");
    check(w.toClient.count(QStringLiteral("tune:0,true;")) == 1,
          "the requesting client is told the tune started, once");

    w.clear();
    w.send(QStringLiteral("tune:0,false;"));
    check(!w.model.transmitModel().isTuning(), "tune:0,false over TCI stops the tune");
    check(w.toClient.count(QStringLiteral("tune:0,false;")) == 1,
          "the requesting client is told the tune stopped, once");

    // The client repeats its stop until it hears one. A stop that moves
    // nothing still has to answer, exactly once.
    w.clear();
    w.send(QStringLiteral("tune:0,false;"));
    check(w.toClient == QStringList{QStringLiteral("tune:0,false;")},
          "a stop with no tune running is answered tune:0,false, once");

    // Tune is radio-wide; the edge a TCI client caused is reported in the
    // trx that client addressed, so it can match its own request.
    w.clear();
    w.send(QStringLiteral("tune:1,true;"));
    check(w.broadcasts.contains(QStringLiteral("tune:1,true;")),
          "a TCI tune is reported in the requester's trx");
    w.send(QStringLiteral("tune:1,false;"));
    check(!w.model.transmitModel().isTuning(), "fixture: tune:1,false stops it");

    // A malformed trx never starts a carrier, and is still answered.
    w.clear();
    w.send(QStringLiteral("tune:-1,true;"));
    check(!w.model.transmitModel().isTuning(), "tune:-1,true starts nothing");
    check(w.toClient == QStringList{QStringLiteral("tune:0,false;")},
          "tune:-1,true is answered with the real state");
    check(w.broadcasts.isEmpty(), "a stop that changed nothing is not broadcast");

    // A start the tune admission refuses re-emits tuneChanged(false) to resync
    // the TUNE button. That is not an edge and must not reach the wire.
    w.clear();
    w.model.transmitModel().setTuneAdmission([] { return QStringLiteral("blocked for test"); });
    w.model.transmitModel().startTune();
    TuneWire::settle();
    check(!w.model.transmitModel().isTuning(), "fixture: the tune admission refuses");
    check(w.broadcasts.filter(QStringLiteral("tune:")).isEmpty(),
          "a tuneChanged that changes nothing is not broadcast");
}
#endif

static void testBackendControlCapabilities()
{
    RadioModel model;
    model.connectToRadio(hl2Info());
    const auto hl2 = model.backendCapabilities();
    check(!hl2.radioBandStack && !hl2.radioGraphicEqControl,
          "HL2 uses direct tuning and host graphic EQ");
    check(model.panStream() == nullptr,
          "HL2 has no PanadapterStream, hence no DAX data plane");

    model.connectToRadio(flexInfo());
    const auto flex = model.backendCapabilities();
    check(flex.radioBandStack && flex.radioGraphicEqControl && flex.speechProcessorControl,
          "switching to Flex restores band-stack, graphic EQ and processor support");
}

#ifdef HAVE_WEBSOCKETS
// The predicate that keeps prepareTxAudio() from arranging a radio-side DAX TX
// route on a radio that has no such thing.
static void testTciSeesHostModulation()
{
    RadioModel model;
    TciServer server(&model);
    check(!Hl2TciSignalingTest::hostModulating(server),
          "Flex modulates on-radio: TCI arranges the DAX TX route");

    model.connectToRadio(hl2Info());
    check(Hl2TciSignalingTest::hostModulating(server),
          "HL2 host-modulates: TCI skips the Flex DAX TX route entirely");
}
#endif

// ── Refusing to key, without faking a transmit ────────────────────────────
//
// setTransmit() refuses a key on a backend reporting canTransmit=false. MOX and
// TUNE do not go through it -- they reach the seam through mox/tuneCommandIssued
// -- and had no such test, so with the HL2 transmit gate closed the backend
// logged "key refused" and returned while this side published the raw-TX edge
// anyway. TciServer then broadcast trx:...,true; for a transmission that never
// happened, and its "already transmitting" guard rejected the next genuine TCI
// key: nothing on the air, and TCI keying dead until the flag cleared.
static void testRefusedKeyPublishesNoTransmitEdge()
{
    // Reproduce the gate the way the product closes it: an automation run with
    // no ALLOW_TX. Hl2Backend decides m_txAllowed once, in its constructor, so
    // the environment has to be set before the backend is built.
    qputenv("AETHER_AUTOMATION", "1");
    qunsetenv("AETHER_AUTOMATION_ALLOW_TX");

    RadioModel model;
    prepareTxFixture(model);
    check(!model.backendCapabilities().canTransmit,
          "fixture precondition: the HL2 transmit gate is closed");

    QSignalSpy edges(&model, &RadioModel::radioTransmittingChanged);

    model.transmitModel().setMox(true);
    check(edges.isEmpty(), "a refused MOX publishes no raw-TX edge");
    check(!model.isRadioTransmitting(),
          "a refused MOX leaves isRadioTransmitting() false");
    check(!model.transmitModel().isTransmitting(),
          "a refused MOX rolls back the optimistic MOX state");

    // TUNE is the path a fix applied only to MOX would miss, and the one that
    // latches: TransmitModel sets m_tune before the seam ever refuses.
    model.transmitModel().startTune(TransmitModel::PttSource::Dax);
    check(edges.isEmpty(), "a refused TUNE publishes no raw-TX edge");
    check(!model.transmitModel().isTuning(),
          "a refused TUNE does not leave the TUNE button latched on");

    // The TCI hardware-PTT path. It keys through requestPttOn() -> setMox(),
    // so it is refused in the preflight before any optimistic state is built.
    model.transmitModel().requestPttOn(TransmitModel::PttSource::TciHardware);
    check(edges.isEmpty(), "a refused TCI hardware PTT publishes no raw-TX edge");
    check(!model.transmitModel().isTransmitting(),
          "a refused TCI hardware PTT does not report a transmit");

#ifdef HAVE_WEBSOCKETS
    // Refused over TCI: the wire must not claim a tune that never keyed, and
    // the requester is told the truth instead of nothing.
    {
        TuneWire w;
        w.send(QStringLiteral("tune:0,true;"));
        check(!w.model.transmitModel().isTuning(), "a refused TCI tune does not latch");
        check(!w.broadcasts.contains(QStringLiteral("tune:0,true;"))
                  && !w.toClient.contains(QStringLiteral("tune:0,true;")),
              "a refused TCI tune never reaches the wire as tune:0,true");
        check(w.toClient == QStringList{QStringLiteral("tune:0,false;")},
              "a refused TCI tune answers the requester tune:0,false");
    }
#endif

    qunsetenv("AETHER_AUTOMATION");
}

#ifdef HAVE_WEBSOCKETS
// ── VFO B / split on a radio that has neither ─────────────────────────────
//
// WSJT-X with Split = Rig (or Fake It) sends split_enable:0,true; before it
// transmits. On a single-slice radio that resolves to RouteAction::Create,
// which issued a Flex `slice create` -- swallowed by a radio that speaks HPSDR,
// with a completion callback that therefore never ran. The route transition
// opened around it never closed, and handleTrxRequest() defers every trx:true
// while one is in flight, so WSJT-X could not transmit again for the rest of
// the connection with the rig still showing connected throughout.
//
// The capacity check ahead of the create does NOT catch this: maxSlices() is
// the model-string-derived Flex estimate, so a one-slice HL2 looks like it has
// room to make a second.
static void testSeamBackendCannotWedgeOnVfoB()
{
    RadioModel model;
    model.connectToRadio(hl2Info());

    QString error;
    if (!model.automationApplySliceFixture(0, QString(), &error)) {
        check(false, "fixture precondition: a slice exists to route from");
        std::fprintf(stderr, "  (%s)\n", qPrintable(error));
        return;
    }
    // The HL2's single slice IS its transmitter (Hl2Backend publishes
    // txSlice=true); the fixture seeds tx=0, so say so explicitly.
    SliceDelta txFlag;
    txFlag.txSlice = true;
    model.slice(0)->applyChanges(txFlag);
    // maxSlices() now reports what the BACKEND says, not the Flex model-string
    // estimate — so on a backend that is not connected (this fixture) it is 1,
    // and the CAPACITY guard is what refuses rather than the command-plane one.
    //
    // Which guard refuses is not the subject. The subject is that whichever one
    // does, it must not strand the route transition — so the precondition now
    // pins the honest capacity instead of an over-report, and every invariant
    // below is unchanged.
    check(model.maxSlices() == 1,
          "fixture precondition: maxSlices() reports the backend's own capacity");

    TciServer server(&model);
    TciClient client;

    // What handleSplitRequest() does for WSJT-X's split_enable:0,true; once
    // resolveVfoB() has returned RouteAction::Create: split already latched
    // optimistically, the confirmation held back until the route exists.
    Hl2TciSignalingTest::setSplitRequested(server, true);
    Hl2TciSignalingTest::createVfoB(server, &client,
                                    TciProtocol::VfoRequest{0, 1, 14074000},
                                    model.slice(0),
                                    QStringLiteral("split_enable:0,true;"), true);

    check(!Hl2TciSignalingTest::routeTransitionInFlight(server),
          "a refused VFO-B create leaves no route transition in flight");
    check(!Hl2TciSignalingTest::pendingVfoBCreate(server),
          "a refused VFO-B create leaves no create pending on a reply that "
          "will never arrive");
    check(!Hl2TciSignalingTest::splitRequested(server),
          "a refused split is rolled back, not left half-armed");

    // The whole point: the key that follows must not be deferred forever.
    Hl2TciSignalingTest::trx(server, &client,
                             TciProtocol::TrxRequest{0, true, QStringLiteral("tci")});
    check(!Hl2TciSignalingTest::hasPendingTrx(server),
          "the key after a refused split is handled, not queued behind a "
          "transition that never ends");

    // The plain channel-1 VFO route (WSJT-X's Fake It band hop) takes the same
    // path with no split confirmation to withdraw.
    Hl2TciSignalingTest::createVfoB(server, &client,
                                    TciProtocol::VfoRequest{0, 1, 7074000},
                                    model.slice(0), QString(), false);
    check(!Hl2TciSignalingTest::routeTransitionInFlight(server),
          "a refused VFO-B tune leaves no route transition in flight");
}


// promoteTxSliceAndContinue() has the same shape of trap: `slice set N tx=1` is
// Flex text with no seam counterpart, and every caller opens a route transition
// around it. A continuation that never runs strands that transition, so the
// contract on a seam backend is to ANSWER -- false is fine, silence is not.
static void testSeamBackendPromoteAlwaysAnswers()
{
    // setBackendForTest, as prepareTxFixture does: it opens TX admission as
    // RadioModel::onConnected() does. connectToRadio() to an address that never
    // answers leaves admission closed, and requestTxSlice refuses the promotion.
    RadioModel model;
    model.setBackendForTest(std::make_unique<hl2::Hl2Backend>(), QStringLiteral("hl2"));

    QString error;
    if (!model.automationApplySliceFixture(0, QString(), &error)) {
        check(false, "fixture precondition: a slice exists to promote");
        return;
    }
    check(!model.slice(0)->isTxSlice(),
          "fixture precondition: the FIXTURE seeded tx=0 on this slice");

    auto* hl2 = dynamic_cast<hl2::Hl2Backend*>(model.backend());
    check(hl2 != nullptr, "fixture precondition: the HL2 backend is live");
    if (!hl2) { return; }
    // A TCI client promotes a slice on a connected radio.
    hl2::Hl2TxGateTestAccess::setConnected(*hl2, true);

    TciServer server(&model);
    bool answered = false, selected = false;
    Hl2TciSignalingTest::promote(server, 0, &answered, &selected);
    check(answered, "promoteTxSliceAndContinue answers on a seam backend");
    // There IS a seam verb now (IRadioBackend::setTxSlice), so this no longer
    // answers a flat "not selected". It asks the backend and reports what the
    // backend says — and the backend's answer for slice 0 is that it already
    // owns transmit, which it CONFIRMS by republishing rather than returning
    // silently. The fixture's seeded tx=0 was the disagreement, and the
    // backend's answer is the one that survives it.
    //
    // The contract this test exists for is unchanged and is the line above:
    // ANSWER. False is fine, silence strands the route transition.
    check(selected, "it reports the backend's answer: slice 0 already owns transmit");
    check(model.slice(0)->isTxSlice(),
          "and the backend's republish corrected the model's seeded tx=0");

    // A slice that is ALREADY the TX slice still succeeds without a command:
    // this is the path every HL2 TCI key takes, and it must not regress.
    SliceDelta txFlag;
    txFlag.txSlice = true;
    model.slice(0)->applyChanges(txFlag);
    Hl2TciSignalingTest::promote(server, 0, &answered, &selected);
    check(answered && selected,
          "an already-TX slice is selected with no command at all");
    hl2::Hl2TxGateTestAccess::setConnected(*hl2, false);
}
#endif

// ── TCI TX audio reaching a local modulator ───────────────────────────────
static void testHostModulatedTxAudio()
{
    AudioEngine audio;
    TxCoordinator coordinator([](const auto&, auto) {});
    const auto operation = coordinator.acquire(coordinator.registerActor({true, 0}), TxCoordinator::monotonicMs()).operation;
    const auto context = coordinator.mediaContext(coordinator.registerProducer(), operation);

    // The exact frame TciServer hands over: float32 interleaved stereo at
    // 24 kHz, already gain- and overflow-processed, L == R (WSJT-X duplicates).
    constexpr int kFrames = 8;
    QByteArray in(kFrames * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* f = reinterpret_cast<float*>(in.data());
    for (int n = 0; n < kFrames; ++n) {
        const float v = 0.25f * static_cast<float>(n - 4);   // spans negative and positive
        f[2 * n]     = v;
        f[2 * n + 1] = v;
    }

    const auto output = std::make_shared<AetherSDR::FlexTxAudio>(std::make_shared<AetherSDR::ReceiveDataEpoch>(), nullptr);
    audio.setTxAudioSession({output, {}});
    // ---- Flex, no TX stream: nothing goes anywhere (unchanged behavior) ----
    {
        QSignalSpy monitor(&audio, &AudioEngine::txFinalMonitorPcmReady);
        QSignalSpy packets(output.get(), &AetherSDR::FlexTxAudio::packetReady);
        audio.setHostModulation(false);
        audio.feedTciTxAudio(in, context);
        check(monitor.isEmpty() && packets.isEmpty(),
              "no TX stream and no host modulation: TCI audio is dropped");
    }

    // ---- Host-modulating backend: the local modulator gets it ----
    QSignalSpy monitor(&audio, &AudioEngine::txFinalMonitorPcmReady);
    QSignalSpy packets(output.get(), &AetherSDR::FlexTxAudio::packetReady);
    audio.setHostModulation(true);
    audio.feedTciTxAudio(in, context);

    check(monitor.size() == 1,
          "host modulation: TCI audio reaches the final-monitor tap");
    check(packets.isEmpty(),
          "host modulation: no VITA-49 packet is built (there is no stream)");
    if (monitor.isEmpty())
        return;

    // TCI audio must arrive marked client-leveled: the sender owns its level
    // (WSJT-X's Pwr slider is a digital attenuator on this very stream), so
    // the HL2 modulator bypasses its ALC for it (#4796). The mic chain emits
    // Microphone; feedTciTxAudio is the external-client path.
    //
    // COMPARE THE ENUM, NEVER toBool(). This read `at(1).toBool()` while the
    // argument was a bool, and kept compiling when it became TxAudioSource —
    // where toBool() goes enum -> int -> bool and reads BOTH ClientLeveled(1)
    // and EngineGenerated(2) as true. The assertion stayed green through a
    // deliberate reversal of the tag, which is the exact #4796 regression it
    // exists to catch. Anything asserting on this signal compares the enum.
    check(monitor.first().size() >= 2
              && monitor.first().at(1).value<AetherSDR::TxAudioSource>()
                     == AetherSDR::TxAudioSource::ClientLeveled,
          "host modulation: TCI audio is marked client-leveled at the tap");

    // MainWindow routes that tap to RadioModel::submitTxAudio(), whose HL2
    // implementation requires int16 interleaved stereo at 24 kHz and averages
    // L/R. Stereo must survive, or the averaging halves every sample.
    const QByteArray out = monitor.first().first().toByteArray();
    check(out.size() == kFrames * 2 * static_cast<int>(sizeof(qint16)),
          "host modulation: output is int16 STEREO, one sample per input sample");

    const auto* o = reinterpret_cast<const qint16*>(out.constData());
    bool converted = true;
    for (int n = 0; n < kFrames; ++n) {
        const qint16 want = static_cast<qint16>(f[2 * n] * 32768.0f);
        if (o[2 * n] != want || o[2 * n + 1] != want)
            converted = false;
    }
    check(converted, "host modulation: float32 -> int16 is a plain full-scale map");
}

// ── Per-mode default passband ─────────────────────────────────────────────
// WSJT-X selects DIGU. Before this table the HL2's passband was simply sticky,
// so arriving at DIGU from CW handed the decoder a ~500 Hz window and it
// decoded nothing -- with the mode visibly correct, which is what made it hard
// to see. A radio that owns its DSP echoes a mode-appropriate filter and heals
// this; we own the DSP, so nothing does.
static void testModeDefaultPassband()
{
    hl2::Hl2Backend backend;

    int low = 0, high = 0;
    int deltas = 0;
    QObject::connect(&backend, &IRadioBackend::sliceChanged, &backend,
                     [&](int, const SliceDelta& d) {
        if (d.filterLow)  low  = *d.filterLow;
        if (d.filterHigh) high = *d.filterHigh;
        ++deltas;
    });

    // Arrive at DIGU from CW, the case that broke: a CW-width filter must not
    // survive into the mode the decoder runs in.
    backend.setSliceMode(0, QStringLiteral("CWU"));
    const int cwWidth = high - low;
    check(cwWidth > 0 && cwWidth <= 900,
          "CWU gets a CW-width passband, not the SSB default");

    // "CW" is the spelling TciProtocol produces for TCI's `cw` and the one a
    // Flex reports; only "CWU" was recognised, so plain CW silently landed on
    // the USB fallback -- right mode indicator, wrong detector and passband.
    backend.setSliceMode(0, QStringLiteral("USB"));
    backend.setSliceMode(0, QStringLiteral("CW"));
    check(high - low <= 900, "plain \"CW\" is CW, not the USB fallback");

    backend.setSliceMode(0, QStringLiteral("DIGU"));
    check(low > 0 && high > 0, "DIGU passband is upper-sideband (both bounds positive)");
    check(high - low >= 2500,
          "DIGU passband is wide enough for WSJT-X's 3 kHz decode window");

    // DIGL is the mirror. A positive passband here is the bug SliceModel's
    // polarity normalizer would silently paper over, so assert the sign.
    backend.setSliceMode(0, QStringLiteral("DIGL"));
    check(low < 0 && high < 0, "DIGL passband is lower-sideband (both bounds negative)");
    check(high - low >= 2500, "DIGL passband is as wide as DIGU");

    // AM straddles the carrier -- an envelope detector fed a one-sided passband
    // is detecting a suppressed-carrier signal and sounds distorted, not silent.
    backend.setSliceMode(0, QStringLiteral("AM"));
    check(low < 0 && high > 0, "AM passband straddles the carrier");

    // An operator's own filter edit must survive until the NEXT mode change,
    // or every deliberate narrowing would be undone by a repeated mode set.
    backend.setSliceMode(0, QStringLiteral("DIGU"));
    backend.setSliceFilter(0, 500, 2000);
    backend.setSliceMode(0, QStringLiteral("DIGU"));
    check(low == 500 && high == 2000,
          "re-selecting the SAME mode leaves an operator filter edit alone");
}

// ── DIGU/DIGL default AGC (#5629) ─────────────────────────────────────────
// Medium AGC lifts the noise between FT8 frames into WSJT-X's noise reference,
// which costs weak decodes beside a strong neighbour. The data modes therefore
// open with AGC off, and the receiver's own AGC returns on leaving them.
static void testDigitalModeDefaultAgc()
{
    // Before the operator has set an AGC, capture falls back to the receiver,
    // and must read the mode held behind a data mode's off.
    {
        hl2::Hl2Backend fresh;
        fresh.setSliceMode(0, QStringLiteral("DIGU"));
        check(fresh.currentOperatingState().agcMode == QStringLiteral("med"),
              "with no AGC set yet, capture reads the held mode, not the off");
    }

    hl2::Hl2Backend backend;

    QString agc;
    QObject::connect(&backend, &IRadioBackend::sliceChanged, &backend,
                     [&](int, const SliceDelta& d) {
        if (d.agcMode) agc = *d.agcMode;
    });

    backend.setSliceMode(0, QStringLiteral("LSB"));
    backend.setSliceAgc(0, QStringLiteral("slow"), 65);
    check(agc == QStringLiteral("slow"), "the operator's AGC is in force in LSB");

    backend.setSliceMode(0, QStringLiteral("DIGU"));
    check(agc == QStringLiteral("off"), "entering DIGU turns AGC off");
    check(backend.currentOperatingState().agcMode == QStringLiteral("slow"),
          "the data mode's off is not captured as the operator's AGC");

    backend.setSliceMode(0, QStringLiteral("DIGL"));
    check(agc == QStringLiteral("off"), "DIGU to DIGL keeps AGC off");

    backend.setSliceMode(0, QStringLiteral("USB"));
    check(agc == QStringLiteral("slow"),
          "leaving the data modes restores the AGC held before them");

    agc.clear();   // so the check cannot pass on the earlier publish
    backend.setSliceMode(0, QStringLiteral("CWU"));
    check(agc == QStringLiteral("slow"), "a non-data mode change leaves AGC alone");

    // An operator's own AGC choice inside a data mode survives re-selecting
    // the mode, and is theirs to keep on leaving it.
    backend.setSliceMode(0, QStringLiteral("DIGL"));
    check(agc == QStringLiteral("off"), "entering DIGL turns AGC off");
    backend.setSliceAgc(0, QStringLiteral("fast"), 65);
    backend.setSliceMode(0, QStringLiteral("DIGL"));
    check(agc == QStringLiteral("fast"),
          "re-selecting the same data mode leaves an operator AGC choice alone");
    backend.setSliceMode(0, QStringLiteral("USB"));
    check(agc == QStringLiteral("fast"),
          "an AGC the operator set inside a data mode is kept on leaving it");

    // A threshold change inside a data mode must not persist the off. It
    // arrives with no mode, or with the slice's current mode repeated.
    backend.setSliceMode(0, QStringLiteral("DIGU"));
    backend.setSliceAgc(0, QString(), 40);
    backend.setSliceAgc(0, QStringLiteral("off"), 45);
    check(agc == QStringLiteral("off"), "a threshold change keeps the data mode's off");
    check(backend.currentOperatingState().agcMode == QStringLiteral("fast"),
          "a threshold change in a data mode does not capture off");
    backend.setSliceMode(0, QStringLiteral("USB"));
    check(agc == QStringLiteral("fast"), "and the held AGC still returns afterwards");
}

// The AGC-off level is captured per receiver: the open receiver's new level
// over the remembered list, so a receiver that is not open keeps its own.
static void testAgcOffLevelCapture()
{
    hl2::Hl2Backend backend;
    RestoredRadioState remembered;
    remembered.agcOffLevels = {20, 61};
    backend.applyRestoredState(remembered);
    check(backend.currentOperatingState().agcOffLevels == QList<int>({20, 61}),
          "the remembered AGC-off levels are captured before any change");

    int captureAsks = 0;
    QObject::connect(&backend, &IRadioBackend::operatingStateChanged, &backend,
                     [&captureAsks] { ++captureAsks; });
    SliceAgcRequest request;
    request.field = SliceAgcRequest::Field::OffLevel;
    request.offLevel = 37;
    backend.requestSliceAgc(0, request);
    check(captureAsks == 1, "an AGC-off level change asks for a capture");
    check(backend.currentOperatingState().agcOffLevels == QList<int>({37, 61}),
          "the capture carries the new level and keeps the closed receiver's");
}

}  // namespace AetherSDR

int main(int argc, char** argv)
{
    // Before QCoreApplication: AudioEngine and RadioModel both read AppSettings,
    // and this test must not touch the operator's real configuration.
    TestSettingsProfile profile(QStringLiteral("hl2-tci-signaling-test"));
    QCoreApplication app(argc, argv);

    AetherSDR::testTransmitEdgeIsPublished();
    AetherSDR::testMoxPathPublishesTheSameEdge();
    AetherSDR::testTunePathPublishesTheSameEdge();
    AetherSDR::testFlexEdgeStaysInterlockOwned();
    AetherSDR::testBackendControlCapabilities();
#ifdef HAVE_WEBSOCKETS
    AetherSDR::testTciSeesHostModulation();
    AetherSDR::testSeamBackendCannotWedgeOnVfoB();
    AetherSDR::testSeamBackendPromoteAlwaysAnswers();
    AetherSDR::testLocalTuneIsBroadcastAfterTheCarrier();
    AetherSDR::testTciTuneRequestIsConfirmed();
    AetherSDR::testTciTuneDiesWithItsClient();
    AetherSDR::testInProcessClientKeyDiesWithIt();
    AetherSDR::testInProcessClientTrxDiesWithIt();
    AetherSDR::testInProcessLabelIsEscapedInTheLog();
    AetherSDR::testCarrierFirstControllerRestartsTheTune();
    AetherSDR::testRadioReportedTuneIsBroadcast();
#endif
    AetherSDR::testHostModulatedTxAudio();
    AetherSDR::testModeDefaultPassband();
    AetherSDR::testDigitalModeDefaultAgc();
    AetherSDR::testAgcOffLevelCapture();
    // Last: it closes the HL2 transmit gate through the environment, and every
    // test above needs it open.
    AetherSDR::testRefusedKeyPublishesNoTransmitEdge();

    if (AetherSDR::g_failures == 0)
        std::fprintf(stderr, "hl2_tci_signaling_test: all checks passed\n");
    return AetherSDR::g_failures == 0 ? 0 : 1;
}
