#include "FlexSliceStatusTestSupport.h"
#include "TestSettingsProfile.h"
#include "PanControlTestFixture.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/DigitalVoiceModeRegistry.h"
#include "core/QsoRecorder.h"
#include "core/RadioDiscovery.h"
#include "core/TciProtocol.h"
#include "core/TciKeepAlive.h"
#include "core/TciServer.h"
#include "core/TciTrxMap.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/InterlockStatusDelta.h"
#include "core/backends/flex/RadioConnection.h"
#include "core/backends/RadioCapabilities.h"
#include "core/backends/sim/SimBackend.h"
#include "models/DaxIqModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "IqStatusFixture.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QAbstractSocket>
#include <QEventLoop>
#include <QHostAddress>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QScopeGuard>
#include <QThread>
#include <QUrl>
#include <QWebSocket>

#include <cmath>
#include <cstring>
#include <cstdio>
#include <memory>
#include <utility>



namespace AetherSDR
{

namespace
{

// Qt calls the message handler on whichever thread logs, and TciServer,
// RadioConnection and the audio workers all log off the main thread while the
// test reads the capture on it. One mutex guards the sink pointer AND the list
// it points at, so a worker can neither append while the test reads nor append
// into a list the test has already detached (TSan, #6156).
QMutex       g_logSinkMutex;
QStringList* g_logSink = nullptr;

void setLogSink(QStringList* sink)
{
    QMutexLocker lock(&g_logSinkMutex);
    g_logSink = sink;
}

void captureLogHandler(QtMsgType, const QMessageLogContext&, const QString& msg)
{
    QMutexLocker lock(&g_logSinkMutex);
    if (g_logSink) {
        *g_logSink << msg;
    }
}

// Collect everything logged while `body` runs. aether.cat defaults to
// QtWarningMsg, so the info-level route line needs the rule as well as the
// handler.
template <typename Body>
QStringList captureCatLog(Body body)
{
    QStringList captured;
    setLogSink(&captured);
    const QtMessageHandler previous = qInstallMessageHandler(captureLogHandler);
    QLoggingCategory::setFilterRules(QStringLiteral("aether.cat.info=true"));

    body();

    QLoggingCategory::setFilterRules(QString());
    qInstallMessageHandler(previous);
    setLogSink(nullptr);
    return captured;
}

QString findLine(const QStringList& lines, const char* prefix)
{
    for (const QString& line : lines) {
        if (line.startsWith(QLatin1String(prefix))) {
            return line;
        }
    }
    return QString();
}

// An injected live TX-capable state source, not a radio peer. It gives this
// socket-free TCI test the normal backend capability and connection contract.
class TxCapableBackend final : public IRadioBackend
{
public:
    explicit TxCapableBackend(bool canTransmit = true) { caps.canTransmit = canTransmit; }
    RadioCapabilities caps;
    int txSelections{0};
    RadioCapabilities capabilities() const override { return caps; }
    void setTxSlice(int) override { ++txSelections; }
    bool isConnected() const override { return m_connected; }
    void setConnected(bool connected) { m_connected = connected; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}

private:
    bool m_connected{true};
};

} // namespace

class TciServerReviewTest
{
public:
    // #5985: the keepalive deadline, socket-free. The state machine probes
    // after the idle interval, aborts at the silent-drop window, and any frame
    // heard from the peer (a pong included) resets it.
    static bool keepAliveProbesAfterIdleAndAbortsAtTheWindow()
    {
        using K = TciKeepAlive;
        K k(0);
        for (qint64 t = 0; t < K::kIdleMs; t += 250) {
            if (k.poll(t) != K::Action::None) { return false; }
        }
        if (k.poll(K::kIdleMs) != K::Action::Ping || !k.probing()) { return false; }
        // One probe outstanding at a time; nothing more until the window.
        for (qint64 t = K::kIdleMs + 1; t < K::kSilentDropWindowMs; t += 250) {
            if (k.poll(t) != K::Action::None) { return false; }
        }
        if (k.poll(K::kSilentDropWindowMs) != K::Action::Abort || !k.expired()) { return false; }
        // Abort is reported once, and a late frame cannot revive the client.
        k.heard(K::kSilentDropWindowMs + 1);
        for (qint64 t = K::kSilentDropWindowMs; t < 4 * K::kSilentDropWindowMs; t += 500) {
            if (k.poll(t) != K::Action::None) { return false; }
        }
        return k.expired();
    }

    static bool keepAliveAnyFrameResetsTheDeadline()
    {
        using K = TciKeepAlive;
        K k(0);
        // A pong (or any frame) after each probe keeps the client indefinitely.
        qint64 t = 0;
        int pings = 0;
        for (int round = 0; round < 20; ++round) {
            for (qint64 step = 0; step <= K::kIdleMs; step += 500) {
                t += 500;
                const K::Action a = k.poll(t);
                if (a == K::Action::Abort) { return false; }
                if (a == K::Action::Ping) { ++pings; k.heard(t + 200); }
            }
        }
        // Traffic before the idle interval means no probe at all.
        K busy(0);
        for (qint64 u = 0; u < 10 * K::kSilentDropWindowMs; u += 1000) {
            busy.heard(u);
            if (busy.poll(u + 999) != K::Action::None) { return false; }
        }
        // A frame heard just before the window restarts the whole interval.
        K late(0);
        if (late.poll(K::kIdleMs) != K::Action::Ping) { return false; }
        late.heard(K::kSilentDropWindowMs - 1);
        if (late.probing() || late.poll(K::kSilentDropWindowMs) != K::Action::None) { return false; }
        const qint64 resumed = K::kSilentDropWindowMs - 1;
        if (late.poll(resumed + K::kIdleMs) != K::Action::Ping) { return false; }
        return pings >= 20 && !k.expired()
            && late.poll(resumed + K::kSilentDropWindowMs) == K::Action::Abort;
    }

    // A probe that goes out late, after a stall on our side, is still given
    // its minimum wait before the client is dropped.
    static bool keepAliveLateProbeGetsItsPongWait()
    {
        using K = TciKeepAlive;
        K k(0);
        const qint64 stalled = K::kSilentDropWindowMs - 1000;
        if (k.poll(stalled) != K::Action::Ping) { return false; }
        if (k.poll(K::kSilentDropWindowMs) != K::Action::None) { return false; }
        if (k.poll(stalled + K::kMinimumPongWaitMs - 1) != K::Action::None) { return false; }
        return k.poll(stalled + K::kMinimumPongWaitMs) == K::Action::Abort;
    }

    // The worker acts on the decision: it pings through the transport, and at
    // the deadline it ABORTS (never a graceful close) and reports the close
    // itself, so the controller's PTT abort runs even when the dead peer's
    // socket never emits disconnected. A client already closing gracefully is
    // escalated, not skipped.
    static bool keepAliveDeadlineAbortsAndReportsTheClose()
    {
        for (const bool transportReports : {false, true}) {
            for (const bool alreadyClosing : {false, true}) {
                TciIoWorker worker;
                qint64 now = 0;
                int pings = 0;
                int aborts = 0;
                int closes = 0;
                int closeCode = -1;
                worker.m_keepAliveNow = [&now] { return now; };
                worker.m_keepAlivePing = [&pings](quint64) { ++pings; };
                worker.m_keepAliveAbort = [&](quint64 id) {
                    ++aborts;
                    if (transportReports) { worker.socketDisconnected(id); }
                };
                QObject::connect(&worker, &TciIoWorker::clientClosed, &worker,
                    [&](quint64, int code, int, const QString&) { ++closes; closeCode = code; });
                TxCoordinator coordinator([](const auto&, auto) {});
                const auto actor = coordinator.registerActor({true, 0});
                TciIoWorker::Client client;
                client.lifetime = std::make_shared<TciClientLifetime>();
                client.producer = coordinator.registerProducer(actor);
                client.keepAlive = TciKeepAlive(now);
                const quint64 id = client.lifetime->id;
                const auto producer = client.producer;
                worker.m_clients.insert(id, client);
                if (alreadyClosing) {
                    worker.closeClient(id, QWebSocketProtocol::CloseCodeTooMuchData,
                                       QStringLiteral("test backlog"));
                }

                // A live peer's frames keep it alive with no probe. A closing
                // peer's frames are dropped unread and do not: it is aborted one
                // window after the close although it keeps writing.
                qint64 abortedAt = -1;
                for (; now < 3 * TciKeepAlive::kSilentDropWindowMs; now += TciKeepAlive::kPollMs) {
                    worker.heardFrom(id);
                    worker.checkKeepAlive();
                    if (aborts == 1 && abortedAt < 0) { abortedAt = now; }
                }
                if (alreadyClosing) {
                    if (pings != 0 || aborts != 1 || closes != 1
                        || abortedAt != TciKeepAlive::kSilentDropWindowMs || producer.valid()
                        || closeCode != int(QWebSocketProtocol::CloseCodeAbnormalDisconnection)) {
                        return false;
                    }
                    continue;
                }
                if (pings != 0 || aborts != 0 || closes != 0) { return false; }
                // Silence: one probe, then the abort.
                const qint64 lastHeard = now - TciKeepAlive::kPollMs;
                for (; now < lastHeard + TciKeepAlive::kSilentDropWindowMs; now += TciKeepAlive::kPollMs) {
                    worker.checkKeepAlive();
                }
                if (pings != 1 || aborts != 0 || closes != 0) { return false; }
                worker.checkKeepAlive();
                if (aborts != 1 || closes != 1
                    || closeCode != int(QWebSocketProtocol::CloseCodeAbnormalDisconnection)) {
                    return false;
                }
                // Retired once: no second close or abort, nothing re-armed.
                for (int i = 0; i < 30; ++i) {
                    now += TciKeepAlive::kPollMs;
                    worker.heardFrom(id);
                    worker.checkKeepAlive();
                }
                worker.socketDisconnected(id);
                const auto it = worker.m_clients.constFind(id);
                if (aborts != 1 || closes != 1 || producer.valid()
                    || it == worker.m_clients.cend() || it->lifetime->live.load()) {
                    return false;
                }
            }
        }
        return true;
    }

    static bool freeDvModeAliasesPreserveSidebands()
    {
        struct ModeEntry {
            const char* radioMode;
            const char* tciMode;
        };
        const ModeEntry modes[] = {
            {"FDVU", "digu"}, {"fdvu", "digu"}, {"FdVu", "digu"},
            {"FDVL", "digl"}, {"fdvl", "digl"}, {"FdVl", "digl"},
            {"FDV", "digu"}, {"fdv", "digu"}, {"FdV", "digu"},
            {"RAD2", "digu"}, {"rad2", "digu"},
        };
        for (const ModeEntry& entry : modes) {
            if (TciProtocol::smartsdrToTci(QString::fromLatin1(entry.radioMode))
                != QString::fromLatin1(entry.tciMode)) {
                std::printf("      radio mode %s did not map to TCI %s\n",
                            entry.radioMode, entry.tciMode);
                return false;
            }
        }

        const ModeEntry digitalModes[] = {
            {"DIGU", "digu"}, {"DIGU", "DIGU"}, {"DIGU", "DiGu"},
            {"DIGL", "digl"}, {"DIGL", "DIGL"}, {"DIGL", "DiGl"},
        };
        for (const ModeEntry& entry : digitalModes) {
            bool recognized = false;
            const QString radioMode = TciProtocol::tciToSmartSDR(
                QString::fromLatin1(entry.tciMode), &recognized);
            if (!recognized || radioMode != QString::fromLatin1(entry.radioMode)) {
                std::printf("      TCI %s did not retain ordinary radio mode %s\n",
                            entry.tciMode, entry.radioMode);
                return false;
            }
        }

        const char* unsupportedAliases[] = {"fdv", "fdvu", "fdvl", "FreeDV"};
        for (const char* alias : unsupportedAliases) {
            bool recognized = true;
            (void)TciProtocol::tciToSmartSDR(QString::fromLatin1(alias), &recognized);
            if (recognized) {
                std::printf("      unadvertised TCI alias %s was accepted\n", alias);
                return false;
            }
        }
        return true;
    }

    static bool deferredAbortIsClientScoped()
    {
        RadioModel model;
        model.setBackendForTest(std::make_unique<TxCapableBackend>(), QStringLiteral("test"));
        TciServer server(&model);
        TciClient client;
        TciClient otherClient;
        // Routing-only PTT must not require admission to a DAX audio session.
        const TciProtocol::TrxRequest key{0, true, QString()};
        if (server.trxWantsAudio(&client, key)) {
            return false;
        }

        server.m_routeTransitionInFlight = true;
        server.handleVfoRequest(&client, TciProtocol::VfoRequest{
            0, 1, 14076000
        });
        server.handleTrxRequest(&client, key);
        if (!server.m_pendingTrxRequest
            || server.m_pendingTrxRequest->client != &client
            || server.m_pendingRouteCommands.size() != 1) {
            return false;
        }

        server.handleTrxRequest(&client, TciProtocol::TrxRequest{
            0, false, QString()
        });
        if (server.m_pendingTrxRequest
            || !server.m_pendingRouteCommands.isEmpty()) {
            return false;
        }

        server.m_pendingTrxRequest = TciServer::PendingTrxRequest{
            &otherClient, key
        };
        TciServer::PendingRouteCommand otherRoute;
        otherRoute.client = &otherClient;
        otherRoute.vfo = TciProtocol::VfoRequest{0, 1, 7076000};
        server.m_pendingRouteCommands.append(otherRoute);

        server.handleTrxRequest(&client, TciProtocol::TrxRequest{
            0, false, QString()
        });
        return server.m_pendingTrxRequest
            && server.m_pendingTrxRequest->client == &otherClient
            && server.m_pendingRouteCommands.size() == 1
            && server.m_pendingRouteCommands.first().client == &otherClient;
    }

    static bool unownedAudioPttIsRefusedBeforeRouting()
    {
        RadioModel model;
        TciServer server(&model);
        TciClient client;
        const TciProtocol::TrxRequest key{0, true, QStringLiteral("tci")};
        if (!client.live() || !model.backendCapabilities().hasDaxStreams
            || model.daxTxAudioPermit().permits() || !server.trxWantsAudio(&client, key)) {
            return false;
        }
        QStringList replies;
        client.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        server.m_routeTransitionInFlight = true;
        server.handleTrxRequest(&client, key);
        return !server.m_pendingTrxRequest
            && replies == QStringList{QStringLiteral("trx:0,false;")};
    }

#ifdef AETHER_ENABLE_RADE_V2
    // RAD2 sends the PC microphone. A client that keys with its own audio is
    // refused and the operator told; every neighbouring case is left alone.
    static bool clientAudioKeyIsRefusedInRad2()
    {
        struct Case {
            const char* what;
            const char* mode;
            const char* source;
            bool provided;
            bool daxRadio;   // a radio whose DAX stream would have to be created
            bool refused;
        };
        const Case cases[] = {
            {"own audio (tci) in RAD2", "RAD2", "tci", true, false, true},
            {"own audio (dax) in RAD2", "RAD2", "dax", true, false, true},
            {"own audio in RAD2, no DAX stream yet", "RAD2", "tci", true, true, true},
            {"a plain key in RAD2", "RAD2", "", true, false, false},
            {"own audio in DIGU", "DIGU", "tci", true, false, false},
            {"own audio in another program's RAD2", "RAD2", "tci", false, false, false},
        };
        bool ok = true;
        auto& registry = DigitalVoiceModeRegistry::instance();
        const auto restore = qScopeGuard([&registry] { registry.deactivateMode(DigitalVoiceModeId::RadeV2); });
        for (const Case& c : cases) {
            registry.activateMode(DigitalVoiceModeId::RadeV2);
            RadioModel model;
            TciServer server(&model);
            if (!c.daxRadio) {
                model.setBackendForTest(std::make_unique<TxCapableBackend>(), QStringLiteral("test"));
            }
            SliceDelta slice;
            slice.inUse = true;
            slice.active = true;
            slice.mode = QString::fromLatin1(c.mode);
            slice.frequency = 14.236;
            slice.panId = QStringLiteral("0x40000000");
            slice.txSlice = true;
            QString error;
            if (!c.daxRadio) {
                model.emitBackendSliceChangedForTest(0, slice);
            } else if (model.automationApplySliceFixture(0, QStringLiteral("A"), &error)) {
                model.slice(0)->applyChanges(slice);
            }
            if (!model.slice(0) || model.slice(0)->mode() != QLatin1String(c.mode)
                || model.backendCapabilities().hasDaxStreams != c.daxRadio) {
                std::printf("      fixture: no slice in %s for: %s\n", c.mode, c.what);
                ok = false;
                continue;
            }
            if (!c.provided) {
                registry.deactivateMode(DigitalVoiceModeId::RadeV2);
            }
            TciClient client;
            QStringList replies;
            client.textSink = [&replies](const QString& message) -> qint64 {
                replies.append(message.trimmed());
                return message.size();
            };
            QStringList notices;
            QObject::connect(&server, &TciServer::clientAudioRefusedForMode,
                             [&notices](const QString&, const QString& mode) { notices.append(mode); });
            const quint64 acceptedBefore = server.m_tciPttAcceptedOnCount;
            server.handleTrxRequest(&client, TciProtocol::TrxRequest{0, true, QString::fromLatin1(c.source)});
            const bool noticed = notices == QStringList{QStringLiteral("RAD2")};
            if (c.refused) {
                if (!noticed || replies != QStringList{QStringLiteral("trx:0,false;")}
                    || server.m_pendingTrxRequest || server.m_tciPttClient
                    || server.m_tciPttAcceptedOnCount != acceptedBefore) {
                    std::printf("      %s: not refused cleanly (replies [%s], notices %d)\n",
                                c.what, qPrintable(replies.join(QLatin1Char(' '))), int(notices.size()));
                    ok = false;
                }
            } else if (!notices.isEmpty()) {
                std::printf("      %s: refused as RAD2 client audio\n", c.what);
                ok = false;
            }
        }

        // A client that keyed plainly and repeats the key asking for its own audio keeps
        // its over: what a key asked for is fixed when it goes down.
        {
            registry.activateMode(DigitalVoiceModeId::RadeV2);
            ReleaseFixture f;
            QString error;
            if (!f.model.automationApplySliceFixture(0, QStringLiteral("A"), &error)) { return false; }
            SliceDelta slice;
            slice.mode = QStringLiteral("RAD2");
            slice.txSlice = true;
            f.model.slice(0)->applyChanges(slice);
            TciServer::ClientState registration;
            registration.socket = &f.client;
            registration.txProducer = f.model.registerTxProducer(&f.client);
            f.server.m_clients.append(registration);
            int notices = 0;
            QObject::connect(&f.server, &TciServer::clientAudioRefusedForMode, [&notices] { ++notices; });
            f.send(true);
            f.server.handleTrxRequest(&f.client, TciProtocol::TrxRequest{0, true, QStringLiteral("tci")});
            const TciServer::ClientState* state = f.server.clientStateFor(&f.client);
            if (f.replies != QStringList(2, QStringLiteral("trx:0,true;")) || notices != 0
                || f.server.m_tciPttClient != &f.client || !state || !state->pttRequest.valid()) {
                std::printf("      a plain key repeated with tci: replies [%s], notices %d, held %d\n",
                            qPrintable(f.replies.join(QLatin1Char(' '))), notices,
                            int(f.server.m_tciPttClient == &f.client));
                ok = false;
            }
        }

        // Asked during the operator's own over: refused at once with the state of
        // the receiver, not kept until the over ends, and no DAX stream is made.
        // audio_start can route a trx:0 key to receiver 1, but only the number
        // announced on air will get a matching false at the end of the over.
        for (const int txTrx : {0, 1}) {
            registry.activateMode(DigitalVoiceModeId::RadeV2);
            RadioModel model;
            QStringList replies;
            TciClient client;
            TciServer server(&model);
            QString error;
            if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)) { return false; }
            if (txTrx == 1 && !model.automationApplySliceFixture(1, QStringLiteral("B"), &error)) {
                return false;
            }
            SliceDelta slice;
            slice.mode = QStringLiteral("RAD2");
            slice.txSlice = true;
            model.slice(txTrx)->applyChanges(slice);
            InterlockStatusDelta keyed;
            keyed.state = QStringLiteral("TRANSMITTING");
            model.applyInterlockStatus(keyed);
            if (!model.isRadioTransmitting()) {
                std::printf("      fixture: the radio is not on the air\n");
                return false;
            }
            TciServer::ClientState registration;
            registration.socket = &client;
            registration.audioReceiver = txTrx;
            registration.txProducer = model.registerTxProducer(&client);
            server.m_clients.append(registration);
            client.textSink = [&replies](const QString& message) -> qint64 {
                replies.append(message.trimmed());
                return message.size();
            };
            int notices = 0;
            QObject::connect(&server, &TciServer::clientAudioRefusedForMode, [&notices] { ++notices; });
            server.handleTrxRequest(&client, TciProtocol::TrxRequest{0, true, QStringLiteral("tci")});
            const QString expected = txTrx == 0 ? QStringLiteral("trx:0,true;") : QStringLiteral("trx:0,false;");
            if (replies != QStringList{expected} || notices != 1
                || server.m_pendingTrxRequest || server.m_tciPttClient) {
                std::printf("      operator on trx %d: replies [%s], notices %d, kept %d\n",
                            txTrx, qPrintable(replies.join(QLatin1Char(' '))), notices,
                            int(server.m_pendingTrxRequest.has_value()));
                ok = false;
            }
        }

        // A key-up queued in DIGU is judged by the mode it would transmit in.
        registry.activateMode(DigitalVoiceModeId::RadeV2);
        RadioModel model;
        model.setBackendForTest(std::make_unique<TxCapableBackend>(), QStringLiteral("test"));
        TciServer server(&model);
        SliceDelta slice;
        slice.inUse = true;
        slice.active = true;
        slice.mode = QStringLiteral("DIGU");
        slice.frequency = 14.236;
        slice.panId = QStringLiteral("0x40000000");
        slice.txSlice = true;
        model.emitBackendSliceChangedForTest(0, slice);
        TciClient client;
        int notices = 0;
        QObject::connect(&server, &TciServer::clientAudioRefusedForMode, [&notices] { ++notices; });
        server.m_routeTransitionInFlight = true;
        server.handleTrxRequest(&client, TciProtocol::TrxRequest{0, true, QString()});
        if (!server.m_pendingTrxRequest || !server.m_pendingTrxRequest->wantsAudio || notices != 0) {
            std::printf("      fixture: the DIGU key-up did not wait with its audio\n");
            return false;
        }
        SliceDelta toRad2;
        toRad2.mode = QStringLiteral("RAD2");
        model.slice(0)->applyChanges(toRad2);
        server.m_routeTransitionInFlight = false;
        server.drainDeferredRoutingAndPtt();
        if (notices != 1 || server.m_pendingTrxRequest || server.m_tciPttClient) {
            std::printf("      a key-up queued in DIGU was carried into RAD2\n");
            ok = false;
        }
        return ok;
    }
