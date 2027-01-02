// Read-only client of an already connected local aetherd. No radio verbs.
#include "core/control/DisplayValidation.h"
#include "core/control/LocalControlServer.h"
#include "core/control/LocalCredentialHandshake.h"
#include "core/control/LocalDisplay.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace AetherSDR::control;
using namespace AetherSDR::control::display;

namespace {
class Observer {
public:
    bool connect(const QString& name)
    {
        const QString endpoint = LocalControlServer::clientEndpoint(name);
        if (endpoint.isEmpty()) { return false; }
        m_socket.setReadBufferSize(262145);
        m_socket.connectToServer(endpoint);
        if (!m_socket.waitForConnected(3000) || !localServerIsCurrentUser(m_socket.socketDescriptor())) {
            return false;
        }
        const QJsonObject hello = call("hello", {{"versions", QJsonArray{1}}});
        m_session = hello.value("sessionId").toString();
        return !m_session.isEmpty() && hello.value("capabilities").toArray().contains("display.local.open");
    }

    QJsonObject call(const QString& method, const QJsonObject& params, QJsonObject* error = nullptr)
    {
        const QString id = QString::number(++m_next);
        QJsonObject request{{"v", 1}, {"id", id}, {"method", method}, {"params", params}};
        if (!m_session.isEmpty()) { request.insert("sessionId", m_session); }
        const QByteArray bytes = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
        if (m_socket.write(bytes) != bytes.size()) { return {}; }
        m_socket.flush();
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 5000 && m_socket.state() == QLocalSocket::ConnectedState) {
            if (!m_socket.canReadLine()) {
                if (m_socket.bytesAvailable() >= m_socket.readBufferSize()) { return {}; }
                m_socket.waitForReadyRead(50);
                continue;
            }
            const QJsonObject reply = QJsonDocument::fromJson(m_socket.readLine()).object();
            if (reply.value("event") == "resource.changed" || reply.value("event") == "resource.removed") {
                continue;
            }
            if (reply.value("id") != id) { return {}; }
            if (error) { *error = reply.value("error").toObject(); }
            return reply.value("result").toObject();
        }
        return {};
    }

    QJsonObject open(const QString& pan, int bins, int hz)
    {
        const auto baseline = call("resource.subscribe", {{"resources", QJsonArray{
            QJsonObject{{"type", "panadapter"}, {"radioSession", "radio-1"}}}}});
        QJsonObject selected;
        for (const QJsonValue entry : baseline.value("resources").toArray()) {
            const auto item = entry.toObject();
            const auto value = item.value("value").toObject();
            const auto id = item.value("resource").toObject().value("id");
            if (!value.value("owned").toBool() || (!pan.isEmpty() && id != pan)) { continue; }
            if (!selected.isEmpty()) { return {}; }
            selected = item;
        }
        if (selected.isEmpty()) { return {}; }
        const QJsonObject address = selected.value("resource").toObject();
        QJsonObject params{{"version", 1}, {"radioSession", "radio-1"}, {"panadapter", address.value("id")},
            {"revision", selected.value("revision")}, {"spectrumBins", bins}, {"spectrumHz", hz},
            {"waterfallBins", bins}, {"waterfallHz", hz}};
        QJsonObject error;
        const QJsonObject result = call("display.local.open", params, &error);
        if (error.value("code") != "request.conflict" || !error.value("retryable").toBool()) {
            return result;
        }
        // Refresh only this pan, once. A lost reply may already have reserved a binding.
        const QJsonObject fresh = call("resource.get", {{"resource", address}});
        if (fresh.value("resource").toObject() != address
            || !fresh.value("value").toObject().value("owned").toBool()) { return {}; }
        params.insert("revision", fresh.value("revision"));
        return call("display.local.open", params);
    }

