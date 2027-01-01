// Socket-free bridge boundary checks: JSON id rules, the MHz contract, memory
// activation, deferred connect failures, FM repeater and transmit verbs, and
// DEXP omission on the sim backend, and the titlebar/applet deferral contract. Requests go straight to handleLine; no
// listener, socket, network peer or real radio is involved, and TX permission
// is only granted on a model with no transport behind it.
#include "RadioSetupControlFixture.h"
#include "TestSettingsProfile.h"
// AutomationServer's QPointer members require these complete types.
#include "core/AudioEngine.h"
#include "core/ClientQuindarTone.h"
#include "core/QsoRecorder.h"
#include "core/AutomationServer.h"
#include "core/IConnectionAutomation.h"
#include "core/RadioDiscovery.h"
#include "core/backends/sim/SimBackend.h"
#include "models/RadioModel.h"
#include "models/MemoryAutomation.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QLocalSocket>
#include <QTimer>
#include <QJsonArray>
#include <QJsonValue>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

namespace AetherSDR {

class AutomationServerTestAccess
{
public:
    using Wait = AutomationServer::ConnectWait;

    static QJsonObject request(AutomationServer& server, const QJsonObject& request,
                               QLocalSocket* owner = nullptr)
    {
        return server.handleLine(QJsonDocument(request).toJson(QJsonDocument::Compact),
                                 owner);
    }
    static QJsonObject request(AutomationServer& server, const QByteArray& line)
    {
        return server.handleLine(line, nullptr);
    }
    static QLocalSocket* disconnectableClient(AutomationServer& server)
    {
        auto* client = new QLocalSocket(&server);
        QObject::connect(client, &QLocalSocket::disconnected, &server, &AutomationServer::onDisconnected);
        return client;
    }
    static QTimer* activityTimer(AutomationServer& server) { return server.m_activityTimer; }
    static std::shared_ptr<Wait> addWait(AutomationServer& server)
    {
        auto wait = std::make_shared<Wait>();
        server.m_connectWaits.push_back(wait);
        return wait;
    }
    static bool waitPending(const AutomationServer& server, const std::shared_ptr<Wait>& wait)
    {
        return std::find(server.m_connectWaits.begin(), server.m_connectWaits.end(), wait)
            != server.m_connectWaits.end();
    }
    static void dropWaits(AutomationServer& server) { server.m_connectWaits.clear(); }
    static QString lastError(const AutomationServer& server) { return server.m_lastConnectError; }
    static qint64 lastErrorMs(const AutomationServer& server) { return server.m_lastConnectErrorMs; }
    static void noteFailure(AutomationServer& server, const QString& what,
                            const QString& error, bool answerPendingWaits)
    {
        server.noteConnectFailure(what, error, answerPendingWaits);
    }
    // start() is the only production writer and also opens the listener.
    static void setTxMaxPower(AutomationServer& server, int watts)
    {
        server.m_txMaxPower = watts;
    }
};

} // namespace AetherSDR

using namespace AetherSDR;
using Access = AutomationServerTestAccess;

namespace {

int failures = 0;

void check(bool ok, const QString& description, const QJsonObject& reply = {})
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", qPrintable(description));
    if (!ok) {
        ++failures;
        if (!reply.isEmpty()) {
            std::printf("     reply: %s\n",
                        QJsonDocument(reply).toJson(QJsonDocument::Compact).constData());
        }
    }
}

bool ok(const QJsonObject& reply) { return reply.value(QStringLiteral("ok")).toBool(); }
QString errorOf(const QJsonObject& reply) { return reply.value(QStringLiteral("error")).toString(); }

template <typename Predicate>
bool pumpUntil(Predicate done, int timeoutMs = 2000)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return done();
}

QJsonObject tuneWithId(const QJsonValue& id)
{
    QJsonObject request{{QStringLiteral("cmd"), QStringLiteral("tune")},
                        {QStringLiteral("value"), QStringLiteral("14.225")}};
    if (!id.isUndefined()) {
        request.insert(QStringLiteral("id"), id);
    }
    return request;
}