#endif

    // #4547: two WSJT-X instances both address trx 0, so the wire request
    // cannot tell them apart. The receiver each declared in audio_start does.
    static bool pttBindsToTheDeclaredAudioReceiver()
    {
        RadioModel model;
        TciServer server(&model);
        TciClient wsjtxA;
        TciClient wsjtxB;
        TciClient controlOnly;

        TciServer::ClientState a;
        a.socket = &wsjtxA;
        a.audioEnabled = true;
        a.audioReceiver = 0;
        TciServer::ClientState b;
        b.socket = &wsjtxB;
        b.audioEnabled = true;
        b.audioReceiver = 1;
        TciServer::ClientState c;      // Stream Deck: control only, no audio
        c.socket = &controlOnly;
        c.audioReceiver = -1;
        server.m_clients.append(a);
        server.m_clients.append(b);
        server.m_clients.append(c);

        // Both instances put trx 0 on the wire; B is operating receiver 1.
        return server.effectiveTrx(&wsjtxA, 0) == 0
            && server.effectiveTrx(&wsjtxB, 0) == 1
            // ...but ONLY trx 0 is redirected. trx 0 is the ambiguous default
            // every WSJT-X instance sends whatever receiver it operates, so it
            // carries no intent to override. A non-zero trx is a deliberate
            // address: B declared receiver 1 and is honoured when it asks for
            // trx 0, and still honoured when it explicitly asks for trx 2.
            // Overriding that would key a slice the client never asked for —
            // #4547's own defect class, re-entered through its fix.
            && server.effectiveTrx(&wsjtxB, 2) == 2
            && server.effectiveTrx(&wsjtxA, 1) == 1
            // A client that declared none keeps whatever it addresses.
            && server.effectiveTrx(&controlOnly, 0) == 0
            && server.effectiveTrx(&controlOnly, 2) == 2
            // An unknown socket falls back to the wire index rather than
            // guessing receiver 0.
            && server.effectiveTrx(nullptr, 3) == 3;
    }

    // #5193: the ownership join. resolveVfoB() only ever sees
    // TciSliceEndpoint::operatedByAnotherClient; routingEndpoints(requester)
    // is the one place that sets it, from each OTHER client's declared
    // audio_start receiver resolved through the strict trx map. The
    // tci_trxmap_test cases hand-build the flag, so this is the case that
    // fails if the join stops setting it. Socket-free: the TciClient objects
    // are never opened — they are identity keys for ClientState, exactly as
    // in pttBindsToTheDeclaredAudioReceiver() above.
    // CONSTRUCTED from the measured #5193 topology (FLEX-8400, 2026-09-13):
    // two WSJT-X instances, receiver 0 on slice A, receiver 1 on slice B, plus
    // a control-only client.
    static bool routingEndpointsFlagOnlyForeignDeclaredReceivers()
    {
        RadioModel model;
        TciServer server(&model);

        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)
            || !model.automationApplySliceFixture(1, QStringLiteral("B"),
                                                  &error)) {
            std::fprintf(stderr, "ownership fixtures failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        if (server.sliceForTrxStrict(0) != model.slice(0)
            || server.sliceForTrxStrict(1) != model.slice(1)) {
            std::fprintf(stderr, "ownership setup: expected trx0=A trx1=B\n");
            return false;
        }

        TciClient wsjtxA;
        TciClient wsjtxB;
        TciClient controlOnly;
        TciClient staleDeclarer;

        TciServer::ClientState a;
        a.socket = &wsjtxA;
        a.audioEnabled = true;
        a.audioReceiver = 0;
        TciServer::ClientState b;
        b.socket = &wsjtxB;
        b.audioEnabled = true;
        b.audioReceiver = 1;
        TciServer::ClientState c;      // control only, declared nothing
        c.socket = &controlOnly;
        c.audioReceiver = -1;
        TciServer::ClientState d;      // declared a receiver with no live slice
        d.socket = &staleDeclarer;
        d.audioEnabled = true;
        d.audioReceiver = 2;
        server.m_clients.append(a);
        server.m_clients.append(b);
        server.m_clients.append(c);
        server.m_clients.append(d);

        const auto flagged = [](const QVector<TciSliceEndpoint>& endpoints,
                                int sliceId, bool* found) -> bool {
            for (const TciSliceEndpoint& endpoint : endpoints) {
                if (endpoint.sliceId == sliceId) {
                    *found = true;
                    return endpoint.operatedByAnotherClient;
                }
            }
            *found = false;
            return false;
        };

        bool foundA = false;
        bool foundB = false;

        // B asks: A's slice is another client's receiver, B's own is not.
        const QVector<TciSliceEndpoint> forB = server.routingEndpoints(&wsjtxB);
        const bool forBOk = forB.size() == 2
            && flagged(forB, 0, &foundA) && foundA
            && !flagged(forB, 1, &foundB) && foundB;
        if (!forBOk) {
            std::fprintf(stderr, "ownership: requester B expected A flagged, "
                                 "B not\n");
            return false;
        }

        // A asks: the mirror image.
        const QVector<TciSliceEndpoint> forA = server.routingEndpoints(&wsjtxA);
        const bool forAOk = forA.size() == 2
            && !flagged(forA, 0, &foundA) && foundA
            && flagged(forA, 1, &foundB) && foundB;
        if (!forAOk) {
            std::fprintf(stderr, "ownership: requester A expected B flagged, "
                                 "A not\n");
            return false;
        }

        // The control-only client asks: both WSJT-X slices are foreign.
        const QVector<TciSliceEndpoint> forC
            = server.routingEndpoints(&controlOnly);
        const bool forCOk = forC.size() == 2
            && flagged(forC, 0, &foundA) && foundA
            && flagged(forC, 1, &foundB) && foundB;
        if (!forCOk) {
            std::fprintf(stderr, "ownership: control-only requester expected "
                                 "both flagged\n");
            return false;
        }

        // No requester (the PTT path's call): nothing is flagged, and the
        // stale declaration (receiver 2, no live slice) claims nothing above.
        const QVector<TciSliceEndpoint> forNone = server.routingEndpoints();
        const bool forNoneOk = forNone.size() == 2
            && !flagged(forNone, 0, &foundA) && foundA
            && !flagged(forNone, 1, &foundB) && foundB;
        if (!forNoneOk) {
            std::fprintf(stderr, "ownership: no requester expected nothing "
                                 "flagged\n");
            return false;
        }

        // audio_stop resets the declaration (-1): A's slice stops being
        // claimed for B on the next call.
        server.m_clients[0].audioReceiver = -1;
        const QVector<TciSliceEndpoint> afterStop
            = server.routingEndpoints(&wsjtxB);
        return afterStop.size() == 2
            && !flagged(afterStop, 0, &foundA) && foundA
            && !flagged(afterStop, 1, &foundB) && foundB;
    }

    // The #4547 / #4567 seam. sliceForTrx() resolves through the stable trx
    // map; the PTT path must resolve through the SAME map, not TciProtocol's
    // positional statics. If it did not, a band-stack recreate would key
    // whichever slice happened to sit at the requested index while every other
    // command followed the binding — and nothing would catch it: the #4547
    // tests build no map, the #4567 tests never key.
    static bool pttResolvesThroughTheStableMap()
    {
        RadioModel model;
        TciServer server(&model);

        QString err;
        model.automationApplySliceFixture(0, QString(), &err);
        model.automationApplySliceFixture(1, QString(), &err);
        SliceModel* s0 = model.slice(0);
        SliceModel* s1 = model.slice(1);
        if (!s0 || !s1) return false;

        // Bind so the map deliberately DISAGREES with list position: slice id 1
        // holds receiver 0. That is the state a mid-session recreate produces,
        // and it is the only state in which a positional resolver is visibly
        // wrong. (Clear first — the sliceAdded handler already bound these in
        // creation order.)
        server.m_trxMap.clear();
        if (server.m_trxMap.acquire(1) != 0 || server.m_trxMap.acquire(0) != 1) {
            return false;
        }

        // Receiver 0 is slice id 1, even though slices()[0] is slice id 0.
        return server.sliceForTrxStrict(0) == s1
            && server.sliceForTrxStrict(1) == s0
            // Guard: if this ever equals the positional answer the seam has
            // regressed, whatever the first two assertions happen to say.
            && server.sliceForTrxStrict(0) != s0
            // And the strict variant still agrees with the lax one wherever
            // the lax one is not guessing.
            && server.sliceForTrxStrict(0) == server.sliceForTrx(0);
    }

    static bool routeFailureIsObservable()
    {
        RadioModel model;
        TciServer server(&model);
        server.m_routingState.setSplitRequested(true);
        server.reportVfoBRouteFailure(nullptr,
            TciProtocol::VfoRequest{0, 1, 14076000},
            QStringLiteral("capacity test"), true);

        const QJsonObject snapshot = server.routingSnapshot();
        return !server.m_routingState.splitRequested()
            && snapshot.value(QStringLiteral("lastRouteError")).toString()
                == QStringLiteral("capacity test");
    }

    static bool chronoStallSnapshotIsIdle()
    {
        RadioModel model;
        TciServer server(&model);
        const QJsonObject chrono =
            server.routingSnapshot().value(QStringLiteral("chrono")).toObject();
        return chrono.value(QStringLiteral("polls")).toInteger() == 0
            && chrono.value(QStringLiteral("latePolls")).toInteger() == 0
            && chrono.value(QStringLiteral("catchUpFrames")).toInteger() == 0
            && chrono.value(QStringLiteral("active")).toBool() == false
            && chrono.contains(QStringLiteral("periodMs"));
    }

    static bool chronoStallCountsCatchUpAndLatePolls()
    {
        RadioModel model;
        TciServer server(&model);
        server.m_io->noteTxChronoPoll(5'000'000, 1);
        server.m_io->noteTxChronoPoll(50'000'000, 3);
        return server.m_io->m_txChronoPollCount == 2
            && server.m_io->m_txChronoLatePolls == 1
            && server.m_io->m_txChronoCatchUpBursts == 1
            && server.m_io->m_txChronoCatchUpFrames == 2
            && server.m_io->m_txChronoMaxCatchUp == 3
            && server.m_io->m_txChronoMaxPollGapNs == 50'000'000;
    }

    static bool disconnectSnapshotIsPayloadFreeAndUsesUnsetError()
    {
        RadioModel model;
        TciServer server(&model);
        TciClient socket;
        TciServer::ClientState client;
        client.socket = &socket;

        const QJsonObject snapshot = server.disconnectSnapshot(client, &socket);
        return !snapshot.contains(QStringLiteral("closeReason"))
            && snapshot.value(QStringLiteral("socketError")).toInt() == -1
            && snapshot.value(QStringLiteral("socketErrorString")).toString().isEmpty()
            && snapshot.value(QStringLiteral("lastSocketErrorAgeMs")).toInt() == -1;
    }

    static bool outboundTextAccountingIsCentralized()
    {
        RadioModel model;
        TciServer server(&model);
        TciClient socket;
        TciServer::ClientState client;
        client.socket = &socket;
        server.m_clients.append(client);

        server.sendClientText(
            &socket, QStringLiteral("rx_channel_sensors:0,0,-73.0;"));
        return server.m_clients.first().lastTextTxAtMs >= 0
            && server.m_clients.first().lastTxCommand
                == QStringLiteral("rx_channel_sensors");
    }

    // ── #4547 PTT routing diagnostic ────────────────────────────────────────

    // Two slices, slice 1 holding transmit, and a routing cache still pointing
    // at slice 0 from when slice 0 was TX. This is the exact state behind the
    // fldigi capture on #4547: the client addresses the slice that genuinely
    // has TX, branch 1 of resolvePttSlice is therefore skipped, and the stale
    // cache drags transmit back to slice 0 — wrong band, wrong antenna.
    static bool pttRouteFixture(RadioModel& model, TciServer& server)
    {
        // Route diagnostics are independent of Flex DAX media admission.
        model.setBackendForTest(std::make_unique<TxCapableBackend>(), QStringLiteral("test"));
        SliceDelta rx;
        rx.inUse = true;
        rx.active = true;
        rx.mode = QStringLiteral("USB");
        rx.frequency = 14.225;
        rx.panId = QStringLiteral("0x40000000");
        rx.txSlice = false;
        model.emitBackendSliceChangedForTest(0, rx);
        model.emitBackendSliceChangedForTest(1, rx);
        SliceModel* s1 = model.slice(1);
        if (!s1) {
            return false;
        }
        // The TX flag is radio-authoritative — drive the status path the way
        // the radio would, rather than calling setTxSlice() (which only sends).
        SliceDelta txOn;
        txOn.txSlice = true;
        s1->applyChanges(txOn);

        // The stale route: bound while slice 0 held transmit, never refreshed.
        server.m_routingState.bindCreatedRoute(1, 0);
        return true;
    }

    // The diagnostic's whole reason to exist is showing the cached route
    // DISAGREEING with the live TX assignment. Pinned because the sampling
    // order that makes it possible is load-bearing and invisible:
    // resolvePttSlice() writes the live assignment through to the cache on its
    // external-TX branch, so reading cachedTx AFTER the resolve reports the
    // cache agreeing with liveTx on every path — the line stays plausible and
    // says nothing. Move those three reads below the resolve and this fails.
    static bool pttRouteLogExposesStaleCache()
    {
        RadioModel model;
        TciServer server(&model);
        TciClient client;
        if (!pttRouteFixture(model, server)) {
            return false;
        }
        const TciProtocol::TrxRequest key{1, true, QString()};
        if (server.trxWantsAudio(&client, key)) {
            return false;
        }

        const QStringList log = captureCatLog([&] {
            server.handleTrxRequest(&client, key);
        });

        const QString route = findLine(log, "TCI PTT route:");
        if (route.isEmpty()) {
            std::fprintf(stderr, "no TCI PTT route line was logged\n");
            return false;
        }
        // Slice ids carry their receiver number, because the wire speaks trx
        // and a reader correlating the two must not have to guess (#4567).
        //
        // The resolved slice here is the LIVE transmitter, not the stale cache:
        // #4547 made the live TX slice outrank a cached route, so the scenario
        // this fixture builds — a route bound while slice 0 held transmit,
        // never refreshed after the operator moved transmit to slice 1 — no
        // longer drags transmit back onto slice 0. The diagnostic's own job is
        // unchanged and is still what this pins: cachedTx must be sampled
        // BEFORE the resolve, so it can still show the disagreement (0 vs 1)
        // that the resolve is about to write away.
        const char* const required[] = {
            "trx=1",
            "rxSlice=1(trx1)",
            "-> txSlice=1(trx1)",
            "(the requested slice)",
            "liveTx=1(trx1)",       // transmit is really on slice 1...
            "cachedTx=0(trx0)",     // ...and the cache still said slice 0
            "owner=tci-created",
        };
        for (const char* needle : required) {
            if (!route.contains(QLatin1String(needle))) {
                std::fprintf(stderr, "route line missing %s\n  got: %s\n",
                             needle, route.toUtf8().constData());
                return false;
            }
        }
        // And transmit does NOT move. This is the #4547 secondary defect in its
        // literal form: before the fix this logged "transmit will move from
        // slice 1(trx1) to slice 0(trx0)" and then keyed slice 0's band and
        // antenna with no operator action.
        return findLine(log, "TCI PTT: transmit will move from slice").isEmpty();
    }

    // The other half of the same defect, and the one that pins the sampling
    // ORDER. Here the client addresses a slice that is NOT the transmitter, so
    // resolvePttSlice() takes its external-TX branch — and that branch writes
    // the live assignment through to the cache (m_txSliceId, m_rxSliceId,
    // m_owner) before returning. Read cachedTx AFTER the resolve and it always
    // equals liveTx: the line still prints, still looks reasonable, and has
    // quietly stopped reporting the disagreement it exists for. That is what
    // 60b78967 shipped and 0610df79 fixed. Move the three reads below the
    // resolve and this test fails; the one above it does not.
    static bool pttRouteLogSamplesCacheBeforeResolve()
    {
        RadioModel model;
        TciServer server(&model);
        TciClient client;
        if (!pttRouteFixture(model, server)) {
            return false;
        }
        SliceModel* s1 = model.slice(1);
        if (!s1) {
            return false;
        }
        // Inhibit the slice that holds transmit. The route line is logged
        // before this guard, so the decision is still fully recorded — and the
        // request stops here instead of running on into a real key-down.
        model.setPanTransmitInhibited(s1->panId(), true,
                                      QStringLiteral("inhibited for test"));

        // Split is what makes a TX route answer this request at all since
        // #4547: a bare PTT now keys the slice it names, and the external-TX
        // branch — the one that writes the live assignment through to the cache
        // and so is the only branch that can erase the disagreement this test
        // exists to catch — is reached only when a route actually applies.
        server.m_routingState.setSplitRequested(true);

        // trx 0 addresses slice 0, which is not the TX slice: with a route
        // applying, the requested receiver is resolved away onto slice 1.
        const TciProtocol::TrxRequest key{0, true, QString()};
        if (server.trxWantsAudio(&client, key)) {
            return false;
        }
        const QStringList log = captureCatLog([&] {
            server.handleTrxRequest(&client, key);
        });

        const QString route = findLine(log, "TCI PTT route:");
        if (route.isEmpty()) {
            std::fprintf(stderr, "no TCI PTT route line was logged\n");
            return false;
        }
        const char* const required[] = {
            "trx=0",
            "rxSlice=0(trx0)",
            "-> txSlice=1(trx1)",
            "(NOT the requested slice)",
            "liveTx=1(trx1)",
            "cachedTx=0(trx0)",     // post-resolve this reads 1(trx1)
            "cachedRx=1(trx1)",     // post-resolve this reads 0(trx0)
            "owner=tci-created",    // post-resolve this reads external
        };
        for (const char* needle : required) {
            if (!route.contains(QLatin1String(needle))) {
                std::fprintf(stderr, "route line missing %s\n  got: %s\n",
                             needle, route.toUtf8().constData());
                return false;
            }
        }
        // The drop reason is stated, and names the slice in both numberings.
        return !findLine(log, "TCI PTT: slice 1(trx1) is transmit-inhibited - "
                              "inhibited for test")
                    .isEmpty();
    }

    // source= is client-supplied and printed with .noquote(), so without
    // sanitising, any TCI client could emit a newline and forge a second
    // "TCI PTT route:" line into the log a reporter attaches to an issue.
    // Drop the simplified() call and this fails.
    static bool pttRouteLogSanitizesClientSource()
    {
        RadioModel model;
        TciServer server(&model);
        TciClient client;
        if (!pttRouteFixture(model, server)) {
            return false;
        }

        const QStringList log = captureCatLog([&] {
            server.handleTrxRequest(&client, TciProtocol::TrxRequest{
                1, true,
                QStringLiteral("dax\nTCI PTT route: trx=9 rxSlice=9(trx9)")
            });
        });

        int routeLines = 0;
        for (const QString& line : log) {
            if (line.contains(QLatin1String("TCI PTT route:"))) {
                ++routeLines;
            }
        }
        if (routeLines != 1) {
            std::fprintf(stderr, "expected 1 route line, got %d\n", routeLines);
            return false;
        }
        const QString route = findLine(log, "TCI PTT route:");
        if (route.contains(QLatin1Char('\n'))) {
            std::fprintf(stderr, "route line carries an embedded newline: %s\n",
                         route.toUtf8().constData());
            return false;
        }
        // Neutralised in place and bounded, not silently dropped — the field
        // is still evidence about which client sent the request. source= is
        // last on the line, so what follows it is exactly the rendered field.
        const QString source = route.section(QLatin1String(" source="), 1);
        if (!source.startsWith(QLatin1String("dax TCI PTT route:"))) {
            std::fprintf(stderr, "source not neutralised in place: '%s'\n",
                         source.toUtf8().constData());
            return false;
        }
        if (source.size() > 32) {
            std::fprintf(stderr, "source not bounded: %lld chars\n",
                         static_cast<long long>(source.size()));
            return false;
        }
        return true;
    }

    // ── #4161 power / flag broadcast internals ──────────────────────────────

    // Run the event loop for `ms` so a QTimer (the power rate limiter) can fire,
    // without pulling in QtTest.
    static void spin(int ms)
    {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    }

    // Rapid rfPowerChanged collapses to a prompt leading edge plus one trailing
    // send of the settled value; an unchanged value produces nothing.
    static bool powerBroadcastRateLimits()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QStringList drives;
        QObject::connect(&server, &TciServer::tciMessage,
            [&drives](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx")
                    && msg.startsWith(QLatin1String("drive:")))
                    drives << msg.trimmed();
            });

        auto& tx = model.transmitModel();
        tx.setRfPower(55);                       // leading edge — sent at once
        if (drives != QStringList{QStringLiteral("drive:0,55;")}) return false;

        tx.setRfPower(56);                       // inside the 100 ms window:
        tx.setRfPower(57);                       // collapsed, nothing on the wire
        tx.setRfPower(58);
        if (drives.size() != 1) return false;

        spin(160);                               // trailing flush of the latest
        if (drives != QStringList{QStringLiteral("drive:0,55;"),
                                  QStringLiteral("drive:0,58;")}) return false;

        tx.setRfPower(58);                       // unchanged → no broadcast
        spin(160);
        return drives.size() == 2;
    }

    // The #4161 mislabel fix: when the TX flag momentarily clears (the
    // band-change slice-recreation gap), drive: keeps the last resolved TX trx
    // from m_lastTxTrx rather than falling back to trx 0.
    static bool driveTrxSurvivesTxFlagClear()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QString err;
        model.automationApplySliceFixture(0, QString(), &err);
        model.automationApplySliceFixture(1, QString(), &err);
        SliceModel* s0 = model.slice(0);
        SliceModel* s1 = model.slice(1);
        if (!s0 || !s1) return false;
        // wireSlice() is driven by MainWindow_Session in the app; call it here.
        server.wireSlice(s0->sliceId(), s0);
        server.wireSlice(s1->sliceId(), s1);
        // TX flag is radio-authoritative — setTxSlice() only sends a command, so
        // drive the status path (as the radio would) to mark slice 1 TX.
        SliceDelta txOn;
        txOn.txSlice = true;
        s1->applyChanges(txOn);                  // → txSliceChanged → caches trx

        QStringList drives;
        QObject::connect(&server, &TciServer::tciMessage,
            [&drives](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx")
                    && msg.startsWith(QLatin1String("drive:")))
                    drives << msg.trimmed();
            });

        server.m_drivePending = true;
        server.m_lastDriveSent = -1;
        server.broadcastPower();
        if (drives.size() != 1) return false;
        const QString withTx = drives.first();   // e.g. "drive:1,100;"
        // The TX slice must map to a non-zero trx, or the test can't tell the
        // cache apart from the old trx-0 fallback.
        if (withTx == QStringLiteral("drive:0,100;")) return false;

        drives.clear();
        SliceDelta txOff;
        txOff.txSlice = false;
        s1->applyChanges(txOff);                 // TX flag cleared → txTrxIndex -1
        server.m_drivePending = true;
        server.m_lastDriveSent = -1;
        server.broadcastPower();
        return drives.size() == 1 && drives.first() == withTx;
    }

    // The last-sent cache is forgotten when the last client leaves, so a genuine
    // change back to the remembered value after a reconnect is not suppressed.
    static bool powerCacheResetsWhenClientsLeave()
    {
        RadioModel model;
        TciServer server(&model);
        server.m_lastDriveSent = 55;
        server.m_lastTuneDriveSent = 19;
        server.m_drivePending = true;
        server.m_tuneDrivePending = true;
        server.broadcastPower();                 // no clients → reset + bail
        return server.m_lastDriveSent == -1 && server.m_lastTuneDriveSent == -1;
    }

    // wireSlice schedules a de-duping change handler plus a *deferred* settled
    // seed, both sharing one baseline. Nothing goes on the wire synchronously;
    // after the settle window the seed announces the current value once, and a
    // repeat edge does not re-announce.
    static bool flagRelaySeedsAndDeDups()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QStringList nb;
        QObject::connect(&server, &TciServer::tciMessage,
            [&nb](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx")
                    && msg.startsWith(QLatin1String("rx_nb_enable:")))
                    nb << msg.trimmed();
            });

        QString err;
        model.automationApplySliceFixture(0, QString(), &err);
        SliceModel* s0 = model.slice(0);
        if (!s0) return false;
        server.wireSlice(s0->sliceId(), s0);     // as MainWindow_Session does
        if (!nb.isEmpty()) return false;         // seed is deferred, not sync
        spin(450);                               // let the settled seed fire
        const bool seeded
            = nb == QStringList{QStringLiteral("rx_nb_enable:0,false;")};

        nb.clear();
        s0->setNb(true);                         // real edge → one broadcast
        const bool oneOnChange
            = nb == QStringList{QStringLiteral("rx_nb_enable:0,true;")};

        s0->setNb(true);                         // same value again → de-duped
        return seeded && oneOnChange && nb.size() == 1;
    }

    // A SET's echo announces rx_record/rx_play (#8343). The model change that
    // confirms it is not announced again; a later change of its own is.
    static bool recordPlayEchoIsNotRepeated()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QStringList lines;
        QObject::connect(&server, &TciServer::tciMessage,
            [&lines](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx")
                    && msg.startsWith(QLatin1String("rx_record:")))
                    lines << msg.trimmed();
            });

        QString err;
        model.automationApplySliceFixture(0, QString(), &err);
        SliceModel* s0 = model.slice(0);
        if (!s0) return false;
        server.wireSlice(s0->sliceId(), s0);

        // The echo, as onTextMessage() records it after broadcasting.
        server.noteRecordPlayAnnounced(QStringLiteral("rx_record:0,true;"));
        SliceDelta on;
        on.recordOn = true;
        s0->applyChanges(on);                    // confirms the echo: silent
        const bool confirmSilent = lines.isEmpty();

        SliceDelta off;
        off.recordOn = false;
        s0->applyChanges(off);                   // the radio's own change
        const bool ownChangeSent =
            lines == QStringList{QStringLiteral("rx_record:0,false;")};

        // A re-wire forgets the slice's own TRX, not the list position that
        // wireSlice() is handed.
        server.noteRecordPlayAnnounced(QStringLiteral("rx_record:0,true;"));
        server.wireSlice(2, s0);
        lines.clear();
        s0->applyChanges(on);
        const bool forgotten =
            lines == QStringList{QStringLiteral("rx_record:0,true;")};

        // A TRX number with no slice is never remembered.
        const QString unknown = QStringLiteral("rx_record:99,true;");
        const bool notKept = server.noteRecordPlayAnnounced(unknown)
            && server.noteRecordPlayAnnounced(unknown);

        return confirmSilent && ownChangeSent && forgotten && notKept;
    }

    // The #4161 transient fix: on a band-change re-wire the seed reads the
    // *settled* flag, not the recreated slice's pre-settle state, so a client
    // sees exactly one correct edge — never a stale blip then a correction.
    // Model it: wire a slice holding a pre-settle value, flip it inside the
    // settle window (as the radio's restore does), and require the client to
    // see only the final value, once. An immediate seed would emit the blip.
    static bool flagSeedReadsSettledNotTransient()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QStringList nb;
        QObject::connect(&server, &TciServer::tciMessage,
            [&nb](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx")
                    && msg.startsWith(QLatin1String("rx_nb_enable:")))
                    nb << msg.trimmed();
            });

        QString err;
        model.automationApplySliceFixture(0, QString(), &err);
        SliceModel* s0 = model.slice(0);
        if (!s0) return false;
        s0->setNb(true);                         // recreated slice's pre-settle
        nb.clear();
        server.wireSlice(s0->sliceId(), s0);     // re-wire; seed deferred
        spin(120);                               // still inside the window
        s0->setNb(false);                        // radio restores settled value
        // Handler announces the settled edge exactly once...
        if (nb != QStringList{QStringLiteral("rx_nb_enable:0,false;")})
            return false;
        spin(400);                               // ...and the deferred seed de-dups.
        return nb.size() == 1;
    }

    // The sql_level relay (#6857) follows the flag relays above: nothing on
    // the wire at wire time, the settled level announced once after the
    // ~400 ms settle, then one broadcast per change in dB. An enable-only edge
    // re-emits squelchChanged with the same level and is de-duped.
    static bool sqlLevelRelaySeedsAndDeDups()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QStringList sql;
        QObject::connect(&server, &TciServer::tciMessage,
            [&sql](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx")
                    && msg.startsWith(QLatin1String("sql_level:")))
                    sql << msg.trimmed();
            });

        QString err;
        model.automationApplySliceFixture(0, QString(), &err);
        SliceModel* s0 = model.slice(0);
        if (!s0) return false;
        s0->setSquelch(false, 30);               // -130 dB on the -160 + level map
        server.wireSlice(s0->sliceId(), s0);
        if (!sql.isEmpty()) return false;        // seed is deferred, not sync
        spin(450);
        const bool seeded = sql == QStringList{QStringLiteral("sql_level:0,-130;")};

        sql.clear();
        s0->setSquelch(false, 60);               // GUI slider → one broadcast
        const bool oneOnChange = sql == QStringList{QStringLiteral("sql_level:0,-100;")};
        s0->setSquelch(true, 60);                // enable edge, same level → none
        return seeded && oneOnChange && sql.size() == 1;
    }

    // Band-change re-wire: the recreated slice holds a pre-settle level and the
    // radio restores the settled one inside the window. The client sees the
    // settled value once, never the transient (cf. #2824).
    static bool sqlLevelSeedReadsSettledNotTransient()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QStringList sql;
        QObject::connect(&server, &TciServer::tciMessage,
            [&sql](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx")
                    && msg.startsWith(QLatin1String("sql_level:")))
                    sql << msg.trimmed();
            });

        QString err;
        model.automationApplySliceFixture(0, QString(), &err);
        SliceModel* s0 = model.slice(0);
        if (!s0) return false;
        s0->setSquelch(false, 70);               // recreated slice's pre-settle
        sql.clear();
        server.wireSlice(s0->sliceId(), s0);
        spin(120);                               // still inside the window
        s0->setSquelch(false, 40);               // radio restores settled value
        if (sql != QStringList{QStringLiteral("sql_level:0,-120;")})
            return false;
        spin(400);                               // the deferred seed de-dups
        return sql.size() == 1;
    }

    // A TX slice *closed* (removed with no recreation) must not leave
    // m_lastTxTrx pointing at a dead index. The deferred cleanup resets it once
    // the settle window passes with no live slice carrying that trx; a
    // same-id recreation (band change) inside the window must not reset it.
    static bool lastTxTrxResetsOnClose()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QString err;
        model.automationApplySliceFixture(0, QString(), &err);
        model.automationApplySliceFixture(1, QString(), &err);
        SliceModel* s0 = model.slice(0);
        SliceModel* s1 = model.slice(1);
        if (!s0 || !s1) return false;
        server.wireSlice(s0->sliceId(), s0);
        server.wireSlice(s1->sliceId(), s1);
        SliceDelta txOn;
        txOn.txSlice = true;
        s1->applyChanges(txOn);                  // caches m_lastTxTrx = trx(s1)
        const int cachedTrx = server.m_lastTxTrx;
        if (cachedTrx == 0) return false;        // need non-zero to detect a reset

        model.automationRemoveSliceFixture(1, &err);   // close it for good
        // Immediately after removal the cache is untouched (band-change grace).
        if (server.m_lastTxTrx != cachedTrx) return false;
        spin(600);                               // past the 500 ms cleanup
        return server.m_lastTxTrx == 0;
    }

    // #4160 — GUI focus must reach TCI, and a slice must seed focus from
    // *current* state rather than waiting for a future activeChanged edge.
    // RadioModel applies active=1 (emitting activeChanged) BEFORE it emits
    // sliceAdded, and MainWindow wires the slice from sliceAdded — so the edge
    // has already fired by the time TciServer::wireSlice() runs. wireSlice()
    // therefore seeds from isActive() as well as connecting for future edges.
    // That seed was previously exercised only on hardware (see PR #4323
    // test-plan note); this covers it in-process by mirroring MainWindow's
    // wireTciSlice() call over the disconnected slice-fixture seam.
    static bool activeSliceSeedsFromCurrentState()
    {
        RadioModel model;
        TciServer server(&model);

        // Mirror MainWindow_Session::wireTciSlice(): trx is the contiguous
        // index within the owned slice list.
        auto wire = [&](SliceModel* s) {
            server.wireSlice(model.slices().indexOf(s), s);
        };

        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)) {
            std::fprintf(stderr, "fixture A failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        wire(model.slices().value(0));
        // No client is connected, yet focus is tracked already: the seed runs
        // unconditionally so the *next* client's init burst is correct.
        if (server.m_activeTrx != 0
            || server.m_activeLetter != QStringLiteral("A")) {
            std::fprintf(stderr,
                         "seed after fixture A: got trx=%d letter=%s\n",
                         server.m_activeTrx,
                         server.m_activeLetter.toUtf8().constData());
            return false;
        }

        // Adding a second slice moves GUI focus (single-active semantics). TCI
        // follows by slice identity; trx is positional, so B resolves to trx 1.
        if (!model.automationApplySliceFixture(1, QStringLiteral("B"), &error)) {
            std::fprintf(stderr, "fixture B failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        wire(model.slices().value(1));
        if (server.m_activeTrx != 1
            || server.m_activeLetter != QStringLiteral("B")) {
            std::fprintf(stderr,
                         "focus switch to B: got trx=%d letter=%s\n",
                         server.m_activeTrx,
                         server.m_activeLetter.toUtf8().constData());
            return false;
        }

        // The seed handoff the accept path performs (TciServer connection
        // setup) must make a newly connected client's protocol report current
        // focus, not a stale scan — the exact bug #4160 is about.
        TciProtocol seeded(&model, &server.m_routingState);
        seeded.setActiveSlice(server.m_activeTrx, server.m_activeLetter);
        return seeded.handleCommand(QStringLiteral("active_slice"))
            == QStringLiteral("active_slice:1,B;");
    }

    // #4160 established this hook when trx was positional (removal renumbered
    // every later slice). Under #4567's stable bindings removal no longer
    // renumbers ANYTHING — the focused slice keeps its trx — but the hook
    // still matters: removing the FOCUSED slice must clear the tracked trx
    // rather than leave it naming a dead slice. Both halves covered here.
    static bool activeSliceFollowsSliceRemoval()
    {
        RadioModel model;
        TciServer server(&model);
        auto wire = [&](SliceModel* s) {
            server.wireSlice(model.slices().indexOf(s), s);
        };

        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)
            || !model.automationApplySliceFixture(1, QStringLiteral("B"),
                                                  &error)) {
            std::fprintf(stderr, "removal fixtures failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        wire(model.slices().value(0));
        wire(model.slices().value(1));
        if (server.m_activeTrx != 1
            || server.m_activeLetter != QStringLiteral("B")) {
            std::fprintf(stderr,
                         "removal setup: expected focus B at trx 1, got trx=%d letter=%s\n",
                         server.m_activeTrx,
                         server.m_activeLetter.toUtf8().constData());
            return false;
        }

        // Remove the EARLIER, unfocused slice. Focus stays with B — and under
        // #4567's stable bindings B KEEPS trx 1 (the pre-#4567 positional
        // policy renumbered it to 0 here; that silent renumber-under-a-live-
        // client is the defect #4567 fixed).
        if (!model.automationRemoveSliceFixture(0, &error)) {
            std::fprintf(stderr, "remove slice 0 failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        if (server.m_activeTrx != 1
            || server.m_activeLetter != QStringLiteral("B")) {
            std::fprintf(stderr,
                         "after removing trx 0: expected focus B to KEEP trx 1 (#4567), "
                         "got trx=%d letter=%s\n",
                         server.m_activeTrx,
                         server.m_activeLetter.toUtf8().constData());
            return false;
        }

        // Remove the FOCUSED slice: nothing holds focus until the radio picks a
        // new slice, so the tracked trx clears rather than naming a slice that
        // no longer exists.
        if (!model.automationRemoveSliceFixture(1, &error)) {
            std::fprintf(stderr, "remove slice 1 failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        if (server.m_activeTrx != -1) {
            std::fprintf(stderr,
                         "after removing the focused slice: expected cleared focus, got trx=%d\n",
                         server.m_activeTrx);
            return false;
        }

        // A client connecting in that window must be told nothing rather than
        // be handed a scanned guess that was never broadcast.
        TciProtocol seeded(&model, &server.m_routingState);
        seeded.setActiveSlice(server.m_activeTrx, server.m_activeLetter);
        return seeded.handleCommand(QStringLiteral("active_slice")).isEmpty();
    }

    // #4567 — the captured defect, end to end on the model: a band-stack
    // switch destroys and recreates its slice (same Flex slice id) while a
    // second slice is open. The recreate re-enters RadioModel's list at the
    // tail, so positional numbering handed the surviving slice receiver 0 —
    // silently re-routing a live client. With stable bindings the recreated
    // slice reclaims its number (the release is deferred past the settle
    // window, and no event loop runs here, so the binding is held exactly as
    // it is on hardware) and the survivor never moves.
    static bool trxStableAcrossSliceRecreate()
    {
        RadioModel model;
        TciServer server(&model);

        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)
            || !model.automationApplySliceFixture(1, QStringLiteral("B"),
                                                  &error)) {
            std::fprintf(stderr, "recreate fixtures failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        SliceModel* b = model.slice(1);
        if (server.m_trxMap.trxForSlice(&model, model.slice(0)) != 0
            || server.m_trxMap.trxForSlice(&model, b) != 1) {
            std::fprintf(stderr, "recreate setup: expected A=0 B=1\n");
            return false;
        }

        // The band switch: destroy A, recreate it with the same slice id.
        // The recreated slice is APPENDED — list order is now [B, newA].
        if (!model.automationRemoveSliceFixture(0, &error)
            || !model.automationApplySliceFixture(0, QStringLiteral("A"),
                                                  &error)) {
            std::fprintf(stderr, "recreate cycle failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        SliceModel* newA = model.slice(0);
        if (!newA || model.slices().indexOf(newA) != 1) {
            std::fprintf(stderr,
                         "recreate precondition lost: expected the recreated "
                         "slice at the list tail\n");
            return false;
        }

        // The regression: positional numbering answered B=0 / newA=1 here.
        if (server.m_trxMap.trxForSlice(&model, newA) != 0) {
            std::fprintf(stderr, "recreated slice did not reclaim trx 0\n");
            return false;
        }
        if (server.m_trxMap.trxForSlice(&model, b) != 1) {
            std::fprintf(stderr, "surviving slice lost trx 1\n");
            return false;
        }
        return server.m_trxMap.sliceForTrx(&model, 0) == newA
            && server.m_trxMap.sliceForTrx(&model, 1) == b;
    }

    // #6352 — clients learn about receivers opening and closing. A new slice
    // is announced at once; a genuine close is announced after the 500 ms
    // settle window; a band-change recreate (same slice id re-added inside
    // that window) says nothing in either direction.
    static bool rxEnableFollowsSliceLifecycle()
    {
        RadioModel model;
        TciServer server(&model);

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& dir, const QString& msg) {
            if (dir == QLatin1String("tx")
                && msg.startsWith(QLatin1String("rx_enable:")))
                sent << msg.trimmed();
        });

        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)
            || !model.automationApplySliceFixture(1, QStringLiteral("B"),
                                                  &error)) {
            std::fprintf(stderr, "rx_enable fixtures failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        const QStringList opened{QStringLiteral("rx_enable:0,true;"),
                                 QStringLiteral("rx_enable:1,true;")};
        if (sent != opened) {
            std::fprintf(stderr, "open: expected '%s', got '%s'\n",
                         opened.join(' ').toUtf8().constData(),
                         sent.join(' ').toUtf8().constData());
            return false;
        }

        // Band-change recreate of A: no close, no re-open.
        sent.clear();
        if (!model.automationRemoveSliceFixture(0, &error)
            || !model.automationApplySliceFixture(0, QStringLiteral("A"),
                                                  &error)) {
            std::fprintf(stderr, "recreate cycle failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        spin(600);
        if (!sent.isEmpty()) {
            std::fprintf(stderr, "recreate announced '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }

        // Genuine close of B: silent until the settle window passes, then
        // announced on B's receiver.
        if (!model.automationRemoveSliceFixture(1, &error)) {
            std::fprintf(stderr, "remove B failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        if (!sent.isEmpty()) {
            std::fprintf(stderr, "close announced before the settle window: '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }
        spin(600);
        if (sent != QStringList{QStringLiteral("rx_enable:1,false;")}) {
            std::fprintf(stderr, "close: expected 'rx_enable:1,false;', got '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }

        // Reopening reuses the freed receiver and announces it.
        sent.clear();
        if (!model.automationApplySliceFixture(1, QStringLiteral("B"), &error)) {
            std::fprintf(stderr, "reopen B failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        if (sent != QStringList{QStringLiteral("rx_enable:1,true;")}) {
            std::fprintf(stderr, "reopen: expected 'rx_enable:1,true;', got '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }
        return true;
    }

    // #6352 — two recreates of one slice in a row, each inside the 500 ms
    // window, must stay silent. The first removal's timer ends while the second
    // gap is open and used to announce a close the second recreate then undid.
    static bool overlappingRecreatesStaySilent()
    {
        RadioModel model;
        TciServer server(&model);

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& dir, const QString& msg) {
            if (dir == QLatin1String("tx")
                && msg.startsWith(QLatin1String("rx_enable:")))
                sent << msg.trimmed();
        });

        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)
            || !model.automationApplySliceFixture(1, QStringLiteral("B"),
                                                  &error)) {
            std::fprintf(stderr, "overlap fixtures failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        sent.clear();

        // remove 0 ms, add 200 ms, remove 400 ms, add 700 ms: the first timer
        // fires at 500 ms inside the second gap.
        if (!model.automationRemoveSliceFixture(0, &error)) {
            std::fprintf(stderr, "first remove failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        spin(200);
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)) {
            std::fprintf(stderr, "first re-add failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        spin(200);
        if (!model.automationRemoveSliceFixture(0, &error)) {
            std::fprintf(stderr, "second remove failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        spin(300);
        if (!sent.isEmpty()) {
            std::fprintf(stderr, "stale timer announced '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)) {
            std::fprintf(stderr, "second re-add failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        spin(700);
        if (!sent.isEmpty()) {
            std::fprintf(stderr, "overlapping recreates announced '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }
        if (server.m_trxMap.trxForSliceId(0) != 0
            || server.m_trxMap.trxForSliceId(1) != 1) {
            std::fprintf(stderr, "bindings moved: %d/%d\n",
                         server.m_trxMap.trxForSliceId(0),
                         server.m_trxMap.trxForSliceId(1));
            return false;
        }

        // A genuine close after the recreates is still announced.
        if (!model.automationRemoveSliceFixture(0, &error)) {
            std::fprintf(stderr, "final remove failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        spin(600);
        if (sent != QStringList{QStringLiteral("rx_enable:0,false;")}) {
            std::fprintf(stderr, "final close: expected 'rx_enable:0,false;', got '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }
        return true;
    }

    // #6352 — a slice reclaimed after a reconnect emits slotOccupancyChanged
    // but no sliceAdded, so the disconnect-cleared map left it unbound and its
    // close was never announced. The occupancy edge must rebind it quietly.
    static bool closeAnnouncedForSliceReclaimedAfterReconnect()
    {
        RadioModel model;
        TciServer server(&model);

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& dir, const QString& msg) {
            if (dir == QLatin1String("tx")
                && msg.startsWith(QLatin1String("rx_enable:")))
                sent << msg.trimmed();
        });

        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)
            || !model.automationApplySliceFixture(1, QStringLiteral("B"),
                                                  &error)) {
            std::fprintf(stderr, "reclaim fixtures failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }

        // The reconnect end state: slices live, bindings cleared at disconnect.
        server.m_trxMap.clear();
        sent.clear();
        model.slotOccupancyChanged(1);
        if (server.m_trxMap.trxForSliceId(0) != 0
            || server.m_trxMap.trxForSliceId(1) != 1) {
            std::fprintf(stderr, "reclaimed slices not rebound: %d/%d\n",
                         server.m_trxMap.trxForSliceId(0),
                         server.m_trxMap.trxForSliceId(1));
            return false;
        }
        if (!sent.isEmpty()) {
            std::fprintf(stderr, "rebind announced '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }

        if (!model.automationRemoveSliceFixture(1, &error)) {
            std::fprintf(stderr, "remove B failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }
        spin(600);
        if (sent != QStringList{QStringLiteral("rx_enable:1,false;")}) {
            std::fprintf(stderr, "close: expected 'rx_enable:1,false;', got '%s'\n",
                         sent.join(' ').toUtf8().constData());
            return false;
        }
        return true;
    }

    // #4577 review — the reconnect hole: stageSessionModelsForReconnect()
    // reclaims the previous session's slices without sliceAdded (RadioModel's
    // !reclaimed guard) while the map was cleared at disconnect, so every
    // slice is live but unbound. The next genuine slice-add must not collide:
    // binding only the new slice would hand it trx 0 on top of the slice the
    // positional fallback already resolves to 0. The fixture reproduces the
    // reclaim END STATE directly (live slices + cleared map) rather than the
    // staging machinery — identical from the map's point of view.
    static bool liveSlicesKeepDistinctTrxAfterReconnect()
    {
        RadioModel model;
        TciServer server(&model);

        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)
            || !model.automationApplySliceFixture(1, QStringLiteral("B"),
                                                  &error)) {
            std::fprintf(stderr, "reconnect fixtures failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }

        // The disconnect/reclaim cycle: bindings die with the connection,
        // slices survive into the new session unbound.
        server.m_trxMap.clear();

        // First slice-add of the new session.
        if (!model.automationApplySliceFixture(2, QStringLiteral("C"),
                                               &error)) {
            std::fprintf(stderr, "reconnect add failed: %s\n",
                         error.toUtf8().constData());
            return false;
        }

        // The invariant the design rests on: no two live slices resolve to
        // the same trx.
        QSet<int> seen;
        for (SliceModel* s : model.slices()) {
            const int trx = server.m_trxMap.trxForSlice(&model, s);
            if (seen.contains(trx)) {
                std::fprintf(stderr,
                             "duplicate trx %d among live slices after "
                             "reconnect + add\n",
                             trx);
                return false;
            }
            seen.insert(trx);
        }
        // And the rebind walk reproduces the numbering the positional policy
        // would have given: A=0 B=1 C=2 in list order.
        return server.m_trxMap.trxForSlice(&model, model.slice(0)) == 0
            && server.m_trxMap.trxForSlice(&model, model.slice(1)) == 1
            && server.m_trxMap.trxForSlice(&model, model.slice(2)) == 2;
    }

    // #4577 review — inside the 500 ms settle window the two lookup
    // directions must not contradict: trxForSlice answers from the held
    // binding (the survivor keeps its number), so sliceForTrx answering the
    // held number positionally would route an inbound command to the wrong
    // slice — during exactly the window a band-changing client is most
    // likely to send one. A held-but-not-live trx answers "no slice right
    // now"; callers already treat null as unknown-receiver and drop the
    // command.
    //
    // Runs against the demo's synthetic wire (the demo_backend_swap_test
    // pattern): the positional fallback opens with an isConnected() guard,
    // so on a disconnected fixture model the pre-fix code answers null by
    // coincidence and the case cannot discriminate. The event loop spins
    // only BEFORE the removal — the deferred release stays held through the
    // assertions, exactly as it is on hardware inside the window.
    static bool heldTrxRefusesInsteadOfRepointing()
    {
        RadioModel model;
        TciServer server(&model);

        RadioInfo demo;
        demo.name    = QStringLiteral("FLEX-6700");
        demo.model   = SimBackend::demoModelName();
        demo.serial  = SimBackend::demoSerial();
        demo.family  = SimBackend::familyName();
        demo.address = QHostAddress(QHostAddress::LocalHost);  // never dialed
        demo.port    = 4992;
        model.connectToRadio(demo);
        for (int i = 0;
             i < 40 && !(model.isConnected() && !model.slices().isEmpty());
             ++i) {
            QEventLoop loop;
            QTimer::singleShot(50, &loop, &QEventLoop::quit);
            loop.exec();
        }
        if (!model.isConnected() || model.slices().isEmpty()) {
            std::fprintf(stderr,
                         "settle: demo connect did not settle (connected=%d "
                         "slices=%d)\n",
                         model.isConnected(), int(model.slices().size()));
            return false;
        }
        SliceModel* live = model.slices().first();

        // A standalone map holding the settle-window state directly: trx 0 is
        // bound to a slice id with no live slice (exactly what the deferred
        // release preserves after a band-change destroy), while a live slice
        // sits at list position 0. The demo cannot grow a second slice and
        // the slice fixtures refuse while connected, so the held state is
        // constructed on the map itself — identical from sliceForTrx's point
        // of view, and the model is genuinely connected, which is what arms
        // the positional fallback the pre-fix code fell through to.
        TciTrxMap map;
        const int heldTrx = map.acquire(9999);            // dead id holds 0
        const int liveTrx = map.acquire(live->sliceId()); // live slice gets 1
        if (heldTrx != 0 || liveTrx != 1) {
            std::fprintf(stderr, "settle setup: expected held=0 live=1, got "
                         "%d/%d\n", heldTrx, liveTrx);
            return false;
        }

        // Outbound: the live slice keeps its own number.
        if (map.trxForSlice(&model, live) != liveTrx) {
            std::fprintf(stderr, "live slice lost trx %d\n", liveTrx);
            return false;
        }
        // Inbound: the held number answers nothing. The pre-fix fallback
        // answered the live slice at list position 0 — an inbound command
        // for the held receiver re-pointed at a different slice, the very
        // failure #4567 is about.
        if (SliceModel* wrong = map.sliceForTrx(&model, heldTrx)) {
            std::fprintf(stderr,
                         "held trx %d answered slice id %d instead of null\n",
                         heldTrx, wrong->sliceId());
            return false;
        }
        // The live slice's own number still resolves to it.
        return map.sliceForTrx(&model, liveTrx) == live;
    }

    // ── vfo: SET must confirm the frequency it actually reached (#4500/#4493) ──
    //
    // A raw `slice tune` written at the connection bypasses SliceModel, and the
    // radio answers it with no RF_frequency status, so the model was never
    // updated and the confirmation echoed the PRE-TUNE frequency forever.
    // WSJT-X's do_frequency() waits on that echo: it concluded the radio had not
    // moved and failed every band change, while the radio was in fact on the new
    // band — which is how transmissions ended up out of band.
    //
    // Asserted on the wire (broadcast() emits tciMessage even with no clients
    // attached) rather than only on the model, because the echo is what clients
    // actually consume.
    static bool vfoSetConfirmsTheAcceptedFrequency()
    {
        RadioModel model;
        QString error;
        if (!model.automationApplySliceFixture(0, QString(), &error)) {
            std::printf("      fixture precondition failed: %s\n", qPrintable(error));
            return false;
        }
        SliceModel* slice = model.slice(0);
        if (!slice)
            return false;

        TciServer server(&model);
        // In production this runs at session setup (MainWindow_Session.cpp),
        // which is what makes frequencyChanged -> broadcastSliceFrequencies()
        // live for a real move; without it this test would only ever exercise
        // tuneSliceAndConfirm's own explicit confirmation, never the automatic
        // path it now defers to on channel 0 (#5086).
        server.wireSlice(0, slice);
        TciClient client;
        // broadcastSliceFrequencies() bails early on an empty m_clients (it
        // has no client to send to yet), unlike the explicit confirmation
        // below it, which broadcast()s unconditionally. A registered client
        // is what makes the automatic path observable here at all.
        TciClient sock;
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& dir, const QString& msg) {
            if (dir == QLatin1String("tx"))
                sent << msg.trimmed();
        });

        // Nine successive relative tunes — the Stream Deck encoder case from
        // #4493. Each confirmation must carry the frequency just reached, or a
        // client accumulating "current + delta" recomputes every step from the
        // same stale origin and the radio oscillates instead of walking.
        long long hz = TciProtocol::mhzToHz(slice->frequency());
        if (hz <= 0)
            return false;
        for (int step = 0; step < 9; ++step) {
            const long long want = hz - 1000;
            sent.clear();
            server.tuneSliceAndConfirm(&client, 0, 0, 0, want);

            if (TciProtocol::mhzToHz(slice->frequency()) != want) {
                std::printf("      step %d: model did not take the tune "
                            "(wanted %lld, model holds %lld)\n",
                            step, want, TciProtocol::mhzToHz(slice->frequency()));
                return false;
            }
            if (!sent.contains(QStringLiteral("vfo:0,0,%1;").arg(want))) {
                std::printf("      step %d: no confirmation for %lld; sent: %s\n",
                            step, want, qPrintable(sent.join(QStringLiteral(" "))));
                return false;
            }
            // The pre-tune value must not also go out, or a client cannot tell
            // which of the two echoes is current.
            if (sent.contains(QStringLiteral("vfo:0,0,%1;").arg(hz))) {
                std::printf("      step %d: stale %lld echoed alongside %lld\n",
                            step, hz, want);
                return false;
            }
            hz = want;
        }
        return true;
    }

    // A tune the model refuses must be confirmed with what the model HOLDS, not
    // with what the client asked for — otherwise the client's mirror walks away
    // from the radio, which is the same divergence by a different route.
    static bool vfoSetConfirmsTruthWhenRefused()
    {
        RadioModel model;
        QString error;
        if (!model.automationApplySliceFixture(0, QString(), &error))
            return false;
        SliceModel* slice = model.slice(0);
        if (!slice)
            return false;

        TciServer server(&model);
        TciClient client;

        const long long parked = TciProtocol::mhzToHz(slice->frequency());
        slice->setLocked(true);

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& dir, const QString& msg) {
            if (dir == QLatin1String("tx"))
                sent << msg.trimmed();
        });

        server.tuneSliceAndConfirm(&client, 0, 0, 0, parked - 5000);

        if (TciProtocol::mhzToHz(slice->frequency()) != parked) {
            std::printf("      a locked slice moved\n");
            return false;
        }
        // Confirmed at all (never leave a client waiting out its timeout), and
        // confirmed with the truth.
        return sent.contains(QStringLiteral("vfo:0,0,%1;").arg(parked))
            && !sent.contains(QStringLiteral("vfo:0,0,%1;").arg(parked - 5000));
    }

    // A repeat of the frequency the slice is already on still has to answer.
    // This used to short-circuit ahead of the tune and confirm from the model
    // without commanding the radio — harmless alone, but combined with the stale
    // model above it silently dropped real tunes once the two had diverged. With
    // the model authoritative again the short-circuit is gone; what must survive
    // is that a no-op is still acknowledged rather than met with silence.
    static bool vfoSetAcknowledgesANoOp()
    {
        RadioModel model;
        QString error;
        if (!model.automationApplySliceFixture(0, QString(), &error))
            return false;
        SliceModel* slice = model.slice(0);
        if (!slice)
            return false;

        TciServer server(&model);
        TciClient client;

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& dir, const QString& msg) {
            if (dir == QLatin1String("tx"))
                sent << msg.trimmed();
        });

        const long long parked = TciProtocol::mhzToHz(slice->frequency());
        server.tuneSliceAndConfirm(&client, 0, 0, 0, parked);
        return sent.contains(QStringLiteral("vfo:0,0,%1;").arg(parked));
    }

    // #5086: a channel-0 SET that actually moves the frequency is already
    // broadcast once by frequencyChanged -> broadcastSliceFrequencies(),
    // fired synchronously inside setFrequency()/tuneAndRecenter() before
    // tuneSliceAndConfirm's own confirmation runs. Sending it again produced
    // two near-simultaneous vfo: frames for the same value, suspected of
    // racing a TCI client's own frequency-restore scheduler (intermittent RX
    // frequency drift on WSJT-X "Fake It" split, after a TX/RX cycle). Exactly
    // one vfo:0,0,<hz>; must reach the wire per real move, not two.
    static bool vfoSetChannelZeroBroadcastsExactlyOnce()
    {
        RadioModel model;
        QString error;
        if (!model.automationApplySliceFixture(0, QString(), &error))
            return false;
        SliceModel* slice = model.slice(0);
        if (!slice)
            return false;

        TciServer server(&model);
        // Matches production session setup (MainWindow_Session.cpp): without
        // this, frequencyChanged -> broadcastSliceFrequencies() is never
        // live, and the test can't observe the duplicate this fix removes.
        server.wireSlice(0, slice);
        TciClient client;
        // broadcastSliceFrequencies() bails early on an empty m_clients,
        // unlike the explicit confirmation, which broadcast()s
        // unconditionally — a registered client makes the automatic path
        // observable here at all.
        TciClient sock;
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& dir, const QString& msg) {
            if (dir == QLatin1String("tx"))
                sent << msg.trimmed();
        });

        const long long want = TciProtocol::mhzToHz(slice->frequency()) - 1000;
        server.tuneSliceAndConfirm(&client, 0, 0, 0, want);

        const QString expected = QStringLiteral("vfo:0,0,%1;").arg(want);
        const int occurrences = sent.count(expected);
        if (occurrences != 1) {
            std::printf("      expected exactly one %s, saw %d (sent: %s)\n",
                        qPrintable(expected), occurrences,
                        qPrintable(sent.join(QStringLiteral(" "))));
            return false;
        }
        return true;
    }

    // Drives handleVfoRequest() with channel 0 = A then channel 1 = A, split
    // off: no route may be recorded. Without a backend no slice can be
    // created, so the route assertion is the one that bites. A differs from
    // the slice's start frequency, so the comparison must see the frequency
    // channel 0 just set.
    static bool vfoBAtVfoAWithoutSplitCreatesNoSlice()
    {
        RadioModel model;
        QString error;
        if (!model.automationApplySliceFixture(0, QString(), &error))
            return false;
        SliceModel* slice = model.slice(0);
        if (!slice)
            return false;

        TciServer server(&model);
        server.wireSlice(0, slice);
        TciClient sock;
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        const int slicesBefore = model.slices().size();
        const long long a = TciProtocol::mhzToHz(slice->frequency()) + 1000;

        server.handleVfoRequest(&sock, TciProtocol::VfoRequest{0, 0, a});
        server.handleVfoRequest(&sock, TciProtocol::VfoRequest{0, 1, a});

        if (model.slices().size() != slicesBefore) {
            std::printf("      a simplex restate created a slice (%d -> %d)\n",
                        slicesBefore, int(model.slices().size()));
            return false;
        }
        // No route recorded: a later bare PTT must not find a TX slice here.
        if (server.m_routingState.txSliceId() >= 0
            || server.m_routingState.rxSliceId() >= 0) {
            std::printf("      a simplex restate recorded a route (rx=%d tx=%d)\n",
                        server.m_routingState.rxSliceId(),
                        server.m_routingState.txSliceId());
            return false;
        }
        return true;
    }

    // #4744: switching from resampled TCI RX to native rate carries staged
    // samples into the native frame source. Releasing that buffer before
    // gain conversion or sendBinaryMessage() left the payload pointer dangling.
    // Our real WebSocket server and a local client run while the model owner
    // deliberately does not process events. No radio is connected: a standalone
    // coordinator supplies only an in-process media permit for the chrono test.
    static bool workerKeepsStreamingDuringOwnerStall()
    {
        RadioModel model;
        TciServer server(&model);
        QString error;
        if (!model.automationApplySliceFixture(0, QString(), &error)) { return false; }
        model.slice(0)->setDaxChannel(1);
        if (!server.start(0)) { return false; }
        if (server.thread() != model.thread() || server.m_io->thread() == model.thread()) { return false; }

        QThread peerThread;
        QObject peer;
        QThread* ownerThread = QThread::currentThread();
        peer.moveToThread(&peerThread);
        peerThread.start();
        QWebSocket* socket = nullptr;
        std::atomic<int> audioFrames{0};
        std::atomic<int> chronoFrames{0};
        const auto cleanup = qScopeGuard([&] {
            QMetaObject::invokeMethod(&peer, [&] {
                delete socket;
                peer.moveToThread(ownerThread);
            }, Qt::BlockingQueuedConnection);
            peerThread.quit();
            peerThread.wait();
        });
        const quint16 port = server.port();
        QMetaObject::invokeMethod(&peer, [&] {
            socket = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, &peer);
            QObject::connect(socket, &QWebSocket::connected, socket, [socket] {
                socket->sendTextMessage(QStringLiteral("audio_samplerate:24000;audio_start:0;"));
            });
            QObject::connect(socket, &QWebSocket::binaryMessageReceived, socket,
                [&](const QByteArray& packet) {
                    if (packet.size() < qsizetype(sizeof(TciAudioHeader))) { return; }
                    TciAudioHeader header{};
                    std::memcpy(&header, packet.constData(), sizeof(header));
                    if (header.type == 1) { ++audioFrames; }
                    if (header.type == 3) { ++chronoFrames; }
                });
            socket->open(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(port)));
        }, Qt::BlockingQueuedConnection);
        for (int i = 0; i < 100 && (server.m_clients.isEmpty() || !server.m_clients.first().audioEnabled); ++i) {
            spin(10);
        }
        if (server.m_clients.isEmpty() || !server.m_clients.first().audioEnabled) { return false; }
        const quint64 id = server.m_clients.first().socket->id();
        TxCoordinator coordinator([](const auto&, auto) {});
        const auto actor = coordinator.registerActor({true, 0});
        const auto producer = coordinator.registerProducer(actor);
        const auto request = producer.request();
        const auto admission = coordinator.acquire(actor, TxCoordinator::monotonicMs());
        const auto intent = coordinator.beginRequest(request, admission.operation, TxCoordinator::Activity::Mox);
        const auto media = coordinator.mediaContext(request);
        if (!media.permitsDispatch(TxCoordinator::monotonicMs())) { return false; }
        server.m_io->post([io = server.m_io.get(), id, producer, media] {
            io->activate(id, producer);
            io->startChrono(id, 0, media);
        });
        const auto sink = server.daxPcmSink();
        QMetaObject::invokeMethod(&peer, [&, sink] {
            auto pcm = std::make_shared<PcmProducer>();
            pcm->start(PcmPurpose::Auxiliary);
            auto* timer = new QTimer(socket);
            QObject::connect(timer, &QTimer::timeout, socket, [pcm, sink] {
                if (const auto frame = pcm->produce(QVector<float>(480, 0.125f))) { sink(1, *frame); }
            });
            timer->start(10);
        }, Qt::BlockingQueuedConnection);
        // No spin()/processEvents(): both the peer and TCI must make progress
        // without any controller callback, model access or GUI acknowledgement.
        QThread::msleep(350);
        const bool progressed = audioFrames.load() >= 4 && chronoFrames.load() >= 4;
        const bool snapshots = !server.routingSnapshot().isEmpty()
            && server.connectedClients().size() == 1;
        QMetaObject::invokeMethod(&peer, [&] {
            socket->sendTextMessage(QStringLiteral("trx:0,false;"));
        }, Qt::BlockingQueuedConnection);
        QThread::msleep(100);
        const int stoppedAt = chronoFrames.load();
        const bool released = !media.permitsDispatch(TxCoordinator::monotonicMs());
        QThread::msleep(100);
        const bool chronoStopped = chronoFrames.load() == stoppedAt;
        QMetaObject::invokeMethod(&peer, [&] { socket->abort(); }, Qt::BlockingQueuedConnection);
        QThread::msleep(50);
        const bool disconnected = !producer.valid();
        server.stop();
        const bool stopped = (!server.m_ioThread || !server.m_ioThread->isRunning()) && server.m_io->thread() == ownerThread;
        // A callback already copied by the network source cannot reach freed
        // worker storage after teardown (covered under ASan in the churn case).
        std::printf("      stalled owner: RX=%d chrono=%d released=%d disconnected=%d\n",
                    audioFrames.load(), chronoFrames.load(), released, disconnected);
        return progressed && snapshots && released && chronoStopped && disconnected && stopped;
    }

    static bool ingressReleaseFencesEarlierCommands()
    {
        TxCoordinator coordinator([](const auto&, auto) {});
        const auto actor = coordinator.registerActor({true, 0});
        TciIoWorker worker;
        TciIoWorker::Client client;
        client.lifetime = std::make_shared<TciClientLifetime>();
        client.producer = coordinator.registerProducer(actor);
        client.texts.push_back({QStringLiteral("trx:0,true;"), {}});
        client.texts.push_back({QStringLiteral("trx:0,false;"), {}});
        client.texts.push_back({QStringLiteral("trx:0,true;"), {}});
        worker.captureTextInputs(client);
        const auto old = client.texts[0].input;
        const auto fresh = client.texts[2].input;
        worker.captureTextInputs(client);
        // Recapturing an invalidated request would renew stale input.
        return !old.valid() && !client.texts[0].input.valid()
            && fresh.valid() && fresh.sameRequest(client.texts[2].input);
    }

    // tx_sensors' SWR is the TciServer consumer of MeterModel::txMetersChanged.
    // Drive it through real meter updates, so the forward power the gate sees
    // is whatever the production hookup reads, and observe the cached value
    // tx_sensors sends. The 30 mW "pause" is below the filter's 50 mW floor
    // while MeterModel's smoothed forward power still reads about 4 W, so a
    // hookup that gated on the smoothed value would let the 4.0 through.
    static bool tciSwrIsGatedOnInstantForwardPower()
    {
        RadioModel model;
        TciServer server(&model);
        MeterModel& meters = model.meterModel();
        meters.defineMeter({1, "TX", 0, "FWDPWR", "Watts", 0, 100, "Forward power"});
        meters.defineMeter({2, "TX", 0, "SWR", "SWR", 1, 100, "Standing wave ratio"});
        const auto feed = [&meters](float watts, float swr) {
            meters.updateValueByName(QStringLiteral("TX"), QStringLiteral("FWDPWR"), watts);
            meters.updateValueByName(QStringLiteral("TX"), QStringLiteral("SWR"), swr);
        };
        bool ok = true;
        const auto expect = [&](float want, const char* what) {
            if (std::fabs(server.m_cachedSwr - want) > 0.01f) {
                std::printf("      %s: tx_sensors SWR %.2f, expected %.2f\n",
                            what, static_cast<double>(server.m_cachedSwr),
                            static_cast<double>(want));
                ok = false;
            }
        };

        server.onRadioTransmittingChanged(true);
        feed(5.0f, 1.3f);
        expect(1.3f, "reading under carrier");
        feed(0.03f, 4.0f);
        expect(1.3f, "reading without measurable carrier holds");
        feed(5.0f, 2.5f);
        expect(2.5f, "worsening under carrier passes");
        server.onRadioTransmittingChanged(false);
        expect(1.0f, "un-key returns to rest");
        server.onRadioTransmittingChanged(true);
        feed(0.03f, 4.0f);
        expect(1.0f, "no held reading survives into the next over");
        return ok;
    }

    // #7809: an owner's key-up that arrives while its own release is still
    // unkeying the radio. The fixture is a confirmed over owned by `client`,
    // with the radio keyed; replies to the client are collected.
    struct ReleaseFixture
    {
        RadioModel model;
        TciServer server{&model};
        TciClient client;
        QStringList replies;

        ReleaseFixture()
        {
            client.textSink = [this](const QString& message) -> qint64 {
                replies.append(message.trimmed());
                return message.size();
            };
            server.m_tciPttClient = &client;
            server.m_tciPttConfirmedOn = true;
            model.m_radioTransmitting = true;
            server.onRadioTransmittingChanged(true);
        }

        void send(bool transmitting)
        {
            server.handleTrxRequest(&client, TciProtocol::TrxRequest{0, transmitting, QString()});
        }

        // The radio reports receive. Returns whether a held key-up was
        // replayed: with no slices it reaches receiver resolution and is
        // declined there.
        bool unkeyReplays()
        {
            const QStringList log = captureCatLog([this] {
                model.m_radioTransmitting = false;
                server.onRadioTransmittingChanged(false);
            });
            return log.filter(QStringLiteral("cannot be resolved")).size() == 1;
        }
    };

    static bool icomReleaseHoldsUntilConfirmed()
    {
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        f.send(true);
        const quint64 generation = f.server.m_icomUnkeySettle.activeGeneration();
        f.model.m_radioTransmitting = false;
        f.server.onRadioTransmittingChanged(false);
        f.server.onRadioTransmitConfirmed(false);
        if (!generation || !f.server.m_pendingTrxRequest || !f.server.m_tciPttClient) {
            std::printf("      key-up in the settle was not held behind the owner: "
                        "generation=%llu held=%d owner=%d\n",
                        static_cast<unsigned long long>(generation),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        f.server.m_tciPttClient ? 1 : 0);
            return false;
        }
        const QStringList log = captureCatLog([&] {
            f.server.finishIcomUnkeySettle(generation);
        });
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        if (replays != 1 || f.server.m_pendingTrxRequest || f.server.m_tciPttClient) {
            std::printf("      confirmed RX: replays=%lld held=%d owner=%d\n",
                        static_cast<long long>(replays),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        f.server.m_tciPttClient ? 1 : 0);
            return false;
        }
        return true;
    }

    static bool icomReleaseCannotReplayExpiredPress()
    {
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        f.send(true);
        // End the 0.5 s window directly, so no stall can let the hold timer
        // fire before the repeat below. The hold timer itself stays real.
        f.server.finishIcomUnkeySettle(f.server.m_icomUnkeySettle.activeGeneration());
        if (!f.server.m_icomUnkeySettle.isAwaitingConfirmation()
            || f.server.m_icomUnkeySettle.isSettling()) {
            std::printf("      settle state after the window: awaiting=%d settling=%d\n",
                        f.server.m_icomUnkeySettle.isAwaitingConfirmation() ? 1 : 0,
                        f.server.m_icomUnkeySettle.isSettling() ? 1 : 0);
            return false;
        }
        f.send(true);
        spin(1300);
        if (f.server.m_pendingTrxRequest || f.server.m_tciPttClient != &f.client
            || f.replies != QStringList{QStringLiteral("trx:0,false;")}) {
            std::printf("      press not refused at its deadline: [%s] held=%d owner=%d\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        f.server.m_tciPttClient == &f.client ? 1 : 0);
            return false;
        }
        f.model.m_radioTransmitting = false;
        const QStringList log = captureCatLog([&] {
            f.server.onRadioTransmitConfirmed(false);
        });
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        if (f.server.m_tciPttClient || replays != 0) {
            std::printf("      late RX: owner=%d replays=%lld\n",
                        f.server.m_tciPttClient ? 1 : 0, static_cast<long long>(replays));
            return false;
        }
        return true;
    }

    static bool icomExpiredBeforeTimerDelivery()
    {
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        TciClient other;
        QStringList replies;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        f.send(false);
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        if (!f.server.m_pendingTrxRequest || f.server.m_pendingTrxRequest->releaseDeadline.isForever()) {
            std::printf("      second client's press is not held with a deadline: held=%d\n",
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0);
            return false;
        }
        f.server.m_pendingTrxRequest->releaseDeadline = QDeadlineTimer(0);
        f.server.finishIcomUnkeySettle(f.server.m_icomUnkeySettle.activeGeneration());
        f.model.m_radioTransmitting = false;
        const QStringList log = captureCatLog([&] {
            f.server.onRadioTransmitConfirmed(false);
        });
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        if (f.server.m_pendingTrxRequest || f.server.m_tciPttClient || !f.replies.isEmpty()
            || replies != QStringList{QStringLiteral("trx:1,false;")} || replays != 0) {
            std::printf("      late RX: other=[%s] owner=[%s] held=%d owned=%d replays=%lld\n",
                        qPrintable(replies.join(QLatin1Char(' '))),
                        qPrintable(f.replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        f.server.m_tciPttClient ? 1 : 0, static_cast<long long>(replays));
            return false;
        }
        return true;
    }

    static bool icomReleaseCancelsPendingPress()
    {
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        f.send(true);
        f.send(false);
        f.model.m_radioTransmitting = false;
        f.server.onRadioTransmitConfirmed(false);
        const QStringList log = captureCatLog([&] {
            f.server.finishIcomUnkeySettle(f.server.m_icomUnkeySettle.activeGeneration());
        });
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        if (f.server.m_pendingTrxRequest || f.server.m_tciPttClient || replays != 0) {
            std::printf("      cancelled press: held=%d owner=%d replays=%lld\n",
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        f.server.m_tciPttClient ? 1 : 0, static_cast<long long>(replays));
            return false;
        }
        return true;
    }

    // The owner's teardown cancels the Icom unkey barrier. Mirrors
    // onClientDisconnected(): abortTciPtt(), then a drain for the clients left.
    // A replayed press is also answered trx:1,false; here (no slice), so the
    // log tells a refusal from a replay.
    static bool icomOwnerTeardownRefusesHeldPress()
    {
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        TciClient other;
        QStringList replies;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        f.send(false);
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        if (!f.server.m_pendingTrxRequest || !f.server.m_pendingTrxRequest->heldForRelease) {
            std::printf("      second client's press in the settle was not held\n");
            return false;
        }
        f.model.m_radioTransmitting = false;
        const QStringList log = captureCatLog([&] {
            f.server.abortTciPtt();
            f.server.drainDeferredRoutingAndPtt();
        });
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        if (f.server.m_pendingTrxRequest || replies != QStringList{QStringLiteral("trx:1,false;")}
            || replays != 0) {
            std::printf("      after teardown: other=[%s] held=%d replays=%lld\n",
                        qPrintable(replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        static_cast<long long>(replays));
            return false;
        }
        return true;
    }

    // An expired hold retires its request, so the refused press keeps no
    // producer session or DAX grant. The client is registered, with a real
    // producer, because retireTrxRequest() only acts on a client it knows.
    static bool icomExpiredHoldRetiresTheRequest()
    {
        // Declared before the fixture: the registered socket outlives the server.
        QStringList replies;
        TciClient other;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        TciServer::ClientState registration;
        registration.socket = &other;
        registration.txProducer = f.model.registerTxProducer(&other);
        f.server.m_clients.append(registration);
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        const TciServer::ClientState* state = f.server.clientStateFor(&other);
        if (!state || !state->pttRequest.valid() || !f.server.m_pendingTrxRequest
            || !f.server.m_pendingTrxRequest->heldForRelease
            || !f.server.m_pendingTrxRequest->txRequest.sameRequest(state->pttRequest)) {
            std::printf("      registered client's press is not held on its own request\n");
            return false;
        }
        const TxCoordinator::Request held = state->pttRequest;
        f.server.finishIcomUnkeySettle(f.server.m_icomUnkeySettle.activeGeneration());
        f.server.m_pendingTrxRequest->releaseDeadline = QDeadlineTimer(0);
        f.model.m_radioTransmitting = false;
        f.server.onRadioTransmitConfirmed(false);
        state = f.server.clientStateFor(&other);
        const QStringList answers = replies.filter(QStringLiteral("trx:1,"));
        if (f.server.m_pendingTrxRequest || !state || state->pttRequest.sameRequest(held)
            || state->pttDaxPermit.permits() || state->pttWantsAudio
            || answers != QStringList{QStringLiteral("trx:1,false;")}) {
            std::printf("      expired hold: answers=[%s] held=%d retired=%d\n",
                        qPrintable(answers.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        state && !state->pttRequest.sameRequest(held) ? 1 : 0);
            return false;
        }
        return true;
    }

    // After the 0.5 s window, a key-up from a client with nothing held is
    // answered at once and leaves the held press, and its deadline, alone.
    static bool icomLatePressDoesNotDisplaceAHeldPress()
    {
        // Declared before the fixture: the clients outlive the server.
        QStringList firstReplies;
        QStringList secondReplies;
        TciClient first;
        TciClient second;
        first.textSink = [&firstReplies](const QString& message) -> qint64 {
            firstReplies.append(message.trimmed());
            return message.size();
        };
        second.textSink = [&secondReplies](const QString& message) -> qint64 {
            secondReplies.append(message.trimmed());
            return message.size();
        };
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        f.server.handleTrxRequest(&first, TciProtocol::TrxRequest{1, true, QString()});
        f.server.finishIcomUnkeySettle(f.server.m_icomUnkeySettle.activeGeneration());
        if (f.server.m_icomUnkeySettle.isSettling()
            || !f.server.m_icomUnkeySettle.isAwaitingConfirmation()
            || !f.server.m_pendingTrxRequest || f.server.m_pendingTrxRequest->client != &first) {
            std::printf("      first client's press is not held after the window\n");
            return false;
        }
        const QDeadlineTimer deadline = f.server.m_pendingTrxRequest->releaseDeadline;
        f.server.handleTrxRequest(&second, TciProtocol::TrxRequest{2, true, QString()});
        f.send(true);
        const bool stillHeld = f.server.m_pendingTrxRequest
            && f.server.m_pendingTrxRequest->client == &first
            && f.server.m_pendingTrxRequest->heldForRelease
            && f.server.m_pendingTrxRequest->releaseDeadline == deadline;
        if (!stillHeld || !firstReplies.isEmpty()
            || secondReplies != QStringList{QStringLiteral("trx:2,false;")}
            || f.replies != QStringList{QStringLiteral("trx:0,true;")}) {
            std::printf("      late presses: first=[%s] second=[%s] owner=[%s] stillHeld=%d\n",
                        qPrintable(firstReplies.join(QLatin1Char(' '))),
                        qPrintable(secondReplies.join(QLatin1Char(' '))),
                        qPrintable(f.replies.join(QLatin1Char(' '))), stillHeld ? 1 : 0);
            return false;
        }
        return true;
    }

    // A client with a held key-up asks for another receiver: both are refused,
    // inside the 0.5 s window and after it, and nothing replays on receive.
    // Registered, so the shared request is seen to be retired.
    static bool icomKeyUpForAnotherReceiverRefusesBoth()
    {
        // Declared before the fixture: the registered socket outlives the server.
        QStringList replies;
        TciClient other;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        const quint64 generation = f.server.m_icomUnkeySettle.activeGeneration();
        TciServer::ClientState registration;
        registration.socket = &other;
        registration.txProducer = f.model.registerTxProducer(&other);
        f.server.m_clients.append(registration);
        // The owner's trx 0 broadcasts reach this client too; keep its own answers.
        const auto answers = [&replies] {
            QStringList own;
            for (const QString& reply : replies) {
                if (!reply.startsWith(QLatin1String("trx:0,"))) { own.append(reply); }
            }
            return own;
        };
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{2, true, QString()});
        const TciServer::ClientState* state = f.server.clientStateFor(&other);
        if (f.server.m_pendingTrxRequest || !state || state->pttRequest.valid()
            || answers() != QStringList{QStringLiteral("trx:1,false;"), QStringLiteral("trx:2,false;")}) {
            std::printf("      in the window: answers=[%s] held=%d requestLive=%d\n",
                        qPrintable(answers().join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        state && state->pttRequest.valid() ? 1 : 0);
            return false;
        }
        replies.clear();
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        f.server.finishIcomUnkeySettle(generation);
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{3, true, QString()});
        if (f.server.m_pendingTrxRequest
            || answers() != QStringList{QStringLiteral("trx:1,false;"), QStringLiteral("trx:3,false;")}) {
            std::printf("      after the window: answers=[%s] held=%d\n",
                        qPrintable(answers().join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0);
            return false;
        }
        f.model.m_radioTransmitting = false;
        const QStringList log = captureCatLog([&] {
            f.server.onRadioTransmitConfirmed(false);
        });
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        if (replays != 0) {
            std::printf("      late RX replayed a refused key-up: replays=%lld\n",
                        static_cast<long long>(replays));
            return false;
        }
        return true;
    }

    // The same on any radio: the owner's key-up held during its own unkey,
    // then a key-up for another receiver.
    static bool keyUpForAnotherReceiverDuringOwnUnkeyRefusesBoth()
    {
        ReleaseFixture f;
        f.send(false);
        f.send(true);
        f.server.handleTrxRequest(&f.client, TciProtocol::TrxRequest{1, true, QString()});
        if (f.server.m_pendingTrxRequest
            || f.replies != QStringList{QStringLiteral("trx:0,false;"), QStringLiteral("trx:1,false;")}) {
            std::printf("      owner's other receiver: [%s] held=%d\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0);
            return false;
        }
        if (f.unkeyReplays()) {
            std::printf("      a refused key-up replayed after the unkey\n");
            return false;
        }
        return true;
    }

    // Any radio: tearing the session down refuses the owner's held key-up, and
    // the radio's later receive report does not replay it.
    static bool heldKeyUpIsRefusedAtTeardown()
    {
        ReleaseFixture f;
        f.send(false);
        f.send(true);
        if (!f.server.m_pendingTrxRequest || !f.server.m_pendingTrxRequest->heldForRelease) {
            std::printf("      owner's key-up during its unkey was not held\n");
            return false;
        }
        f.server.abortTciPtt();
        if (f.server.m_pendingTrxRequest
            || f.replies != QStringList{QStringLiteral("trx:0,false;")}) {
            std::printf("      after teardown: [%s] held=%d\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0);
            return false;
        }
        if (f.unkeyReplays() || f.replies.size() != 1) {
            std::printf("      held key-up replayed after the teardown: [%s]\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))));
            return false;
        }
        return true;
    }

    // The radio disconnects during the Icom unkey: the held key-up is answered,
    // not dropped, and nothing is left to replay. Signals in the order
    // RadioModel::onDisconnected() sends them: receive, then disconnected.
    static bool radioDisconnectRefusesHeldKeyUp()
    {
        // Declared before the fixture: the client outlives the server.
        QStringList replies;
        TciClient other;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        if (!f.server.m_pendingTrxRequest || !f.server.m_pendingTrxRequest->heldForRelease) {
            std::printf("      second client's press in the settle was not held\n");
            return false;
        }
        const QStringList log = captureCatLog([&] {
            f.model.m_txSessionClosing = true;
            f.model.m_radioTransmitting = false;
            f.server.onRadioTransmittingChanged(false);
            emit f.model.connectionStateChanged(false);
            f.server.onRadioTransmitConfirmed(false);
        });
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        if (f.server.m_pendingTrxRequest || replies != QStringList{QStringLiteral("trx:1,false;")}
            || replays != 0) {
            std::printf("      radio disconnect: other=[%s] held=%d replays=%lld\n",
                        qPrintable(replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        static_cast<long long>(replays));
            return false;
        }
        return true;
    }

    // The Icom unkey settle ends with the connection. Its timer finds nothing
    // to expire, and after the reconnect a fresh key-up reaches routing
    // instead of the settle's immediate answer.
    static bool radioDisconnectEndsTheIcomSettle()
    {
        // Declared before the fixture: the client outlives the server.
        QStringList replies;
        TciClient other;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        const quint64 generation = f.server.m_icomUnkeySettle.activeGeneration();
        f.model.m_txSessionClosing = true;
        f.model.m_radioTransmitting = false;
        f.server.onRadioTransmittingChanged(false);
        emit f.model.connectionStateChanged(false);
        // What the settle timer does when it fires.
        const QStringList expiry = captureCatLog([&] {
            f.server.finishIcomUnkeySettle(generation);
        });
        const bool timedOut = !expiry.filter(QStringLiteral("expired without authoritative")).isEmpty();
        if (!generation || f.server.m_icomUnkeySettle.isAwaitingConfirmation()
            || f.server.m_icomUnkeySettle.isSettling() || timedOut) {
            std::printf("      settle after disconnect: generation=%llu awaiting=%d settling=%d timedOut=%d\n",
                        static_cast<unsigned long long>(generation),
                        f.server.m_icomUnkeySettle.isAwaitingConfirmation() ? 1 : 0,
                        f.server.m_icomUnkeySettle.isSettling() ? 1 : 0, timedOut ? 1 : 0);
            return false;
        }
        // Reconnected (onConnected() reopens TX admission); the radio still
        // reports receive.
        f.model.m_txSessionClosing = false;
        emit f.model.connectionStateChanged(true);
        const QStringList log = captureCatLog([&] {
            f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        });
        // No slice in the fixture: a key-up that reaches routing is declined
        // there, so the log, not the reply, shows it got past the settle.
        const qsizetype routed = log.filter(QStringLiteral("cannot be resolved")).size();
        if (routed != 1) {
            std::printf("      fresh key-up after reconnect: routed=%lld other=[%s] held=%d owner=%d\n",
                        static_cast<long long>(routed),
                        qPrintable(replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        f.server.m_tciPttClient ? 1 : 0);
            return false;
        }
        return true;
    }

    // The Icom settle timed out and republished keyed, then the radio
    // disconnects. No CI-V readback will report the unkey, so the disconnect
    // does: the last trx a client sees is false.
    static bool radioDisconnectAfterSettleTimeoutReportsUnkey()
    {
        // Declared before the fixture: the registered socket outlives the server.
        QStringList replies;
        TciClient other;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        ReleaseFixture f;
        f.model.m_family = QStringLiteral("icom");
        f.send(false);
        TciServer::ClientState registration;
        registration.socket = &other;
        f.server.m_clients.append(registration);
        f.server.finishIcomUnkeySettle(f.server.m_icomUnkeySettle.activeGeneration());
        const auto trxLines = [&replies] {
            return replies.filter(QStringLiteral("trx:"));
        };
        if (trxLines() != QStringList{QStringLiteral("trx:0,true;")}) {
            std::printf("      settle timeout did not republish keyed: [%s]\n",
                        qPrintable(trxLines().join(QLatin1Char(' '))));
            return false;
        }
        // While waiting for confirmation, a press on another receiver cannot
        // inherit the keyed state that was republished for receiver 0.
        f.send(true);
        f.server.handleTrxRequest(&f.client, TciProtocol::TrxRequest{1, true, QString()});
        if (f.replies != QStringList{QStringLiteral("trx:0,true;"), QStringLiteral("trx:1,false;")}) {
            std::printf("      other receiver after settle timeout: [%s]\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))));
            return false;
        }
        f.model.m_txSessionClosing = true;
        f.model.m_radioTransmitting = false;
        f.server.onRadioTransmittingChanged(false);
        emit f.model.connectionStateChanged(false);
        if (trxLines() != QStringList{QStringLiteral("trx:0,true;"), QStringLiteral("trx:0,false;")}
            || f.server.m_icomUnkeySettle.isAwaitingConfirmation() || f.server.m_tciPttClient) {
            std::printf("      after disconnect: [%s] awaiting=%d owner=%d\n",
                        qPrintable(trxLines().join(QLatin1Char(' '))),
                        f.server.m_icomUnkeySettle.isAwaitingConfirmation() ? 1 : 0,
                        f.server.m_tciPttClient ? 1 : 0);
            return false;
        }
        return true;
    }

    // A key-up queued behind a route change, not held for an unkey, is
    // answered too when the radio disconnects, and its request is retired.
    // Registered, with a real producer, so the retire is seen.
    static bool radioDisconnectRefusesQueuedKeyUp()
    {
        // Declared before the fixture: the registered socket outlives the server.
        QStringList replies;
        TciClient other;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        ReleaseFixture f;
        TciServer::ClientState registration;
        registration.socket = &other;
        registration.txProducer = f.model.registerTxProducer(&other);
        f.server.m_clients.append(registration);
        f.server.m_routeTransitionInFlight = true;
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        const TciServer::ClientState* state = f.server.clientStateFor(&other);
        if (!f.server.m_pendingTrxRequest || f.server.m_pendingTrxRequest->heldForRelease
            || !state || !state->pttRequest.valid()) {
            std::printf("      key-up was not queued behind the route change on its own request\n");
            return false;
        }
        f.model.m_txSessionClosing = true;
        f.model.m_radioTransmitting = false;
        f.server.onRadioTransmittingChanged(false);
        emit f.model.connectionStateChanged(false);
        state = f.server.clientStateFor(&other);
        // The owner's trx 0 broadcasts reach this client too; keep its own answers.
        const QStringList answers = replies.filter(QStringLiteral("trx:1,"));
        if (f.server.m_pendingTrxRequest || answers != QStringList{QStringLiteral("trx:1,false;")}
            || !state || state->pttRequest.valid()) {
            std::printf("      radio disconnect: answers=[%s] queued=%d requestLive=%d\n",
                        qPrintable(answers.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        state && state->pttRequest.valid() ? 1 : 0);
            return false;
        }
        return true;
    }

    // Any radio: the owner's key-up held during its own unkey when the radio
    // disconnects. RadioModel closes TX admission, reports receive, then the
    // disconnect; the receive edge must refuse the key-up, not replay it.
    static bool radioDisconnectRefusesOwnersHeldKeyUp()
    {
        ReleaseFixture f;
        f.send(false);
        f.send(true);
        if (!f.server.m_pendingTrxRequest || !f.server.m_pendingTrxRequest->heldForRelease) {
            std::printf("      owner's key-up during its unkey was not held\n");
            return false;
        }
        const QStringList log = captureCatLog([&] {
            f.model.m_txSessionClosing = true;
            f.model.m_radioTransmitting = false;
            f.server.onRadioTransmittingChanged(false);
            emit f.model.connectionStateChanged(false);
        });
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        if (f.server.m_pendingTrxRequest || f.replies != QStringList{QStringLiteral("trx:0,false;")}
            || replays != 0) {
            std::printf("      radio disconnect: owner=[%s] held=%d replays=%lld\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        static_cast<long long>(replays));
            return false;
        }
        return true;
    }

    // A key-up queued behind a cancelled late key-up when the radio
    // disconnects: the receive edge clears the cancel and must refuse the
    // queued key-up, not replay it. Registered, so the retire is seen.
    static bool radioDisconnectRefusesKeyUpQueuedBehindCancel()
    {
        // Declared before the fixture: the registered socket outlives the server.
        QStringList replies;
        TciClient other;
        other.textSink = [&replies](const QString& message) -> qint64 {
            replies.append(message.trimmed());
            return message.size();
        };
        ReleaseFixture f;
        // The owner's key-up was accepted, then aborted before the radio
        // confirmed it: a late keyed edge may still come, so key-ups queue.
        f.server.m_tciPttConfirmedOn = false;
        f.server.m_tciPttRequestedOn = true;
        f.server.abortTciPtt();
        TciServer::ClientState registration;
        registration.socket = &other;
        registration.txProducer = f.model.registerTxProducer(&other);
        f.server.m_clients.append(registration);
        f.server.handleTrxRequest(&other, TciProtocol::TrxRequest{1, true, QString()});
        const TciServer::ClientState* state = f.server.clientStateFor(&other);
        if (!f.server.m_tciPttCancelPending || !f.server.m_pendingTrxRequest
            || f.server.m_pendingTrxRequest->heldForRelease || !state || !state->pttRequest.valid()) {
            std::printf("      key-up was not queued behind the cancel: cancel=%d queued=%d\n",
                        f.server.m_tciPttCancelPending ? 1 : 0,
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0);
            return false;
        }
        const QStringList log = captureCatLog([&] {
            f.model.m_txSessionClosing = true;
            f.model.m_radioTransmitting = false;
            f.server.onRadioTransmittingChanged(false);
            emit f.model.connectionStateChanged(false);
        });
        state = f.server.clientStateFor(&other);
        const qsizetype replays = log.filter(QStringLiteral("cannot be resolved")).size();
        const QStringList answers = replies.filter(QStringLiteral("trx:1,"));
        if (f.server.m_pendingTrxRequest || answers != QStringList{QStringLiteral("trx:1,false;")}
            || replays != 0 || !state || state->pttRequest.valid()) {
            std::printf("      radio disconnect: answers=[%s] queued=%d replays=%lld requestLive=%d\n",
                        qPrintable(answers.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0,
                        static_cast<long long>(replays),
                        state && state->pttRequest.valid() ? 1 : 0);
            return false;
        }
        return true;
    }

    // A key-up the radio accepted but never confirmed when it disconnects:
    // the owner is answered, since no confirmation and no time-out reply
    // will come once the state is cleared.
    static bool radioDisconnectAnswersUnconfirmedKeyUp()
    {
        ReleaseFixture f;
        f.server.m_tciPttConfirmedOn = false;
        f.server.m_tciPttRequestedOn = true;
        f.server.m_tciPttTrx = 0;
        f.model.m_txSessionClosing = true;
        f.model.m_radioTransmitting = false;
        f.server.onRadioTransmittingChanged(false);
        if (!f.replies.isEmpty() || !f.server.m_tciPttRequestedOn) {
            std::printf("      receive edge ended the unconfirmed key-up: [%s]\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))));
            return false;
        }
        emit f.model.connectionStateChanged(false);
        if (f.replies != QStringList{QStringLiteral("trx:0,false;")}
            || f.server.m_tciPttRequestedOn || f.server.m_tciPttClient) {
            std::printf("      radio disconnect: owner=[%s] requested=%d owner=%d\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))),
                        f.server.m_tciPttRequestedOn ? 1 : 0,
                        f.server.m_tciPttClient ? 1 : 0);
            return false;
        }
        return true;
    }

    static bool keyUpDuringOwnUnkeyIsHeld()
    {
        ReleaseFixture f;
        f.send(false);
        f.send(true);
        if (!f.replies.isEmpty() || !f.server.m_pendingTrxRequest
            || !f.server.m_pendingTrxRequest->heldForRelease) {
            std::printf("      key-up during the unkey was answered or not held: %s\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))));
            return false;
        }
        if (!f.unkeyReplays() || f.server.m_pendingTrxRequest) {
            std::printf("      held key-up was not replayed once after the unkey\n");
            return false;
        }
        return !f.replies.contains(QStringLiteral("trx:0,true;"));
    }

    static bool releaseDuringHeldKeyUpDropsIt()
    {
        ReleaseFixture f;
        f.send(false);
        f.send(true);
        f.send(false);
        if (f.server.m_pendingTrxRequest) {
            return false;
        }
        return !f.unkeyReplays() && f.replies.isEmpty();
    }

    static bool repeatedKeyUpInSteadyOverIsAnswered()
    {
        ReleaseFixture f;
        f.send(true);
        f.server.handleTrxRequest(&f.client, TciProtocol::TrxRequest{1, true, QString()});
        return f.replies == QStringList{QStringLiteral("trx:0,true;"), QStringLiteral("trx:1,false;")}
            && f.server.m_tciPttClient == &f.client
            && !f.server.m_pendingTrxRequest;
    }

    static bool heldKeyUpIsRefusedAfterTimeLimit()
    {
        ReleaseFixture f;
        f.send(false);
        f.send(true);
        // The radio stays keyed (operator MOX, say) past the hold limit.
        spin(1500);
        if (f.replies != QStringList{QStringLiteral("trx:0,false;")}
            || f.server.m_pendingTrxRequest) {
            std::printf("      held key-up not refused at the limit: %s\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))));
            return false;
        }
        return !f.unkeyReplays();
    }

    static bool repeatedKeyUpKeepsTheFirstDeadline()
    {
        ReleaseFixture f;
        f.send(false);
        f.send(true);
        spin(800);
        // A repeat under operator MOX must not restart the hold limit.
        f.send(true);
        if (!f.replies.isEmpty() || !f.server.m_pendingTrxRequest) {
            std::printf("      repeat during the hold was answered or dropped: %s\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))));
            return false;
        }
        spin(800);
        if (f.replies != QStringList{QStringLiteral("trx:0,false;")}
            || f.server.m_pendingTrxRequest) {
            std::printf("      held key-up not refused 1.25 s after the first: %s, held=%d\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))),
                        f.server.m_pendingTrxRequest.has_value() ? 1 : 0);
            return false;
        }
        return !f.unkeyReplays();
    }

    static bool releaseStateEndsWithTheOver()
    {
        ReleaseFixture f;
        f.send(false);
        (void)f.unkeyReplays();
        // A fresh, confirmed over by the same client: its repeated key-up is a
        // steady-over repeat, not a key-up during an unkey.
        f.server.m_tciPttClient = &f.client;
        f.server.m_tciPttConfirmedOn = true;
        f.model.m_radioTransmitting = true;
        f.server.onRadioTransmittingChanged(true);
        f.replies.clear();
        f.send(true);
        if (f.replies != QStringList{QStringLiteral("trx:0,true;")}
            || f.server.m_pendingTrxRequest) {
            std::printf("      next over's repeated key-up was held: %s\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))));
            return false;
        }
        return true;
    }

    static bool heldKeyUpRefusesAnotherClientsQueuedKeyUp()
    {
        ReleaseFixture f;
        TciClient other;
        QStringList otherReplies;
        other.textSink = [&otherReplies](const QString& message) -> qint64 {
            otherReplies.append(message.trimmed());
            return message.size();
        };
        f.server.m_pendingTrxRequest = TciServer::PendingTrxRequest {
            &other, TciProtocol::TrxRequest{1, true, QString()}, {}, false,
            DaxTxAudioPermit::blocked() };
        f.send(false);
        f.send(true);
        if (otherReplies != QStringList{QStringLiteral("trx:1,false;")}) {
            std::printf("      displaced client got: %s\n",
                        qPrintable(otherReplies.join(QLatin1Char(' '))));
            return false;
        }
        return f.replies.isEmpty() && f.server.m_pendingTrxRequest
            && f.server.m_pendingTrxRequest->heldForRelease
            && f.server.m_pendingTrxRequest->client == &f.client;
    }

    // The held request's timer must leave alone a different client's
    // deferred key-up that displaced it.
    static bool heldTimerLeavesADisplacingRequest()
    {
        ReleaseFixture f;
        TciClient other;
        QStringList otherReplies;
        other.textSink = [&otherReplies](const QString& message) -> qint64 {
            otherReplies.append(message.trimmed());
            return message.size();
        };
        f.send(false);
        f.send(true);
        f.server.queuePendingTrxRequest(TciServer::PendingTrxRequest {
            &other, TciProtocol::TrxRequest{1, true, QString()}, {}, false,
            DaxTxAudioPermit::blocked() });
        spin(1500);
        const bool ok = f.replies == QStringList{QStringLiteral("trx:0,false;")}
            && otherReplies.isEmpty() && f.server.m_pendingTrxRequest
            && f.server.m_pendingTrxRequest->client == &other
            && !f.server.m_pendingTrxRequest->heldForRelease;
        if (!ok) {
            std::printf("      owner=[%s] other=[%s]\n",
                        qPrintable(f.replies.join(QLatin1Char(' '))),
                        qPrintable(otherReplies.join(QLatin1Char(' '))));
        }
        f.server.m_pendingTrxRequest.reset();
        return ok;
    }

    static bool heldKeyUpOfAGoneClientIsNotReplayed()
    {
        ReleaseFixture f;
        f.send(false);
        f.send(true);
        f.client.lifetime->live.store(false, std::memory_order_release);
        return !f.unkeyReplays() && !f.server.m_pendingTrxRequest && f.replies.isEmpty();
    }

    static bool lateKeyIsAbortedOnModelThread()
    {
        RadioModel model;
        TciServer server(&model);
        const auto producer = model.registerTxProducer();
        const auto request = producer.request();
        server.m_tciPttRequest = request;
        server.m_tciPttCancelPending = true;
        server.onRadioTransmittingChanged(true);
        return !request.valid();
    }

    static bool native24kAudioDiscardsPriorRatePayload()
    {
        RadioModel model;
        TciServer server(&model);
        if (!server.start(0) || !server.isRunning()) {
            std::printf("      TCI server failed to bind an ephemeral port\n");
            return false;
        }
        const quint16 port = server.port();

        QByteArray receivedFrame;
        QWebSocket client;
        QObject::connect(&client, &QWebSocket::binaryMessageReceived,
                         [&receivedFrame](const QByteArray& frame) {
            receivedFrame = frame;
        });
        client.open(QUrl(QStringLiteral("ws://127.0.0.1:%1")
                             .arg(port)));

        for (int i = 0; i < 100
             && (client.state() != QAbstractSocket::ConnectedState
                 || server.m_clients.isEmpty()); ++i) {
            spin(10);
        }
        if (client.state() != QAbstractSocket::ConnectedState
            || server.m_clients.isEmpty()) {
            std::printf("      clientState=%d clients=%lld error=%s\n",
                        static_cast<int>(client.state()),
                        static_cast<long long>(server.m_clients.size()),
                        client.errorString().toUtf8().constData());
            return false;
        }

        client.sendTextMessage(QStringLiteral(
            "audio_samplerate:48000;audio_stream_sample_type:float32;"
            "audio_stream_channels:2;audio_start:0;"));
        for (int i = 0; i < 100 && !server.m_clients.first().audioEnabled; ++i) {
            spin(10);
        }
        if (!server.m_clients.first().audioEnabled
            || server.m_clients.first().audioSampleRate != 48000) {
            std::printf("      audioEnabled=%d sampleRate=%d\n",
                        server.m_clients.first().audioEnabled,
                        server.m_clients.first().audioSampleRate);
            return false;
        }

        constexpr int kFrames = 128;
        QByteArray pcm(kFrames * 2 * static_cast<int>(sizeof(float)),
                       Qt::Uninitialized);
        float* samples = reinterpret_cast<float*>(pcm.data());
        for (int i = 0; i < kFrames * 2; ++i) {
            samples[i] = static_cast<float>(i + 1) / 1024.0f;
        }
        constexpr float kGain = 0.5f;
        server.setRxChannelGain(1, kGain);

        // Seed a sub-threshold 48 kHz resampler accumulation, then switch to
        // native 24 kHz.  The old implementation retained this staging buffer
        // across the rate change. A4 discards that prior-rate staging; the
        // native gain loop reads only the new owning frame.
        PcmProducer producer;
        producer.start(PcmPurpose::Slice, 0);
        QString error;
        model.automationApplySliceFixture(0, QString(), &error);
        const auto framedPcm = producer.legacyStereo24(pcm);
        if (!framedPcm) {
            std::fprintf(stderr, "FAIL: producer did not frame the pcm payload\n");
            return false;
        }
        server.onSlicePcmReady(0, *framedPcm);
        spin(20);
        if (!receivedFrame.isEmpty()) {
            std::printf("      48 kHz staging unexpectedly emitted a frame\n");
            return false;
        }

        client.sendTextMessage(QStringLiteral("audio_samplerate:24000;"));
        for (int i = 0; i < 100
             && server.m_clients.first().audioSampleRate != 24000; ++i) {
            spin(10);
        }
        if (server.m_clients.first().audioSampleRate != 24000) {
            std::printf("      sampleRate=%d after native-rate switch\n",
                        server.m_clients.first().audioSampleRate);
            return false;
        }

        QByteArray nextPcm = pcm;
        float* nextSamples = reinterpret_cast<float*>(nextPcm.data());
        for (int i = 0; i < kFrames * 2; ++i) {
            nextSamples[i] = -samples[i];
        }
        QByteArray expectedPcm = nextPcm;
        float* expectedSamples = reinterpret_cast<float*>(expectedPcm.data());
        for (int i = 0; i < kFrames * 2; ++i) {
            expectedSamples[i] *= kGain;
        }
        const auto framedNextpcm = producer.legacyStereo24(nextPcm);
        if (!framedNextpcm) {
            std::fprintf(stderr, "FAIL: producer did not frame the nextPcm payload\n");
            return false;
        }
        server.onSlicePcmReady(0, *framedNextpcm);

        for (int i = 0; i < 100 && receivedFrame.isEmpty(); ++i) {
            spin(10);
        }
        constexpr int kHeaderBytes = 64;
        if (receivedFrame.size() != kHeaderBytes + expectedPcm.size()) {
            std::printf("      received=%lld expected=%lld\n",
                        static_cast<long long>(receivedFrame.size()),
                        static_cast<long long>(kHeaderBytes + expectedPcm.size()));
        }
        return receivedFrame.size() == kHeaderBytes + expectedPcm.size()
            && std::memcmp(receivedFrame.constData() + kHeaderBytes,
                           expectedPcm.constData(),
                           static_cast<size_t>(expectedPcm.size())) == 0;
    }

    // Put a fixture slice on a panadapter of its own. automationApplySliceFixture
    // hardcodes pan 0x40000000 for every slice, which is the shared-pan case —
    // useful on its own, but it cannot exercise four distinct channels.
    static void movePan(RadioModel& model, int sliceId, const QString& panId)
    {
        QMap<QString, QString> kvs;
        kvs.insert(QStringLiteral("pan"), panId);
        applyFlexSliceStatus(model, sliceId, kvs, false);
    }

    struct IqHarness {
        QVector<QByteArray> frames;
    };

    static void publishIqSlices(PanControlFixture& fixture, int count, bool distinct = false)
    {
        for (int id = 0; id < count; ++id) {
            const QString pan = QStringLiteral("0x4000000%1").arg(distinct ? id : 0);
            fixture.publish(pan);
            fixture.status(QStringLiteral("slice %1").arg(id),
                {{"in_use", "1"}, {"client_handle", "0x71"}, {"pan", pan}, {"mode", "USB"},
                 {"RF_frequency", "14.225"}, {"index_letter", QString(QChar('A' + id))}});
        }
        fixture.clear();
    }

    static QSet<int> frameReceivers(const QVector<QByteArray>& frames)
    {
        QSet<int> receivers;
        for (const QByteArray& frame : frames) {
            if (frame.size() < 64) {
                continue;
            }
            quint32 receiver = 0;
            quint32 type = 0;
            std::memcpy(&receiver, frame.constData(), sizeof(receiver));
            std::memcpy(&type,
                        frame.constData() + 6 * static_cast<int>(sizeof(quint32)),
                        sizeof(type));
            if (type == 0) {
                receivers.insert(static_cast<int>(receiver));
            }
        }
        return receivers;
    }

    // Four receivers on four panadapters: the ordinary skimmer setup. Each takes
    // its documented channel (trx n → DAX IQ channel n+1, #3913), each pan is
    // bound to it, and stopping one leaves the other three streaming.
    static bool fourPansGiveFourIqStreams()
    {
        PanControlFixture fixture;
        RadioModel& model = fixture.radio;
        publishIqSlices(fixture, DaxIqModel::NUM_CHANNELS, true);
        TciServer server(&model);

        IqHarness h;

        if (!server.start(0) || !server.isRunning()) {
            std::printf("      TCI server failed to bind an ephemeral port\n");
            return false;
        }

        QWebSocket client;
        QObject::connect(&client, &QWebSocket::binaryMessageReceived,
                         [&h](const QByteArray& f) { h.frames.append(f); });
        client.open(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(server.port())));
        for (int i = 0; i < 100
             && (client.state() != QAbstractSocket::ConnectedState
                 || server.m_clients.isEmpty()); ++i) {
            spin(10);
        }
        if (client.state() != QAbstractSocket::ConnectedState
            || server.m_clients.isEmpty()) {
            return false;
        }

        client.sendTextMessage(QStringLiteral(
            "iq_samplerate:96000;iq_start:0;iq_start:1;iq_start:2;iq_start:3;"));
        for (int i = 0; i < 100
             && server.m_clients.first().iqReceivers.size()
                    != DaxIqModel::NUM_CHANNELS; ++i) {
            spin(10);
        }
        const QSet<int> allReceivers{0, 1, 2, 3};
        if (server.m_iqSampleRate != 96000
            || server.m_clients.first().iqReceivers != allReceivers) {
            std::printf("      IQ subscriptions=%lld rate=%d\n",
                        static_cast<long long>(
                            server.m_clients.first().iqReceivers.size()),
                        server.m_iqSampleRate);
            return false;
        }
        for (int channel = 1; channel <= DaxIqModel::NUM_CHANNELS; ++channel) {
            if (!fixture.backend->commands().contains(
                    QStringLiteral("stream create type=dax_iq daxiq_channel=%1")
                        .arg(channel))) {
                std::printf("      no DAX IQ create for channel %d\n", channel);
                return false;
            }
            // The stream is inert until its pan is routed to it. Assert the
            // bind, not just the create — nothing else in this file did, so
            // four channels fighting over one pan looked identical to four
            // working streams.
            if (!fixture.backend->commands().contains(
                    QStringLiteral("display pan set 0x4000000%1 daxiq_channel=%2")
                        .arg(channel - 1).arg(channel))) {
                std::printf("      no pan bind for channel %d\n", channel);
                return false;
            }
        }

        const QVector<float> rawPayload{0.25f, -0.5f};
        for (int channel = 1; channel <= DaxIqModel::NUM_CHANNELS; ++channel) {
            server.onIqDataReady(channel, rawPayload, 96000);
        }
        for (int i = 0; i < 100
             && h.frames.size() < DaxIqModel::NUM_CHANNELS; ++i) {
            spin(10);
        }
        if (frameReceivers(h.frames) != allReceivers) {
            std::printf("      four-stream frame receivers=%lld\n",
                        static_cast<long long>(frameReceivers(h.frames).size()));
            return false;
        }

        // Stopping receiver 1 must leave 0, 2 and 3 live on this same socket,
        // and must release channel 2 — stream AND pan binding, so the pan is
        // not left routed at a channel nothing reads.
        fixture.clear();
        client.sendTextMessage(QStringLiteral("iq_stop:1;"));
        for (int i = 0; i < 100
             && server.m_clients.first().iqReceivers.contains(1); ++i) {
            spin(10);
        }
        if (!fixture.backend->commands().contains(
                QStringLiteral("display pan set 0x40000001 daxiq_channel=0"))) {
            std::printf("      stopped receiver left its pan bound\n");
            return false;
        }
        h.frames.clear();
        for (int channel = 1; channel <= DaxIqModel::NUM_CHANNELS; ++channel) {
            server.onIqDataReady(channel, rawPayload, 96000);
        }
        for (int i = 0; i < 100 && h.frames.size() < 3; ++i) {
            spin(10);
        }
        return server.m_clients.first().iqReceivers == QSet<int>{0, 2, 3}
            && frameReceivers(h.frames) == QSet<int>{0, 2, 3};
    }

    // Two receivers whose slices share a panadapter — the ordinary A/B layout.
    // On a FLEX the pan↔channel binding is 1:1 in both directions, so binding a
    // second channel to the same pan takes the first one away and the earlier
    // skimmer goes silent with no error anywhere. Both receivers see the same
    // spectrum, so ONE channel serves both, and each gets its own frame header.
    static bool receiversSharingAPanShareOneChannel()
    {
        PanControlFixture fixture;
        RadioModel& model = fixture.radio;
        publishIqSlices(fixture, 2);
        TciServer server(&model);
        // Both fixtures are already on 0x40000000; assert that rather than
        // assume it, so a fixture change cannot quietly void this test.
        if (model.slice(0)->panId() != model.slice(1)->panId()) {
            std::printf("      fixtures are not on a shared pan\n");
            return false;
        }

        IqHarness h;

        if (!server.start(0) || !server.isRunning()) {
            std::printf("      TCI server failed to bind an ephemeral port\n");
            return false;
        }
        QWebSocket client;
        QObject::connect(&client, &QWebSocket::binaryMessageReceived,
                         [&h](const QByteArray& f) { h.frames.append(f); });
        client.open(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(server.port())));
        for (int i = 0; i < 100
             && (client.state() != QAbstractSocket::ConnectedState
                 || server.m_clients.isEmpty()); ++i) {
            spin(10);
        }
        if (server.m_clients.isEmpty()) return false;

        client.sendTextMessage(QStringLiteral("iq_start:0;iq_start:1;"));
        for (int i = 0; i < 100
             && server.m_clients.first().iqReceivers.size() != 2; ++i) {
            spin(10);
        }
        if (server.m_clients.first().iqReceivers != QSet<int>{0, 1}) {
            std::printf("      shared-pan receivers=%lld\n",
                        static_cast<long long>(
                            server.m_clients.first().iqReceivers.size()));
            return false;
        }
        // Exactly one stream, on channel 1, and no second pan bind that would
        // have stolen it back.
        if (fixture.backend->commands().filter(QStringLiteral("stream create type=dax_iq")).size() != 1
            || !fixture.backend->commands().contains(
                   QStringLiteral("stream create type=dax_iq daxiq_channel=1"))) {
            std::printf("      shared pan created %d streams\n",
                        static_cast<int>(fixture.backend->commands()
                            .filter(QStringLiteral("stream create type=dax_iq")).size()));
            return false;
        }
        if (fixture.backend->commands().contains(
                QStringLiteral("display pan set 0x40000000 daxiq_channel=2"))) {
            std::printf("      second receiver stole the pan binding\n");
            return false;
        }

        // One payload on that one channel feeds both receivers, each stamped
        // with its own receiver index.
        const QVector<float> rawPayload{0.25f, -0.5f};
        server.onIqDataReady(1, rawPayload, 48000);
        for (int i = 0; i < 100 && h.frames.size() < 2; ++i) {
            spin(10);
        }
        if (frameReceivers(h.frames) != QSet<int>{0, 1}) {
            std::printf("      shared-channel frame receivers=%lld\n",
                        static_cast<long long>(frameReceivers(h.frames).size()));
            return false;
        }

        // Stopping one must NOT tear down the channel the other still uses.
        fixture.clear();
        client.sendTextMessage(QStringLiteral("iq_stop:0;"));
        for (int i = 0; i < 100
             && server.m_clients.first().iqReceivers.contains(0); ++i) {
            spin(10);
        }
        if (!server.m_tciIqChannels.contains(1)
            || fixture.backend->commands().contains(
                   QStringLiteral("display pan set 0x40000000 daxiq_channel=0"))) {
            std::printf("      shared channel released while still in use\n");
            return false;
        }
        h.frames.clear();
        server.onIqDataReady(1, rawPayload, 48000);
        for (int i = 0; i < 100 && h.frames.isEmpty(); ++i) {
            spin(10);
        }
        return frameReceivers(h.frames) == QSet<int>{1};
    }

    // A DAX IQ channel the operator's applet already owns is never taken over.
    // Binding it to the TCI slice's pan makes the radio push daxiq_channel=0 to
    // the operator's pan and stops their consumer at the source, and nothing
    // ever puts it back — so refuse, and SAY so rather than going silent.
    static bool borrowedIqChannelIsRefused()
    {
        PanControlFixture fixture;
        RadioModel& model = fixture.radio;
        publishIqSlices(fixture, 1);
        TciServer server(&model);
        // The applet owns channel 1: the stream exists and TCI did not make it.
        QMap<QString, QString> kvs;
        kvs.insert(QStringLiteral("daxiq_channel"), QStringLiteral("1"));
        kvs.insert(QStringLiteral("daxiq_rate"), QStringLiteral("192000"));
        model.daxIqModel().applyStreamDelta(iqStatus(0x2000abcd, kvs));
        if (!model.daxIqModel().stream(1).exists) {
            std::printf("      applet stream fixture did not take\n");
            return false;
        }

        if (!server.start(0) || !server.isRunning()) {
            std::printf("      TCI server failed to bind an ephemeral port\n");
            return false;
        }
        QStringList replies;
        QWebSocket client;
        QObject::connect(&client, &QWebSocket::textMessageReceived,
                         [&replies](const QString& m) { replies.append(m); });
        client.open(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(server.port())));
        for (int i = 0; i < 100
             && (client.state() != QAbstractSocket::ConnectedState
                 || server.m_clients.isEmpty()); ++i) {
            spin(10);
        }
        if (server.m_clients.isEmpty()) return false;
        replies.clear();

        client.sendTextMessage(QStringLiteral("iq_start:0;"));
        for (int i = 0; i < 60; ++i) {
            spin(10);
        }
        if (!server.m_clients.first().iqReceivers.isEmpty()) {
            std::printf("      refused start still subscribed the receiver\n");
            return false;
        }
        // The operator's pan binding and rate are untouched...
        if (!fixture.backend->commands().filter(QStringLiteral("display pan set")).isEmpty()) {
            std::printf("      borrow retargeted the operator's pan\n");
            return false;
        }
        if (!fixture.backend->commands().isEmpty()) {
            std::printf("      borrow touched the applet's stream: %s\n",
                        fixture.backend->commands().first().toUtf8().constData());
            return false;
        }
        // ...and the refusal ANSWERS, so a blocked skimmer does not hang.
        for (const QString& r : std::as_const(replies)) {
            if (r.contains(QStringLiteral("iq_stop:0;"))) {
                return true;
            }
        }
        std::printf("      refused start sent no reply\n");
        return false;
    }

    // Ownership, in-flight-create and pending-removal are three separate facts.
    // Conflating them wedged a receiver whose stream create was never confirmed:
    // repeated iq_start could not re-create it (contradicting the documented
    // re-arm), and a stop()/start() cycle — TciApplet's enable toggle and port
    // change both do exactly that on this same object — carried the stale claim
    // into the next session, so no client could ever get IQ again.
    static bool iqStreamRearmsAfterStopStartCycle()
    {
        PanControlFixture fixture;
        RadioModel& model = fixture.radio;
        publishIqSlices(fixture, 1);
        TciServer server(&model);

        // Deliberately NOT registered in m_clients: stop() closes and deletes
        // every registered socket, and this test only needs the subscription
        // bookkeeping that startIqForClient drives.
        TciServer::ClientState cs;
        const auto startOnce = [&](TciServer& srv) {
            return srv.startIqForClient(cs, 0);
        };

        if (!server.start(0) || !server.isRunning()) {
            std::printf("      TCI server failed to bind an ephemeral port\n");
            return false;
        }
        if (!startOnce(server)
            || !fixture.backend->commands().contains(
                   QStringLiteral("stream create type=dax_iq daxiq_channel=1"))) {
            std::printf("      first iq_start did not create a stream\n");
            return false;
        }
        // The radio never confirms the create, so stream(1).exists stays false.
        // A repeated iq_start must not re-issue a create while that one is still
        // outstanding — but it must not be wedged by it either.
        const RadioControlCompletion originalCreate = fixture.backend->writes.back().completion;
        server.stop();
        fixture.clear();

        if (!server.start(0) || !server.isRunning()) {
            return false;
        }
        if (!startOnce(server)) {
            std::printf("      iq_start refused after a stop()/start() cycle\n");
            return false;
        }
        originalCreate({RadioControlReply::Kind::Accepted, 0, QStringLiteral("0x20000100")});
        spin(1);
        if (!fixture.backend->commands().contains(
                QStringLiteral("stream create type=dax_iq daxiq_channel=1"))) {
            std::printf("      receiver wedged: no create after restart\n");
            return false;
        }
        if (!server.ownsIqChannel(1)) {
            std::printf("      restarted TCI lost the replacement creation revision\n");
            return false;
        }
        const RadioControlCompletion replacement = fixture.backend->writes.back().completion;
        replacement({RadioControlReply::Kind::Accepted, 0, QStringLiteral("0x20000101")});
        server.stop();
        if (model.daxIqModel().createPending(1) || !model.daxIqModel().createStream(1)) {
            std::printf("      an accepted create without status blocked reuse after stop\n");
            return false;
        }
        PanControlFixture competing;
        publishIqSlices(competing, 1);
        TciServer other(&competing.radio);
        if (!competing.radio.daxIqModel().createStream(1)) {
            std::printf("      competing owner did not queue its request\n");
            return false;
        }
        competing.clear();
        if (other.ensureIqStream(0) || !competing.backend->commands().isEmpty()) {
            std::printf("      TCI borrowed another pending creation\n");
            return false;
        }
        return true;
    }

    // Receiver resources are refcounted across clients. One client's stop must
    // not remove a stream another still consumes; only the last stop releases
    // it, and a stop racing the create status stays pending until an id exists.
    static bool sharedIqSubscriptionIsClientScoped()
    {
        PanControlFixture fixture;
        RadioModel& model = fixture.radio;
        publishIqSlices(fixture, 1);
        TciServer server(&model);
        TciClient clientA;
        TciClient clientB;
        TciServer::ClientState a;
        a.socket = &clientA;
        TciServer::ClientState b;
        b.socket = &clientB;
        server.m_clients.append(a);
        server.m_clients.append(b);
        if (!server.startIqForClient(server.m_clients[0], 0)
            || !server.startIqForClient(server.m_clients[1], 0)) {
            std::printf("      shared start refused\n");
            return false;
        }
        if (!server.m_tciIqChannels.contains(1)
            || server.m_iqPanChannel.value(model.slice(0)->panId()) != 1) {
            return false;
        }

        server.stopIqForClient(server.m_clients[0], 0);
        if (!server.m_tciIqChannels.contains(1)
            || !server.m_clients[1].iqReceivers.contains(0)) {
            std::printf("      one client's stop released a shared channel\n");
            return false;
        }

        // Last subscriber leaves. The radio never confirmed the create, so the
        // model revokes it and removes its late ID; TCI releases the channel
        // and drops the pan binding now rather than leaving it routed at a
        // channel nothing reads.
        server.stopIqForClient(server.m_clients[1], 0);
        if (server.m_tciIqChannels.contains(1) || !server.m_iqPanChannel.isEmpty()) {
            std::printf("      last stop kept the channel or its pan binding\n");
            return false;
        }
        RadioControlCompletion create;
        for (const auto& write : fixture.backend->writes) {
            if (write.command == QStringLiteral("stream create type=dax_iq daxiq_channel=1")) { create = write.completion; }
        }
        if (!create) { return false; }
        create({RadioControlReply::Kind::Accepted, 0, QStringLiteral("0x20000100")});
        spin(1);
        return fixture.backend->commands().contains(QStringLiteral("stream remove 0x20000100"));
    }

    static bool txPermissionFollowsModesAndCapabilities()
    {
        QStringList sent;
        RadioModel model;
        auto backendOwner = std::make_unique<TxCapableBackend>();
        TxCapableBackend* backend = backendOwner.get();
        backend->caps.receiveOnlyModes = QStringList{QStringLiteral("WFM")};
        model.setBackendForTest(std::move(backendOwner), QStringLiteral("test"));
        TciServer server(&model);
        SliceDelta usb;
        usb.mode = QStringLiteral("USB");
        usb.txSlice = true;
        SliceDelta wfm;
        wfm.mode = QStringLiteral("wfm");
        model.emitBackendSliceChangedForTest(0, usb);
        model.emitBackendSliceChangedForTest(1, wfm);
        server.wireSlice(0, model.slice(0));
        server.wireSlice(1, model.slice(1));
        TciProtocol protocol(&model, &server.m_routingState, &server.m_trxMap);
        const QString init = protocol.generateInitBurst();
        if (!init.contains(QStringLiteral("tx_enable:0,true;"))
            || !init.contains(QStringLiteral("tx_enable:1,false;"))) {
            return false;
        }
        bool called = false;
        bool permitted = true;
        server.promoteTxSliceAndContinue(1, [&](bool accepted) {
            called = true;
            permitted = accepted;
        });
        if (!called || permitted || backend->txSelections != 0) {
            return false;
        }

        TciClient socket;
        TciServer::ClientState client;
        client.socket = &socket;
        server.m_clients.append(client);
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& direction, const QString& text) {
            if (direction == QLatin1String("tx")) {
                sent.append(text.trimmed());
            }
        });
        SliceDelta mode;
        mode.mode = QStringLiteral("USB");
        model.emitBackendSliceChangedForTest(1, mode);
        if (!sent.contains(QStringLiteral("tx_enable:1,true;"))) {
            return false;
        }
        sent.clear();
        mode.mode = QStringLiteral("WFM");
        model.emitBackendSliceChangedForTest(1, mode);
        if (!sent.contains(QStringLiteral("tx_enable:1,false;"))
            || sent.contains(QStringLiteral("tx_enable:0,false;"))) {
            return false;
        }
        sent.clear();
        backend->caps.canTransmit = false;
        emit model.capabilitiesChanged(true, backend->caps);
        if (!sent.contains(QStringLiteral("tx_enable:0,false;"))
            || !sent.contains(QStringLiteral("tx_enable:1,false;"))) {
            return false;
        }
        sent.clear();
        backend->caps.canTransmit = true;
        emit model.capabilitiesChanged(true, backend->caps);
        if (!sent.contains(QStringLiteral("tx_enable:0,true;"))
            || !sent.contains(QStringLiteral("tx_enable:1,false;"))) {
            return false;
        }
        sent.clear();
        backend->caps.receiveOnlyModes.clear();
        emit model.capabilitiesChanged(true, backend->caps);
        return sent.contains(QStringLiteral("tx_enable:0,true;"))
            && sent.contains(QStringLiteral("tx_enable:1,true;"));
    }

    // #6438: tx_enable advertises permission to request PTT for each receiver,
    // not the single receiver that currently owns TX. A pan inhibit is the
    // dynamic exception, and must reach existing clients as well as new ones.
    static bool txPermissionIsIndependentOfTxOwnership()
    {
        QStringList sent;
        RadioModel model;
        auto backendOwner = std::make_unique<TxCapableBackend>();
        TxCapableBackend* backend = backendOwner.get();
        model.setBackendForTest(std::move(backendOwner), QStringLiteral("test"));
        TciServer server(&model);

        const QMap<QString, QString> sliceStatus{
            {QStringLiteral("in_use"), QStringLiteral("1")},
        };
        applyFlexSliceStatus(model, 0, sliceStatus);
        applyFlexSliceStatus(model, 1, sliceStatus);
        applyFlexSliceStatus(model, 2, sliceStatus);
        SliceDelta first;
        first.panId = QStringLiteral("pan-a");
        first.frequency = 14.074;
        first.txSlice = true;
        SliceDelta second;
        second.panId = QStringLiteral("pan-a");
        second.frequency = 14.076;
        SliceDelta otherPan;
        otherPan.panId = QStringLiteral("pan-b");
        otherPan.frequency = 7.074;
        model.emitBackendSliceChangedForTest(0, first);
        model.emitBackendSliceChangedForTest(1, second);
        model.emitBackendSliceChangedForTest(2, otherPan);
        SliceModel* sliceA = model.slice(0);
        SliceModel* sliceB = model.slice(1);
        SliceModel* sliceC = model.slice(2);
        if (!sliceA || !sliceB || !sliceC) {
            return false;
        }
        const QString panA = sliceA->panId();
        const QString panB = sliceC->panId();
        if (panA.isEmpty() || panA != sliceB->panId() || panA == panB) {
            return false;
        }
        server.wireSlice(0, sliceA);
        server.wireSlice(1, sliceB);
        server.wireSlice(2, sliceC);

        TciProtocol protocol(&model, &server.m_routingState, &server.m_trxMap);
        const QString init = protocol.generateInitBurst();
        if (!init.contains(QStringLiteral("tx_enable:0,true;"))
            || !init.contains(QStringLiteral("tx_enable:1,true;"))
            || !init.contains(QStringLiteral("tx_enable:2,true;"))) {
            std::printf("      init did not grant all receivers: %s\n",
                        init.toUtf8().constData());
            return false;
        }

        TciClient socket;
        TciServer::ClientState client;
        client.socket = &socket;
        server.m_clients.append(client);
        QObject::connect(&server, &TciServer::tciMessage,
                         [&sent](const QString& direction, const QString& text) {
            if (direction == QLatin1String("tx")) {
                sent.append(text.trimmed());
            }
        });

        // The reconnect lifecycle clears the stable map while the old slices
        // are staged. A reclaimed slice reports slot occupancy, not sliceAdded.
        // Exercise that server-side seam directly: the backend's connection
        // answer changes first, as it does before RadioModel emits each edge.
        backend->setConnected(false);
        emit model.connectionStateChanged(false);
        if (!sent.contains(QStringLiteral("tx_enable:0,false;"))
            || !sent.contains(QStringLiteral("tx_enable:1,false;"))
            || !sent.contains(QStringLiteral("tx_enable:2,false;"))) {
            return false;
        }
        sent.clear();
        model.stageSessionModelsForReconnectForTest();
        backend->setConnected(true);
        emit model.connectionStateChanged(true);
        emit model.capabilitiesChanged(true, backend->caps);
        // capabilitiesChanged runs on this edge, but the staged model has no
        // live slices. Reclaim below is the only path allowed to restore the
        // per-receiver permission advertisement.
        if (!sent.isEmpty()) {
            std::printf("      reconnect announced permission before reclaim: %s\n",
                        sent.join(QLatin1Char(' ')).toUtf8().constData());
            return false;
        }
        model.emitBackendSliceChangedForTest(0, first);
        model.emitBackendSliceChangedForTest(1, second);
        model.emitBackendSliceChangedForTest(2, otherPan);
        if (!sent.contains(QStringLiteral("tx_enable:0,true;"))
            || !sent.contains(QStringLiteral("tx_enable:1,true;"))
            || !sent.contains(QStringLiteral("tx_enable:2,true;"))) {
            std::printf("      reclaim did not restore TX permission: %s\n",
                        sent.join(QLatin1Char(' ')).toUtf8().constData());
            return false;
        }
        sent.clear();

        SliceDelta moveTx;
        moveTx.txSlice = true;
        model.emitBackendSliceChangedForTest(1, moveTx);
        moveTx.txSlice = false;
        model.emitBackendSliceChangedForTest(0, moveTx);
        if (sent.contains(QStringLiteral("tx_enable:0,false;"))
            || sent.contains(QStringLiteral("tx_enable:1,false;"))) {
            std::printf("      TX ownership change withdrew permission: %s\n",
                        sent.join(QLatin1Char(' ')).toUtf8().constData());
            return false;
        }

        model.setPanTransmitInhibited(panA, true,
                                      QStringLiteral("test inhibit"));
        if (!sent.contains(QStringLiteral("tx_enable:0,false;"))
            || !sent.contains(QStringLiteral("tx_enable:1,false;"))
            || sent.contains(QStringLiteral("tx_enable:2,false;"))) {
            return false;
        }
        sent.clear();
        SliceDelta moveToOtherPan;
        moveToOtherPan.panId = QStringLiteral("pan-b");
        model.emitBackendSliceChangedForTest(1, moveToOtherPan);
        if (!sent.contains(QStringLiteral("tx_enable:1,true;"))) {
            return false;
        }
        sent.clear();
        SliceDelta moveBackToInhibitedPan;
        moveBackToInhibitedPan.panId = QStringLiteral("pan-a");
        model.emitBackendSliceChangedForTest(1, moveBackToInhibitedPan);
        if (!sent.contains(QStringLiteral("tx_enable:1,false;"))) {
            return false;
        }
        sent.clear();
        model.setPanTransmitInhibited(panA, false);
        if (!sent.contains(QStringLiteral("tx_enable:0,true;"))
            || !sent.contains(QStringLiteral("tx_enable:1,true;"))) {
            return false;
        }

        // A band-change recreation retains its receiver and permission, but
        // a genuine close must revoke permission before that receiver is reused.
        sent.clear();
        applyFlexSliceStatus(model, 1, {}, true);
        model.emitBackendSliceChangedForTest(1, second);
        spin(600);
        if (sent.contains(QStringLiteral("tx_enable:1,false;"))) {
            std::printf("      recreation withdrew TX permission\n");
            return false;
        }
        sent.clear();
        applyFlexSliceStatus(model, 1, {}, true);
        spin(600);
        if (!sent.contains(QStringLiteral("tx_enable:1,false;"))
            || sent.contains(QStringLiteral("tx_enable:0,false;"))
            || sent.contains(QStringLiteral("tx_enable:2,false;"))) {
            std::printf("      close did not revoke only receiver 1: %s\n",
                        sent.join(QLatin1Char(' ')).toUtf8().constData());
            return false;
        }
        sent.clear();
        model.emitBackendSliceChangedForTest(3, second);
        if (server.m_trxMap.trxForSliceId(3) != 1
            || !sent.contains(QStringLiteral("tx_enable:1,true;"))) {
            std::printf("      reused receiver did not regain TX permission\n");
            return false;
        }

        RadioModel receiveOnly;
        receiveOnly.setBackendForTest(std::make_unique<TxCapableBackend>(false),
                                      QStringLiteral("test"));
        applyFlexSliceStatus(receiveOnly, 0, sliceStatus);
        SliceDelta receiveOnlySlice;
        receiveOnlySlice.panId = QStringLiteral("pan-a");
        receiveOnly.emitBackendSliceChangedForTest(0, receiveOnlySlice);
        TciProtocol receiveOnlyProtocol(&receiveOnly);
        return receiveOnlyProtocol.generateInitBurst()
            .contains(QStringLiteral("tx_enable:0,false;"));
    }
    // The init burst names the TCI version the server targets. WSJT-X and
    // JTDX key their command formats on "ExpertSDR3" alone, so the version
    // can follow the spec without changing what they send.
    static bool initBurstAnnouncesTci21()
    {
        RadioModel model;
        model.setBackendForTest(std::make_unique<TxCapableBackend>(),
                                QStringLiteral("test"));
        TciProtocol protocol(&model);
        const QString init = protocol.generateInitBurst();
        return init.contains(QStringLiteral("protocol:ExpertSDR3,2.1;"))
            && !init.contains(QStringLiteral("protocol:ExpertSDR3,1.5;"));
    }
    // #5524 / #6538: TCI's TX audio session turns on the radio's
    // `transmit dax` flag and must hand back what it found. Left on, the next
    // mic transmission keys with no modulation, and Windows has no slice-mode
    // sync to clear it. Both starting states, so a restore that always writes
    // 0 (or never writes) fails one of them.
    static bool txAudioRestoresTransmitDaxAsFound()
    {
        for (const bool before : {false, true}) {
            RadioModel model;
            TransmitModel& tx = model.transmitModel();
            tx.setDax(before);
            TciServer server(&model);

            server.prepareTxAudio();
            if (!tx.daxOn()) {
                std::printf("      before=%d: TCI TX did not take dax\n", before);
                return false;
            }
            server.stopTxChrono();
            if (tx.daxOn() != before) {
                std::printf("      before=%d: dax left at %d after TCI TX\n",
                            before, tx.daxOn());
                return false;
            }
            // A second stop must not write the flag again: the hold is spent.
            tx.setDax(!before);
            server.stopTxChrono();
            if (tx.daxOn() != !before) {
                std::printf("      before=%d: a repeated stop rewrote dax\n", before);
                return false;
            }
        }

        // An abort stops the chrono while the carrier is still up. The mic
        // must not be switched in mid-over; the flag goes back at RX. A
        // key-up before that RX keeps the value found by the FIRST session,
        // not the dax=1 this server put there itself.
        RadioModel model;
        TransmitModel& tx = model.transmitModel();
        tx.setDax(false);
        TciServer server(&model);

        server.prepareTxAudio();
        model.m_radioTransmitting = true;
        server.stopTxChrono();
        if (!tx.daxOn()) {
            std::printf("      dax restored while the radio was still keyed\n");
            return false;
        }
        server.prepareTxAudio();
        server.stopTxChrono();
        model.m_radioTransmitting = false;
        emit model.radioTransmittingChanged(false);
        if (tx.daxOn()) {
            std::printf("      dax not restored when the radio reached RX\n");
            return false;
        }
        return true;
    }
    // #7737: TCI also turns the ENGINE's DAX TX mode on for its over, and must
    // hand that back as found too. Written off at the end of every over, a
    // digital-mode TX slice lost it, and the DAX bridge's transmit audio was
    // refused until the slice's mode changed (Linux and macOS).
    static bool txAudioRestoresEngineDaxTxModeAsFound()
    {
        for (const bool before : {false, true}) {
            RadioModel model;
            AudioEngine audio;
            TciServer server(&model);
            server.setAudioEngine(&audio);
            audio.setDaxTxMode(before);

            server.prepareTxAudio();
            if (!audio.isDaxTxMode()) {
                std::printf("      before=%d: TCI TX did not turn the DAX TX mode on\n", before);
                return false;
            }
            // A second prepare inside the same over must not take the mode
            // TCI set itself for the one to hand back.
            server.prepareTxAudio();
            server.stopTxChrono();
            if (audio.isDaxTxMode() != before) {
                std::printf("      before=%d: DAX TX mode left at %d after TCI TX\n",
                            before, audio.isDaxTxMode());
                return false;
            }
            // A second stop must not write the mode again.
            audio.setDaxTxMode(!before);
            server.stopTxChrono();
            if (audio.isDaxTxMode() != !before) {
                std::printf("      before=%d: a repeated stop rewrote the DAX TX mode\n", before);
                return false;
            }
            // The next over starts from what it finds then, not from the
            // first over's saved value.
            server.prepareTxAudio();
            server.stopTxChrono();
            if (audio.isDaxTxMode() != !before) {
                std::printf("      before=%d: a later over handed back the first over's mode\n",
                            before);
                return false;
            }
        }
        return true;
    }
    // #7737: the TX slice can change mode during a TCI over (a modulation:
    // command or the GUI), and on macOS / PipeWire updateDaxTxMode() then
    // writes the engine's DAX TX mode. That write is newer than the value saved
    // at prepare, so the over's cleanup must leave it: DIGU -> USB would
    // otherwise mute the mic on the next voice over, USB -> DIGU would refuse
    // DAX transmit audio.
    static bool txSliceModeChangeDuringOverIsKept()
    {
        RadioModel model;
        AudioEngine audio;
        TciServer server(&model);
        server.setAudioEngine(&audio);
        audio.setDaxTxMode(true);          // DIGU TX slice before the over
        server.prepareTxAudio();
        audio.setDaxTxMode(false);         // slice -> USB mid-over (updateDaxTxMode)
        server.stopTxChrono();
        if (audio.isDaxTxMode()) {
            std::printf("      DIGU -> USB during the over: DAX TX mode put back on\n");
            return false;
        }
        // And the reverse: USB before the over, DIGU during it.
        server.prepareTxAudio();
        audio.setDaxTxMode(true);          // slice -> DIGU mid-over
        server.stopTxChrono();
        if (!audio.isDaxTxMode()) {
            std::printf("      USB -> DIGU during the over: DAX TX mode put back off\n");
            return false;
        }
        return true;
    }
    // DSB is a mode on every backend that has one (Flex, ANAN, HL2), but TCI
    // knew no name for it: a radio-side DSB went out as usb, and a client's
    // modulation:0,dsb was refused. It is advertised, and it round-trips.
    static bool dsbRoundTripsAndIsAdvertised()
    {
        bool ok = false;
        if (TciProtocol::smartsdrToTci(QStringLiteral("DSB")) != QStringLiteral("dsb")
            || TciProtocol::tciToSmartSDR(QStringLiteral("dsb"), &ok) != QStringLiteral("DSB")
            || !ok) {
            std::printf("      DSB does not map to dsb and back\n");
            return false;
        }
        RadioModel model;
        TciProtocol protocol(&model);
        const QString burst = protocol.generateInitBurst();
        const int at = burst.indexOf(QStringLiteral("modulations_list:"));
        const QString list = burst.mid(at, burst.indexOf(QLatin1Char(';'), at) - at);
        if (!list.split(QLatin1Char(':')).value(1).split(QLatin1Char(','))
                 .contains(QStringLiteral("dsb"))) {
            std::printf("      modulations_list lacks dsb: %s\n", qPrintable(list));
            return false;
        }
        return true;
    }

    // rx_ctun_ex is Thetis's CTUN switch; AetherSDR maps it onto center
    // lock, inverted. A SET is handed to TciServer as a request and
    // broadcast; a GET is answered only once a query is injected.
    static bool rxCtunExDrivesCenterLockInverted()
    {
        RadioModel model;
        TciServer server(&model);
        QString error;
        if (!model.automationApplySliceFixture(0, QStringLiteral("A"), &error)) {
            std::printf("      slice fixture failed: %s\n", qPrintable(error));
            return false;
        }
        // The fixture model is not connected, so trx 0 resolves only
        // through the server's stable map, as on the live accept path.
        TciProtocol protocol(&model, &server.m_routingState, &server.m_trxMap);

        if (!protocol.handleCommand(QStringLiteral("rx_ctun_ex:0")).isEmpty()) {
            std::printf("      GET answered without a center-lock query\n");
            return false;
        }

        protocol.handleCommand(QStringLiteral("rx_ctun_ex:0,true"));
        const QString note = protocol.pendingNotification();
        const auto off = protocol.takeCenterLockRequest();
        if (!off || off->sliceId != 0 || off->locked
            || note != QStringLiteral("rx_ctun_ex:0,true;")) {
            std::printf("      ctun true did not request center lock off\n");
            return false;
        }

        protocol.handleCommand(QStringLiteral("rx_ctun_ex:0,false"));
        const auto on = protocol.takeCenterLockRequest();
        if (!on || !on->locked) {
            std::printf("      ctun false did not request center lock on\n");
            return false;
        }

        protocol.handleCommand(QStringLiteral("rx_ctun_ex:0,maybe"));
        if (protocol.takeCenterLockRequest()) {
            std::printf("      malformed bool produced a request\n");
            return false;
        }

        protocol.setCenterLockQuery([](int sliceId) { return sliceId == 0; });
        if (protocol.handleCommand(QStringLiteral("rx_ctun_ex:0"))
            != QStringLiteral("rx_ctun_ex:0,false;")) {
            std::printf("      GET of a locked slice is not ctun false\n");
            return false;
        }
        return true;
    }

    // tx_sensors goes out during tune, not only during a MOX/PTT transmit.
    static bool txSensorsFollowTune()
    {
        bool ok = true;
        const auto expect = [&ok](bool cond, const char* what) {
            if (!cond) {
                std::printf("      %s\n", what);
                ok = false;
            }
        };

        RadioModel model;
        expect(!TciServer::txSensorsKeyed(model), "idle: no tx_sensors");
        TransmitDelta tune;
        tune.tune = true;
        model.transmitModel().applyChanges(tune);
        expect(TciServer::txSensorsKeyed(model), "tune alone sends tx_sensors");
        tune.tune = false;
        model.transmitModel().applyChanges(tune);
        expect(!TciServer::txSensorsKeyed(model), "tune off stops tx_sensors");

        return ok;
    }

    // tx_sensors follows this station's own transmission only: when another
    // multiFLEX station holds the transmitter, its power and SWR are not ours.
    static bool txSensorsFollowOwnTransmissionOnly()
    {
        bool ok = true;
        const auto expect = [&ok](bool cond, const char* what) {
            if (!cond) {
                std::printf("      %s\n", what);
                ok = false;
            }
        };
        const auto holder = [](RadioModel& model, quint32 handle) {
            InterlockStatusDelta d;
            d.txClientHandle = handle;
            model.applyInterlockStatus(d);
        };

        RadioModel model;
        expect(model.txOwnedByUs(), "nobody holds the transmitter at start");

        // The radio reports a key held by this station (or by nobody, as on a
        // single-station backend): tx_sensors goes out.
        model.m_radioTransmitting = true;
        expect(TciServer::txSensorsKeyed(model), "own radio-keyed transmission sends tx_sensors");

        // Another station holds the transmitter and keys it.
        holder(model, 0x40000001u);
        expect(!model.txOwnedByUs(), "fixture: another station holds the transmitter");
        expect(!TciServer::txSensorsKeyed(model),
               "another station's transmission sends no tx_sensors");

        // Its tune neither.
        TransmitDelta tune;
        tune.tune = true;
        model.transmitModel().applyChanges(tune);
        expect(!TciServer::txSensorsKeyed(model), "another station's tune sends no tx_sensors");
        tune.tune = false;
        model.transmitModel().applyChanges(tune);

        // The transmitter comes back to nobody: this station's key counts again.
        holder(model, 0u);
        expect(TciServer::txSensorsKeyed(model), "transmitter released: own key sends again");
        model.m_radioTransmitting = false;
        expect(!TciServer::txSensorsKeyed(model), "un-keyed: no tx_sensors");

        return ok;
    }

    // A Flex has one TX slice for the whole radio, so TX on another slice is
    // trx 0's split only when the GUI pairs them or a client asked for it.
    // An independent receiver transmitting must reach trx 0 clients as neither
    // split_enable:0,true nor vfo:0,1 (#8213, crashed JTDX).
    static bool independentTxIsNotMainSplit()
    {
        bool ok = true;
        const auto expect = [&ok](bool cond, const char* what) {
            if (!cond) {
                std::printf("      %s\n", what);
                ok = false;
            }
        };

        // Two slices with TX on slice 0, and one connected client per receiver.
        struct Rig {
            RadioModel model;
            TciClient sock0;
            TciClient sock1;
            TciServer server{&model};
            TciProtocol protocol{&model, &server.m_routingState, &server.m_trxMap};
            QStringList sent;
            SliceModel* s0{nullptr};
            SliceModel* s1{nullptr};

            Rig(const QString& pan0, const QString& pan1)
            {
                for (TciClient* sock : {&sock0, &sock1}) {
                    TciServer::ClientState cs;
                    cs.socket = sock;
                    server.m_clients.append(cs);
                }
                QString err;
                model.automationApplySliceFixture(0, QStringLiteral("A"), &err);
                model.automationApplySliceFixture(1, QStringLiteral("B"), &err);
                s0 = model.slice(0);
                s1 = model.slice(1);
                if (!s0 || !s1) {
                    return;
                }
                protocol.setMainSplitQuery([this] { return server.mainSplitActive(); });
                SliceDelta d;
                d.panId = pan0;
                d.frequency = 7.074;
                d.txSlice = true;
                s0->applyChanges(d);
                d.panId = pan1;
                d.frequency = 3.573;
                d.txSlice = false;
                s1->applyChanges(d);
                server.wireSlice(0, s0);
                server.wireSlice(1, s1);
                server.publishMainSplit();
                QObject::connect(&server, &TciServer::tciMessage, &server,
                    [this](const QString& dir, const QString& msg) {
                        if (dir == QLatin1String("tx")) {
                            sent << msg.trimmed();
                        }
                    });
            }
            bool valid() const { return s0 && s1; }
            // Move TX, settle, then retune the TX slice while it holds TX.
            void transmitOn(SliceModel* to)
            {
                sent.clear();
                SliceDelta off;
                off.txSlice = false;
                (to == s0 ? s1 : s0)->applyChanges(off);
                SliceDelta on;
                on.txSlice = true;
                to->applyChanges(on);
                server.publishMainSplit();
                SliceDelta tune;
                tune.frequency = to->frequency() + 0.001;
                to->applyChanges(tune);
            }
            bool sentVfoB() const
            {
                for (const QString& m : sent) {
                    if (m.startsWith(QLatin1String("vfo:0,1,"))) {
                        return true;
                    }
                }
                return false;
            }
            bool sentSplit() const
            {
                return sent.contains(QStringLiteral("split_enable:0,true;"));
            }
            // GET and the init burst both report `expected`; a missing frame fails.
            bool reportsSplit(bool expected = true)
            {
                const QString frame = expected ? QStringLiteral("split_enable:0,true;")
                                               : QStringLiteral("split_enable:0,false;");
                return protocol.handleCommand(QStringLiteral("split_enable:0")) == frame
                    && protocol.generateInitBurst().contains(frame);
            }
            void retune(SliceModel* s)
            {
                sent.clear();
                SliceDelta tune;
                tune.frequency = s->frequency() + 0.001;
                s->applyChanges(tune);
            }
            // A third slice, e.g. a VFO B TCI created for one receiver.
            SliceModel* addSlice(const QString& pan, double mhz)
            {
                QString err;
                model.automationApplySliceFixture(2, QStringLiteral("C"), &err);
                SliceModel* s = model.slice(2);
                if (s) {
                    SliceDelta d;
                    d.panId = pan;
                    d.frequency = mhz;
                    s->applyChanges(d);
                    server.wireSlice(2, s);
                }
                return s;
            }
            // TX to `to` from whichever slice holds it now.
            void moveTx(SliceModel* to)
            {
                sent.clear();
                for (SliceModel* s : model.slices()) {
                    if (s && s != to && s->isTxSlice()) {
                        SliceDelta off;
                        off.txSlice = false;
                        s->applyChanges(off);
                    }
                }
                SliceDelta on;
                on.txSlice = true;
                to->applyChanges(on);
                server.publishMainSplit();
            }
        };
        const QString panA = QStringLiteral("0x40000000");
        const QString panB = QStringLiteral("0x40000001");

        // The reported setup, with and without the receivers declared.
        for (const bool declared : {true, false}) {
            Rig rig(panA, panB);
            if (!rig.valid()) {
                std::printf("      slice fixture failed\n");
                return false;
            }
            if (declared) {
                rig.server.m_clients[0].audioReceiver = 0;
                rig.server.m_clients[1].audioReceiver = 1;
            }
            rig.transmitOn(rig.s1);
            expect(!rig.sentSplit() && !rig.sentVfoB(),
                   "TX on another pan's receiver announced as trx 0 split");
            expect(rig.sent.contains(QStringLiteral("vfo:1,0,3574000;")),
                   "the other receiver's own VFO A was not broadcast");
            expect(rig.reportsSplit(false), "TX on another pan reported as trx 0 split");
        }

        {   // Two clients on one pan: the TX slice is the other one's receiver.
            Rig rig(panA, panA);
            rig.server.m_clients[1].audioReceiver = 1;
            rig.transmitOn(rig.s1);
            expect(!rig.sentSplit() && !rig.sentVfoB() && rig.reportsSplit(false),
                   "another client's receiver on the same pan taken as VFO B");
        }

        {   // Same pan, nobody operates the TX slice: a real split.
            Rig rig(panA, panA);
            rig.transmitOn(rig.s1);
            expect(rig.sentSplit() && rig.sentVfoB() && rig.reportsSplit(),
                   "same-pan split not reported");
            rig.transmitOn(rig.s0);
            expect(rig.sent.contains(QStringLiteral("split_enable:0,false;"))
                       && rig.reportsSplit(false),
                   "end of same-pan split not reported");
        }

        {   // SPLIT opened the TX slice on its own pan (#7669): the GUI knows.
            Rig rig(panA, panB);
            rig.server.setGuiSplitPairQuery([](int rx, int tx) { return rx == 0 && tx == 1; });
            rig.transmitOn(rig.s1);
            expect(rig.sentSplit() && rig.sentVfoB() && rig.reportsSplit(),
                   "split on a pan of its own not reported");
        }

        {   // The GUI's answer wins over the same-pan guess.
            Rig rig(panA, panA);
            rig.server.setGuiSplitPairQuery([](int, int) { return false; });
            rig.transmitOn(rig.s1);
            expect(!rig.sentSplit() && !rig.sentVfoB() && rig.reportsSplit(false),
                   "split reported although the GUI shows no pair");
        }

        {   // Split requested for trx 0: reported, wherever its TX slice is.
            Rig rig(panA, panB);
            rig.server.m_routingState.setSplitRequested(true, 0);
            rig.server.m_routingState.bindCreatedRoute(0, 1);
            rig.transmitOn(rig.s1);
            expect(rig.sentSplit() && rig.sentVfoB() && rig.reportsSplit(),
                   "split requested on trx 0 not reported");

            // The second client's request replaces it in the shared state:
            // trx 0 hears neither true nor a false it did not ask for.
            rig.server.m_routingState.setSplitRequested(true, 1);
            rig.server.m_routingState.bindCreatedRoute(1, 0);
            rig.transmitOn(rig.s0);
            expect(rig.sent.filter(QStringLiteral("split_enable:0,")).isEmpty(),
                   "a displaced trx 0 split request was announced as ended");
        }

        {   // Split requested for trx 1 only.
            Rig rig(panA, panB);
            rig.server.m_routingState.setSplitRequested(true, 1);
            rig.server.m_routingState.bindCreatedRoute(1, 0);
            rig.transmitOn(rig.s1);
            expect(rig.sent.filter(QStringLiteral("split_enable:0,")).isEmpty()
                       && !rig.sentVfoB() && rig.reportsSplit(false),
                   "split requested on trx 1 announced on trx 0");
        }

        {   // The same 1 -> 0 request with both slices on one pan: TX back on
            // slice 1 looks like a same-pan pair, but trx 0 stays silent while
            // trx 1's request is held, on retune too.
            Rig rig(panA, panA);
            rig.server.m_routingState.setSplitRequested(true, 1);
            rig.server.m_routingState.bindCreatedRoute(1, 0);
            rig.transmitOn(rig.s1);
            expect(rig.sent.filter(QStringLiteral("split_enable:0,")).isEmpty()
                       && !rig.sentVfoB(),
                   "trx 0 VFO B announced while trx 1's split request is held");
        }

        // A route cached from trx 0's vfo:0,1 while TX sat on an unclaimed
        // slice, then that slice declared by the other client, in both orders.
        // Split stays off throughout.
        for (const bool claimFirst : {false, true}) {
            Rig rig(panA, panB);
            rig.transmitOn(rig.s1);
            if (claimFirst) {
                rig.server.m_clients[1].audioReceiver = 1;
            }
            const TciProtocol::VfoRequest vfoB{0, 1,
                TciProtocol::mhzToHz(rig.s1->frequency())};
            rig.server.handleVfoRequest(&rig.sock0, vfoB);
            if (!claimFirst) {
                // Unclaimed, the route is a real VFO B (TX parked on a spare
                // slice, #1807) and keeps reaching trx 0.
                rig.retune(rig.s1);
                expect(rig.sentVfoB(), "unclaimed cached VFO B route stopped broadcasting");
                rig.server.m_clients[1].audioReceiver = 1;
            }
            rig.server.publishMainSplit();
            rig.retune(rig.s1);
            expect(!rig.sentVfoB(),
                   claimFirst ? "claimed slice adopted as trx 0 VFO B on retune"
                              : "cached route kept broadcasting a claimed receiver as trx 0 VFO B");
            expect(rig.sent.contains(QStringLiteral("vfo:1,0,%1;")
                                         .arg(TciProtocol::mhzToHz(rig.s1->frequency()))),
                   "the claimed receiver's own VFO A was not broadcast");
            expect(rig.reportsSplit(false), "claimed receiver reported as trx 0 split");
        }

        {   // Trx 1 asked for split and got VFO B slice 2. Trx 0, in Split None,
            // then sends its usual vfo:0,1: it uses the route, but did not ask.
            Rig rig(panA, panB);
            rig.server.m_clients[1].audioReceiver = 1;
            SliceModel* vfoB = rig.addSlice(panB, 3.575);
            if (!vfoB) {
                std::printf("      third slice fixture failed\n");
                return false;
            }
            rig.moveTx(vfoB);
            rig.server.handleSplitRequest(&rig.sock1, TciProtocol::SplitRequest{1, true});
            expect(rig.server.m_routingState.splitRequested()
                       && rig.server.m_routingState.splitRequesterRxSliceId() == 1
                       && rig.server.m_splitRequestClient == &rig.sock1,
                   "split_enable:1,true did not record its requester");
            const TciProtocol::VfoRequest vfo0{0, 1, TciProtocol::mhzToHz(rig.s0->frequency())};
            rig.server.handleVfoRequest(&rig.sock0, vfo0);
            rig.sent.clear();
            rig.server.publishMainSplit();
            expect(!rig.sentSplit() && rig.reportsSplit(false),
                   "trx 1's split request reported on trx 0 after trx 0 used the route");
        }

        {   // Trx 1's requester leaves while trx 0's client stays. Its request
            // must not keep trx 0 silent: a later GUI split on trx 0 is announced.
            Rig rig(panA, panB);
            rig.server.m_clients[1].audioReceiver = 1;
            SliceModel* vfoB = rig.addSlice(panB, 3.575);
            if (!vfoB) {
                std::printf("      third slice fixture failed\n");
                return false;
            }
            rig.moveTx(vfoB);
            rig.server.handleSplitRequest(&rig.sock1, TciProtocol::SplitRequest{1, true});
            expect(rig.server.m_routingState.splitRequested()
                       && rig.server.m_routingState.splitRequesterRxSliceId() == 1
                       && rig.server.m_splitRequestClient == &rig.sock1,
                   "split_enable:1,true did not record its requester");
            // onClientDisconnected()'s split step, then its re-check.
            expect(rig.server.releaseSplitRequestOf(&rig.sock1)
                       && !rig.server.m_routingState.splitRequested(),
                   "the departing requester's split request was not released");
            expect(!rig.server.releaseSplitRequestOf(&rig.sock0),
                   "a client that made no request released one");
            rig.server.m_clients.removeAt(1);
            rig.server.publishMainSplit();
            SliceDelta toPanA;
            toPanA.panId = panA;
            vfoB->applyChanges(toPanA);
            rig.moveTx(rig.s0);
            rig.moveTx(vfoB);
            expect(rig.sentSplit() && rig.reportsSplit(),
                   "a departed client's trx 1 request kept trx 0's GUI split silent");
        }
        return ok;
    }

    // Split made in the GUI (trx 0 paired with the TX slice) is reported as
    // split_enable on trx 0, and GUI RIT/XIT offset changes reach clients.
    static bool guiSplitAndRitOffsetReachClients()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QString err;
        model.automationApplySliceFixture(0, QStringLiteral("A"), &err);
        model.automationApplySliceFixture(1, QStringLiteral("B"), &err);
        SliceModel* s0 = model.slice(0);
        SliceModel* s1 = model.slice(1);
        if (!s0 || !s1) {
            std::printf("      slice fixture failed: %s\n", qPrintable(err));
            return false;
        }
        server.wireSlice(s0->sliceId(), s0);
        server.wireSlice(s1->sliceId(), s1);
        SliceDelta onPan;
        onPan.panId = QStringLiteral("0x40000000");
        s0->applyChanges(onPan);
        s1->applyChanges(onPan);
        TciProtocol protocol(&model, &server.m_routingState, &server.m_trxMap);
        protocol.setMainSplitQuery([&server] { return server.mainSplitActive(); });

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
            [&sent](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx"))
                    sent << msg.trimmed();
            });

        SliceDelta aTx;
        aTx.txSlice = true;
        s0->applyChanges(aTx);
        server.publishMainSplit();
        if (protocol.handleCommand(QStringLiteral("split_enable:0"))
            != QStringLiteral("split_enable:0,false;")) {
            std::printf("      TX on trx 0 reported as split\n");
            return false;
        }

        sent.clear();
        SliceDelta aRx;
        aRx.txSlice = false;
        s0->applyChanges(aRx);
        SliceDelta bTx;
        bTx.txSlice = true;
        s1->applyChanges(bTx);
        server.publishMainSplit();
        if (!sent.contains(QStringLiteral("split_enable:0,true;"))) {
            std::printf("      GUI split was not broadcast\n");
            return false;
        }
        bool vfoB = false;
        for (const QString& m : sent) {
            vfoB = vfoB || m.startsWith(QLatin1String("vfo:0,1,"));
        }
        if (!vfoB) {
            std::printf("      GUI split did not announce VFO B\n");
            return false;
        }
        if (protocol.handleCommand(QStringLiteral("split_enable:0"))
                != QStringLiteral("split_enable:0,true;")
            || protocol.handleCommand(QStringLiteral("split_enable:1"))
                != QStringLiteral("split_enable:1,false;")) {
            std::printf("      split_enable GET does not follow the GUI split\n");
            return false;
        }
        if (!protocol.generateInitBurst().contains(QStringLiteral("split_enable:0,true;"))) {
            std::printf("      init burst misses the GUI split\n");
            return false;
        }

        sent.clear();
        server.publishMainSplit();
        if (sent.contains(QStringLiteral("split_enable:0,true;"))) {
            std::printf("      unchanged split was announced again\n");
            return false;
        }

        sent.clear();
        SliceDelta rit;
        rit.ritFreq = 120;
        s0->applyChanges(rit);
        SliceDelta xit;
        xit.xitFreq = -50;
        s0->applyChanges(xit);
        if (!sent.contains(QStringLiteral("rit_offset:0,120;"))
            || !sent.contains(QStringLiteral("xit_offset:0,-50;"))) {
            std::printf("      GUI RIT/XIT offset was not broadcast\n");
            return false;
        }

        sent.clear();
        SliceDelta agc;
        agc.agcMode = QStringLiteral("fast");
        agc.agcThreshold = 72;  // 65 is the default: no change, no signal
        s0->applyChanges(agc);
        if (!sent.contains(QStringLiteral("agc_mode:0,fast;"))
            || !sent.contains(QStringLiteral("agc_gain:0,81;"))) {
            std::printf("      GUI AGC change was not broadcast\n");
            return false;
        }
        if (!protocol.generateInitBurst().contains(QStringLiteral("agc_gain:0,81;"))) {
            std::printf("      init burst misses agc_gain\n");
            return false;
        }

        s0->setExternalReceiveAudioReplacementMute(true, false);
        s0->setAgcThreshold(-90);
        s0->setExternalReceiveAudioReplacementMute(false, false);
        sent.clear();
        protocol.handleCommand(QStringLiteral("agc_gain:0,-10"));
        const bool speculative = !protocol.pendingNotification().isEmpty();
        s0->setExternalReceiveAudioReplacementMute(true, false);
        QCoreApplication::processEvents();
        if (speculative || sent.count(QStringLiteral("agc_gain:0,-90;")) != 1
            || sent.contains(QStringLiteral("agc_gain:0,-10;"))
            || protocol.handleCommand(QStringLiteral("agc_gain:0"))
                != QStringLiteral("agc_gain:0,-90;")) {
            std::printf("      dropped AGC SET did not preserve observed-state notifications\n");
            return false;
        }

        sent.clear();
        protocol.handleCommand(QStringLiteral("agc_gain:0,-80"));
        if (!protocol.pendingNotification().isEmpty()) {
            std::printf("      Kiwi AGC SET announced before delivery\n");
            return false;
        }
        QCoreApplication::processEvents();
        if (sent.count(QStringLiteral("agc_gain:0,-80;")) != 1) {
            std::printf("      applied Kiwi AGC SET was not relayed once\n");
            return false;
        }
        sent.clear();
        protocol.handleCommand(QStringLiteral("agc_gain:0,-80"));
        QCoreApplication::processEvents();
        spin(450);
        if (sent.contains(QStringLiteral("agc_gain:0,-80;"))) {
            std::printf("      unchanged Kiwi AGC or deferred seed was announced again\n");
            return false;
        }
        s0->setExternalReceiveAudioReplacementMute(false, false);
        if (sent.count(QStringLiteral("agc_gain:0,81;")) != 1) {
            std::printf("      native AGC was not restored in the relay\n");
            return false;
        }
        return true;
    }

    // #2824 on the value relays: a band change recreates the slice and the
    // radio can restore RIT/XIT offsets and AGC without a change signal on
    // the new object. The deferred settled seed still announces each value
    // once, and a status refresh with the same value is de-duped against it.
    static bool valueRelaySeedsAfterRewire()
    {
        RadioModel model;
        TciClient sock;
        TciServer server(&model);
        TciServer::ClientState cs;
        cs.socket = &sock;
        server.m_clients.append(cs);

        QString err;
        model.automationApplySliceFixture(0, QStringLiteral("A"), &err);
        SliceModel* s0 = model.slice(0);
        if (!s0) {
            std::printf("      slice fixture failed: %s\n", qPrintable(err));
            return false;
        }
        SliceDelta restored;                      // state before the re-wire
        restored.ritFreq = 120;
        restored.xitFreq = -50;
        restored.agcMode = QStringLiteral("fast");
        restored.agcThreshold = 72;
        s0->applyChanges(restored);

        QStringList sent;
        QObject::connect(&server, &TciServer::tciMessage,
            [&sent](const QString& dir, const QString& msg) {
                if (dir == QLatin1String("tx"))
                    sent << msg.trimmed();
            });
        server.wireSlice(s0->sliceId(), s0);
        const QStringList expected {
            QStringLiteral("rit_offset:0,120;"), QStringLiteral("xit_offset:0,-50;"),
            QStringLiteral("agc_mode:0,fast;"), QStringLiteral("agc_gain:0,81;"),
        };
        for (const QString& m : expected) {
            if (sent.contains(m)) {
                std::printf("      %s seeded synchronously\n", qPrintable(m));
                return false;
            }
        }
        spin(450);
        for (const QString& m : expected) {
            if (sent.count(m) != 1) {
                std::printf("      %s seeded %lld times after the settle\n",
                            qPrintable(m), static_cast<long long>(sent.count(m)));
                return false;
            }
        }

        sent.clear();
        s0->applyChanges(restored);               // status refresh, same values
        SliceDelta rit;
        rit.ritFreq = 120;
        rit.ritOn = true;                         // flag edge re-emits the same hz
        s0->applyChanges(rit);
        for (const QString& m : expected) {
            if (sent.contains(m)) {
                std::printf("      unchanged %s announced again\n", qPrintable(m));
                return false;
            }
        }
        return true;
    }
};

} // namespace AetherSDR

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(
        QStringLiteral("aether-tci-server-review-test"));
    // The DAX IQ fixture builds a pipe, which would load module-pipe-source
    // into the user's live PulseAudio through pactl on the model's worker
    // thread. Answer it here: no process is launched (#6726).
    AetherSDR::DaxIqModel::setPactlRunnerForTest([](const QStringList&) {
        return quint32{0};
    });
    QCoreApplication app(argc, argv);
    AetherSDR::AppSettings::instance().load();

    const bool validProfile = settingsProfile.isValid();
    const bool freeDvModeAliases
        = AetherSDR::TciServerReviewTest::freeDvModeAliasesPreserveSidebands();
    const bool deferredAbort
        = AetherSDR::TciServerReviewTest::deferredAbortIsClientScoped();
    const bool unownedAudioRefused
        = AetherSDR::TciServerReviewTest::unownedAudioPttIsRefusedBeforeRouting();
    const bool observableFailure
        = AetherSDR::TciServerReviewTest::routeFailureIsObservable();
    const bool payloadFreeDisconnect
        = AetherSDR::TciServerReviewTest::disconnectSnapshotIsPayloadFreeAndUsesUnsetError();
    const bool outboundTextAccounting
        = AetherSDR::TciServerReviewTest::outboundTextAccountingIsCentralized();
    const bool pttBindsReceiver
        = AetherSDR::TciServerReviewTest::pttBindsToTheDeclaredAudioReceiver();
    const bool pttUsesStableMap
        = AetherSDR::TciServerReviewTest::pttResolvesThroughTheStableMap();
    const bool ownershipJoin
        = AetherSDR::TciServerReviewTest::routingEndpointsFlagOnlyForeignDeclaredReceivers();
    const bool powerRateLimits
        = AetherSDR::TciServerReviewTest::powerBroadcastRateLimits();
    const bool trxCacheHolds
        = AetherSDR::TciServerReviewTest::driveTrxSurvivesTxFlagClear();
    const bool cacheResets
        = AetherSDR::TciServerReviewTest::powerCacheResetsWhenClientsLeave();
    const bool flagSeedsDeDups
        = AetherSDR::TciServerReviewTest::flagRelaySeedsAndDeDups();
    const bool flagSeedSettled
        = AetherSDR::TciServerReviewTest::flagSeedReadsSettledNotTransient();
    const bool recordPlayOnce
        = AetherSDR::TciServerReviewTest::recordPlayEchoIsNotRepeated();
    const bool sqlSeedsDeDups
        = AetherSDR::TciServerReviewTest::sqlLevelRelaySeedsAndDeDups();
    const bool sqlSeedSettled
        = AetherSDR::TciServerReviewTest::sqlLevelSeedReadsSettledNotTransient();
    const bool vfoConfirmsAccepted
        = AetherSDR::TciServerReviewTest::vfoSetConfirmsTheAcceptedFrequency();
    const bool vfoConfirmsRefusal
        = AetherSDR::TciServerReviewTest::vfoSetConfirmsTruthWhenRefused();
    const bool vfoAcksNoOp
        = AetherSDR::TciServerReviewTest::vfoSetAcknowledgesANoOp();
    const bool vfoChannelZeroOnce
        = AetherSDR::TciServerReviewTest::vfoSetChannelZeroBroadcastsExactlyOnce();
    const bool vfoBRestateNoSlice
        = AetherSDR::TciServerReviewTest::vfoBAtVfoAWithoutSplitCreatesNoSlice();
    const bool txTrxResets
        = AetherSDR::TciServerReviewTest::lastTxTrxResetsOnClose();
    const bool activeSliceSeed
        = AetherSDR::TciServerReviewTest::activeSliceSeedsFromCurrentState();
    const bool activeSliceRemoval
        = AetherSDR::TciServerReviewTest::activeSliceFollowsSliceRemoval();
    const bool rxEnableLifecycle
        = AetherSDR::TciServerReviewTest::rxEnableFollowsSliceLifecycle();
    const bool overlapSilent
        = AetherSDR::TciServerReviewTest::overlappingRecreatesStaySilent();
    const bool reclaimCloseAnnounced
        = AetherSDR::TciServerReviewTest::closeAnnouncedForSliceReclaimedAfterReconnect();
    const bool trxStableRecreate
        = AetherSDR::TciServerReviewTest::trxStableAcrossSliceRecreate();
    const bool trxDistinctReconnect
        = AetherSDR::TciServerReviewTest::liveSlicesKeepDistinctTrxAfterReconnect();
    const bool heldTrxRefuses
        = AetherSDR::TciServerReviewTest::heldTrxRefusesInsteadOfRepointing();
    const bool routeLogStaleCache
        = AetherSDR::TciServerReviewTest::pttRouteLogExposesStaleCache();
    const bool routeLogSampleOrder
        = AetherSDR::TciServerReviewTest::pttRouteLogSamplesCacheBeforeResolve();
    const bool routeLogSanitizes
        = AetherSDR::TciServerReviewTest::pttRouteLogSanitizesClientSource();
    const bool native24kPayload
        = AetherSDR::TciServerReviewTest::native24kAudioDiscardsPriorRatePayload();
    const bool fourIqStreams
        = AetherSDR::TciServerReviewTest::fourPansGiveFourIqStreams();
    const bool sharedPanChannel
        = AetherSDR::TciServerReviewTest::receiversSharingAPanShareOneChannel();
    const bool borrowRefused
        = AetherSDR::TciServerReviewTest::borrowedIqChannelIsRefused();
    const bool iqRearms
        = AetherSDR::TciServerReviewTest::iqStreamRearmsAfterStopStartCycle();
    const bool iqClientScoped
        = AetherSDR::TciServerReviewTest::sharedIqSubscriptionIsClientScoped();
    const bool modePermission
        = AetherSDR::TciServerReviewTest::txPermissionFollowsModesAndCapabilities();
    const bool txPermission
        = AetherSDR::TciServerReviewTest::txPermissionIsIndependentOfTxOwnership();
    const bool chronoIdle
        = AetherSDR::TciServerReviewTest::chronoStallSnapshotIsIdle();
    const bool chronoCatchUp
        = AetherSDR::TciServerReviewTest::chronoStallCountsCatchUpAndLatePolls();
    const bool initProtocol
        = AetherSDR::TciServerReviewTest::initBurstAnnouncesTci21();
    const bool daxRestored
        = AetherSDR::TciServerReviewTest::txAudioRestoresTransmitDaxAsFound();
    const bool engineDaxRestored
        = AetherSDR::TciServerReviewTest::txAudioRestoresEngineDaxTxModeAsFound();
    const bool engineDaxNewerKept
        = AetherSDR::TciServerReviewTest::txSliceModeChangeDuringOverIsKept();
    const bool dsbMode
        = AetherSDR::TciServerReviewTest::dsbRoundTripsAndIsAdvertised();
    const bool rxCtunEx
        = AetherSDR::TciServerReviewTest::rxCtunExDrivesCenterLockInverted();
    const bool guiSplit
        = AetherSDR::TciServerReviewTest::guiSplitAndRitOffsetReachClients();
    const bool independentTx
        = AetherSDR::TciServerReviewTest::independentTxIsNotMainSplit();
    const bool valueSeed
        = AetherSDR::TciServerReviewTest::valueRelaySeedsAfterRewire();
    const bool txSensorsNow
        = AetherSDR::TciServerReviewTest::txSensorsFollowTune();
    const bool txSensorsOwn
        = AetherSDR::TciServerReviewTest::txSensorsFollowOwnTransmissionOnly();

    std::printf("%s  isolated settings profile\n",
                validProfile ? "PASS" : "FAIL");
    std::printf("%s  FreeDV TCI aliases preserve sidebands and ordinary digital modes\n",
                freeDvModeAliases ? "PASS" : "FAIL");
    std::printf("%s  deferred TRX abort is client-scoped\n",
                deferredAbort ? "PASS" : "FAIL");
    std::printf("%s  unowned DAX audio PTT is refused before deferred routing\n",
                unownedAudioRefused ? "PASS" : "FAIL");
#ifdef AETHER_ENABLE_RADE_V2
    const bool rad2ClientAudio = AetherSDR::TciServerReviewTest::clientAudioKeyIsRefusedInRad2();
    std::printf("%s  a key with the client's own audio is refused in RAD2\n",
                rad2ClientAudio ? "PASS" : "FAIL");
#else
    constexpr bool rad2ClientAudio = true;
#endif
    std::printf("%s  VFO-B route failure is observable\n",
                observableFailure ? "PASS" : "FAIL");
    std::printf("%s  disconnect snapshot omits peer text and uses unset error\n",
                payloadFreeDisconnect ? "PASS" : "FAIL");
    std::printf("%s  outbound TCI text accounting is centralized\n",
                outboundTextAccounting ? "PASS" : "FAIL");
    std::printf("%s  PTT binds to the declared audio receiver (#4547)\n",
                pttBindsReceiver ? "PASS" : "FAIL");
    std::printf("%s  PTT resolves through the stable trx map (#4547/#4567)\n",
                pttUsesStableMap ? "PASS" : "FAIL");
    std::printf("%s  routingEndpoints flags only foreign declared receivers (#5193)\n",
                ownershipJoin ? "PASS" : "FAIL");
    std::printf("%s  drive: rate-limits and de-dups\n",
                powerRateLimits ? "PASS" : "FAIL");
    std::printf("%s  drive: trx survives a TX-flag clear\n",
                trxCacheHolds ? "PASS" : "FAIL");
    std::printf("%s  power cache resets when clients leave\n",
                cacheResets ? "PASS" : "FAIL");
    std::printf("%s  flag relay seeds and de-dups\n",
                flagSeedsDeDups ? "PASS" : "FAIL");
    std::printf("%s  flag seed reads settled, no band-change transient\n",
                flagSeedSettled ? "PASS" : "FAIL");
    std::printf("%s  rx_record echo is not repeated by the model change\n",
                recordPlayOnce ? "PASS" : "FAIL");
    std::printf("%s  sql_level relay seeds after the settle and de-dups in dB\n",
                sqlSeedsDeDups ? "PASS" : "FAIL");
    std::printf("%s  sql_level seed reads settled, no band-change transient\n",
                sqlSeedSettled ? "PASS" : "FAIL");
    std::printf("%s  m_lastTxTrx resets when TX slice is closed\n",
                txTrxResets ? "PASS" : "FAIL");
    std::printf("%s  active_slice seeds from current GUI focus (#4160)\n",
                activeSliceSeed ? "PASS" : "FAIL");
    std::printf("%s  active_slice holds trx / clears on slice removal (#4160/#4567)\n",
                activeSliceRemoval ? "PASS" : "FAIL");
    std::printf("%s  receiver numbers stable across slice recreate (#4567)\n",
                trxStableRecreate ? "PASS" : "FAIL");
    std::printf("%s  rx_enable follows slice open/close, not recreate (#6352)\n",
                rxEnableLifecycle ? "PASS" : "FAIL");
    std::printf("%s  overlapping recreates stay silent (#6352)\n",
                overlapSilent ? "PASS" : "FAIL");
    std::printf("%s  close of a slice reclaimed after reconnect is announced (#6352)\n",
                reclaimCloseAnnounced ? "PASS" : "FAIL");
    std::printf("%s  live slices keep distinct trx after reconnect (#4577)\n",
                trxDistinctReconnect ? "PASS" : "FAIL");
    std::printf("%s  held trx refuses instead of re-pointing in the settle "
                "window (#4577)\n",
                heldTrxRefuses ? "PASS" : "FAIL");
    std::printf("%s  vfo: SET confirms the frequency reached (#4500/#4493)\n",
                vfoConfirmsAccepted ? "PASS" : "FAIL");
    std::printf("%s  vfo: SET confirms the truth when the tune is refused\n",
                vfoConfirmsRefusal ? "PASS" : "FAIL");
    std::printf("%s  vfo: SET still acknowledges a no-op\n",
                vfoAcksNoOp ? "PASS" : "FAIL");
    std::printf("%s  vfo: SET on channel 0 broadcasts exactly once per move "
                "(#5086)\n",
                vfoChannelZeroOnce ? "PASS" : "FAIL");
    std::printf("%s  vfo: VFO B at VFO A without split creates no slice or "
                "route (#7071)\n",
                vfoBRestateNoSlice ? "PASS" : "FAIL");
    std::printf("%s  PTT route log shows the cache disagreeing with live TX "
                "(#4547)\n",
                routeLogStaleCache ? "PASS" : "FAIL");
    std::printf("%s  PTT route log samples the cache before the resolve "
                "(#4547)\n",
                routeLogSampleOrder ? "PASS" : "FAIL");
    std::printf("%s  PTT route log neutralises a client-supplied source "
                "(#4547)\n",
                routeLogSanitizes ? "PASS" : "FAIL");
    std::printf("%s  native 24 kHz TCI RX drops prior-rate staging (#4744, A4)\n",
                native24kPayload ? "PASS" : "FAIL");
    std::printf("%s  four pans give one TCI client four independent IQ streams\n",
                fourIqStreams ? "PASS" : "FAIL");
    std::printf("%s  receivers sharing a pan share one DAX IQ channel\n",
                sharedPanChannel ? "PASS" : "FAIL");
    std::printf("%s  an applet-owned DAX IQ channel is refused, not borrowed\n",
                borrowRefused ? "PASS" : "FAIL");
    std::printf("%s  IQ re-arms after a stop()/start() cycle\n",
                iqRearms ? "PASS" : "FAIL");
    std::printf("%s  shared IQ subscriptions are client-scoped\n",
                iqClientScoped ? "PASS" : "FAIL");
    std::printf("%s  TCI TX permission follows modes and live capabilities (#6438)\n",
                modePermission ? "PASS" : "FAIL");
    std::printf("%s  TCI TX permission is independent of TX ownership (#6438)\n",
                txPermission ? "PASS" : "FAIL");
    std::printf("%s  TX_CHRONO stall snapshot is idle before TX\n",
                chronoIdle ? "PASS" : "FAIL");
    std::printf("%s  TX_CHRONO stall counts late polls and catch-up bursts\n",
                chronoCatchUp ? "PASS" : "FAIL");
    std::printf("%s  TCI TX hands transmit dax back as found (#6538)\n",
                daxRestored ? "PASS" : "FAIL");
    std::printf("%s  TCI TX hands the engine's DAX TX mode back as found (#7737)\n",
                engineDaxRestored ? "PASS" : "FAIL");
    std::printf("%s  a TX slice mode change during a TCI over keeps its DAX TX mode (#7737)\n",
                engineDaxNewerKept ? "PASS" : "FAIL");
    std::printf("%s  init burst announces TCI protocol 2.1\n",
                initProtocol ? "PASS" : "FAIL");
    std::printf("%s  DSB maps to dsb both ways and is in modulations_list\n",
                dsbMode ? "PASS" : "FAIL");
    std::printf("%s  rx_ctun_ex drives center lock, inverted\n",
                rxCtunEx ? "PASS" : "FAIL");
    std::printf("%s  GUI split, RIT/XIT offsets and AGC reach clients\n",
                guiSplit ? "PASS" : "FAIL");
    std::printf("%s  an independent receiver's TX is not trx 0's split (#8213)\n",
                independentTx ? "PASS" : "FAIL");
    std::printf("%s  RIT/XIT offset and AGC relays seed once after a re-wire (#2824)\n",
                valueSeed ? "PASS" : "FAIL");
    std::printf("%s  tx_sensors follows tune\n",
                txSensorsNow ? "PASS" : "FAIL");
    std::printf("%s  tx_sensors follows this station's own transmission only\n",
                txSensorsOwn ? "PASS" : "FAIL");

    const bool tciSwrGated = AetherSDR::TciServerReviewTest::tciSwrIsGatedOnInstantForwardPower();
    std::printf("%s  tx_sensors SWR is gated on instant forward power and resets on un-key\n",
                tciSwrGated ? "PASS" : "FAIL");

    const bool keepAliveIdle = AetherSDR::TciServerReviewTest::keepAliveProbesAfterIdleAndAbortsAtTheWindow();
    const bool keepAliveReset = AetherSDR::TciServerReviewTest::keepAliveAnyFrameResetsTheDeadline();
    const bool keepAliveLate = AetherSDR::TciServerReviewTest::keepAliveLateProbeGetsItsPongWait();
    const bool keepAliveAbort = AetherSDR::TciServerReviewTest::keepAliveDeadlineAbortsAndReportsTheClose();
    std::printf("%s  keepalive probes after the idle interval, aborts at the window (#5985)\n",
                keepAliveIdle ? "PASS" : "FAIL");
    std::printf("%s  keepalive: a pong or any frame resets the deadline (#5985)\n",
                keepAliveReset ? "PASS" : "FAIL");
    std::printf("%s  keepalive: a late probe still gets its pong wait (#5985)\n",
                keepAliveLate ? "PASS" : "FAIL");
    std::printf("%s  keepalive deadline aborts and reports the close itself (#5985)\n",
                keepAliveAbort ? "PASS" : "FAIL");

    const bool workerStall = AetherSDR::TciServerReviewTest::workerKeepsStreamingDuringOwnerStall();
    const bool lateKeyAbort = AetherSDR::TciServerReviewTest::lateKeyIsAbortedOnModelThread();
    const bool inputFence = AetherSDR::TciServerReviewTest::ingressReleaseFencesEarlierCommands();
    const bool keyUpHeld = AetherSDR::TciServerReviewTest::keyUpDuringOwnUnkeyIsHeld();
    const bool heldDropped = AetherSDR::TciServerReviewTest::releaseDuringHeldKeyUpDropsIt();
    const bool steadyRepeat = AetherSDR::TciServerReviewTest::repeatedKeyUpInSteadyOverIsAnswered();
    const bool heldRefused = AetherSDR::TciServerReviewTest::heldKeyUpIsRefusedAfterTimeLimit();
    const bool heldDeadline = AetherSDR::TciServerReviewTest::repeatedKeyUpKeepsTheFirstDeadline();
    const bool releaseEnds = AetherSDR::TciServerReviewTest::releaseStateEndsWithTheOver();
    const bool heldDisplaces = AetherSDR::TciServerReviewTest::heldKeyUpRefusesAnotherClientsQueuedKeyUp();
    const bool heldGone = AetherSDR::TciServerReviewTest::heldKeyUpOfAGoneClientIsNotReplayed();
    const bool heldTimerScoped = AetherSDR::TciServerReviewTest::heldTimerLeavesADisplacingRequest();
    std::printf("%s  release fences queued key input without renewing it\n", inputFence ? "PASS" : "FAIL");
    std::printf("%s  worker streams and revokes TX while owner is stalled\n", workerStall ? "PASS" : "FAIL");
    std::printf("%s  late key abort runs on model owner\n", lateKeyAbort ? "PASS" : "FAIL");
    std::printf("%s  owner key-up during its own unkey is held, then replayed\n", keyUpHeld ? "PASS" : "FAIL");
    std::printf("%s  release before the unkey drops a held key-up\n", heldDropped ? "PASS" : "FAIL");
    std::printf("%s  repeated key-up in a steady over is answered keyed\n", steadyRepeat ? "PASS" : "FAIL");
    std::printf("%s  held key-up is refused when the unkey never comes\n", heldRefused ? "PASS" : "FAIL");
    std::printf("%s  a repeated key-up keeps the first hold deadline\n", heldDeadline ? "PASS" : "FAIL");
    std::printf("%s  the release state ends with the over\n", releaseEnds ? "PASS" : "FAIL");
    std::printf("%s  a held key-up refuses another client's queued key-up\n", heldDisplaces ? "PASS" : "FAIL");
    std::printf("%s  a gone client's held key-up is not replayed\n", heldGone ? "PASS" : "FAIL");
    std::printf("%s  the hold timer leaves a displacing request alone\n", heldTimerScoped ? "PASS" : "FAIL");

    // Each row below prints right after it runs, so its diagnostics sit above
    // its own PASS/FAIL line.
    const bool icomTimely = AetherSDR::TciServerReviewTest::icomReleaseHoldsUntilConfirmed();
    std::printf("%s  Icom release replays once after confirmed RX\n", icomTimely ? "PASS" : "FAIL");
    const bool icomExpired = AetherSDR::TciServerReviewTest::icomReleaseCannotReplayExpiredPress();
    std::printf("%s  Icom late RX cannot replay a timed-out press\n", icomExpired ? "PASS" : "FAIL");
    const bool icomOverdue = AetherSDR::TciServerReviewTest::icomExpiredBeforeTimerDelivery();
    std::printf("%s  late RX before timer delivery respects the second client's deadline\n", icomOverdue ? "PASS" : "FAIL");
    const bool icomCancel = AetherSDR::TciServerReviewTest::icomReleaseCancelsPendingPress();
    std::printf("%s  Icom release cancels a pending press\n", icomCancel ? "PASS" : "FAIL");
    const bool icomTeardown = AetherSDR::TciServerReviewTest::icomOwnerTeardownRefusesHeldPress();
    std::printf("%s  Icom owner teardown refuses another client's held press\n", icomTeardown ? "PASS" : "FAIL");
    const bool icomRetire = AetherSDR::TciServerReviewTest::icomExpiredHoldRetiresTheRequest();
    std::printf("%s  Icom expired hold retires the refused request\n", icomRetire ? "PASS" : "FAIL");
    const bool icomLatePress = AetherSDR::TciServerReviewTest::icomLatePressDoesNotDisplaceAHeldPress();
    std::printf("%s  Icom press after the window does not displace a held press\n", icomLatePress ? "PASS" : "FAIL");
    const bool icomOtherTrx = AetherSDR::TciServerReviewTest::icomKeyUpForAnotherReceiverRefusesBoth();
    std::printf("%s  Icom key-up for another receiver refuses both\n", icomOtherTrx ? "PASS" : "FAIL");
    const bool heldOtherTrx = AetherSDR::TciServerReviewTest::keyUpForAnotherReceiverDuringOwnUnkeyRefusesBoth();
    std::printf("%s  key-up for another receiver during the owner's unkey refuses both\n", heldOtherTrx ? "PASS" : "FAIL");
    const bool heldTeardown = AetherSDR::TciServerReviewTest::heldKeyUpIsRefusedAtTeardown();
    std::printf("%s  teardown refuses the owner's held key-up, with no replay\n", heldTeardown ? "PASS" : "FAIL");
    const bool radioDropHeld = AetherSDR::TciServerReviewTest::radioDisconnectRefusesHeldKeyUp();
    std::printf("%s  radio disconnect refuses a held key-up\n", radioDropHeld ? "PASS" : "FAIL");
    const bool radioDropSettle = AetherSDR::TciServerReviewTest::radioDisconnectEndsTheIcomSettle();
    std::printf("%s  radio disconnect ends the Icom unkey settle\n", radioDropSettle ? "PASS" : "FAIL");
    const bool radioDropUnkey = AetherSDR::TciServerReviewTest::radioDisconnectAfterSettleTimeoutReportsUnkey();
    std::printf("%s  radio disconnect after a settle timeout reports the unkey\n", radioDropUnkey ? "PASS" : "FAIL");
    const bool radioDropQueued = AetherSDR::TciServerReviewTest::radioDisconnectRefusesQueuedKeyUp();
    std::printf("%s  radio disconnect refuses a queued key-up\n", radioDropQueued ? "PASS" : "FAIL");
    const bool radioDropOwnHeld = AetherSDR::TciServerReviewTest::radioDisconnectRefusesOwnersHeldKeyUp();
    std::printf("%s  radio disconnect refuses the owner's held key-up at the receive edge\n", radioDropOwnHeld ? "PASS" : "FAIL");
    const bool radioDropCancel = AetherSDR::TciServerReviewTest::radioDisconnectRefusesKeyUpQueuedBehindCancel();
    std::printf("%s  radio disconnect refuses a key-up queued behind a cancel\n", radioDropCancel ? "PASS" : "FAIL");
    const bool radioDropUnconfirmed = AetherSDR::TciServerReviewTest::radioDisconnectAnswersUnconfirmedKeyUp();
    std::printf("%s  radio disconnect answers an unconfirmed key-up\n", radioDropUnconfirmed ? "PASS" : "FAIL");

    return keepAliveIdle && keepAliveReset && keepAliveLate && keepAliveAbort
        && workerStall && lateKeyAbort && inputFence && validProfile
        && icomTimely && icomExpired && icomOverdue && icomCancel && icomTeardown
        && icomRetire && icomLatePress && icomOtherTrx && heldOtherTrx && heldTeardown
        && radioDropHeld && radioDropSettle && radioDropUnkey && radioDropQueued
        && radioDropOwnHeld && radioDropCancel && radioDropUnconfirmed
        && keyUpHeld && heldDropped && steadyRepeat && heldRefused
        && heldDeadline && releaseEnds && heldDisplaces && heldGone
        && heldTimerScoped && freeDvModeAliases
        && deferredAbort && unownedAudioRefused && rad2ClientAudio && observableFailure
        && payloadFreeDisconnect && outboundTextAccounting && pttBindsReceiver
        && pttUsesStableMap && ownershipJoin
        && powerRateLimits && trxCacheHolds && cacheResets && flagSeedsDeDups
        && flagSeedSettled && recordPlayOnce && sqlSeedsDeDups && sqlSeedSettled && txTrxResets
        && activeSliceSeed && activeSliceRemoval && trxStableRecreate
        && rxEnableLifecycle && overlapSilent && reclaimCloseAnnounced
        && trxDistinctReconnect && heldTrxRefuses
        && vfoConfirmsAccepted && vfoConfirmsRefusal && vfoAcksNoOp
        && vfoChannelZeroOnce && vfoBRestateNoSlice
        && routeLogStaleCache && routeLogSampleOrder && routeLogSanitizes
        && native24kPayload && fourIqStreams && sharedPanChannel
        && borrowRefused && iqRearms && iqClientScoped && txPermission && modePermission
        && chronoIdle && chronoCatchUp && daxRestored && engineDaxRestored && engineDaxNewerKept && initProtocol
        && dsbMode && rxCtunEx && guiSplit && independentTx && valueSeed && txSensorsNow && txSensorsOwn && tciSwrGated
        ? 0 : 1;
}
