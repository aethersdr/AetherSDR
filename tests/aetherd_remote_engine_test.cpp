// The remote-engine backend's socket-free pieces (docs/aetherd-remote-backend.md
// §2): the client bucket and its size from welcome.limits, latest-wins per
// resource and method with one request in flight per resource, the resource ->
// seam mapping (Hz/MHz, panId, audio, AGC, receive-only capabilities), and the
// WireGuard admission check for ws://, with an injected interface lookup.
#include "core/backends/aetherd/RemoteEngineMapping.h"
#include "core/backends/aetherd/RemoteEngineScheduler.h"
#ifdef HAVE_WEBSOCKETS
#include "core/backends/aetherd/RemoteEngineBackend.h"
#include "core/control/ControlService.h"
#include "core/control/ControlSession.h"
#include <QJsonDocument>
#endif

#include <QCoreApplication>
#include <QJsonArray>
#include <algorithm>
#include <cstdio>

using namespace AetherSDR;
using namespace AetherSDR::aetherd;

#ifdef HAVE_WEBSOCKETS
namespace AetherSDR::aetherd {
struct RemoteEngineTestPeer {
    using Backend = RemoteEngineBackend;
    static void begin(Backend& backend, const QString& session = "test")
    {
        backend.m_sessionId = session;
        backend.m_phase = Backend::Phase::Live;
        backend.m_connected = true;
        backend.subscribe();
    }

    static QJsonObject subscribe(Backend& backend)
    {
        const auto frame = backend.m_scheduler.takeNext();
        if (!frame || frame->method != "resource.subscribe") { return {}; }
        backend.m_pending.insert("sub", {Backend::Pending::Kind::Subscribe, {}, frame->method, frame->params});
        return frame->params;
    }

    static void respond(Backend& backend, const QJsonObject& result, const QJsonObject& error = {})
    {
        backend.onResponse({{"id", "sub"}, {"result", result}, {"error", error}});
    }

    static bool expiring(const Backend& backend) { return backend.m_expiry.isActive(); }
    static void tick(Backend& backend) { backend.expireMeters(); }
    static qsizetype count(Backend& backend) { return backend.m_observations.size(); }
};
} // namespace AetherSDR::aetherd
#endif

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
    failures += !condition;
}

QJsonObject reading(int id, double value = -72, int age = 0, qint64 observation = 1)
{
    return {{"id", QString::number(id)},
            {"definition", QJsonObject{{"source", "SLC"}, {"sourceIndex", 0}, {"name", "LEVEL"},
                {"unit", "dBm"}, {"minimum", -160}, {"maximum", 20}, {"description", "Receive"}}},
            {"sample", QJsonObject{{"known", true}, {"fresh", true}, {"valid", true},
                {"observation", observation}, {"ageMs", age}, {"value", value}}}};
}