void agentActivity()
{
    AutomationServer server;
    QLocalSocket first, second; // Unconnected objects supply distinct connection identities.
    QStringList changes;
    QObject::connect(&server, &AutomationServer::agentActivityChanged,
                     [&](const QString& text, const QString&) { changes.append(text); });
    auto report = [&](QLocalSocket& client, const QString& text) {
        return Access::request(server, {{"cmd", "agentActivity"}, {"text", text}}, &client);
    };
    QTimer* timer = Access::activityTimer(server);
    check(timer->interval() == 300000 && !timer->isActive(), "claim starts unowned with a five-minute timeout");
    timer->setInterval(100); // Exercise the real expiry handler without waiting five minutes.
    server.setReadOnly(true);
    check(!ok(report(first, "Testing meters")) && changes.isEmpty(), "observe-only bridge refuses claim");
    server.setReadOnly(false);
    check(ok(report(first, "Testing meters")) && changes == QStringList{"Testing meters"}, "first report claims");
    const auto initialTimer = timer->id();
    check(errorOf(report(second, "Testing tuning")) == "busy" && errorOf(report(second, "")) == "busy",
          "other connection cannot update or release");
    Access::request(server, {{"cmd", "get"}, {"model", "radio"}}, &first);
    check(!ok(Access::request(server, {{"cmd", "agentActivity"}, {"action", "renew"}}, &first)),
          "implicit renew request is refused");
    check(!ok(report(first, QStringLiteral("\u202e\u2066\n"))) && timer->id() == initialTimer
              && changes == QStringList{"Testing meters"},
          "ordinary work, competing claims and invalid reports preserve the deadline and activity");
    check(ok(report(first, "Testing meters")) && timer->id() != initialTimer && changes.size() == 1,
          "repeating an explicit report renews without another announcement");
    const QString boundary = QString(63, u'm') + QStringLiteral("\U0001f4fb");
    check(ok(report(first, QStringLiteral("\u202d\u202e\u2066\u0085\t") + boundary + "extra"))
              && changes.last() == boundary, "strip controls before the 64-code-point cap, preserving the final emoji");
    const QJsonObject spaced = report(first, QStringLiteral("Tuning\tSlice\nA\u200b B"));
    check(ok(spaced) && changes.last() == QStringLiteral("Tuning Slice A B")
              && spaced.contains(QStringLiteral("expiresInMs")),
          "whitespace controls separate words before other controls are stripped");
    check(pumpUntil([&] { return changes.last().isEmpty(); }), "expiry clears the connected owner's activity");
    check(ok(report(second, "Testing tuning")) && errorOf(report(first, "")) == "busy",
          "stale owner cannot clear a replacement claim");
    check(ok(report(second, "")) && ok(report(second, "")) && changes.last().isEmpty() && !timer->isActive(),
          "explicit release clears the claim and is repeatable");
    check(!report(second, "").contains(QStringLiteral("expiresInMs")), "a release reports no claim lifetime");
    auto* owner = Access::disconnectableClient(server);
    auto* observer = Access::disconnectableClient(server);
    check(ok(report(*owner, "Testing meters")), "disconnect fixture claims");
    const auto claimTimer = timer->id();
    observer->disconnected();
    check(changes.last() == "Testing meters" && timer->id() == claimTimer,
          "unrelated disconnect preserves the claim and deadline");
    owner->disconnected();
    check(changes.last().isEmpty() && !timer->isActive(), "owner disconnect clears activity immediately");

    check(ok(report(first, "Testing tuning")), "new owner can claim after disconnect");
    check(!ok(report(first, QStringLiteral("\u200b\ufeff"))) && changes.last() == "Testing tuning",
          "zero-width-only report preserves the previous activity");
    server.setReadOnly(true);
    check(changes.last().isEmpty() && !timer->isActive(), "observe-only transition clears the claim");
    server.setReadOnly(false);
    check(ok(report(first, "Testing tuning")), "owner can claim after observe-only ends");
    server.setAuthToken("new-token");
    check(changes.last().isEmpty() && !timer->isActive(), "token rotation clears the claim");
    check(errorOf(Access::request(server, QJsonObject{{"cmd", "agentActivity"}}, &first)).startsWith("unauthorized"),
          "unauthenticated malformed report gets the token error");
    server.setAuthToken({});
    check(ok(report(first, "Testing tuning")), "owner can claim before stop");
    server.stop();
    check(changes.last().isEmpty() && !timer->isActive(), "stopping the bridge clears the claim");
}

void agentStationRename()
{
    RadioModel radio;
    RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
    QStringList shown; // Outlives the server, whose destructor clears the held claim.
    AutomationServer server;
    server.setRadioModel(&radio);
    QLocalSocket owner; // Unconnected; it only supplies the claim identity.
    QObject::connect(&server, &AutomationServer::agentActivityChanged,
                     [&](const QString& text, const QString& agent) { shown.append(text + u'|' + agent); });
    const QJsonObject idle = Access::request(server, {{"cmd", "station"}, {"value", "Idle"}}, &owner);
    check(ok(idle) && shown.isEmpty(), "a rename without a claim announces nothing", idle);
    check(ok(Access::request(server, {{"cmd", "agentActivity"}, {"text", "Testing meters"}}, &owner)),
          "claim before the rename");
    const QJsonObject renamed = Access::request(server, {{"cmd", "station"}, {"value", "Codex"}}, &owner);
    check(ok(renamed) && shown.last() == QStringLiteral("Testing meters|Codex")
              && backend->commands.last().contains(QLatin1String("Codex")),
          "a rename during a claim reaches the badge", renamed);
}

