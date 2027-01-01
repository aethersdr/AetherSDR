#include "FlexCommandTestSupport.h"
// Inject production command sinks and socket state; no descriptors or peers.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexSessionControls.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/flex/RadioConnection.h"
#include "core/backends/flex/WanConnection.h"
#include "core/backends/sim/SimBackend.h"
#include "models/RadioModel.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QSemaphore>
#include <QThread>
#include <QSignalSpy>
#include <QTimer>
#include <QtTest>
#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

using namespace AetherSDR;
namespace AetherSDR {
class FlexReceiveDataTestAccess {
public:
    static void udp(FlexBackend& backend)
    {
        backend.m_receiveTelemetry.firstPacketSeen = true;
        backend.m_receiveTelemetry.packets += 100;
    }
    static void firstPacket(FlexBackend& backend, bool seen) { backend.panStream()->m_hasReceivedPacket = seen; }
    static void wan(FlexBackend& backend) { backend.m_wanMode = true; }
};
class SessionControlTestAccess {
public:
    static void begin(RadioModel& model, FlexBackend& backend)
    {
        FlexCommandTestAccess::inject(model, backend.connection());
        beginProduction(model, backend);
    }
    // A live session on the model's own, fully wired backend. Nothing is sent.
    static void beginProduction(RadioModel& model, FlexBackend& backend)
    {
        model.m_panStream = backend.panStream();
        FlexCommandTestAccess::wire(model)->m_state.store(ConnectionState::Connected);
        FlexCommandTestAccess::wire(model)->m_handle.store(7);
        model.m_sessionCommands = SessionCommandGuard::create();
        FlexCommandTestAccess::establish(model);
    }
    static ReceiveDispatch request(RadioModel& model, const SessionControlRequest& request,
                                   const SessionControlCompletion& completion = {})
    { return model.requestSessionControl(request, completion); }
    static void retire(RadioModel& model) { model.resetSessionControls(); }
    static void requestInfo(RadioModel& model) { model.requestRadioInfo(); }
    static void registerClient(RadioModel& model, const QString& id) { model.registerAsGuiClient(id); }
    static void setup(RadioModel& model, const RadioSetupRequest& request) { model.requestStartupSetup(request); }
    static void subscribeDvk(RadioModel& model) { model.subscribeDvk(); }
    static void disconnectClients(RadioModel& model, const QList<quint32>& handles, std::function<void()> done)
    { model.disconnectClientHandlesThen(handles, std::move(done)); }
    static int pending(const RadioModel& model) { return model.m_sessionCancellations.size(); }
    static bool expire(RadioModel& model)
    {
        for (QTimer* timer : model.findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (timer->isActive() && timer->isSingleShot() && timer->interval() == 30000
                && timer->objectName() != QLatin1String("sessionReplyExpiry")) {
                return QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection);
            }
        }
        return false;
    }
    static bool pingActive(const RadioModel& model) { return model.m_pingTimer.isActive(); }
    static void ntpListState(RadioModel& model, RadioModel::NtpListState state) { model.m_ntpListState = state; }
    static void startMonitor(RadioModel& model) { model.startNetworkMonitor(); }
    static bool pingTick(RadioModel& model, bool poor)
    {
        if (poor) { model.m_netState = RadioModel::NetState::Poor; }
        return QMetaObject::invokeMethod(&model.m_pingTimer, "timeout", Qt::DirectConnection);
    }
    static void observeClient(RadioModel& model)
    { model.m_lastMultiFlexClientConnectMs = QDateTime::currentMSecsSinceEpoch(); }
    static qint64 graceUntil(const RadioModel& model) { return model.m_multiFlexPingGraceUntilMs; }
    static void changeTransport(RadioModel& model) { ++FlexCommandTestAccess::wire(model)->m_sessionGeneration; }
    static SessionCommandGuard sessionRequest(RadioModel& model) { return model.m_sessionCommands.request(); }
    static quint32 send(RadioModel& model, const QString& command, const SessionCommandGuard& guard)
    {
        FlexCommandSession::Options options;
        options.guard = guard; options.guarded = true;
        return FlexCommandTestAccess::send(model, command, {}, options);
    }
    static bool transfer(RadioModel& model, const FileTransferGuard& guard)
    {
        auto* backend = static_cast<FlexBackend*>(model.backend());
        FlexCommandTestAccess::bind(model, *backend);
        return backend->requestFileTransfer({FileTransferPurpose::ProfileExport, 0, {}, 0}, {}, guard,
            [] { return true; }) == ReceiveDispatch::Dispatched;
    }
    static void closeTransport(RadioModel& model, ConnectionState state)
    {
        FlexCommandTestAccess::wire(model)->m_state.store(state);
        ++FlexCommandTestAccess::wire(model)->m_sessionGeneration;
    }
    static bool reconnectActive(const RadioModel& model) { return model.m_reconnectTimer.isActive(); }
    static bool registered(const RadioModel& model)
    { return model.m_guiClientRegistrationState.phase() == GuiClientRegistrationState::Phase::Registered; }
    static void installWriter(RadioConnection& connection, std::function<void(quint32, const QString&)> writer)
    {
        connection.m_state.store(ConnectionState::Connected);
        connection.m_commandSinkForTest = std::move(writer);
    }
    static void replaceTransport(RadioConnection& connection) { ++connection.m_sessionGeneration; }
    static void prepareWan(WanConnection& connection) { FlexCommandTestAccess::prepareWan(connection); }
    static void replaceWan(WanConnection& connection) { ++connection.m_sessionGeneration; }
};
}

