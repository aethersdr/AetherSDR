#include "core/control/ControlEngine.h"
#include "core/control/RemoteDisplaySession.h"
#include "core/backends/aetherd/RemoteEngineScheduler.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <cstdio>

using namespace AetherSDR::control;

namespace {
int errors = 0;
void check(bool ok, const char* name)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL %s\n", name);
        ++errors;
    }
}
QJsonObject result(const QJsonObject& reply) { return reply["result"].toObject(); }
bool refused(const QJsonObject& reply) { return reply.contains("error"); }

void run(ControlCredentials::Role role)
{
    ControlCredentials credentials;
    ControlEngine engine;
    QByteArray token;
    const auto record = ControlCredentials::generateRemote(role, &token);
    check(credentials.replace({record}) && engine.service.bindCredentials(&credentials), "credential");
    const ResourceAddress pan{"panadapter", "radio-1", "p"};
    check(engine.resources.upsert(pan, {{"owned", true}}), "owned pan");
    ControlSession session(&engine.resources, 4 * 1024 * 1024, SessionAuthorization::NetworkScoped);
    auto feed = std::make_shared<DisplayFeed>();
    bool current = true;
    quint64 epoch = 1;
    feed->current = [&] { return current; };
    feed->geometry = [&] { return epoch; };
    qint64 now = 10'000'000'000;
    int backlog = 0;
    bool revoke = false;
    QList<RemoteDisplayFrame> sent;
    auto provider = [&](const QString&) { return feed; };
    RemoteDisplaySession output(session, provider, {
        [&] { return backlog; },
        [&](const QByteArray& bytes) {
            const auto frame = RemoteDisplayFrame::decode(bytes);
            check(frame.has_value(), "decode sent bytes");
            if (frame) { sent.append(*frame); }
            if (revoke) { session.revokeAuthorization(); }
            return true;
        },
        [](const QJsonObject&) { return true; },
        [&] { return now; }});
    auto call = [&](const QString& method, const QJsonObject& params) {
        QJsonObject request{{"v", 1}, {"id", "req"}, {"method", method}, {"params", params}};
        if (method != "hello") { request["sessionId"] = session.sessionId(); }
        return engine.service.handle(QJsonDocument(request).toJson(QJsonDocument::Compact), &session).message;
    };
    const auto welcome = result(call("hello", {{"versions", QJsonArray{1}},
        {"auth", QJsonObject{{"scheme", "bearer"}, {"token", QString::fromLatin1(token.toHex())}}}}));
    check(welcome["capabilities"].toArray().contains("display.remote.open"), "offer");
    auto subscribe = [&] {
        return result(call("resource.subscribe", {{"resources", QJsonArray{
            QJsonObject{{"type", "panadapter"}, {"radioSession", "radio-1"}}}}}))["subscription"].toString();
    };
    const QString subscription = subscribe();
    QJsonObject params{{"pan","p"}, {"subscription","sub-wrong"}, {"radioSession","radio-1"},
        {"revision",QString::number(engine.resources.get(pan)->revision)}, {"format","f32le"},
        {"version",1}, {"view",RemoteView{30,15,2,100,true}.json()}};
    auto open = [&] { return call("display.remote.open", params); };
    check(refused(open()), "wrong subscription");
    params["subscription"] = subscription;
    auto publish = [&](bool row = false) {
        RemoteDisplayFrame frame;
        frame.waterfall = row;
        frame.flags = RemoteDisplayFrame::Geometry;
        frame.center = 2200;
        frame.span = 5500;
        frame.data.binsDbm = {-101,-70,-90,-99,-20};
        frame.low = -0.001;
        frame.high = 0.01;
        frame.epoch = epoch;
        feed->planes[row].offer(frame, [] { return true; });
    };
    publish();
    check(result(open())["binding"] == "1" && sent.isEmpty(), "open before delivery");
    output.flush();
    check(sent.isEmpty(), "fresh samples only");
    check(refused(open()), "duplicate");
    publish();
    backlog = 512 * 1024;
    output.flush();
    check(sent.isEmpty(), "blocked writer");
    publish();
    backlog = 0;
    output.flush();
    if (sent.size() != 1) { check(false, "one newest spectrum"); return; }
    check(sent.last().source == 3 && sent.last().ordinal == 1 && sent.last().data.sequence == 1
        && sent.last().data.binsDbm == QVector<float>{-70,-20}, "ordered projected spectrum");
    publish();
    publish(true);
    output.flush();
    check(sent.size() == 2 && sent.last().waterfall && sent.last().data.binsDbm.size() == 5, "late native row");
    ++epoch;
    now += 100000000;
    output.flush();
    check(sent.size() == 2, "prior epoch dropped");
    params["replace"] = "1";
    params["view"] = RemoteView{60,60,65504,65508,false}.json();
    check(refused(open()), "reject unaffordable replacement");
    publish();
    output.flush();
    check(sent.size() == 3 && sent.last().binding == 1, "refusal preserves old view");
    params["view"] = RemoteView{0,10,1,100,false}.json();
    check(result(open())["binding"] == "2", "fresh alias");
    check(refused(call("display.remote.close", {{"binding","1"}})), "late close");
    publish(true);
    output.flush();
    check(sent.last().binding == 2 && sent.last().ordinal == 4, "across replacement");
    check(result(call("display.remote.ack", {{"ordinal","3"}}))["outstandingBytes"].toInt() == 132,
          "retirement does not return credit");
    check(refused(call("display.remote.ack", {{"ordinal","5"}})), "future ordinal");
    check(!refused(call("resource.unsubscribe", {{"subscription",subscription}})), "unsubscribe");
    params.remove("replace");
    check(refused(open()), "obsolete subscription");
    params["subscription"] = subscribe();
    check(result(open())["binding"] == "3", "supersede before timer tick");
    const auto before = sent.size();
    current = false;
    publish(true);
    output.flush();
    current = true;
    publish(true);
    output.flush();
    check(sent.size() == before, "same ID cannot reclaim");
    check(engine.resources.upsert(pan, {{"owned", false}}), "foreign pan");
    params["revision"] = QString::number(engine.resources.get(pan)->revision);
    check(refused(open()), "foreign denied");
    check(engine.resources.upsert(pan, {{"owned", true}}), "owned again");
    params["revision"] = QString::number(engine.resources.get(pan)->revision);
    check(result(open())["binding"] == "4", "explicit reclaim");
    // Exercise admission with real resource selectors. Every rejected open
    // must leave the eight smaller subscriptions intact.
    for (int n = 1; n <= 8; ++n) {
        const ResourceAddress extra{"panadapter", "radio-1", QString("extra-%1").arg(n)};
        check(engine.resources.upsert(extra, {{"owned", true}}), "additional pan");
        params["pan"] = extra.id;
        params["revision"] = QString::number(engine.resources.get(extra)->revision);
        params["view"] = RemoteView{60,60,65504,65508,false}.json();
        check(refused(open()), "wide requests respect byte budget");
        params["view"] = RemoteView{5,0,128,1,true}.json();
        check(refused(open()) == (n == 8), "eight active pans at most");
    }
    revoke = true;
    publish(true);
    output.flush();
    now += 100000000;
    publish(true);
    output.flush();
    check(session.isRevoked() && sent.size() == before + 1, "revoked during write");
}

void scheduler()
{
    qint64 now = 0;
    AetherSDR::aetherd::RemoteEngineScheduler scheduler([&] { return now; });
    scheduler.setLimits({50, 1});
    scheduler.submitIntent("pan", "user", {});
    check(scheduler.enqueueDisplay("display.remote.ack", {{"ordinal","1"}}), "new ACK");
    check(!scheduler.enqueueDisplay("display.remote.ack", {{"ordinal","2"}}), "coalesce ACK");
    const auto ack = scheduler.takeNext();
    check(ack && ack->display && ack->params["ordinal"] == "2" && !scheduler.takeNext(), "charged once");
    scheduler.enqueueDisplay("display.remote.ack", {{"ordinal","3"}});
    now += 20;
    const auto user = scheduler.takeNext();
    check(user && !user->display && user->method == "user", "user control gets a turn");
    now += 20;
    const auto next = scheduler.takeNext();
    check(next && next->display, "credit progresses while intent in flight");
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    run(ControlCredentials::Role::RemoteObserve);
    run(ControlCredentials::Role::RemoteControl);
    scheduler();
    return errors ? 1 : 0;
}