void interlockProbe()
{
    AutomationServer server;
    for (const QString& source : {QStringLiteral("MIC"), QStringLiteral("MIC,VOX"),
                                  QStringLiteral("VOX,MIC"), QStringLiteral("SW,RCA")}) {
        const QJsonObject reply = Access::request(server,
            QStringLiteral("interlock probe source=%1").arg(source).toUtf8());
        const QJsonArray samples = reply.value(QStringLiteral("snapshots")).toArray();
        check(ok(reply) && samples.size() == 5
                  && !samples.at(0).toObject().value(QStringLiteral("transmitting")).toBool()
                  && samples.at(1).toObject().value(QStringLiteral("transmitting")).toBool()
                  && samples.at(1).toObject().value(QStringLiteral("txAudioGate")).toBool()
                  && !samples.at(2).toObject().value(QStringLiteral("transmitting")).toBool()
                  && !samples.at(4).toObject().value(QStringLiteral("txAudioGate")).toBool(),
              "isolated bridge probe runs production hardware reconciliation and release", reply);
        const QJsonValue commands = reply.value(QStringLiteral("commands"));
        const QJsonValue intents = reply.value(QStringLiteral("keyingIntents"));
        check(commands.isArray() && commands.toArray().isEmpty()
                  && intents.isArray() && intents.toArray().isEmpty(),
              "probe observes no command or keying intent", reply);
    }
    for (const QByteArray& invalid : {QByteArray("interlock"), QByteArray("interlock fixture"),
            QByteArray("interlock probe"), QByteArray("interlock probe source=MIC source=RCA"),
            QByteArray("interlock probe source=MIC vox=2"), QByteArray("interlock probe source=MIC owner=us"),
            QByteArray("interlock probe source=MIC unknown=1"), QByteArray("interlock probe source=MIC;VOX"),
            QByteArray("interlock probe source=MIC bogus"), QByteArray("interlock probe source=MIC\tVOX"),
            QByteArray("interlock probe source=") + QByteArray(129, 'M')}) {
        check(!ok(Access::request(server, invalid)), "malformed probe options fail closed");
    }
    const QJsonObject unknown = Access::request(server, QByteArray("interlock probe source=MICROPHONE,RCAX"));
    check(ok(unknown) && !unknown.value(QStringLiteral("snapshots")).toArray().at(1).toObject()
              .value(QStringLiteral("transmitting")).toBool(),
          "unknown substring sources cannot reconcile local TX", unknown);
    const QJsonObject vox = Access::request(server, QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("interlock")}, {QStringLiteral("action"), QStringLiteral("probe")},
        {QStringLiteral("value"), QStringLiteral("source=VOX vox=1")}});
    check(ok(vox) && vox.value(QStringLiteral("snapshots")).toArray().at(1).toObject()
              .value(QStringLiteral("transmitting")).toBool(),
          "JSON probe preserves enabled legacy VOX reconciliation", vox);
    const QJsonObject foreign = Access::request(server, QByteArray("interlock probe source=MIC,VOX vox=1 owner=other"));
    check(ok(foreign) && !foreign.value(QStringLiteral("snapshots")).toArray().at(1).toObject()
              .value(QStringLiteral("txAudioGate")).toBool(),
          "foreign ownership wins in isolated probe", foreign);
    const QJsonObject empty = Access::request(server, QByteArray("interlock probe source="));
    check(ok(empty) && !empty.value(QStringLiteral("snapshots")).toArray().at(1).toObject()
              .value(QStringLiteral("transmitting")).toBool(),
          "explicit empty source is supported without TX intent", empty);
    RadioModel live;
    live.transmitModel().setTransmitting(true);
    server.setRadioModel(&live);
    Access::request(server, QByteArray("interlock probe source=MIC,VOX"));
    check(live.transmitModel().isTransmitting() && !live.isRadioTransmitting(),
          "probe never touches the bridge's attached model");

    server.setReadOnly(true);
    const QJsonObject observed = Access::request(server, QByteArray("interlock probe source=MIC,VOX"));
    check(ok(observed) && observed.value(QStringLiteral("snapshots")).toArray().size() == 5,
          "isolated interlock probe remains available in observe-only mode", observed);
    const QJsonObject driven = Access::request(server, QByteArray("slice fixture 0 A"));
    check(!ok(driven) && errorOf(driven).contains(QStringLiteral("read-only mode")),
          "observe-only interlock exception does not admit model mutations", driven);
    const QJsonObject unsupported = Access::request(server, QByteArray("interlock fixture source=MIC"));
    check(!ok(unsupported) && errorOf(unsupported).contains(QStringLiteral("read-only mode")),
          "only the interlock probe action is classified as read-only", unsupported);

    const QJsonObject uppercase = Access::request(server, QByteArray("interlock PROBE source=MIC"));
    check(!ok(uppercase) && errorOf(uppercase).contains(QStringLiteral("read-only mode")),
          "observe-only action classification matches case-sensitive interlock dispatch", uppercase);

    const QString token = QStringLiteral("interlock-probe-test-token");
    server.setAuthToken(token);
    const QJsonObject unauthenticated = Access::request(server, QByteArray("interlock probe source=MIC"));
    check(!ok(unauthenticated) && errorOf(unauthenticated).startsWith(QStringLiteral("unauthorized")),
          "observe-only probe still requires the configured authentication token", unauthenticated);
    const QJsonObject authenticated = Access::request(server, QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("interlock")}, {QStringLiteral("action"), QStringLiteral("probe")},
        {QStringLiteral("value"), QStringLiteral("source=MIC,VOX")}, {QStringLiteral("token"), token}});
    check(ok(authenticated), "authenticated observe-only probe is admitted", authenticated);
    check(live.transmitModel().isTransmitting() && !live.isRadioTransmitting(),
          "observe-only requests leave the attached model unchanged");
}