void telemetryMapping()
{
    check(canonicalMeterId("0") == 0 && canonicalMeterId("65535") == 65535
        && !canonicalMeterId("00") && !canonicalMeterId("+1") && !canonicalMeterId("65536"),
        "only canonical uint16 meter indices");
    check(remoteMeterFrom(0, reading(0, -256)) && remoteMeterFrom(0, reading(0, 32767.0 / 128))
        && !remoteMeterFrom(0, reading(0, 256)) && !remoteMeterFrom(0, reading(0, -256.01))
        && !remoteMeterFrom(0, reading(0, 1e20)) && !remoteMeterFrom(0, reading(0, -1e20)),
        "only representable dBm readings reach the display");
    QJsonObject resource = reading(0, 0);
    const auto level = remoteMeterFrom(0, resource);
    check(level && level->value == 0 && !remoteMeterFrom(1, resource), "zero is real and id must match");
    QJsonObject def = resource.value("definition").toObject();
    const auto accepts = [&](const QString& field, QJsonValue value) {
        QJsonObject changed = def;
        changed.insert(field, value);
        resource.insert("definition", changed);
        return remoteMeterFrom(0, resource).has_value();
    };
    check(accepts("unit", "dBFS") && !accepts("unit", "dB") && !accepts("sourceIndex", -1)
        && !accepts("sourceIndex", 4294967295LL) && !accepts("sourceIndex", 0.5)
        && !accepts("minimum", 21) && !accepts("description", QString(129, 'a'))
        && !accepts("description", QString(QChar(0x200b)))
        && !accepts("description", QString(QChar(0xd800))), "invalid slice identity, units, bounds and text");
    def["source"] = "TX-";
    def["name"] = "PATEMP";
    def["unit"] = "degC";
    def["sourceIndex"] = 4294967295LL;
    check(accepts("source", "RAD") && !accepts("source", "AMP") && !accepts("unit", "degF")
        && !accepts("name", "FWDPWR") && !accepts("sourceIndex", 4294967296LL)
        && accepts("source", "TX-") && remoteMeterFrom(0, resource)->definition.publishedSourceIndex() == 4294967295LL,
        "PA temperature retains the full source handle and excludes other instruments");
    QJsonObject sample = resource.value("sample").toObject();
    const auto sampleAccepted = [&](const QString& field, QJsonValue value) {
        QJsonObject changed = sample;
        changed.insert(field, value);
        resource.insert("sample", changed);
        return remoteMeterFrom(0, resource).has_value();
    };
    check(!sampleAccepted("ageMs", -1) && !sampleAccepted("ageMs", 2001)
        && !sampleAccepted("known", 1) && !sampleAccepted("valid", false)
        && !sampleAccepted("value", QJsonValue::Null) && !sampleAccepted("value", 1e100)
        && !sampleAccepted("observation", 0) && sampleAccepted("observation", QJsonValue::Undefined),
        "sample consistency and legacy observations");
    QJsonObject overload{{"autoGain", QJsonObject{{"armed", true}, {"offsetDb", 4}}}};
    for (const QString& name : QStringList{"unobserved", "clean", "marginal", "hot", "atFloor"}) {
        overload["level"] = name;
        const auto state = overloadFrom(overload);
        check(state && state->autoArmed && state->autoOffsetDb == 4, "overload observation");
    }
    overload["autoGain"] = QJsonObject{{"armed", true}, {"offsetDb", 60}};
    check(overloadFrom(overload).has_value(), "full gain reduction is valid");
    overload["autoGain"] = QJsonObject{{"armed", true}, {"offsetDb", 61}};
    check(!overloadFrom(overload), "out-of-range gain reduction is rejected");
    overload["autoGain"] = QJsonObject{{"armed", true}, {"offsetDb", -1}};
    check(!overloadFrom(overload) && !overloadFrom({}), "malformed overload is never clean");
}

