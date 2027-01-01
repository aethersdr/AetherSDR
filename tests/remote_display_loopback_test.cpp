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
#include <algorithm>
#include <array>
#include <cstdio>

using namespace AetherSDR;
using namespace AetherSDR::control;
using namespace AetherSDR::aetherd;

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
struct Counts {
    int total = 0;
    qint64 last = -1;
    qint64 longest = 0;
    std::array<int, 30> minutes{};
    void record(qint64 t, int duration)
    {
        if (t < 0 || t >= duration) { return; }
        longest = std::max(longest, t - std::max<qint64>(last, 0));
        last = t;
        ++total;
        ++minutes[t / 60000];
    }
};

int exercise(RemoteControlServer& server, const QString& pin,
             DisplayFeed& feed, bool second, int seconds)
{
    const int warmup = seconds == 1800 ? 5000 : 1000;
    const int duration = seconds * 1000;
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
            const int index = int(bins.front() + 120);
            if (index < 0 || index > 999) { ++errors; return; }
            const int peak = (index * 17) % 2046 + 2;
            for (int j = 0; j < bins.size(); ++j) {
                const float expected = j == (peak >> i) ? 1000.f : (j == 0 ? float(index - 120) : -125.f);
                if (bins[j] != expected) { ++errors; break; }
            }
            counts[2*i].record(now(), duration);
        });
        QObject::connect(&client, &IRadioBackend::receiveWaterfallReady, [&, i](const ReceiveWaterfallRow& row) {
            if (!row.current() || row.mapping.id != "test-pan" || !row.mapping.hasBlack
                || row.intensity.size() != 2460 || row.intensity[12] != float(row.timecode)
                || row.autoBlack != 0 || row.lowMhz != 14.0 || row.highMhz != 14.2) { ++errors; }
            counts[2*i + 1].record(now(), duration);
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
        const QJsonObject output{{"elapsedMs", now()}, {"native", counts[0].total},
            {"rows", counts[1].total}, {"reduced", counts[2].total}, {"reducedRows", counts[3].total},
            {"longestMs", counts[0].longest}, {"produced", eligible}, {"controls", sorted.size()},
            {"p95ms", sorted.value(sorted.size()*95/100)}, {"p99ms", sorted.value(sorted.size()*99/100)},
            {"errors", errors}, {"viewers", entries}};
        std::printf("%s\n", QJsonDocument(output).toJson(QJsonDocument::Compact).constData());
        std::fflush(stdout);
    };
    while (now() < duration && !errors) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 4);
        const qint64 t = now();
        if (t >= duration) { break; }
        const qint64 tick = (t + warmup) * 30 / 1000;
        if (tick >= frames) {
            frames = int(tick) + 1;
            RemoteDisplayFrame f;
            f.epoch = 1;
            f.flags = RemoteDisplayFrame::Geometry | RemoteDisplayFrame::Pixels;
            f.center = 14100000;
            f.span = 192000;
            f.height = 256;
            f.data.decodeScale = {-140, 0, 1};
            f.data.binsDbm.fill(-125, 2048);
            const int mark = frames % 999 + 1;
            f.data.binsDbm[0] = float(mark - 120);
            f.data.binsDbm[(mark * 17) % 2046 + 2] = 1000;
            feed.planes[0].offer(f, [] { return true; });
            eligible += t >= 0;
            if (!(tick % 2)) {
                f.waterfall = true;
                f.flags = RemoteDisplayFrame::Geometry | RemoteDisplayFrame::Black;
                f.low = 14.0;
                f.high = 14.2;
                f.timecode = quint32(frames);
                f.data.binsDbm.fill(123.f, 2460);
                f.data.binsDbm[12] = float(frames);
                feed.planes[1].offer(f, [] { return true; });
                rows += t >= 0;
            }
        }
        if (started >= 0 && !RemoteDisplayTestPeer::waiting(viewers[0])) {
            latency.append(t - started);
            started = -1;
        }
        if (t >= nextPoll && started < 0) {
            nextPoll += 250;
            started = t;
            RemoteDisplayTestPeer::poll(viewers[0]);
        }
        if (t >= minute) {
            report();
            minute += 60000;
        }
        QThread::msleep(1);
    }
    report();
    const std::array<int, 4> expected{30,15,10,5};
    for (int i = 0; i < (second ? 4 : 2); ++i) {
        errors += counts[i].total * 100 < seconds * expected[i] * 95;
    }
    if (seconds == 1800) {
        errors += *std::min_element(counts[0].minutes.begin(), counts[0].minutes.end()) < 1500;
    }
    errors += eligible < seconds*30 - seconds/100 || rows < seconds*15 - seconds/100;
    errors += latency.size() < seconds * 3;
    for (auto& client : viewers) {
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
    if (bench && exercise(server, pin, *feed, false, 1800)) { return 1; }
    return exercise(server, pin, *feed, true, bench ? 1800 : 5) ? 1 : 0;
}