void jsonIdAndMhzContract()
{
    RadioModel radio;
    AutomationServer server;
    server.setRadioModel(&radio);
    int tuneCalls = 0;
    int tunedSlice = -99;
    server.setTuneHandler([&](double, int sliceId) {
        ++tuneCalls;
        tunedSlice = sliceId;
        return QJsonObject{{QStringLiteral("ok"), true}};
    });
    int targetCalls = 0;
    double targetMhz = 0.0;
    server.setTargetTuneHandler([&](double mhz) {
        ++targetCalls;
        targetMhz = mhz;
        return QJsonObject{{QStringLiteral("ok"), true}};
    });

    const auto accepted = [&](const QJsonValue& id, int slice, const char* what) {
        const int before = tuneCalls;
        const QJsonObject reply = Access::request(server, tuneWithId(id));
        check(ok(reply) && tuneCalls == before + 1 && tunedSlice == slice, what, reply);
    };
    const auto refused = [&](const QJsonValue& id, const QString& error, const char* what) {
        const int before = tuneCalls;
        const QJsonObject reply = Access::request(server, tuneWithId(id));
        check(!ok(reply) && errorOf(reply) == error && tuneCalls == before, what, reply);
    };
    accepted(QJsonValue::Undefined, -1, "omitted id keeps the active-slice sentinel");
    accepted(QStringLiteral("1"), 1, "string id reaches the requested slice");
    accepted(1, 1, "integer JSON id reaches the requested slice");
    const QString typeError = QStringLiteral("id must be a string or number");
    refused(true, typeError, "bool id refused");
    refused(QJsonObject{{QStringLiteral("slice"), 1}}, typeError, "object id refused");
    refused(QJsonArray{1}, typeError, "array id refused");
    refused(QJsonValue::Null, typeError, "null id refused");
    const QString intError = QStringLiteral("tune: sliceId must be a non-negative integer");
    refused(1.5, intError, "fractional id refused");
    refused(1.0000001, intError, "near-integer id is not rounded down to slice 1");
    refused(0.9999999, intError, "near-integer id is not rounded up to slice 1");

    struct Verb { QString name; int* calls; };
    const Verb verbs[] = {{QStringLiteral("tune"), &tuneCalls},
                          {QStringLiteral("targettune"), &targetCalls},
                          {QStringLiteral("pan center"), nullptr}};
    for (const Verb& verb : verbs) {
        const auto send = [&](const QString& value) {
            if (verb.name == QLatin1String("pan center")) {
                return Access::request(server, QJsonObject{
                    {QStringLiteral("cmd"), QStringLiteral("pan")},
                    {QStringLiteral("action"), QStringLiteral("center")},
                    {QStringLiteral("value"), value}});
            }
            return Access::request(server, QJsonObject{
                {QStringLiteral("cmd"), verb.name}, {QStringLiteral("value"), value}});
        };
        const auto refusedWith = [&](const QString& value, auto&& matches, const QString& what) {
            const int before = verb.calls ? *verb.calls : 0;
            const QJsonObject reply = send(value);
            check(!ok(reply) && matches(errorOf(reply))
                      && (!verb.calls || *verb.calls == before),
                  verb.name + QStringLiteral(": ") + what, reply);
        };
        const auto acceptedValue = [&](const QString& value, const QString& what) {
            const int before = verb.calls ? *verb.calls : 0;
            const QJsonObject reply = send(value);
            check(ok(reply) && (!verb.calls || *verb.calls == before + 1),
                  verb.name + QStringLiteral(": ") + what, reply);
        };
        const QString hzPrefix = verb.name + QStringLiteral(" takes MHz, not Hz");
        const auto hz = [&](const QString& e) { return e.startsWith(hzPrefix); };
        refusedWith(QStringLiteral("14200000"), hz, QStringLiteral("20 m in Hz refused"));
        refusedWith(QStringLiteral("500000"), hz, QStringLiteral("500 kHz in Hz refused"));
        const QString finite = verb.name
            + QStringLiteral(" requires a positive finite frequency in MHz");
        for (const QString& value : {QStringLiteral("nan"), QStringLiteral("NaN"),
                                     QStringLiteral("inf"), QStringLiteral("-inf")}) {
            refusedWith(value, [&](const QString& e) { return e == finite; },
                        value + QStringLiteral(" refused as non-finite"));
        }
        const QString floor = verb.name
            + QStringLiteral(" requires at least 0.001 MHz — got 1e-300");
        refusedWith(QStringLiteral("1e-300"), [&](const QString& e) { return e == floor; },
                    QStringLiteral("sub-floor value refused"));
        refusedWith(QStringLiteral("122250"),
                    [](const QString& e) {
                        return !e.contains(QStringLiteral("did you mean"))
                            && e.contains(QStringLiteral("millimetre-wave"));
                    },
                    QStringLiteral("122.25 GHz names both readings"));
        refusedWith(QStringLiteral("105000.4"),
                    [](const QString& e) { return e.contains(QStringLiteral("got 105000.4,")); },
                    QStringLiteral("over-ceiling value quoted back unrounded"));
        acceptedValue(QStringLiteral("0.001"), QStringLiteral("floor accepted"));
        acceptedValue(QStringLiteral("10368.1"), QStringLiteral("top of band table accepted"));
        acceptedValue(QStringLiteral("14200"), QStringLiteral("kHz-for-MHz passes as 14.2 GHz"));
    }
    check(std::abs(targetMhz - 14200.0) < 1e-9, "targettune hands the parsed MHz to its handler");

    // A handler-less server proves the refusal precedes the handler check.
    AutomationServer bare;
    check(errorOf(Access::request(bare, QByteArrayLiteral("targettune 14200000")))
              .startsWith(QStringLiteral("targettune takes MHz, not Hz")),
          "targettune validates before looking for its handler");
}

void memoryActivate()
{
    AutomationServer server;
    int index = -1;
    QString pan;
    server.setMemoryActivateHandler([&](int memoryIndex, const QString& panId) {
        index = memoryIndex;
        pan = panId;
        return QJsonObject{{QStringLiteral("ok"), true}};
    });
    const QJsonObject reply = Access::request(server, QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("memory")},
        {QStringLiteral("action"), QStringLiteral("activate")},
        {QStringLiteral("value"), QStringLiteral("12 0x40000000")}});
    check(ok(reply) && index == 12 && pan == QStringLiteral("0x40000000"),
          "memory activate keeps index and pan", reply);
    const auto mixed = Access::request(server, QJsonObject{
        {"cmd", "memory"}, {"action", " Activate "}, {"value", "0"}});
    check(ok(mixed) && index == 0 && pan.isEmpty(), "mixed-case recall keeps slot zero", mixed);
    const auto upper = Access::request(server, QJsonObject{
        {"cmd", "memory"}, {"action", "ACTIVATE"}, {"value", "7 0x40000000"}});
    check(ok(upper) && index == 7 && pan == "0x40000000", "uppercase recall keeps pan", upper);
    const auto ping = Access::request(server, QJsonObject{{"cmd", "ping"}, {"params", QJsonValue::Null}});
    check(ok(ping), "unrelated verbs still ignore params", ping);
    const auto invalid = Access::request(server, QJsonObject{
        {"cmd", "memory"}, {"action", "list"}, {"params", QJsonValue::Null}});
    check(!ok(invalid) && errorOf(invalid).contains("object"), "memory requires a params object", invalid);
}

