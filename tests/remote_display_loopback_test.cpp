#include "RemoteControlTestFiles.h"
#include "TestSettingsProfile.h"
#include "core/backends/aetherd/RemoteEngineBackend.h"
#include "core/control/RemoteControlServer.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QThread>
#include <QWebSocket>
#include <algorithm>
#include <array>
#include <cstdio>
#include <utility>

using namespace AetherSDR;
using namespace AetherSDR::control;
using namespace AetherSDR::aetherd;

namespace AetherSDR::control {
struct RemoteDisplayServerTestPeer {
    static void fragment(RemoteControlServer& server)
    {
        for (const auto& [socket, client] : server.m_clients) {
            socket->setOutgoingFrameSize(1024);
        }
    }
};
}

namespace AetherSDR::aetherd {
struct RemoteDisplayTestPeer {
    static void poll(RemoteEngineBackend& client)
    {
        client.m_scheduler.enqueuePlain("resource.get", {{"resource", QJsonObject{
            {"type", "panadapter"}, {"radioSession", "radio-1"}, {"id", "test-pan"}}}});
        client.schedulePump();
    }
    static bool waiting(RemoteEngineBackend& client)
    {
        for (const auto& request : std::as_const(client.m_pending)) {
            if (request.method == "resource.get") { return true; }
        }
        return false;
    }
};
}

namespace {
int lifecycle(RemoteControlServer& server, const QString& pin, DisplayFeed& feed)
{
    using Client = RemoteEngineBackend;
    const auto until = [](const auto& predicate, const char* why) {
        QElapsedTimer timer;
        timer.start();
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            if (predicate()) { return true; }
            QThread::msleep(2);
        } while (timer.elapsed() < 5000);
        std::fprintf(stderr, "FAIL %s\n", why);
        return false;
    };
    const auto stream = [](const Client& c) {
        const auto a = c.displaySummary()["streams"].toArray();
        return a.isEmpty() ? QJsonObject{} : a.first().toObject();
    };
    const auto bound = [&](const Client& c, int id) {
        return stream(c)["binding"] == QString::number(id);
    };
    int errors = 0;
    int width = 0;
    int deliveries = 0;
    ReceiveSpectrumFrame held;
    std::array<Client, 4> clients;
    Client& live = clients.front();
    Client& slow = clients[1];
    Client& plain = clients[2];
    Client& custom = clients.back();
    QObject::connect(&live, &IRadioBackend::receiveSpectrumReady, [&](const ReceiveSpectrumFrame& f) {
        ++deliveries;
        held = f;
        width = int(f.binsDbm.size());
    });
    RadioConnectRequest request;
    request.serial = pin;
    request.host = "127.0.0.1";
    request.port = server.serverPort();
    for (auto& client : clients) {
        client.connectRadio(request);
        client.configureDisplay(std::nullopt);
    }
    const RemoteView native{30,0,8192,1,false};
    live.configureDisplay(native);
    slow.configureDisplay(native, {}, 5000);
    custom.configureDisplay(native);
    if (!until([&] {
            return server.sessionCount() == 4 && plain.isConnected() && bound(live,1)
                && bound(slow,1) && bound(custom,1);
        }, "four paired sessions")) { return 1; }
    RemoteDisplayServerTestPeer::fragment(server);
    RemoteDisplayFrame f;
    f.epoch = 1;
    f.flags = RemoteDisplayFrame::Geometry;
    f.center = 14100000;
    f.span = 192000;
    auto publish = [&](int n) {
        f.data.binsDbm.fill(-105.f, n);
        f.data.binsDbm.last() = -19.f;
        feed.planes[0].offer(f, [] { return true; });
    };
    publish(50);
    if (!until([&] { return width == 50; }, "no synthetic padding")) { return 1; }
    const auto first = held;
    publish(1024);
    if (!until([&] { return width == 1024; }, "reassembled full width")) { return 1; }
    custom.configureDisplay(RemoteView{60,60,65504,65508,false});
    if (!until([&] { return !stream(custom)["error"].toString().isEmpty(); }, "admission")) { return 1; }
    const auto before = stream(custom)["count"].toInteger();
    publish(1024);
    if (!until([&] { return stream(custom)["count"].toInteger() > before && bound(custom,1); },
               "refusal leaves old feed live")) { return 1; }
    custom.configureDisplay(RemoteView{10,0,128,1,true});
    if (!until([&] { return bound(custom,2); }, "replace without reconnect")) { return 1; }
    publish(1024);
    if (!until([&] { return stream(custom)["output"] == 128; }, "live projection")) { return 1; }
    if (!first.current() || !bound(live,1)) { ++errors; }
    custom.configureDisplay(std::nullopt);
    if (!until([&] { return stream(custom).isEmpty(); }, "explicit close")) { return 1; }
    QElapsedTimer duration;
    duration.start();
    while (duration.elapsed() < 1800) {
        publish(8192);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 4);
        QThread::msleep(9);
    }
    RemoteDisplayTestPeer::poll(slow);
    if (!until([&] { return !RemoteDisplayTestPeer::waiting(slow); }, "control during stall")) { return 1; }
    if (stream(slow)["throttles"].toInteger() < 1 || deliveries < 35 || width != 8192
        || plain.displaySummary()["messages"].toInteger() != 0 || !plain.isConnected()) {
        std::fprintf(stderr, "FAIL isolated backpressure\n");
        ++errors;
    }
    // An event loop gap must fence the existing lease before a fresh observation.
    QThread::msleep(1050);
    if (!until([&] { return !held.current() && bound(live,2); }, "resume with fresh binding")) { return 1; }
    const int paused = deliveries;
    publish(2048);
    if (!until([&] { return width == 2048; }, "resume current frame")) { return 1; }
    if (deliveries != paused + 1 || !held.current()) { ++errors; }
    if (!until([&] {
            const auto summary = live.displaySummary();
            return summary["credited"].toString().toLongLong() == summary["messages"].toInteger();
        }, "final partial ACK")) { return 1; }
    for (auto& client : clients) { client.disconnectRadio(); }
    errors += held.current();
    if (!until([&] { return !server.sessionCount(); }, "release all slots")) { return 1; }
    return errors;
}