    bool connected()
    {
        QCoreApplication::processEvents();
        for (int count = 0; count < 64 && m_socket.canReadLine(); ++count) {
            const auto event = QJsonDocument::fromJson(m_socket.readLine()).object().value("event");
            if (event != "resource.changed" && event != "resource.removed") { return false; }
        }
        return m_socket.state() == QLocalSocket::ConnectedState
            && m_socket.bytesAvailable() < m_socket.readBufferSize();
    }

private:
    QLocalSocket m_socket;
    QString m_session;
    int m_next = 0;
};

struct Stats {
    quint64 seen = 0;
    quint64 last = 0;
    quint64 source = 0;
    qint64 firstMs = -1;
    qint64 previousMs = 0;
    qint64 gapMs = 0;
    qint64 periodMs = 6000;
    bool stale = false;

    void observe(const Frame& f, qint64 elapsed, int hz)
    {
        if (!seen) {
            firstMs = elapsed;
        } else {
            const qint64 gap = elapsed - previousMs;
            gapMs = std::max(gapMs, gap);
            if (!stale) {
                periodMs = std::max<qint64>((1000 + hz - 1) / hz, seen == 1 ? gap : (7 * periodMs + gap) / 8);
            }
        }
        previousMs = elapsed;
        stale = false;
        ++seen;
        last = f.sequence;
        source = f.source;
    }

    void print(unsigned plane) const
    {
        std::printf("plane=%u seen=%llu published=%llu offered=%llu first_ms=%lld max_gap_ms=%lld\n",
            plane, static_cast<unsigned long long>(seen), static_cast<unsigned long long>(last),
            static_cast<unsigned long long>(source), static_cast<long long>(firstMs),
            static_cast<long long>(gapMs));
    }
};

// Portable graymap, chronological waterfall below a peak-preserving spectrum.
// A white separator marks missing publications. Bound output independently of runtime.
class Plot {
public:
    void add(Plane plane, const Frame& f, bool gap)
    {
        if (plane == Plane::Waterfall && m_rows.size() >= kWidth * 1024) { return; }
        QByteArray row(kWidth, 0);
        const auto [lo, hi] = std::minmax_element(f.samples.begin(), f.samples.end());
        const double range = std::max(0.001, double(*hi) - *lo);
        for (size_t x = 0; x < kWidth; ++x) {
            const size_t begin = x * f.samples.size() / kWidth;
            const size_t end = std::max(begin + 1, (x + 1) * f.samples.size() / kWidth);
            const float peak = *std::max_element(f.samples.begin() + begin, f.samples.begin() + end);
            row[x] = char(quint8(240 * ((double(peak) - *lo) / range)));
        }
        if (plane == Plane::Spectrum) {
            m_trace = row;
        } else {
            if (gap) { m_rows.append(QByteArray(kWidth, char(255))); }
            m_rows.append(row);
        }
    }
    bool write(const QString& path) const
    {
        QFile file(path);
        if (m_trace.isEmpty() || m_rows.isEmpty() || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            return false;
        }
        QByteArray image = "P5\n1024 " + QByteArray::number(257 + m_rows.size() / kWidth) + "\n255\n";
        QByteArray trace(256 * kWidth, 0);
        for (int x = 0; x < kWidth; ++x) {
            trace[(250 - quint8(m_trace[x])) * kWidth + x] = char(255);
        }
        image += trace + QByteArray(kWidth, char(255)) + m_rows;
        return file.write(image) == image.size() && file.flush();
    }
private:
    static constexpr int kWidth = 1024;
    QByteArray m_trace;
    QByteArray m_rows;
};