void bridgeRevoked()
{
    for (bool allocated : {false, true}) {
        RadioModel model;
        RadioSetupTestBackend* backend = installRadioSetupBackend(model);
        RadioSetupControlTestAccess::serial(model, "TEST-A");
        AutomationServer server;
        server.setRadioModel(&model);
        auto* service = model.findChild<MemoryAutomation*>();
        check(service != nullptr, "the server has a memory service");
        if (!service) { return; }
        QJsonObject list;
        service->execute("list", {}, [&](const QJsonObject& r) { list = r; });
        const QJsonObject fields{{"name", "Revoked"}, {"group", "Test"}, {"frequencyHz", 146520000}, {"mode", "FM"}};
        const QJsonObject params{{"store", list["store"].toObject()["id"]},
                                 {"requestId", "revoke"}, {"fields", fields}};
        int replies = 0;
        QJsonObject result;
        service->execute("create", params, [&](const QJsonObject& r) { ++replies; result = r; });
        if (allocated) {
            backend->replyLast({RadioControlReply::Kind::Accepted, 0, "42"});
        }
        QJsonObject pending;
        service->execute("create", params, [&](const QJsonObject& r) { pending = r; });
        check(pending["outcome"] == "unverified" && pending.value("candidateIndex").toInt(-1) == (allocated ? 42 : -1),
              "pending retry reports exactly the known allocation");
        if (allocated) { server.setReadOnly(true); }
        else { server.setAuthToken("rotated"); }
        check(replies == 1 && result["outcome"] == "unverified"
              && result.value("candidateIndex") == pending.value("candidateIndex")
              && result["store"].toObject()["stale"].toBool() && result["reason"] == "reconcile_original_store",
              "same-store permission loss does not claim cancellation", result);
        backend->replyLast({RadioControlReply::Kind::Accepted, 0, "43"});
        QJsonObject replay;
        service->execute("create", params, [&](const QJsonObject& r) { replay = r; });
        check(replies == 1 && replay == result && backend->commands.size() == (allocated ? 2 : 1),
              "retired allocation cannot trigger population, cleanup or a second response");
    }
}

void memoryObserveOnly()
{
    RadioModel radio;
    AutomationServer server;
    server.setRadioModel(&radio);
    server.setReadOnly(true);
    auto call = [&](const QString& action, const QJsonObject& params = {}) {
        return Access::request(server, QJsonObject{{"cmd", "memory"}, {"action", action}, {"params", params}});
    };
    const auto listed = call("list");
    check(ok(listed) && listed["store"].toObject()["kind"] == "local_bank", "observe-only can list the local bank", listed);
    const QString store = listed["store"].toObject()["id"].toString();
    const auto missing = call("get", {{"id", store + ":99999"}});
    check(missing["reason"] == "not_found", "observe-only get reaches the entry lookup", missing);
    for (const QString& action : {"create", "update", "delete", "activate"}) {
        const auto refused = call(action);
        check(!ok(refused) && errorOf(refused).contains("read-only mode"), "observe-only refuses memory " + action, refused);
    }
}

class RefusingConnection final : public QObject, public IConnectionAutomation
{
public:
    QList<RadioInfo> automationLocalRadios() const override { return {}; }
    bool automationConnectLocalSerial(const QString&, QString* = nullptr) override { return true; }
    bool automationConnectByIp(const QString&, const QString& = QString(),
                               QString* error = nullptr) override
    {
        ++calls;
        if (refuse && error) {
            *error = QStringLiteral("no route to radio");
        }
        return !refuse;
    }
    bool automationDisconnect(QString* = nullptr) override { return true; }
    bool automationDialogVisible() const override { return false; }
    void automationSetDialogVisible(bool) override {}
    QObject* asQObject() override { return this; }

    bool refuse = true;
    int calls = 0;
};

void deferredConnectFailures()
{
    RadioModel radio;
    AutomationServer server;
    server.setRadioModel(&radio);
    RefusingConnection conn;
    server.setConnectionAutomation(&conn);

    check(errorOf(Access::request(server, QByteArrayLiteral("connect wait 60")))
              .contains(QStringLiteral("live automation client")),
          "connect wait without a client is refused rather than parked");

    auto wait = Access::addWait(server);
    const QJsonObject accepted = Access::request(server, QByteArrayLiteral("connect ip 192.0.2.99"));
    check(ok(accepted) && accepted.value(QStringLiteral("deferred")).toBool(),
          "connect ip is accepted up front", accepted);
    check(pumpUntil([&] { return conn.calls == 1; }), "deferred connect ip runs");
    check(wait->complete && wait->error.contains(QStringLiteral("no route to radio"))
              && !Access::waitPending(server, wait),
          "a deferred connect failure answers the pending wait with its message");
    check(Access::lastError(server).contains(QStringLiteral("no route to radio"))
              && Access::lastErrorMs(server) >= 0,
          "the failure is kept as lastError with a timestamp for its age");

    conn.refuse = false;
    check(ok(Access::request(server, QByteArrayLiteral("connect ip 192.0.2.98")))
              && Access::lastError(server).isEmpty() && Access::lastErrorMs(server) < 0,
          "scheduling a fresh connect clears lastError and its age");
    pumpUntil([&] { return conn.calls == 2; });

    auto connectWait = Access::addWait(server);
    Access::noteFailure(server, QStringLiteral("disconnect"), QStringLiteral("port busy"), false);
    check(!connectWait->complete && connectWait->error.isEmpty()
              && Access::waitPending(server, connectWait),
          "a failed disconnect does not answer a connect wait");
    check(Access::lastError(server).contains(QStringLiteral("port busy")),
          "the failed disconnect is still recorded as lastError");
    Access::dropWaits(server);
}