struct Counts {
    int total = 0;
    int source = 0;
    qint64 last = -1;
    qint64 longest = 0;
    std::array<int, 30> minutes{};
    bool record(qint64 t, int duration, int id, int warmup)
    {
        if (id <= source) { return false; }
        source = id;
        if (t < 0 || t >= duration || id <= warmup * 30 / 1000) { return true; }
        longest = std::max(longest, t - std::max<qint64>(last, 0));
        last = t;
        ++total;
        ++minutes[t / 60000];
        return true;
    }
};

int exercise(RemoteControlServer& server, const QString& pin,
             DisplayFeed& feed, bool second, int seconds)
{
    const int warmup = seconds == 1800 ? 5000 : 1000;
    // CTest checks a finite number of observations, including the last
    // asynchronous reply. The benchmark always ends at the fixed deadline.
    const int duration = seconds * 1000;
    const int deadline = seconds == 1800 ? duration : duration + 250;
    const int ticks = (warmup + duration) * 30 / 1000;
    int errors = 0;
    std::array<RemoteEngineBackend, 2> viewers;
    std::array<Counts, 4> counts;
    QElapsedTimer timer;
    timer.start();
    auto now = [&] { return timer.elapsed() - warmup; };
    for (int i = 0; i <= int(second); ++i) {
        auto& client = viewers[i];
        QObject::connect(&client, &IRadioBackend::connectionError, [&](const QString& why) {
            std::fprintf(stderr, "connection error %s\n", qPrintable(why));
            ++errors;
        });
        QObject::connect(&client, &IRadioBackend::receiveSpectrumReady, [&, i](const ReceiveSpectrumFrame& f) {
            const auto& bins = f.binsDbm;
            const auto& sent = feed.planes[0].frame.data.binsDbm;
            if (!f.current() || f.mapping.id != "test-pan" || bins.size() != (i ? 1024 : 2048)
                || sent.size() != 2048 || !f.decodeScale.valid()) {
                ++errors;
                return;
            }
            const int id = int(bins.front() + 120);
            if (id < 1 || id > (seconds + warmup / 1000) * 30) { ++errors; return; }
            const int index = id % 999 + 1;
            const int peak = (index * 17) % 2046 + 2;
            for (int j = 0; j < bins.size(); ++j) {
                const float expected = j == (peak >> i) ? 1000.f : (j == 0 ? float(id - 120) : -125.f);
                if (bins[j] != expected) { ++errors; break; }
            }
            errors += !counts[2*i].record(now(), deadline, id, warmup);
        });
        QObject::connect(&client, &IRadioBackend::receiveWaterfallReady, [&, i](const ReceiveWaterfallRow& row) {
            if (!row.current() || row.mapping.id != "test-pan" || !row.mapping.hasBlack
                || row.intensity.size() != 2460 || row.intensity[12] != float(row.timecode)
                || row.autoBlack != 0 || row.lowMhz != 14.0 || row.highMhz != 14.2) { ++errors; }
            errors += !counts[2*i + 1].record(now(), deadline, int(row.timecode), warmup);
        });
        RadioConnectRequest request;
        request.serial = pin;
        request.host = "127.0.0.1";
        request.port = server.serverPort();
        client.connectRadio(request);
        client.configureDisplay(i ? RemoteView{10, 5, 1024, 2460, true} : RemoteView{30, 15, 2048, 2460, false});
    }
    int frames = 0;
    int eligible = 0;
    int rows = 0;
    int nextPoll = 0;
    qint64 started = -1;
    QVector<qint64> latency;
    qint64 minute = 0;
    const auto report = [&] {
        auto sorted = latency;
        std::sort(sorted.begin(), sorted.end());
        QJsonArray entries;
        for (int i = 0; i <= int(second); ++i) {
            entries.append(viewers[i].displaySummary());
        }
        QJsonArray gaps;
        QJsonArray slowest;
        const int complete = int(std::clamp<qint64>(now() / 60000, 0, 30));
        for (int i = 0; i < (second ? 4 : 2); ++i) {
            const auto& c = counts[i];
            gaps.append(std::max(c.longest, std::min<qint64>(duration, now()) - c.last));
            slowest.append(complete ? *std::min_element(c.minutes.begin(), c.minutes.begin() + complete) : 0);
        }
        const QJsonObject output{{"elapsedMs", now()}, {"native", counts[0].total},
            {"rows", counts[1].total}, {"reduced", counts[2].total}, {"reducedRows", counts[3].total},
            {"longestMs", gaps}, {"slowestMinute", slowest}, {"producedRows", rows}, {"produced", eligible}, {"controls", sorted.size()},
            {"p95ms", sorted.value(sorted.size()*95/100)}, {"p99ms", sorted.value(sorted.size()*99/100)},
            {"errors", errors}, {"viewers", entries}};
        std::printf("%s\n", QJsonDocument(output).toJson(QJsonDocument::Compact).constData());
        std::fflush(stdout);
    };
    while (now() < deadline && !errors) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 4);
        const qint64 t = now();
        if (t >= deadline) { break; }
        // Schedule every tick against the same monotonic origin. A late
        // wake advances one frame, never a burst after the deadline.
        const qint64 tick = frames;
        if (frames < ticks && (t + warmup) * 30 >= tick * 1000) {
            ++frames;
            RemoteDisplayFrame f;
            f.epoch = 1;
            f.flags = RemoteDisplayFrame::Geometry | RemoteDisplayFrame::Pixels;
            f.center = 14100000;
            f.span = 192000;
            f.height = 256;
            f.data.decodeScale = {-140, 0, 1};
            f.data.binsDbm.fill(-125, 2048);
            const int mark = frames % 999 + 1;
            f.data.binsDbm[0] = float(frames - 120);
            f.data.binsDbm[(mark * 17) % 2046 + 2] = 1000;
            feed.planes[0].offer(f, [] { return true; });
            eligible += tick >= warmup * 30 / 1000;
            if (!(tick % 2)) {
                f.waterfall = true;
                f.flags = RemoteDisplayFrame::Geometry | RemoteDisplayFrame::Black;
                f.low = 14.0;
                f.high = 14.2;
                f.timecode = quint32(frames);
                f.data.binsDbm.fill(123.f, 2460);
                f.data.binsDbm[12] = float(frames);
                feed.planes[1].offer(f, [] { return true; });
                rows += tick >= warmup * 30 / 1000;
            }
        }
        if (started >= 0 && !RemoteDisplayTestPeer::waiting(viewers[0])) {
            latency.append(t - started);
            started = -1;
        }
        if (t < duration && t >= nextPoll && started < 0) {
            nextPoll += 250;
            started = t;
            RemoteDisplayTestPeer::poll(viewers[0]);
        }
        if (t >= minute) {
            report();
            minute += 60000;
        }
        QThread::msleep(2);
    }
    report();
    const std::array<int, 4> expected{30,15,10,5};
    for (int i = 0; i < (second ? 4 : 2); ++i) {
        errors += counts[i].total * 100 < seconds * expected[i] * 95;
    }
    if (seconds == 1800) {
        errors += *std::min_element(counts[0].minutes.begin(), counts[0].minutes.end()) < 1500;
    }
    errors += eligible != seconds*30 || rows != seconds*15;
    errors += latency.size() < seconds * 3;
    for (int i = 0; i <= int(second); ++i) {
        auto& client = viewers[i];
        const auto streams = client.displaySummary()["streams"].toArray();
        errors += streams.size() != 2;
        for (const auto& entry : streams) {
            const auto stats = entry.toObject();
            const bool row = stats["plane"] == "waterfall";
            errors += stats["rate"].toInt() != expected[2 * i + int(row)];
            errors += stats["native"].toInt() != (row ? 2460 : 2048);
            errors += stats["output"].toInt() != (row ? 2460 : (i ? 1024 : 2048));
        }
        for (const auto& method : client.sentMethodsForTest()) {
            if (method != "resource.subscribe" && method != "resource.get"
                && !method.startsWith("display.remote.")) { ++errors; }
        }
        client.disconnectRadio();
    }
    QElapsedTimer release;
    release.start();
    while (server.sessionCount() && release.elapsed() < 2000) {
        QCoreApplication::processEvents();
    }
    return errors + int(server.sessionCount());
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile("remote-display");
    RemoteControlTestFiles files;
    if (!profile.isValid() || !files.prepareRuntime()) { return 1; }
    QCoreApplication app(argc, argv);
    const QString openssl = QStandardPaths::findExecutable("openssl");
    if (openssl.isEmpty()) { return 77; }
    QString reason;
    const auto identity = files.makeIdentity(openssl, reason);
    if (!identity) { return 1; }
    const QString pin = RemoteControlServer::certificateSha256(*identity);
    ControlEngine engine;
    ControlCredentials credentials;
    QByteArray secret;
    auto record = ControlCredentials::generateRemote(ControlCredentials::Role::RemoteObserve, &secret);
    record.name = "display observer";
    if (!credentials.replace({}) || !credentials.add(record) || !engine.service.bindCredentials(&credentials)) {
        return 1;
    }
    engine.resources.upsert({"radioSession", {}, "radio-1"}, {{"id", "radio-1"}, {"connected", true}});
    engine.resources.upsert({"panadapter", "radio-1", "test-pan"},
        {{"id", "test-pan"}, {"owned", true}, {"centerHz", 14100000}, {"bandwidthHz", 192000}});
    RemoteControlServer server(engine, RemoteControlServer::Mode::Secure);
    auto feed = std::make_shared<DisplayFeed>();
    feed->current = [] { return true; };
    feed->geometry = [] { return quint64(1); };
    server.setDisplayProvider([feed](const QString&) { return feed; });
    if (!server.setTlsConfiguration(*identity)) { return 1; }
    if (!server.listen({QHostAddress::LocalHost, 0}, &reason)) { return 77; }
    if (!server.startServing()) { return 1; }
    const QString url = QStringLiteral("wss://127.0.0.1:%1").arg(server.serverPort());
    RemoteEngineCredentials::setSession({pin, "loopback", url, {}, QString::fromLatin1(secret.toHex())});
    const bool bench = app.arguments().contains("--benchmark");
    if (!bench && lifecycle(server, pin, *feed)) { return 1; }
    if (bench && exercise(server, pin, *feed, false, 1800)) { return 1; }
    return exercise(server, pin, *feed, true, bench ? 1800 : 5) ? 1 : 0;
}