class RecordingSessionBackend final : public InertSessionBackend<FlexBackend> {
public:
    struct Command { QString text; SessionCommandGuard guard; RadioControlCompletion reply; };
    std::vector<Command> commands;
    QStringList setupCommands;
    std::function<void(const QString&)> onCommand;
    bool accept{true};
    bool isConnected() const override { return wire && wire->isConnected(); }
    bool acceptsClosedRegistration(quint64 epoch) const override
    {
        return wire && epoch == wire->commandSessionGeneration()
            && (wire->state() == ConnectionState::Disconnected || wire->state() == ConnectionState::Error);
    }
    QList<bool> binds;
    bool bindSucceeds{true};
    bool rebindSucceeds{true};
    bool wan{false};
    ReceiveTransportResult startReceiveTransport(bool retry) override
    {
        binds.append(retry);
        if (!bindSucceeds || (retry && !rebindSucceeds)) { return {}; }
        if (wan) { return {true, 49152, ReceiveTransportResult::Transport::Wan}; }
        return {true, quint16(retry ? 49153 : 49152), ReceiveTransportResult::Transport::Lan};
    }
    RadioControlCompletion lastReply(const QString& text) const
    {
        for (auto it = commands.crbegin(); it != commands.crend(); ++it) {
            if (it->text == text) { return it->reply; }
        }
        return {};
    }
    int count(const QString& text) const
    {
        return int(std::count_if(commands.begin(), commands.end(),
            [&text](const Command& command) { return command.text == text; }));
    }
    RecordingSessionBackend()
    {
        setSessionCommandSinkForTest([this](const QString& text, const SessionCommandGuard& guard,
                                     const RadioControlCompletion& reply) {
            commands.push_back({text, guard, reply});
            if (onCommand) { onCommand(text); }
            return accept;
        });
        setSetupCommandSinkForTest([this](const QString& text, const RadioSetupCompletion&) {
            setupCommands.append(text);
            return true;
        });
    }
};