void fmRepeaterAndTransmit()
{
    RadioModel radio; // No slices until the disconnected fixture below.
    AutomationServer server;
    server.setRadioModel(&radio);
    const auto send = [&](const QByteArray& line) { return Access::request(server, line); };
    // A boundary refusal is the verb's own error, not slice resolution's.
    const auto boundary = [&](const QByteArray& line, const QString& fragment) {
        const QJsonObject reply = send(line);
        check(!ok(reply) && errorOf(reply).contains(fragment, Qt::CaseInsensitive)
                  && !errorOf(reply).contains(QStringLiteral("no slice available")),
              QString::fromUtf8(line) + QStringLiteral(" refused at the boundary"), reply);
    };

    const QString empty = errorOf(send("slice"));
    const QString unknown = errorOf(send("slice bogusaction"));
    const QString emptyList = empty.section(QLatin1Char('('), 1).section(QLatin1Char(')'), 0, 0);
    const QString unknownList = unknown.section(QLatin1Char('('), 1).section(QLatin1Char(')'), 0, 0);
    check(!unknownList.isEmpty() && emptyList == unknownList,
          "both slice errors advertise one shared action list");
    for (const char* action : {"filter", "agc", "dsp", "tone", "offset"}) {
        check(unknownList.split(QLatin1Char('|')).contains(QLatin1String(action)),
              QStringLiteral("slice action list advertises ") + QLatin1String(action));
    }
    QStringList undispatched;
    for (const QString& action : unknownList.split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
        if (errorOf(send("slice " + action.toUtf8())).contains(QStringLiteral("unknown slice action"))) {
            undispatched << action;
        }
    }
    check(undispatched.isEmpty(), QStringLiteral("every advertised slice action dispatches: ")
              + undispatched.join(QLatin1Char(' ')));
    check(errorOf(send("slice dsp squelch off")).contains(QStringLiteral("no slice available")),
          "slice dsp squelch still routes to slice lookup");
    check(errorOf(send("slice tone ctcss_tx 100.0")).contains(QStringLiteral("no slice available")),
          "well-formed tone reaches slice lookup (control row)");

    boundary("slice tone", QStringLiteral("requires"));
    boundary("slice tone dcs", QStringLiteral("off/ctcss_tx"));
    boundary("slice tone ctcss_tx 9999", QStringLiteral("CTCSS"));
    boundary("slice tone ctcss_tx 0", QStringLiteral("CTCSS"));
    boundary("slice tone ctcss_tx 123.4", QStringLiteral("CTCSS"));
    boundary("slice tone ctcss_tx 67.1", QStringLiteral("CTCSS"));
    boundary("slice tone ctcss_tx 100.0 typo", QStringLiteral("unexpected"));
    boundary("slice offset", QStringLiteral("requires"));
    boundary("slice offset sideways", QStringLiteral("simplex/up/down"));
    boundary("slice offset up far", QStringLiteral("MHz"));
    boundary("slice offset up 101", QStringLiteral("0..100"));
    boundary("slice offset down -5", QStringLiteral("0..100"));
    boundary("slice offset up nan", QStringLiteral("frequency"));
    boundary("slice offset up inf", QStringLiteral("frequency"));
    boundary("slice offset down 5 typo", QStringLiteral("unexpected"));

    // Drive is not keying: without TX permission rfpower still sets the
    // setpoint, bounded by the ceiling, never by permission (#5851).
    {
        const QJsonObject noPermission = send("transmit rfpower 40");
        check(ok(noPermission) && radio.transmitModel().rfPower() == 40,
              "transmit rfpower without TX permission sets drive", noPermission);
    }
    boundary("transmit rfpower 9999", QStringLiteral("0..100"));
    boundary("transmit wattage 5", QStringLiteral("rfpower|tunepower"));
    boundary("transmit", QStringLiteral("requires an action"));

    // Permission on a transport-less model: nothing downstream can key. The
    // ceiling is injected on purpose: this pins the clamp and its reply field.
    // That RadioModel applies the radio's ceiling is icom_power_clamp_model_test.
    Access::setTxMaxPower(server, 30);
    server.setTxAllowed(true);
    auto& tx = radio.transmitModel();
    const auto power = [&] { return QStringLiteral("%1/%2").arg(tx.rfPower()).arg(tx.tunePower()); };
    QJsonObject reply = send("transmit rfpower 90");
    check(ok(reply) && reply.value(QStringLiteral("requested")).toInt() == 90
              && reply.value(QStringLiteral("clampedTo")).toInt() == 30 && tx.rfPower() == 30,
          "rfpower is clamped to the TX power ceiling and the clamp is reported", reply);
    reply = send("transmit tunepower 90");
    check(ok(reply) && reply.value(QStringLiteral("clampedTo")).toInt() == 30 && tx.tunePower() == 30,
          "tunepower is clamped by the same ceiling", reply);
    reply = send("transmit rfpower 10");
    check(ok(reply) && !reply.contains(QStringLiteral("clampedTo")) && tx.rfPower() == 10,
          "a request under the ceiling is not annotated", reply);
    boundary("transmit rfpower 101", QStringLiteral("0..100"));
    for (const QByteArray& line : {QByteArray("transmit rfpower 30 90"),
                                   QByteArray(R"({"cmd":"transmit","args":"rfpower 30 90"})"),
                                   QByteArray(R"({"cmd":"transmit","action":"rfpower","value":"30 90"})")}) {
        const QString before = power();
        reply = send(line);
        check(!ok(reply) && power() == before,
              QString::fromUtf8(line) + QStringLiteral(" refuses the trailing operand unchanged"), reply);
    }
    server.setTxAllowed(false);

    check(ok(send("slice fixture 0")), "disconnected slice fixture is available");
    const auto offset = [&](const QByteArray& line, double txOffset, const char* dir,
                            double magnitude) {
        const QJsonObject r = send(line);
        SliceModel* s = radio.slice(0);
        check(ok(r) && s && qFuzzyCompare(s->txOffsetFreq() + 1.0, txOffset + 1.0)
                  && s->repeaterOffsetDir() == QLatin1String(dir)
                  && qFuzzyCompare(s->fmRepeaterOffsetFreq() + 1.0, magnitude + 1.0)
                  && qFuzzyCompare(r.value(QStringLiteral("txOffsetFreq")).toDouble() + 1.0,
                                   txOffset + 1.0),
              QString::fromUtf8(line) + QStringLiteral(" writes direction, magnitude and TX split"), r);
    };
    offset("slice offset down 5", -5.0, "down", 5.0);
    offset("slice offset up 5", 5.0, "up", 5.0);
    offset("slice offset simplex", 0.0, "simplex", 5.0);
    offset("slice offset down 5", -5.0, "down", 5.0);
    offset("slice offset down 0.6", -0.6, "down", 0.6);
    check(!ok(send("slice offset down 5 typo")) && qFuzzyCompare(radio.slice(0)->txOffsetFreq(), -0.6),
          "a trailing offset operand leaves the slice unchanged");
    reply = send("slice tone ctcss_tx 123.0");
    check(ok(reply) && radio.slice(0)->fmToneMode() == QLatin1String("ctcss_tx")
              && radio.slice(0)->fmToneValue() == QLatin1String("123.0"),
          "a standard CTCSS tone applies to the fixture slice", reply);
    check(ok(send("slice clearfixture 0")), "slice fixture is removed again");
}

