#include "core/backends/aetherd/RemoteEngineBackend.h"
#include "core/backends/aetherd/RemoteEngineStore.h"
#include <QByteArray>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QTimer>
#include <cstdio>

using namespace AetherSDR;
using namespace AetherSDR::aetherd;

namespace {
int report(int status, const QString& outcome, QJsonObject data = {})
{
    data.insert("outcome", outcome);
    std::printf("%s\n", QJsonDocument(data).toJson(QJsonDocument::Compact).constData());
    return status;
}
}

int main(int argc, char** argv)
{
#ifdef Q_OS_MACOS
    // The Keychain completion runs on the native main dispatch queue,
    // as in the daemon's credential path. Select it for this event loop only.
    const QByteArray prior = qgetenv("QT_EVENT_DISPATCHER_CORE_FOUNDATION");
    qputenv("QT_EVENT_DISPATCHER_CORE_FOUNDATION", "1");
#endif
    QCoreApplication app(argc, argv);
#ifdef Q_OS_MACOS
    if (prior.isNull()) {
        qunsetenv("QT_EVENT_DISPATCHER_CORE_FOUNDATION");
    } else {
        qputenv("QT_EVENT_DISPATCHER_CORE_FOUNDATION", prior);
    }
#endif
    app.setOrganizationName("AetherSDR");
    app.setApplicationName("AetherSDR");
    QCommandLineParser parser;
    parser.setApplicationDescription("Observe a previously paired engine. Never connects or controls its radio.");
    parser.addHelpOption();
    parser.addOptions({
        {"engine", "Saved engine certificate SHA-256 fingerprint.", "id"},
        {"tailnet", "Use the saved tunnel route."},
        {"pan", "Engine pan ID (required for multiple pans).", "id"},
        {"seconds", "Measurement seconds (2 to 3600).", "seconds", "10"},
        {"view", "Delivery options as a JSON object.", "json"},
        {"replace", "Replace with this JSON view halfway through.", "json"},
        {"slow-ms", "Intentionally delay credit (0 to 5000 ms).", "ms", "0"}
    });
    if (!parser.parse(app.arguments()) || !parser.positionalArguments().isEmpty()) {
        return report(2, "invalid-arguments");
    }
    if (parser.isSet("help")) { parser.showHelp(); }
    const QString id = parser.value("engine");
    const QString pan = parser.value("pan");
    const int seconds = parser.value("seconds").toInt();
    bool ok = false;
    const int delay = parser.value("slow-ms").toInt(&ok);
    const auto parse = [&](const QString& key) {
        return control::RemoteView::parse(QJsonDocument::fromJson(parser.value(key).toUtf8()).object());
    };
    const auto first = parser.isSet("view") ? parse("view") : control::RemoteView::fromEnvironment();
    const auto second = parse("replace");
    if (id.isEmpty() || !ok || delay < 0 || delay > 5000 || seconds < 2 || seconds > 3600
        || !first || (parser.isSet("replace") && !second)) {
        return report(2, "invalid-arguments");
    }
    RemoteEngineBackend client;
    QTimer timeout;
    timeout.setSingleShot(true);
    int exitCode = 0;
    bool finished = false;
    const auto finish = [&](int status, const QString& outcome) {
        if (finished) { return; }
        finished = true;
        exitCode = report(status, outcome, client.displaySummary());
        client.disconnectRadio();
        app.quit();
    };
    QObject::connect(&timeout, &QTimer::timeout, &app, [&] { finish(3, "keychain-timeout"); });
    timeout.setTimerType(Qt::PreciseTimer);
    timeout.start(30000);
    QSet<QString> pans;
    QObject::connect(&client, &IRadioBackend::panCenterBandwidthChanged, &app,
        [&](const QString& key, double, double) {
            pans.insert(key);
            if (pans.size() > 1 && pan.isEmpty()) {
                QTimer::singleShot(0, &app, [&] { finish(2, "select-pan"); });
            }
        });
    QObject::connect(&client, &IRadioBackend::connectionError, &app, [&] { finish(8, "transport-failure"); });
    QObject::connect(&client, &IRadioBackend::disconnected, &app, [&] { finish(8, "transport-failure"); });
    QObject::connect(&client, &IRadioBackend::connected, &app, [&] {
        timeout.stop();
        if (second) {
            QTimer::singleShot(seconds * 500, &app, [&] {
                report(0, "before-replacement", client.displaySummary());
                client.configureDisplay(*second, pan, delay);
            });
        }
        QTimer::singleShot(seconds * 1000, &app, [&] {
            const auto data = client.displaySummary();
            if (!data["supported"].toBool()) { finish(4, "unsupported"); return; }
            const auto streams = data["streams"].toArray();
            if (streams.isEmpty()) { finish(5, "no-owned-source"); return; }
            for (const auto& stream : streams) {
                const auto obj = stream.toObject();
                if (!obj["error"].toString().isEmpty()) { finish(6, "refused"); return; }
                if (obj["state"] == "oversize") { finish(7, "oversize"); return; }
                if (obj["state"] == "throttled") { finish(9, "slow-consumer"); return; }
                if (obj["state"] != "active" || !obj["count"].toInteger()) {
                    finish(7, obj["count"].toInteger() ? "stale" : "waiting");
                    return;
                }
            }
            finish(0, "healthy");
        });
    });
    RemoteEngineStore::primeReadOnly(id, &app, [&](bool loaded) {
        if (!loaded) { finish(3, "pairing-unavailable"); return; }
        timeout.stop();
        QTimer::singleShot(10000, &app, [&] {
            if (!client.isConnected()) { finish(8, "transport-failure"); }
        });
        RadioConnectRequest request;
        request.serial = id;
        if (parser.isSet("tailnet")) { request.serial += RemoteEngineCredentials::kTailnetSuffix; }
        client.connectRadio(request);
        client.configureDisplay(*first, pan, delay);
    });
    if (!finished) { app.exec(); }
    return exitCode;
}