int error(const char* reason)
{
    std::fprintf(stderr, "%s\n", reason);
    return 1;
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName("aetherd");
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOptions({{"socket", "Local daemon socket name.", "name"},
                       {"pan", "Owned pan ID (required if ambiguous).", "id"},
                       {"seconds", "Observation duration (1..3600).", "seconds", "10"},
                       {"bins", "Maximum samples per plane.", "count", "65535"},
                       {"hz", "Publication ceiling per plane.", "rate", "60"},
                       {"hold-ms", "Hold the first spectrum view for this long.", "ms", "0"},
                       {"plot", "Write a new normalized grayscale PGM.", "file"},
                       {"validate", "Print sampled frame digests."}});
    parser.process(app);
    const int seconds = parser.value("seconds").toInt();
    const int hold = parser.value("hold-ms").toInt();
    const int hz = parser.value("hz").toInt();
    const int bins = parser.value("bins").toInt();
    if (!parser.isSet("socket") || seconds < 1 || seconds > 3600 || hold < 0 || hold >= seconds * 1000
        || !Format{bins, hz}.valid() || !bins) { parser.showHelp(2); }
    Observer observer;
    if (!observer.connect(parser.value("socket"))) { return error("Local display capability unavailable"); }
    const auto descriptor = observer.open(parser.value("pan"), bins, hz);
    Reader reader;
    if (!reader.attach(descriptor)) { return error("Cannot select or attach display. Check pan and capacity."); }
    const auto id = descriptor.value("binding");
    if (!observer.call("display.local.ready", {{"binding", id}, {"nonce", descriptor.value("nonce")}})
            .value("accepted").toBool()) { return error("Display readiness refused"); }
    bool held = false;
    Stats stats[2];
    Plot plot;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < seconds * 1000) {
        if (!observer.connected() || reader.state() != State::Live) {
            return error(reader.state() == State::Oversize ? "Sample cap exceeded" : "Display retired");
        }
        for (Plane plane : {Plane::Spectrum, Plane::Waterfall}) {
            Stats& s = stats[unsigned(plane)];
            const auto view = reader.read(plane);
            if (!view || !view->current()) {
                if (!s.stale && (s.seen ? reader.stale(plane, s.periodMs) : timer.elapsed() > 18000)) {
                    std::fprintf(stderr, "plane=%u %s\n", unsigned(plane), s.seen ? "stale" : "waiting");
                    s.stale = true;
                }
                continue;
            }
            const Frame& f = view->frame();
            if (hold && plane == Plane::Spectrum && !held) {
                held = true;
                const auto digest = validationDigest(id.toString(), plane, f);
                QThread::msleep(hold);
                if (!observer.connected() || !view->current()
                    || validationDigest(id.toString(), plane, f) != digest) { return error("Held view changed"); }
                continue;
            }
            if (parser.isSet("validate") && !s.seen) {
                std::printf("FORMAT plane=%u count=%zu level=%u bounds=%d low=%.9f high=%.9f "
                            "scale=%llu min=%.2f max=%.2f black=%d coherent=%d\n", unsigned(plane),
                            f.samples.size(), unsigned(f.level), int(f.boundsKnown), f.lowMhz, f.highMhz,
                            static_cast<unsigned long long>(f.scaleGeneration), f.minDbm, f.maxDbm,
                            int(f.black.has_value()), int(f.coherent));
            }
            if (parser.isSet("validate") && f.sequence % 10 == 1) {
                std::printf("READ %u %llu %s\n", unsigned(plane), static_cast<unsigned long long>(f.sequence),
                            validationDigest(id.toString(), plane, f).constData());
            }
            if (parser.isSet("plot")) { plot.add(plane, f, s.stale || (s.last && f.sequence != s.last + 1)); }
            s.observe(f, timer.elapsed(), hz);
        }
        QThread::msleep(1);
    }
    const bool closed = observer.call("display.local.close", {{"binding", id}}).value("accepted").toBool();
    stats[0].print(0);
    stats[1].print(1);
    if (!closed || reader.state() != State::Retired || !stats[0].seen || !stats[1].seen) {
        return error("Missing display data or retirement");
    }
    if (parser.isSet("plot") && !plot.write(parser.value("plot"))) { return error("Cannot write plot"); }
    return 0;
}