void quindarSnapshot()
{
    ClientQuindarTone tone;
    RadioModel radio;
    AutomationServer server;
    server.setRadioModel(&radio);
    const auto snapshot = [&] {
        return Access::request(server, QByteArrayLiteral("get transmit"))
            .value(QStringLiteral("transmit")).toObject();
    };
    const QJsonObject unattached = snapshot();
    check(!unattached.isEmpty() && !unattached.contains(QStringLiteral("quindarPhase"))
              && !unattached.contains(QStringLiteral("quindarActive")),
          QStringLiteral("unattached transmit model omits Quindar"), unattached);

    tone.setEnabled(true);
    tone.setStyle(ClientQuindarTone::Style::Tone);
    tone.setDurationMs(20);
    tone.prepare(48'000);
    radio.transmitModel().setQuindarTone(&tone);
    const auto checkPhase = [&](const char* phase, bool active) {
        const QJsonObject reply = snapshot();
        const QJsonValue playing = reply.value(QStringLiteral("quindarActive"));
        check(reply.value(QStringLiteral("quindarPhase")).toString() == QLatin1String(phase)
                  && playing.isBool() && playing.toBool() == active,
              QStringLiteral("Quindar snapshot reports %1").arg(QLatin1String(phase)), reply);
    };
    checkPhase("idle", false);
    tone.startIntro();
    checkPhase("engaging", false);
    const QJsonObject chip = Access::request(server, QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("get")},
        {QStringLiteral("model"), QStringLiteral("transmit")},
        {QStringLiteral("property"), QStringLiteral("quindarActive")},
    });
    check(ok(chip) && chip.value(QStringLiteral("value")) == QJsonValue(false),
          QStringLiteral("Quindar indicator property preserves false during a raw intro"), chip);
    const QJsonObject property = Access::request(server, QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("get")},
        {QStringLiteral("model"), QStringLiteral("transmit")},
        {QStringLiteral("property"), QStringLiteral("quindarPhase")},
    });
    check(ok(property) && property.value(QStringLiteral("value")).toString() == QLatin1String("engaging"),
          QStringLiteral("Quindar phase is accessible through a property query"), property);

    std::array<float, 4801> audio{};
    tone.process(audio.data(), static_cast<int>(audio.size()), 1);
    checkPhase("live", false);
    tone.startOutro();
    checkPhase("disengaging", false);
    tone.process(audio.data(), static_cast<int>(audio.size()), 1);
    checkPhase("idle", false);
    check(!radio.transmitModel().isMox() && !radio.transmitModel().isTransmitting(),
          QStringLiteral("reading Quindar keeps the transmitter idle"));
    auto& tx = radio.transmitModel();
    tx.setTxModeGetter([] { return QStringLiteral("USB"); });
    // Drive only the coordinator. The disconnected fixture has no producer
    // or backend and the injected engage callback sends no command.
    tx.setPttPreflight({});
    tx.requestPttOn(TransmitModel::PttSource::Mox,
                    [] { return TransmitModel::KeyingPermit([] { return true; }); }, [] {});
    checkPhase("engaging", true);
    tone.process(audio.data(), static_cast<int>(audio.size()), 1);
    checkPhase("live", true);
    tx.cancelPttRelease();
    checkPhase("idle", false);
    tx.setQuindarTone(nullptr);
}

void dexpOmittedOnSim()
{
    RadioModel radio;
    AutomationServer server;
    server.setRadioModel(&radio);
    RadioInfo demo;
    demo.family = SimBackend::familyName();
    demo.serial = SimBackend::demoSerial();
    demo.model = SimBackend::demoModelName();
    radio.connectToRadio(demo);
    check(pumpUntil([&] { return radio.isConnected(); }), "sim backend connects in process");
    const QJsonObject state = Access::request(server, QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("get")},
        {QStringLiteral("model"), QStringLiteral("transmit")}});
    const QJsonObject transmit = state.value(QStringLiteral("transmit")).toObject();
    check(ok(state) && transmit.contains(QStringLiteral("rfPower"))
              && !transmit.contains(QStringLiteral("dexp"))
              && !transmit.contains(QStringLiteral("dexpLevel")),
          "a backend without DEXP omits both fields", state);
    const QJsonObject narrowed = Access::request(server, QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("get")},
        {QStringLiteral("model"), QStringLiteral("transmit")},
        {QStringLiteral("property"), QStringLiteral("dexp")}});
    check(!ok(narrowed) && errorOf(narrowed) == QStringLiteral("no property 'dexp' on transmit"),
          "property narrowing cannot reach unsupported DEXP state", narrowed);
    radio.disconnectFromRadio();
}