class SessionControlTest : public QObject {
    Q_OBJECT
    static RecordingSessionBackend* install(RadioModel& model)
    {
        auto backend = std::make_unique<RecordingSessionBackend>();
        RecordingSessionBackend* result = backend.get();
        model.setBackendForTest(std::move(backend), QStringLiteral("flex"));
        SessionControlTestAccess::begin(model, *result);
        return result;
    }
private slots:
    void encodingAndInputBounds()
    {
        using Field = SessionControlField;
        struct Case { SessionControlRequest request; QString expected; };
        const std::vector<Case> cases{
            {{Field::IdentifyProgram}, "client program AetherSDR"},
            {{Field::LowBandwidth}, "client low_bw_connect"},
            {{Field::RegisterGui}, "client gui"},
            {{Field::RegisterGui, "test-client"}, "client gui test-client"},
            {{Field::ReducedBandwidthDax}, "client set send_reduced_bw_dax=1"},
            {SessionControlRequest::udpPort(4991), "client udpport 4991"},
            {{Field::ClientIp}, "client ip"}, {{Field::RadioInfo}, "info"},
            {{Field::MicrophoneInputs}, "mic list"}, {{Field::SliceInventory}, "slice list"},
            {{Field::Keepalive}, "keepalive enable"}, {{Field::Ping}, "ping"},
            {SessionControlRequest::disconnectClient(0xab), "client disconnect 0xab"}
        };
        for (const Case& item : cases) { QCOMPARE(FlexSessionControls::encode(item.request), item.expected); }
        const QStringList topics = QStringLiteral("slice pan tx atu amplifier meter audio gps apd client xvtr tnf memories cwx dax daxiq radio codec dvk navtex usb_cable spot waveform license").split(' ');
        QCOMPARE(topics.size(), static_cast<qsizetype>(SessionTopic::Count));
        for (int i = 0; i < topics.size(); ++i) {
            QCOMPARE(FlexSessionControls::encode(SessionControlRequest::subscription(static_cast<SessionTopic>(i))),
                     QStringLiteral("sub %1 all").arg(topics[i]));
        }
        for (const SessionControlRequest& request : std::vector<SessionControlRequest>{
            {Field::Count}, {static_cast<Field>(-1)}, {Field::UdpPort, {}, 65536},
            SessionControlRequest::udpPort(0), SessionControlRequest::disconnectClient(0),
            {Field::RegisterGui, "name\nclient disconnect"}, {Field::RegisterGui, "bad|id"},
            {Field::RegisterGui, QString(129, 'a')}, {Field::Ping, "extra"},
            SessionControlRequest::subscription(SessionTopic::Count)}) {
            QVERIFY(FlexSessionControls::encode(request).isEmpty());
        }
    }
    void typedReplies()
    {
        using Field = SessionControlField;
        const auto decode = [](Field field, const QString& body) {
            return FlexSessionControls::decode(field, {RadioControlReply::Kind::Accepted, 0, body});
        };
        const SessionControlReply empty = decode(Field::SliceInventory, {});
        QVERIFY(empty.accepted()); QVERIFY(empty.slices.isEmpty());
        QCOMPARE(decode(Field::SliceInventory, "0 3 12").slices, QList<int>({0, 3, 12}));
        for (const QString& bad : {"0 nope", "-1", "0 0", "2147483648", "0\n1"}) {
            QVERIFY(!decode(Field::SliceInventory, bad).accepted());
        }
        QCOMPARE(decode(Field::MicrophoneInputs, "MIC,BAL,LINE,ACC").microphones,
                 QStringList({"MIC", "BAL", "LINE", "ACC"}));
        QVERIFY(!decode(Field::RadioInfo, QString(65537, 'x')).accepted());
        const SessionControlReply info = decode(Field::RadioInfo,
            "model=FLEX-6700,chassis_serial=ABC,software_ver=4.3.16,callsign=K1ABC,iaru_region=2,unknown=new,ip=bad");
        QVERIFY(info.accepted()); QVERIFY(info.info);
        QCOMPARE(*info.info->radio.model, QString("FLEX-6700"));
        QCOMPARE(*info.info->chassisSerial, QString("ABC"));
        QCOMPARE(*info.info->radio.iaruRegion, 2);
        QVERIFY(!info.info->radio.ip); QVERIFY(!info.info->radio.nickname);
        const SessionControlReply refused = FlexSessionControls::decode(Field::RegisterGui,
            {RadioControlReply::Kind::Refused, 42, "all slots occupied"});
        QVERIFY(!refused.accepted()); QCOMPARE(refused.result.message, QString("all slots occupied"));
    }
    void terminalWriterRejectsReplacedTransport()
    {
        RadioConnection connection;
        int writes = 0;
        SessionControlTestAccess::installWriter(connection, [&](quint32, const QString&) { ++writes; });
        const SessionCommandGuard session = SessionCommandGuard::create();
        const SessionCommandGuard request = session.request();
        const quint64 generation = connection.commandSessionGeneration();
        QVERIFY(connection.writeSessionCommand(1, "ping", generation, request));
        QCOMPARE(writes, 1);
        SessionControlTestAccess::replaceTransport(connection);
        QVERIFY(!connection.writeSessionCommand(2, "client disconnect 0x8", generation, request));
        QCOMPARE(writes, 1);
        request.cancel();
        QVERIFY(!connection.writeSessionCommand(3, "ping", connection.commandSessionGeneration(), request));
        const SessionCommandGuard another = session.request();
        session.retireSession();
        QVERIFY(!another.current());
        QVERIFY(!connection.writeSessionCommand(4, "ping", connection.commandSessionGeneration(), another));
        QCOMPARE(writes, 1);
    }
    // A guarded sendCmd() reaches the wire through the session writer, so a
    // transport replaced before the queued write refuses it.
    void guardedSendUsesSessionWriter()
    {
        for (bool replace : {false, true}) {
            RadioModel model;
            RecordingSessionBackend* backend = install(model);
            RadioConnection* connection = backend->connection();
            std::atomic<int> writes{0};
            SessionControlTestAccess::installWriter(*connection, [&writes](quint32, const QString&) { ++writes; });
            QSemaphore hold;
            QMetaObject::invokeMethod(connection, [&hold] { hold.acquire(); });
            QVERIFY(SessionControlTestAccess::send(model, QStringLiteral("ping"),
                                                   SessionControlTestAccess::sessionRequest(model)) != 0);
            if (replace) { SessionControlTestAccess::changeTransport(model); }
            hold.release();
            QMetaObject::invokeMethod(connection, [] {}, Qt::BlockingQueuedConnection);
            QCOMPARE(writes.load(), replace ? 0 : 1);
        }
    }
    // A transfer write rechecks its transfer guard and transport on the
    // connection thread: cancelled, expired or replaced after dispatch, it
    // never reaches the wire.
    void transferWriteRechecksGuardAndTransport()
    {
        enum class Change { None, Cancel, Expire, Replace };
        for (Change change : {Change::None, Change::Cancel, Change::Expire, Change::Replace}) {
            RadioModel model;
            RecordingSessionBackend* backend = install(model);
            RadioConnection* connection = backend->connection();
            std::atomic<int> writes{0};
            SessionControlTestAccess::installWriter(*connection, [&writes](quint32, const QString&) { ++writes; });
            const FileTransferGuard guard(change == Change::Expire ? 50 : 30000);
            QSemaphore hold;
            QMetaObject::invokeMethod(connection, [&hold] { hold.acquire(); });
            QVERIFY(SessionControlTestAccess::transfer(model, guard));
            if (change == Change::Cancel) { guard.cancel(); }
            if (change == Change::Expire) { QThread::msleep(80); }
            if (change == Change::Replace) { SessionControlTestAccess::changeTransport(model); }
            hold.release();
            QMetaObject::invokeMethod(connection, [] {}, Qt::BlockingQueuedConnection);
            QCOMPARE(writes.load(), change == Change::None ? 1 : 0);
        }
    }
    // All backend reply entries now have bounded lifetimes, including setup.
    void everyCommandReplyExpires()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        SessionControlTestAccess::installWriter(*backend->connection(), [](quint32, const QString&) {});
        int answered = 0;
        for (const QString& text : {QStringLiteral("radio set foo=1"), QStringLiteral("ping")}) {
            QVERIFY(FlexCommandTestAccess::send(model, text, [&answered](int code, const QString&) {
                QVERIFY(code != 0);
                ++answered;
            }) != 0);
        }
        QMetaObject::invokeMethod(backend->connection(), [] {}, Qt::BlockingQueuedConnection);
        QCoreApplication::sendPostedEvents();
        FlexCommandTestAccess::expireAll(FlexCommandTestAccess::session(model));
        QCOMPARE(answered, 2);
        QCOMPARE(FlexCommandTestAccess::pending(model), 0);
    }
    void wanRejectsCancelledAndReplacedSession()
    {
        WanConnection connection;
        SessionControlTestAccess::prepareWan(connection);
        const quint64 generation = connection.commandSessionGeneration();
        const SessionCommandGuard guard = SessionCommandGuard::create();
        SessionControlTestAccess::replaceWan(connection);
        QCOMPARE(connection.sendSessionCommand("client disconnect 0x8", generation, guard), quint32(0));
        guard.retireSession();
        QCOMPARE(connection.sendSessionCommand("ping", connection.commandSessionGeneration(), guard), quint32(0));
    }
    void lateRadioIdentityPublishesIqRatesOnce()
    {
        QList<QList<int>> announced;
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        backend->setModelProvider([&model] { return model.model(); });
        QVERIFY(model.backendCapabilities().daxIqSampleRates.isEmpty());
        connect(&model, &RadioModel::capabilitiesChanged, &model,
                [&announced](bool connected, const RadioCapabilities& caps) {
            if (connected) { announced.append(caps.daxIqSampleRates); }
        });
        for (int attempt = 0; attempt < 2; ++attempt) {
            SessionControlTestAccess::requestInfo(model);
            QCOMPARE(backend->commands.size(), size_t(attempt + 1));
            const auto reply = backend->commands.back().reply;
            reply({RadioControlReply::Kind::Accepted, 0, "model=FLEX-6700"});
            QCOMPARE(model.model(), QStringLiteral("FLEX-6700"));
            QCOMPARE(model.backendCapabilities().daxIqSampleRates, QList<int>({24000, 48000, 96000, 192000}));
            QCOMPARE(announced.size(), 1);
            QCOMPARE(announced.first(), model.backendCapabilities().daxIqSampleRates);
        }
        SessionControlTestAccess::requestInfo(model);
        QCOMPARE(backend->commands.size(), size_t(3));
        const auto staleReply = backend->commands.back().reply;
        SessionControlTestAccess::changeTransport(model);
        staleReply({RadioControlReply::Kind::Accepted, 0, "model=FLEX-6400"});
        QCOMPARE(model.model(), QStringLiteral("FLEX-6700"));
        QCOMPARE(announced.size(), 1);
    }
    void repliesCompleteOnceAndCannotCrossReconnect()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        int replies = 0;
        RadioControlReply::Kind kind = RadioControlReply::Kind::Accepted;
        SessionControlTestAccess::request(model, {SessionControlField::RadioInfo}, [&](const SessionControlReply& reply) {
            ++replies; kind = reply.result.kind;
        });
        const auto reply = backend->commands.back().reply;
        SessionControlTestAccess::changeTransport(model);
        reply({RadioControlReply::Kind::Accepted, 0, "model=FLEX-6700"});
        QCOMPARE(replies, 1); QCOMPARE(kind, RadioControlReply::Kind::Cancelled);
        reply({RadioControlReply::Kind::Accepted, 0, "model=FLEX-6700"});
        QCOMPARE(replies, 1); QCOMPARE(SessionControlTestAccess::pending(model), 0);
        SessionControlTestAccess::begin(model, *backend);
        SessionControlTestAccess::request(model, {SessionControlField::RadioInfo}, [&](const SessionControlReply& reply) {
            ++replies; kind = reply.result.kind;
        });
        const SessionCommandGuard outstanding = backend->commands.back().guard;
        SessionControlTestAccess::retire(model);
        QCOMPARE(replies, 2); QCOMPARE(kind, RadioControlReply::Kind::Cancelled);
        QVERIFY(!outstanding.current());
    }
    void disconnectSequenceAndRetirement()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        int completed = 0;
        SessionControlTestAccess::disconnectClients(model, {0, 7, 8, 8, 9}, [&] { ++completed; });
        QCOMPARE(backend->commands.size(), size_t(1));
        QCOMPARE(backend->commands[0].text, QString("client disconnect 0x8"));
        const auto first = backend->commands[0].reply;
        first({RadioControlReply::Kind::Accepted, 0, {}});
        QCOMPARE(backend->commands.size(), size_t(2));
        QCOMPARE(backend->commands[1].text, QString("client disconnect 0x9"));
        const auto second = backend->commands[1].reply;
        second({RadioControlReply::Kind::Accepted, 0, {}});
        SessionControlTestAccess::retire(model);
        SessionControlTestAccess::begin(model, *backend);
        QTest::qWait(300);
        QCOMPARE(completed, 0);
        QCOMPARE(backend->commands.size(), size_t(2));
    }
    void unansweredRequestCompletesOnce()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        int replies = 0;
        SessionControlTestAccess::request(model, {SessionControlField::SliceInventory}, [&](const SessionControlReply& reply) {
            ++replies;
            QCOMPARE(reply.result.kind, RadioControlReply::Kind::Failed);
            QVERIFY(!reply.accepted());
        });
        const auto lateReply = backend->commands.back().reply;
        const SessionCommandGuard guard = backend->commands.back().guard;
        QVERIFY(SessionControlTestAccess::expire(model));
        QCOMPARE(replies, 1);
        QCOMPARE(SessionControlTestAccess::pending(model), 0);
        QVERIFY(!guard.current());
        lateReply({RadioControlReply::Kind::Accepted, 0, {}});
        QCOMPARE(replies, 1);
    }
    void failedDisconnectCannotStrandInitialization()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        QSignalSpy errors(&model, &RadioModel::connectionError);
        int continued = 0;
        SessionControlTestAccess::disconnectClients(model, {8, 9}, [&] { ++continued; });
        const auto lateReply = backend->commands.back().reply;
        QVERIFY(SessionControlTestAccess::expire(model));
        QCOMPARE(errors.size(), 1);
        QCOMPARE(continued, 0);
        lateReply({RadioControlReply::Kind::Accepted, 0, {}});
        QCOMPARE(backend->commands.size(), size_t(1));
    }
    // A disconnect the session cannot dispatch while still current is a
    // failure too, not a silent end to the bootstrap chain.
    void undispatchedDisconnectFailsLoudly()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        backend->accept = false;
        QSignalSpy errors(&model, &RadioModel::connectionError);
        int continued = 0;
        SessionControlTestAccess::disconnectClients(model, {8}, [&] { ++continued; });
        QCOMPARE(errors.size(), 1);
        QCOMPARE(continued, 0);
    }
    void flowingUdpCannotAcknowledgeControlPings()
    {
        for (bool poor : {false, true}) {
            RadioModel model;
            RecordingSessionBackend* backend = install(model);
            SessionControlTestAccess::startMonitor(model);
            const int threshold = poor ? 15 : 5;
            for (int tick = 1; tick <= threshold; ++tick) {
                FlexReceiveDataTestAccess::udp(*backend);
                QVERIFY(model.firstUdpPacketSeen());
                QVERIFY(SessionControlTestAccess::pingTick(model, poor));
                QCOMPARE(SessionControlTestAccess::pingActive(model), tick < threshold);
            }
            QCOMPARE(backend->count("ping"), threshold - 1);
        }
    }
    void multiFlexGraceProtectsControlMonitor()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        SessionControlTestAccess::startMonitor(model);
        for (int tick = 0; tick < 4; ++tick) {
            QVERIFY(SessionControlTestAccess::pingTick(model, false));
        }
        SessionControlTestAccess::observeClient(model);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(SessionControlTestAccess::pingTick(model, false));
        const qint64 grace = SessionControlTestAccess::graceUntil(model);
        QVERIFY(grace >= now + 5000 && grace <= QDateTime::currentMSecsSinceEpoch() + 5000);
        QVERIFY(SessionControlTestAccess::pingTick(model, false));
        QCOMPARE(SessionControlTestAccess::graceUntil(model), grace);
        QVERIFY(SessionControlTestAccess::pingActive(model));
        QCOMPARE(backend->count("ping"), 6);
    }
    // A radio on 4.3.16 can answer nothing for 40 s after the NTP list request
    // (#8174). Only that wait holds the disconnect off.
    void ntpListWaitHoldsPingDisconnect()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        SessionControlTestAccess::startMonitor(model);
        SessionControlTestAccess::ntpListState(model, RadioModel::NtpListState::Waiting);
        for (int tick = 0; tick < 45; ++tick) {
            QVERIFY(SessionControlTestAccess::pingTick(model, false));
        }
        QVERIFY(SessionControlTestAccess::pingActive(model));
        QCOMPARE(backend->count("ping"), 45);
        SessionControlTestAccess::ntpListState(model, RadioModel::NtpListState::Failed);
        QVERIFY(SessionControlTestAccess::pingTick(model, false));
        QVERIFY(!SessionControlTestAccess::pingActive(model));
    }
    void reentrantMonitorCannotStartOldTimer()
    {
        RadioModel model;
        install(model);
        connect(&model, &RadioModel::adaptiveThrottleChanged, &model,
                [&] { SessionControlTestAccess::retire(model); });
        SessionControlTestAccess::startMonitor(model);
        QVERIFY(!SessionControlTestAccess::pingActive(model));
    }
    // A ping sample on a live session counts only while the monitor runs. A
    // late one after the monitor stopped cannot mark the connection alive.
    void pingSampleNeedsRunningMonitor()
    {
        // The production backend: setBackendForTest() does not wire the
        // backend's session signals. The monitor sends nothing until it ticks.
        RadioModel model;
        auto* backend = static_cast<FlexBackend*>(model.backend());
        SessionControlTestAccess::beginProduction(model, *backend);
        QSignalSpy beats(&model, &RadioModel::pingReceived);
        QVERIFY(!SessionControlTestAccess::pingActive(model));
        emit backend->connectionPingMeasured(42);
        QCOMPARE(beats.size(), 0);
        QCOMPARE(model.lastPingRtt(), 0);
        SessionControlTestAccess::startMonitor(model);
        QVERIFY(SessionControlTestAccess::pingActive(model));
        emit backend->connectionPingMeasured(42);
        QCOMPARE(beats.size(), 1);
        QCOMPARE(model.lastPingRtt(), 42);
    }
    void registrationOrderAndSubscriptionBatch()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        AppSettings::instance().setValue("LowBandwidthConnect", "True");
        QSignalSpy enumeration(&model, &RadioModel::sliceConnectEnumerationStarted);
        SessionControlTestAccess::registerClient(model, "test-client");
        QCOMPARE(backend->commands.size(), size_t(3));
        QCOMPARE(backend->commands[0].text, QString("client program AetherSDR"));
        QCOMPARE(backend->commands[1].text, QString("client low_bw_connect"));
        QCOMPARE(backend->commands[2].text, QString("client gui test-client"));
        QCOMPARE(enumeration.size(), 1);
        // Stop before datagram setup; no test opens a radio transport.
        backend->onCommand = [&](const QString& text) {
            if (text == "mic list") { SessionControlTestAccess::retire(model); }
        };
        const auto registered = backend->commands[2].reply;
        registered({RadioControlReply::Kind::Accepted, 0, {}});
        QVERIFY(SessionControlTestAccess::registered(model));
        QStringList subscriptions;
        for (const auto& command : backend->commands) {
            if (command.text.startsWith("sub ")) {
                subscriptions.append(command.text);
                QVERIFY(!command.reply); // no per-topic acknowledgement wait
            }
        }
        QCOMPARE(subscriptions, QStringList({"sub slice all", "sub pan all", "sub tx all", "sub atu all",
            "sub amplifier all", "sub meter all", "sub audio all", "sub gps all", "sub apd all",
            "sub client all", "sub xvtr all"}));
        AppSettings::instance().setValue("LowBandwidthConnect", "False");
    }
    void receiveRegistrationWaitsForRetry_data()
    {
        QTest::addColumn<QString>("outcome");
        for (const char* outcome : {"accepted", "refused", "expired", "retired", "bind-failed", "legacy"}) {
            QTest::newRow(outcome) << QString::fromLatin1(outcome);
        }
    }
    void receiveRegistrationWaitsForRetry()
    {
        using Kind = RadioControlReply::Kind;
        QFETCH(QString, outcome);
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        QSignalSpy errors(&model, &RadioModel::connectionError);
        backend->rebindSucceeds = outcome != "bind-failed";
        SessionControlTestAccess::registerClient(model, "test-client");
        const auto gui = backend->lastReply("client gui test-client");
        QVERIFY(gui);
        gui({Kind::Accepted, 0, {}});
        const auto first = backend->lastReply("client udpport 49152");
        QVERIFY(first);
        QCOMPARE(backend->count("sub radio all"), 1);
        if (outcome == "legacy") {
            first({Kind::Refused, 42, "Port/IP pair already in use"});
        } else {
            first({Kind::Refused, 0x500000A9, {}});
        }
        first({Kind::Accepted, 0, {}});
        QCOMPARE(backend->binds, QList<bool>({false, true}));
        QCOMPARE(backend->count("info"), 0);
        QCOMPARE(backend->count("slice list"), 0);
        if (outcome == "bind-failed") {
            QCOMPARE(errors.size(), 1);
            QCOMPARE(backend->count("client udpport 49153"), 0);
            return;
        }
        const auto retry = backend->lastReply("client udpport 49153");
        QVERIFY(retry);
        if (outcome == "retired") { SessionControlTestAccess::retire(model); }
        if (outcome == "refused") { retry({Kind::Refused, 0x500000A9, {}}); }
        else if (outcome == "expired") { retry({Kind::Failed, -1, "Timeout"}); }
        else { retry({Kind::Accepted, 0, {}}); }
        retry({Kind::Accepted, 0, {}});
        const int expected = outcome == "accepted" || outcome == "legacy" ? 1 : 0;
        QCOMPARE(backend->count("info"), expected);
        QCOMPARE(backend->count("slice list"), expected);
        QCOMPARE(backend->binds.size(), 2);
        QCOMPARE(errors.size(), outcome == "refused" || outcome == "expired" ? 1 : 0);
    }

    // The connect enumeration window stays open while the listed slices have no
    // status yet (#5281); otherwise the slice list reply closes it.
    void sliceListReplyClosesEnumeration_data()
    {
        QTest::addColumn<bool>("accepted");
        QTest::addColumn<QString>("body");
        QTest::addColumn<bool>("deferred");
        QTest::newRow("statuses still in flight") << true << "0 1" << true;
        QTest::newRow("radio has no slices") << true << "" << false;
        QTest::newRow("slice list refused") << false << "" << false;
    }
    void sliceListReplyClosesEnumeration()
    {
        using Kind = RadioControlReply::Kind;
        QFETCH(bool, accepted);
        QFETCH(QString, body);
        QFETCH(bool, deferred);
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        QSignalSpy finished(&model, &RadioModel::sliceConnectEnumerationFinished);
        SessionControlTestAccess::registerClient(model, "test-client");
        backend->lastReply("client gui test-client")({Kind::Accepted, 0, {}});
        backend->lastReply("client udpport 49152")({Kind::Accepted, 0, {}});
        const auto list = backend->lastReply("slice list");
        QVERIFY(list);
        QCOMPARE(finished.size(), 0);
        list({accepted ? Kind::Accepted : Kind::Refused, accepted ? 0 : 42, body});
        QCOMPARE(finished.size(), deferred ? 0 : 1);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 2000);
    }

    // A first `client udpport` that expires (Failed) or is never sent
    // (Cancelled) ends a LAN connection. SmartLink registers through
    // udp_register and FlexLib sends no client udpport there, so WAN tolerates
    // either and continues to radio info and the slice list.
    void firstReceiveRegistrationWithoutAnswer_data()
    {
        QTest::addColumn<bool>("wan");
        QTest::addColumn<bool>("dispatched");
        QTest::newRow("LAN failed") << false << true;
        QTest::newRow("LAN cancelled") << false << false;
        QTest::newRow("WAN failed") << true << true;
        QTest::newRow("WAN cancelled") << true << false;
    }
    void firstReceiveRegistrationWithoutAnswer()
    {
        using Kind = RadioControlReply::Kind;
        QFETCH(bool, wan);
        QFETCH(bool, dispatched);
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        QSignalSpy errors(&model, &RadioModel::connectionError);
        if (wan) {
            backend->wan = true;
            FlexReceiveDataTestAccess::wan(*backend);
        }
        // Cancelled: the sink refuses only the registration write, so the
        // backend answers it with "Registration was not dispatched."
        backend->onCommand = [backend, dispatched](const QString& command) {
            backend->accept = dispatched || command != "client udpport 49152";
        };
        SessionControlTestAccess::registerClient(model, "test-client");
        const auto gui = backend->lastReply("client gui test-client");
        QVERIFY(gui);
        gui({Kind::Accepted, 0, {}});
        QCOMPARE(backend->count("client udpport 49152"), 1);
        if (dispatched) {
            const auto first = backend->lastReply("client udpport 49152");
            QVERIFY(first);
            first({Kind::Failed, -1, "Timeout"});
        }
        QCOMPARE(backend->binds, QList<bool>({false}));
        QCOMPARE(backend->count("info"), wan ? 1 : 0);
        QCOMPARE(backend->count("slice list"), wan ? 1 : 0);
        QCOMPARE(errors.size(), wan ? 0 : 1);
        if (!wan) {
            QVERIFY(errors.first().first().toString().contains("UDP port registration failed on port 49152"));
        }
    }

    void synchronousReceiveRegistration()
    {
        using Kind = RadioControlReply::Kind;
        for (const QString& mode : {QStringLiteral("bind-failed"), QStringLiteral("retry"),
                                    QStringLiteral("compatibility"), QStringLiteral("wan")}) {
            RadioModel model;
            RecordingSessionBackend* backend = install(model);
            QSignalSpy errors(&model, &RadioModel::connectionError);
            backend->bindSucceeds = mode != "bind-failed";
            if (mode == "wan") {
                backend->wan = true;
                FlexReceiveDataTestAccess::wan(*backend);
            }
            backend->onCommand = [backend, mode](const QString& command) {
                if (command == "client udpport 49152") {
                    const auto reply = backend->lastReply(command);
                    reply({Kind::Refused, mode == "compatibility" ? 0x50001000 : 0x500000A9, {}});
                } else if (command == "client udpport 49153") {
                    const auto reply = backend->lastReply(command);
                    reply({Kind::Accepted, 0, {}});
                }
            };
            SessionControlTestAccess::registerClient(model, "test-client");
            const auto gui = backend->lastReply("client gui test-client");
            QVERIFY(gui);
            gui({Kind::Accepted, 0, {}});
            const int expected = mode == "bind-failed" ? 0 : 1;
            QCOMPARE(backend->binds.size(), mode == "retry" ? 2 : 1);
            QCOMPARE(backend->count("info"), expected);
            QCOMPARE(backend->count("slice list"), expected);
            QCOMPARE(backend->count("sub radio all"), expected);
            QCOMPARE(errors.size(), 1 - expected);
        }
    }

    void receiveWatchdogUsesCurrentBinding()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        QSignalSpy missing(backend, &IRadioBackend::receiveDataMissing);
        const SessionCommandGuard guard = SessionCommandGuard::create();
        const auto bind = [&]() -> QTimer* {
            backend->registerReceiveTransport(guard, [](const RadioControlReply&) {});
            const auto reply = backend->lastReply("client udpport 49152");
            if (!reply) { return nullptr; }
            reply({RadioControlReply::Kind::Accepted, 0, {}});
            QTimer* newest = nullptr;
            for (QTimer* timer : backend->findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) {
                if (timer->interval() == 10000 && timer->isSingleShot()) { newest = timer; }
            }
            return newest;
        };
        const auto fire = [](QTimer* timer) {
            timer->stop();
            return QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection);
        };
        QTimer* old = bind();
        QTimer* live = bind();
        QVERIFY(old && live && old != live);
        QCOMPARE(live->timerType(), Qt::PreciseTimer);
        QVERIFY(fire(old));
        QCOMPARE(missing.size(), 0);
        FlexReceiveDataTestAccess::firstPacket(*backend, true);
        QVERIFY(fire(live));
        QCOMPARE(missing.size(), 0);
        FlexReceiveDataTestAccess::firstPacket(*backend, false);
        QTimer* silent = bind();
        QVERIFY(silent && fire(silent));
        QCOMPARE(missing.size(), 1);
        QTimer* retired = bind();
        guard.retireSession();
        QVERIFY(retired && fire(retired));
        QCOMPARE(missing.size(), 1);
    }

    void registrationRejectionSurvivesQueuedClose()
    {
        for (ConnectionState state : {ConnectionState::Error, ConnectionState::Disconnected}) {
            RadioModel model;
            RecordingSessionBackend* backend = install(model);
            QSignalSpy failures(&model, &RadioModel::guiClientRegistrationFailed);
            QSignalSpy errors(&model, &RadioModel::connectionError);
            SessionControlTestAccess::registerClient(model, "test-client");
            const auto reply = backend->commands.back().reply;
            const size_t before = backend->commands.size();
            SessionControlTestAccess::closeTransport(model, state);
            reply({RadioControlReply::Kind::Refused, static_cast<int>(0xf3000001u), "No GUI client slots"});
            QCOMPARE(failures.size(), 1);
            QVERIFY(!errors.isEmpty());
            QVERIFY(errors.first().first().toString().contains("GUI client registration failed"));
            QVERIFY(failures.first().first().toString().contains("No GUI client slots"));
            QVERIFY(failures.first().first().toString().contains("choose Connect"));
            QVERIFY(!SessionControlTestAccess::reconnectActive(model));
            QVERIFY(!SessionControlTestAccess::registered(model));
            QCOMPARE(backend->commands.size(), before);
            reply({RadioControlReply::Kind::Refused, static_cast<int>(0xf3000001u), "duplicate"});
            QCOMPARE(failures.size(), 1);
        }
    }
    void registrationCannotAdvanceAfterCloseOrReplacement()
    {
        for (bool replace : {false, true}) {
            for (bool refused : {false, true}) {
                if (!replace && refused) { continue; }
                RadioModel model;
                RecordingSessionBackend* backend = install(model);
                QSignalSpy failures(&model, &RadioModel::guiClientRegistrationFailed);
                SessionControlTestAccess::registerClient(model, "test-client");
                const auto reply = backend->commands.back().reply;
                const size_t before = backend->commands.size();
                if (replace) { SessionControlTestAccess::changeTransport(model); }
                else { SessionControlTestAccess::closeTransport(model, ConnectionState::Disconnected); }
                reply({refused ? RadioControlReply::Kind::Refused : RadioControlReply::Kind::Accepted,
                       refused ? 42 : 0, {}});
                QCOMPARE(failures.size(), 0);
                QVERIFY(!SessionControlTestAccess::registered(model));
                QCOMPARE(backend->commands.size(), before);
            }
        }
    }
    void retiredRegistrationRefusalCannotEndReplacementSession()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        QSignalSpy failures(&model, &RadioModel::guiClientRegistrationFailed);
        SessionControlTestAccess::registerClient(model, "test-client");
        const auto reply = backend->commands.back().reply;
        SessionControlTestAccess::retire(model);
        SessionControlTestAccess::begin(model, *backend);
        SessionControlTestAccess::closeTransport(model, ConnectionState::Disconnected);
        reply({RadioControlReply::Kind::Refused, 42, "old session"});
        QCOMPARE(failures.size(), 0);
    }
    void startupDoesNotPersistSettings()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        AppSettings& settings = AppSettings::instance();
        settings.setValue("StationName", "Saved Station");
        const QString clientId = settings.effectiveGuiClientId();
        SessionControlTestAccess::setup(model, {RadioSetupField::ClientStation, QString("Transient Station")});
        SessionControlTestAccess::setup(model, {RadioSetupField::NetworkMtu, 1200});
        QCOMPARE(settings.value("StationName").toString(), QString("Saved Station"));
        QCOMPARE(settings.effectiveGuiClientId(), clientId);
        QCOMPARE(backend->setupCommands, QStringList({QString("client station Transient") + QChar(0x7f) + "Station",
            "client set enforce_network_mtu=1 network_mtu=1200"}));
    }
    void reentrantEnumerationStopsRegistration()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        connect(&model, &RadioModel::sliceConnectEnumerationStarted, &model,
                [&] { SessionControlTestAccess::retire(model); });
        SessionControlTestAccess::registerClient(model, "test-client");
        QCOMPARE(backend->commands.size(), size_t(1));
        QCOMPARE(backend->commands[0].text, QString("client program AetherSDR"));
    }
    void unsupportedBackendDoesNotBootstrap()
    {
        SimBackend backend;
        QVERIFY(!backend.capabilities().sessionControl);
        QCOMPARE(backend.requestSessionControl({SessionControlField::RegisterGui}, SessionCommandGuard::create()),
                 ReceiveDispatch::Unsupported);
    }

    // #7156: firmware 3.9 has no DVK API. It answers `sub dvk all` with
    // 0x50001000 and sends no dvk or license status, so that answer is the only
    // evidence. A refusal takes the voice keyer away for the session; anything
    // that is not the radio saying no (accepted, a timeout, an ended session)
    // leaves the fail-open default.
    void dvkSubscriptionRefusalMeansNoVoiceKeyer_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("code");
        QTest::addColumn<bool>("hasVoiceKeyer");
        using Kind = RadioControlReply::Kind;
        QTest::newRow("accepted") << int(Kind::Accepted) << 0 << true;
        QTest::newRow("fw 3.9 refusal") << int(Kind::Refused) << 0x50001000 << false;
        QTest::newRow("unknown command") << int(Kind::Refused) << 0x50000015 << false;
        QTest::newRow("never reached the radio") << int(Kind::Cancelled) << -1 << true;
    }
    void dvkSubscriptionRefusalMeansNoVoiceKeyer()
    {
        QFETCH(int, kind);
        QFETCH(int, code);
        QFETCH(bool, hasVoiceKeyer);
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        QSignalSpy refresh(&model, &RadioModel::licenseFeaturesChanged);
        SessionControlTestAccess::subscribeDvk(model);
        QCOMPARE(backend->commands.size(), std::size_t(1));
        QCOMPARE(backend->commands.front().text, QStringLiteral("sub dvk all"));
        QVERIFY2(model.hasVoiceKeyer(), "fails open until the radio answers");

        backend->commands.front().reply({static_cast<RadioControlReply::Kind>(kind), code, {}});
        QCOMPARE(model.hasVoiceKeyer(), hasVoiceKeyer);
        QCOMPARE(model.dvkModel().unsupported(), !hasVoiceKeyer);
        // The keyer surfaces re-read hasVoiceKeyer() on this signal.
        QCOMPARE(refresh.count(), hasVoiceKeyer ? 0 : 1);

        // A disconnect resets the DVK model, so the next session starts over.
        model.dvkModel().reset();
        QVERIFY(model.hasVoiceKeyer());
    }
    void dvkSubscriptionTimeoutKeepsVoiceKeyer()
    {
        RadioModel model;
        RecordingSessionBackend* backend = install(model);
        SessionControlTestAccess::subscribeDvk(model);
        QCOMPARE(backend->commands.size(), std::size_t(1));
        QVERIFY(SessionControlTestAccess::expire(model));
        QVERIFY2(model.hasVoiceKeyer(), "no answer is not a refusal");
        QVERIFY(!model.dvkModel().unsupported());
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("session-controls"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    SessionControlTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "session_control_test.moc"