#ifdef HAVE_WEBSOCKETS
void telemetryLifetime()
{
    using Peer = RemoteEngineTestPeer;
    qint64 now = 0;
    RemoteEngineBackend::Options options;
    options.clockMs = [&] { return now; };
    RemoteEngineBackend backend(options, nullptr);
    QList<ReceiveMeterBatch> batches;
    QHash<int, MeterDef> definitions;
    int changes = 0;
    FrontEndOverload overload;
    QObject::connect(&backend, &IRadioBackend::meterDefined, [&](const MeterDef& def) {
        definitions.insert(def.index, def);
    });
    QObject::connect(&backend, &IRadioBackend::meterRemoved, [&](int id) { definitions.remove(id); });
    QObject::connect(&backend, &IRadioBackend::receiveMetersReady, [&](const ReceiveMeterBatch& batch) {
        check(batch.current() && definitions.contains(batch.samples.first().id),
              "live definition precedes a leased sample");
        batches.append(batch);
    });
    QObject::connect(&backend, &IRadioBackend::capabilitiesChanged, [&] { ++changes; });
    QObject::connect(&backend, &IRadioBackend::frontEndOverloadChanged,
                     [&](const FrontEndOverload& state) { overload = state; });
    Peer::begin(backend);
    const auto selectors = Peer::subscribe(backend).value("resources").toArray();
    check(selectors.size() == 5 && !selectors.at(3).toObject().contains("id")
          && !selectors.at(4).toObject().contains("id"), "one wildcard plus singleton, even when idle");
    const QJsonObject session{{"type", "radioSession"}, {"id", "radio-1"}};
    const QJsonObject slice{{"type", "slice"}, {"radioSession", "radio-1"}, {"id", "0"}};
    const QJsonObject meter{{"type", "meter"}, {"radioSession", "radio-1"}, {"id", "0"}};
    const QJsonObject converter{{"type", "frontEndOverload"}, {"radioSession", "radio-1"}};
    QJsonObject radio{{"id", "radio-1"}, {"connected", true}, {"family", "test"}};
    const auto entry = [](const QJsonObject& address, int revision, const QJsonObject& value) {
        return QJsonObject{{"resource", address}, {"revision", revision}, {"value", value}};
    };
    Peer::respond(backend, {{"sequence", 0}, {"resources", QJsonArray{
        entry(meter, 2, reading(0)), entry(session, 1, radio)}}});
    const auto event = [&](int sequence, const QJsonObject& address, int revision,
                           const QJsonObject& value, bool remove = false) {
        auto message = entry(address, revision, value);
        message["v"] = 1;
        message["sessionId"] = "test";
        message["sequence"] = sequence;
        message["event"] = remove ? "resource.removed" : "resource.changed";
        if (remove) { message.remove("value"); }
        backend.receiveTextForTest(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    };
    check(batches.isEmpty() && !Peer::expiring(backend),
          "a pending level needs neither a display nor an expiry timer until its slice exists");
    now = 500;
    event(3, slice, 3, {{"id", "0"}});
    check(batches.size() == 1 && Peer::expiring(backend), "slice zero resolves and schedules the pending level");
    if (batches.isEmpty()) { return; }
    const auto first = batches.first();
    now = 1000;
    event(4, meter, 4, reading(0, -72, 1000));
    event(5, meter, 3, {}, true);
    now = 1499;
    Peer::tick(backend);
    check(first.samples.first().definition->current() && batches.size() == 1,
          "older removal and repeated evidence cannot interrupt the live sample");
    ++now;
    Peer::tick(backend);
    check(definitions.isEmpty() && !Peer::expiring(backend) && !first.samples.first().definition->current(),
          "waiting and age-only publications never renew a reading at 1500 ms");
    now += 5000;
    event(6, meter, 5, reading(0, -72, 0, 2));
    check(batches.size() == 2, "new evidence restores a steady level after a long idle interval");
    event(7, converter, 6, {{"level", "hot"}, {"autoGain", QJsonObject{{"armed", true}, {"offsetDb", 3}}}});
    check(overload.level == FrontEndLevel::Hot && backend.capabilities().frontEndOverloadObservation
        && !backend.capabilities().canTransmit, "observation is independent of transmit and control");
    const int supportChanges = changes;
    event(8, meter, 7, reading(0, -60, 0, 3));
    check(supportChanges == changes, "samples do not republish capabilities");
    const auto previous = batches.last();
    event(9, meter, 8, {{"id", "1"}});
    check(definitions.isEmpty() && !previous.samples.first().definition->current(),
          "a newer mismatched reading invalidates only its own address");
    event(10, meter, 9, reading(0, -80, 0, 4));
    QJsonObject relative = reading(0, -43, 0, 5);
    auto def = relative.value("definition").toObject();
    def["unit"] = "dBFS";
    relative["definition"] = def;
    event(11, meter, 10, relative);
    check(definitions.value(0).unit == "dBFS", "changed units retire the calibrated reading");
    event(12, slice, 11, {}, true);
    event(13, slice, 12, {{"id", "0"}});
    check(definitions.isEmpty(), "slice ID reuse requires another sample");
    event(14, meter, 13, reading(0, -61, 0, 6));
    const auto lease = batches.last().lease;
    radio["identity"] = QJsonObject{{"serial", "initial"}};
    event(15, session, 14, radio);
    check(lease->current(), "late identity details do not reset the radio");
    radio["identity"] = QJsonObject{{"serial", "replacement"}};
    event(16, session, 15, radio);
    check(!lease->current() && overload.level == FrontEndLevel::Unobserved
        && definitions.isEmpty(), "radio replacement on a live socket revokes every observation");
    event(17, slice, 16, {{"id", "0"}});
    for (int id = 0; id <= 64; ++id) {
        auto address = meter;
        address["id"] = QString::number(id);
        event(18 + id, address, 17 + id, reading(id));
    }
    check(Peer::count(backend) == 64 && definitions.isEmpty(),
          "ambiguous routes withheld and even pending observations capped at 64");
    radio["connected"] = false;
    event(100, session, 100, radio);
    check(Peer::count(backend) == 0 && backend.isConnected(), "an idle engine keeps only the socket");
    radio["connected"] = true;
    radio["identity"] = QJsonObject{{"model", "Unknown"}};
    event(101, session, 101, radio);
    event(102, slice, 102, {{"id", "0"}});
    const QJsonObject pan{{"type", "panadapter"}, {"radioSession", "radio-1"}, {"id", "pan"}};
    event(103, pan, 103, {{"id", "pan"}});
    int removed = 0;
    QObject::connect(&backend, &IRadioBackend::sliceRemoved, [&] { ++removed; });
    QObject::connect(&backend, &IRadioBackend::panRemoved, [&] { ++removed; });
    radio["identity"] = QJsonObject{{"model", "Identified"}};
    event(104, session, 104, radio);
    event(105, meter, 105, reading(0));
    check(removed == 0 && definitions.contains(0), "identification keeps the published slice and display");

    auto unsupported = reading(0);
    def["name"] = "OTHER";
    unsupported["definition"] = def;
    event(106, meter, 106, unsupported);
    check(definitions.isEmpty(), "an unsupported replacement withdraws the local reading");
    const auto resync = [&](int sequence, int meterRevision, const QJsonObject& value) {
        backend.receiveTextForTest(QString::fromUtf8(QJsonDocument(QJsonObject{
            {"v", 1}, {"sessionId", "test"}, {"event", "resource.resyncRequired"},
            {"sequence", sequence}, {"subscriptionsInvalidated", true}}).toJson(QJsonDocument::Compact)));
        check(!Peer::subscribe(backend).isEmpty(), "resync requests a fresh snapshot");
        Peer::respond(backend, {{"sequence", sequence}, {"resources", QJsonArray{
            entry(session, 104, radio), entry(slice, 102, {{"id", "0"}}),
            entry(pan, 103, {{"id", "pan"}}), entry(meter, meterRevision, value)}}});
    };
    resync(107, 106, unsupported);
    check(backend.isConnected() && definitions.isEmpty(), "a locally hidden revision may recur in a snapshot");
    event(108, meter, 105, reading(0));
    check(definitions.isEmpty(), "older changes cannot restore a hidden instrument");
    event(109, meter, 109, {}, true);
    resync(110, 109, reading(0));
    check(!backend.isConnected() && definitions.isEmpty(), "a removed revision cannot reappear in a snapshot");

    Peer::begin(backend);
    Peer::subscribe(backend);
    Peer::respond(backend, {{"sequence", 111}, {"resources", QJsonArray{
        entry(session, 111, radio), entry(slice, 111, {{"id", "0"}})}}});
    QObject::connect(&backend, &IRadioBackend::meterDefined, &backend, [&] { backend.disconnectRadio(); });
    const auto count = batches.size();
    event(112, meter, 112, reading(0));
    check(!backend.isConnected() && batches.size() == count, "disconnect during definition suppresses delivery");
}

void slowVitals()
{
    using Peer = RemoteEngineTestPeer;
    qint64 now = 0;
    RemoteEngineBackend::Options options;
    options.clockMs = [&] { return now; };
    RemoteEngineBackend backend(options, nullptr);
    int delivered = 0;
    int withdrawn = 0;
    QObject::connect(&backend, &IRadioBackend::receiveMetersReady,
                     [&](const ReceiveMeterBatch&) { ++delivered; });
    QObject::connect(&backend, &IRadioBackend::meterRemoved, [&](int) { ++withdrawn; });
    Peer::begin(backend);
    Peer::subscribe(backend);
    Peer::respond(backend, {{"sequence", 0}, {"resources", QJsonArray{QJsonObject{
        {"resource", QJsonObject{{"type", "radioSession"}, {"id", "radio-1"}}},
        {"revision", 1}, {"value", QJsonObject{{"id", "radio-1"}, {"connected", true}}}}}}});
    int sequence = 1;
    const auto observe = [&](int id, int observation, int age) {
        auto resource = reading(id, id == 4 ? 13.5 : 34.0, age, observation);
        resource["definition"] = QJsonObject{{"name", id == 4 ? "+13.8A" : "PATEMP"},
            {"unit", id == 4 ? "Volts" : "degC"}, {"source", id == 4 ? "RAD" : "TX-"},
            {"sourceIndex", 4}, {"minimum", 0}, {"maximum", 120}, {"description", "Vital"}};
        if (age == 2001) {
            resource["sample"] = QJsonObject{{"known", true}, {"fresh", false}, {"valid", false},
                {"observation", observation}, {"value", QJsonValue::Null}, {"ageMs", age}};
        }
        ++sequence;
        backend.receiveTextForTest(QString::fromUtf8(QJsonDocument(QJsonObject{
            {"v", 1}, {"sessionId", "test"}, {"event", "resource.changed"},
            {"sequence", sequence}, {"revision", sequence}, {"value", resource},
            {"resource", QJsonObject{{"type", "meter"}, {"radioSession", "radio-1"},
                                     {"id", QString::number(id)}}}}).toJson(QJsonDocument::Compact)));
    };
    observe(4, 1, 0);
    observe(9, 2, 0);
    for (now = 100; now <= 2100; now += 100) {
        Peer::tick(backend);
        observe(4, 1, std::min(2001, int(now)));
        observe(9, 2, std::min(2001, int(now)));
    }
    check(delivered == 2 && withdrawn == 0,
          "slow vitals remain displayed for the normal reporting gap without replaying stale values");
    observe(4, 3, 0);
    observe(9, 4, 0);
    check(delivered == 4 && withdrawn == 0, "identical fresh vitals arrive without display churn");
    now = 3200;
    Peer::tick(backend);
    now = 4200;
    Peer::tick(backend);
    observe(9, 4, 2001);
    now = 5200;
    Peer::tick(backend);
    check(withdrawn == 2 && delivered == 4, "both stopped vitals clear after a bounded display hold");
}

void overflowRecovery()
{
    using namespace AetherSDR::control;
    using Peer = RemoteEngineTestPeer;
    ControlResourceStore store;
    ControlService service(&store);
    ControlSession slow(&store, 670, SessionAuthorization::Observer);
    ControlSession fast(&store, 65536, SessionAuthorization::Observer);
    const auto call = [&](ControlSession& client, const QString& method, const QJsonObject& params) {
        QJsonObject request{{"v", 1}, {"id", "sub"}, {"method", method}, {"params", params}};
        if (method != "hello") { request["sessionId"] = client.sessionId(); }
        return service.handle(QJsonDocument(request).toJson(QJsonDocument::Compact), &client).message;
    };
    store.upsert({"radioSession", {}, "radio-1"}, {{"id", "radio-1"}, {"connected", true}});
    store.upsert({"slice", "radio-1", "0"}, {{"id", "0"}});
    const ResourceAddress address{"meter", "radio-1", "0"};
    store.upsert(address, reading(0));
    RemoteEngineBackend backend;
    QList<ReceiveMeterBatch> batches;
    QObject::connect(&backend, &IRadioBackend::receiveMetersReady,
                     [&](const ReceiveMeterBatch& batch) { batches.append(batch); });
    for (auto* client : {&slow, &fast}) {
        call(*client, "hello", {{"versions", QJsonArray{1}}});
    }
    Peer::begin(backend, slow.sessionId());
    const QJsonObject params = Peer::subscribe(backend);
    call(fast, "resource.subscribe", params);
    const auto feed = [&](const QJsonObject& message) {
        backend.receiveTextForTest(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    };
    feed(call(slow, "resource.subscribe", params));
    check(batches.size() == 1, "server snapshot initializes receiver");
    if (batches.isEmpty()) { return; }
    store.upsert(address, reading(0, -80, 0, 2));
    const ResourceAddress other{"meter", "radio-1", "1"};
    store.upsert(other, reading(1, -70, 0, 3));
    const auto overflow = slow.takePendingFrames();
    check(overflow.size() == 1 && fast.takePendingFrames().size() == 2, "only the bounded slow client overflows");
    if (overflow.isEmpty()) { return; }
    backend.receiveTextForTest(QString::fromUtf8(overflow.first()));
    check(!batches.first().current(), "overflow immediately revokes telemetry");
    store.remove(other);
    check(slow.takePendingFrames().isEmpty(), "server invalidates the subscription");
    const auto replacement = Peer::subscribe(backend);
    check(replacement == params && Peer::subscribe(backend).isEmpty(), "only one replacement subscription");
    feed(call(slow, "resource.subscribe", replacement));
    store.upsert(address, reading(0, -86, 0, 4));
    for (const auto& frame : slow.takePendingFrames()) {
        backend.receiveTextForTest(QString::fromUtf8(frame));
    }
    check(batches.size() == 3 && batches.last().samples.first().value == -86,
          "the real first event after a new baseline reaches the correct receiver");
}

void subscriptionCompatibility()
{
    using Peer = RemoteEngineTestPeer;
    RemoteEngineBackend backend;
    Peer::begin(backend);
    for (int count : {5, 4, 3}) {
        const auto selectors = Peer::subscribe(backend).value("resources").toArray();
        check(selectors.size() == count, "the fallback narrows a single subscription");
        if (count == 5) {
            Peer::respond(backend, {}, {{"code", "request.invalid_params"}, {"message", "unsupported resource type"},
                          {"data", QJsonObject{{"type", "frontEndOverload"}}}});
        } else if (count == 4) {
            Peer::respond(backend, {}, {{"code", "transport.limit_exceeded"},
                          {"message", "subscription baseline is too large; narrow selectors"}});
        } else {
            Peer::respond(backend, {{"sequence", 0}, {"resources", QJsonArray{}}});
        }
    }
    check(backend.isConnected() && Peer::subscribe(backend).isEmpty(), "legacy engine remains connected");
    for (const QString& code : QStringList{"auth.denied", "transport.limit_exceeded", "request.invalid_params"}) {
        RemoteEngineBackend refused;
        Peer::begin(refused);
        Peer::subscribe(refused);
        Peer::respond(refused, {}, {{"code", code}, {"message", "other"}});
        check(!refused.isConnected() && Peer::subscribe(refused).isEmpty(), "unrelated refusals never fall back");
    }
}
#endif

void bucketSize()
{
    const auto limits = RemoteEngineScheduler::clientLimits(
        {{"requestsPerSecond", 100}, {"requestBurst", 200}});
    check(limits.requestsPerSecond == 50.0 && limits.requestBurst == 50.0,
          "the client bucket is half the advertised rate, burst 50 at 100/200");
    check(RemoteEngineScheduler::clientLimits({{"requestsPerSecond", 100}, {"requestBurst", 40}})
              == RemoteEngineScheduler::Limits{50.0, 20.0},
          "and never more than half the advertised burst");
    check(RemoteEngineScheduler::clientLimits({}) == RemoteEngineScheduler::Limits{50.0, 50.0},
          "missing limits fall back to 50/s, burst 50");
    check(RemoteEngineScheduler::clientLimits({{"requestsPerSecond", -1}, {"requestBurst", 200}})
              == RemoteEngineScheduler::Limits{50.0, 50.0},
          "nonsense limits fall back too");
    check(RemoteEngineScheduler::clientLimits({{"requestsPerSecond", 1e300}, {"requestBurst", 1e300}})
              == RemoteEngineScheduler::Limits{50.0, 50.0},
          "an advertised increase cannot exceed the client's maximum budget");
    check(RemoteEngineScheduler::clientLimits({{"requestsPerSecond", 1e-300}, {"requestBurst", 10}})
              == RemoteEngineScheduler::Limits{50.0, 50.0},
          "sub-unit limits cannot overflow the scheduler timer");
}

void bucketCharges()
{
    qint64 now = 0;
    RemoteEngineScheduler scheduler([&now] { return now; });
    scheduler.setLimits({50.0, 50.0});
    for (int i = 0; i < 60; ++i) { scheduler.enqueuePlain("resource.subscribe", {}); }
    int sent = 0;
    while (scheduler.takeNext()) { ++sent; }
    check(sent == 50, "plain frames (subscribes, re-reads) draw on the bucket: a burst of 50");
    check(scheduler.msUntilReady() == 20, "the next token is 20 ms away at 50/s");
    now += 20;
    check(scheduler.takeNext().has_value() && !scheduler.takeNext().has_value(),
          "one token per 20 ms after the burst");
    now += 10'000;
    scheduler.clear();
    check(!scheduler.msUntilReady().has_value(), "nothing waiting, nothing scheduled");
}

void latestWins()
{
    qint64 now = 0;
    RemoteEngineScheduler scheduler([&now] { return now; });
    const QString slice = resourceKey("slice", "radio-1", "0");
    const QString pan = resourceKey("panadapter", "radio-1", "p0");
    for (int hz = 1; hz <= 100; ++hz) {
        scheduler.submitIntent(slice, "slice.setFrequency", {{"hz", 14'000'000 + hz}});
    }
    scheduler.submitIntent(slice, "slice.setMode", {{"mode", "CW"}});
    scheduler.submitIntent(pan, "panadapter.setCenter", {{"hz", 14'100'000}});
    check(scheduler.queuedCount() == 3, "100 frequency intents keep only the newest, beside the mode");
    const auto first = scheduler.takeNext();
    check(first && first->method == "slice.setFrequency" && first->params.value("hz").toInt() == 14'000'100,
          "the oldest pending method goes first, carrying the newest value");
    const auto second = scheduler.takeNext();
    check(second && second->resourceKey == pan, "the slice is in flight, so the pan goes next");
    check(!scheduler.takeNext().has_value(), "the mode waits: one request in flight per resource");
    check(scheduler.intentOutstanding(slice, "slice.setFrequency")
              && scheduler.intentOutstanding(slice, "slice.setMode"),
          "both slice methods count as outstanding (echo held back)");
    scheduler.completed(slice);
    check(!scheduler.intentOutstanding(slice, "slice.setFrequency"), "a reply settles the frequency");
    const auto third = scheduler.takeNext();
    check(third && third->method == "slice.setMode", "the mode is not lost to later frequency intents");
}

void sliceMapping()
{
    const QJsonObject slice{
        {"id", "0"}, {"letter", "A"}, {"panadapterId", "0x40000000"},
        {"frequencyHz", 14'074'000}, {"mode", "USB"},
        {"filter", QJsonObject{{"lowHz", 100}, {"highHz", 2900}}},
        {"active", true}, {"txSlice", true}, {"locked", false},
        {"audio", QJsonObject{{"gain", 63}, {"pan", 50}, {"muted", false}}},
        {"receive", QJsonObject{{"antenna", "ANT1"}, {"rfGain", 0},
            {"agc", QJsonObject{{"mode", "med"}, {"threshold", 72}, {"offLevel", 10}}},
            {"squelch", QJsonObject{{"enabled", false}, {"level", 20}}}}},
        {"receiveObservation", QJsonObject{
            {"noiseBlanker", QJsonObject{{"known", true}, {"value", true}, {"authority", "engine"}}},
            {"noiseReduction", QJsonObject{{"known", false}, {"value", QJsonValue::Null}}},
            {"rit", QJsonObject{{"known", true}, {"enabled", true}, {"offsetHz", -120}}}}}};
    const SliceDelta d = sliceDeltaFrom(slice, {"USB", "LSB", "CW"});
    check(d.frequency && std::abs(*d.frequency - 14.074) < 1e-12, "14 074 000 Hz becomes 14.074 MHz");
    check(d.panId == QString("0x40000000"), "the slice carries its panId (the model's tune gate needs it)");
    check(d.audioGain == 63.0 && d.audioMute == false, "audio gain and mute are carried");
    check(d.agcMode == QString("med") && d.agcThreshold == 72 && d.agcOffLevel == 10, "AGC is carried");
    check(d.filterLow == 100 && d.filterHigh == 2900 && d.mode == QString("USB"), "mode and filter");
    check(d.nb == true && !d.nr.has_value(), "an unknown observation stays absent");
    check(d.ritOn == true && d.ritFreq == -120, "RIT is carried");
    check(d.txSlice == false, "a remote slice is never the TX slice");
    check(d.modeList == QStringList({"USB", "LSB", "CW"}), "the mode list is the engine's");
    check(!canonicalSliceId("07") && !canonicalSliceId("-1") && canonicalSliceId("7") == 7,
          "slice ids must be canonical");
}

void panMapping()
{
    const auto state = panStateFrom({{"centerHz", 7'100'000}, {"bandwidthHz", 192'000},
        {"bandwidthLimitsHz", QJsonObject{{"minimum", 48'000}, {"maximum", 1'536'000}}},
        {"receive", QJsonObject{{"rfGain", -12}}}});
    check(state && std::abs(state->centerMhz - 7.1) < 1e-12 && std::abs(state->bandwidthMhz - 0.192) < 1e-12,
          "pan center and bandwidth in MHz");
    check(state && state->rfGain == -12, "RF gain keeps its sign (ANAN attenuation is negative)");
    check(state && state->minimumBandwidthMhz == 0.048 && state->maximumBandwidthMhz == 1.536,
          "bandwidth limits in MHz");
    check(!panStateFrom({{"centerHz", 7'100'000}, {"bandwidthHz", 0}}), "a zero bandwidth is not a pan");
}

void capabilities()
{
    const QJsonObject session{
        {"identity", QJsonObject{{"model", "ANAN-G2"}, {"manufacturer", "Apache Labs"}}},
        {"capabilities", QJsonObject{
            {"maxSlices", 1}, {"maxPanadapters", 1}, {"canTransmit", true},
            {"sliceFrequencyControl", QJsonObject{{"authority", "engine"}, {"minimumHz", 10'000}, {"maximumHz", 61'440'000}}},
            {"receiveModeControl", QJsonObject{{"authority", "engine"}, {"modes", QJsonArray{"USB", "LSB"}}}},
            {"receiveFilterControl", QJsonValue::Null},
            {"receiveDspControl", QJsonObject{{"authority", "engine"}, {"maximumRitOffsetHz", 9999},
                {"features", QJsonObject{{"agcThreshold", QJsonArray{"USB", "LSB"}}, {"rit", QJsonArray{"USB"}}}}}},
            {"receivePanRfGainControl", QJsonObject{{"authority", "engine"}, {"minimumDb", -31}, {"maximumDb", 0}, {"stepDb", 1}}},
            {"radioSpeakerControl", QJsonObject{{"authority", "engine"}}}}}};
    const RadioCapabilities c = capabilitiesFrom(session, "med");
    check(c.family == "aetherd" && c.model == "ANAN-G2", "the family is aetherd; the model is the engine's radio");
    check(!c.canTransmit && c.txPowerMaxWatts == 0.0, "never transmit, whatever the engine says");
    check(c.clientSettingsDomains == RadioCapabilities::ClientSettingsDomains{},
          "no client settings domains: nothing is restored to the engine (rule 1)");
    check(c.sliceFrequencyControl.authority == SliceFrequencyControl::Authority::Engine
              && c.sliceFrequencyControl.maximumHz == 61'440'000,
          "frequency control mirrors the engine's record");
    check(c.receiveModeControl && c.receiveModeControl->modes == QStringList({"USB", "LSB"}), "modes mirror");
    check(!c.receiveFilterControl && !c.receiveAudioControl && !c.receivePanCenterControl,
          "a record the engine does not send stays absent");
    check(!c.panViewHold, "no Lock view hold: v1 does not say whether the engine's pan follows a tune");
    check(c.receiveDspControl && c.receiveDspControl->supports(ReceiveDspControl::Feature::Agc, "LSB")
              && c.receiveDspControl->supports(ReceiveDspControl::Feature::Rit, "USB")
              && !c.receiveDspControl->supports(ReceiveDspControl::Feature::Rit, "LSB")
              && !c.receiveDspControl->supports(ReceiveDspControl::Feature::Nb, "USB"),
          "DSP features keep their per-mode restriction");
    check(c.hasAgcThreshold && c.agcModes == QStringList({"med"}),
          "AGC: the threshold, and only the running mode is offered");
    check(c.receivePanRfGainControl && c.receivePanRfGainControl->minimumDb == -31, "RF gain range mirrors");
    check(c.radioSpeakerControl.has_value(), "the radio speaker mirrors");
    const RadioCapabilities empty = capabilitiesFrom({}, {});
    check(empty.family == "aetherd" && !empty.canTransmit && !empty.receiveModeControl && empty.agcModes.isEmpty(),
          "before the first snapshot nothing is offered");
}

void tailnetAdmission()
{
#ifdef HAVE_WEBSOCKETS
    const QHostAddress tailnet("100.101.102.103");
    const QHostAddress tailnetPeer("100.110.111.112");
    const QHostAddress wireguard("10.8.0.2");
    const QHostAddress wireguardPeer("10.8.0.3");
    const QHostAddress lan("192.168.50.10");
    using InterfaceAddress = RemoteEngineBackend::InterfaceAddress;
    const QList<InterfaceAddress> linuxInterfaces{
        {"tailscale0", {}, tailnet, 32}, {"wg0", {}, wireguard, 24}, {"eth0", {}, lan, 24}};
    check(RemoteEngineBackend::tailnetPathAdmitted(
              tailnet, tailnetPeer, InterfaceNaming::Linux, linuxInterfaces),
          "a Linux Tailscale peer is admitted");
    check(!RemoteEngineBackend::tailnetPathAdmitted(
              tailnet, lan, InterfaceNaming::Linux, linuxInterfaces),
          "a Tailscale exit route cannot admit an off-tailnet peer");
    check(RemoteEngineBackend::tailnetPathAdmitted(
              wireguard, wireguardPeer, InterfaceNaming::Linux, linuxInterfaces),
          "a Linux WireGuard peer on the tunnel subnet is admitted");
    check(!RemoteEngineBackend::tailnetPathAdmitted(
              wireguard, lan, InterfaceNaming::Linux, linuxInterfaces),
          "a Linux WireGuard peer outside the tunnel subnet is refused");
    check(!RemoteEngineBackend::tailnetPathAdmitted(lan, tailnetPeer, InterfaceNaming::Linux, linuxInterfaces),
          "LAN interfaces cannot admit Tailnet peers");
    check(!RemoteEngineBackend::tailnetPathAdmitted(QHostAddress("100.64.9.9"), tailnetPeer,
                                                    InterfaceNaming::Linux, linuxInterfaces),
          "an address on no known interface is refused");
    check(!RemoteEngineBackend::tailnetPathAdmitted({}, tailnetPeer, InterfaceNaming::Linux, linuxInterfaces)
              && !RemoteEngineBackend::tailnetPathAdmitted(tailnet, {}, InterfaceNaming::Linux, linuxInterfaces),
          "both socket addresses must be known");
    const QList<InterfaceAddress> macInterfaces{{"utun4", {}, tailnet, 32}, {"utun5", {}, wireguard, 24}};
    check(RemoteEngineBackend::tailnetPathAdmitted(
              tailnet, tailnetPeer, InterfaceNaming::MacOS, macInterfaces),
          "macOS recognizes a Tailscale-addressed utun interface");
    check(!RemoteEngineBackend::tailnetPathAdmitted(
              wireguard, wireguardPeer, InterfaceNaming::MacOS, macInterfaces),
          "an unrelated macOS utun is refused");
    const QList<InterfaceAddress> windowsInterfaces{{"{adapter-id}", "Tailscale", tailnet, 32}};
    check(RemoteEngineBackend::tailnetPathAdmitted(
              tailnet, tailnetPeer, InterfaceNaming::Windows, windowsInterfaces),
          "Windows uses the adapter's human-readable name");
#else
    std::printf("[SKIP] no Qt WebSockets: the backend is not built\n");
#endif
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    telemetryMapping();
#ifdef HAVE_WEBSOCKETS
    telemetryLifetime();
    subscriptionCompatibility();
    slowVitals();
    overflowRecovery();
#endif
    bucketSize();
    bucketCharges();
    latestWins();
    sliceMapping();
    panMapping();
    capabilities();
    tailnetAdmission();
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