// Cover the real parser and permission gate without starting its listener.
void netReminderBridge()
{
    AutomationServer server;
    const QJsonObject params{{"id", "saved-net"}};
    const auto request = [&](const QString& action, const QJsonValue& args) {
        return Access::request(server, QJsonObject{{"cmd", "net"}, {"action", action}, {"params", args}});
    };
    check(request("open", params)["reason"] == "no_gui", "net open reports an unavailable GUI");
    int calls = 0;
    server.setNetReminderHandler([&](const QString& action, const QJsonObject& received) {
        ++calls;
        return QJsonObject{{"ok", true}, {"action", action}, {"params", received}};
    });
    const QJsonObject fields{{"name", "City net"}, {"preset", QJsonObject{{"mode", "FM"}}}};
    const QJsonObject addParams{{"id", "saved-net"}, {"fields", fields}};
    const auto added = request("add", addParams);
    check(ok(added) && added["params"].toObject() == addParams, "net add preserves nested fields", added);
    check(!ok(request("add", QJsonArray{})), "net rejects a non-object params envelope");
    check(ok(Access::request(server, QJsonObject{{"cmd", "ping"}, {"params", QJsonArray{}}})),
          "net envelope validation leaves other commands unchanged");
    server.setReadOnly(true);
    for (const QString& action : {"list", "get", "open"}) {
        check(ok(request(action, params)), "observe-only permits net " + action);
    }
    for (const QString& action : {"add", "edit", "delete"}) {
        const auto refused = request(action, params);
        check(!ok(refused), "observe-only refuses net " + action, refused);
    }
    check(calls == 4, "refused net requests never reach the schedule owner");
}

// titlebar / applet (#6198 review): validate synchronously, activate on the
// next main-loop turn — never inside the socket read callback, where a tab
// click can raise a window and `close` runs closeEvent (#3646). The reply
// carries "deferred" and the state from BEFORE the action.
void titleBarAndAppletDeferral()
{
    AutomationServer server;
    int state = 0;      // stands in for the window: actions bump it
    int ran = 0;
    auto handler = [&](const QString& action, const QString&, QString* why,
                       AutomationServer::DeferredUiAction* activate) {
        if (action != QLatin1String("go")) {
            if (why) *why = QStringLiteral("unknown action");
            return false;
        }
        if (activate) *activate = [&] { ++ran; ++state; };
        return true;
    };
    server.setTitleBarSnapshotHandler([&] { return QJsonObject{{QStringLiteral("state"), state}}; });
    server.setTitleBarActionHandler(handler);
    server.setAppletPanelSnapshotHandler([&] { return QJsonObject{{QStringLiteral("state"), state}}; });
    server.setAppletPanelActionHandler(handler);

    QJsonObject reply = Access::request(server, QByteArray("titlebar go"));
    check(ok(reply) && reply.value(QStringLiteral("deferred")).toBool(),
          "titlebar acknowledges a valid action as deferred", reply);
    check(ran == 0, "titlebar does not act inside the request");
    check(reply.value(QStringLiteral("titlebar")).toObject().value(QStringLiteral("state")).toInt() == 0,
          "titlebar echoes the state from before the action", reply);
    check(pumpUntil([&] { return ran == 1; }), "titlebar action runs on the next turn");

    reply = Access::request(server, QByteArray("titlebar nope"));
    check(!ok(reply) && errorOf(reply) == QStringLiteral("unknown action"),
          "an invalid titlebar action still fails synchronously", reply);

    reply = Access::request(server, QByteArray("applet go"));
    check(ok(reply) && reply.value(QStringLiteral("deferred")).toBool()
              && reply.value(QStringLiteral("applet")).toObject().value(QStringLiteral("state")).toInt() == 1
              && ran == 1,
          "applet action is deferred and echoes the pre-action state", reply);
    check(pumpUntil([&] { return ran == 2; }), "applet action runs on the next turn");

    reply = Access::request(server, QByteArray("applet state"));
    check(ok(reply) && !reply.contains(QStringLiteral("deferred")) && ran == 2,
          "applet state is a pure read", reply);

    // Observe-only: the read stays available, the actions do not.
    server.setReadOnly(true);
    reply = Access::request(server, QByteArray("applet state"));
    check(ok(reply), "applet state is allowed in observe-only mode", reply);
    reply = Access::request(server, QByteArray("applet go"));
    check(!ok(reply), "applet actions are refused in observe-only mode", reply);
    reply = Access::request(server, QByteArray("titlebar go"));
    check(!ok(reply), "titlebar actions are refused in observe-only mode", reply);
    QCoreApplication::processEvents();
    check(ran == 2, "a refused action never runs");
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-automation-boundary-core"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "cannot create isolated settings profile\n");
        return 1;
    }
    qunsetenv("AETHER_AUTOMATION_ALLOW_TX");
    QCoreApplication app(argc, argv);
    agentActivity();
    agentStationRename();
    interlockProbe();
    jsonIdAndMhzContract();
    memoryActivate();
    memoryObserveOnly();
    bridgeRevoked();
    deferredConnectFailures();
    fmRepeaterAndTransmit();
    quindarSnapshot();
    dexpOmittedOnSim();
    netReminderBridge();
    titleBarAndAppletDeferral();
    std::printf("\n%s\n", failures == 0 ? "ALL PASS" : "FAILURES PRESENT");
    return failures == 0 ? 0 : 1;
}
