// Socket-free requests to the production client/model, with injected credentials.
#include "models/AetherPDServiceRestartModel.h"
#include "AetherPDTestTransport.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <cstdio>
#include <utility>

using namespace AetherSDR;
namespace {
const QString kInstallation(64, u'c'), kOldInstance(64, u'd'), kNewInstance(64, u'e');
QByteArray advertised(const QString& instance = kOldInstance, int version = 1, const QString& installation = kInstallation)
{
    return QJsonDocument(QJsonObject{{"service", "aetherpd"}, {"version", "0.1.0"}, {"state", "ready"},
        {"control_version", 1}, {"owner_key_version", 1}, {"installation_id", installation},
        {"service_restart_version", version}, {"control_instance", instance}}).toJson();
}
QByteArray accepted(const QString& instance = kOldInstance)
{
    return QJsonDocument(QJsonObject{{"state", "restart_requested"},
        {"installation_id", kInstallation}, {"control_instance", instance}}).toJson();
}
bool check(bool ok, const char* label)
{
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", label); }
    return ok;
}
struct Fixture {
    AetherPDTest::Network network;
    bool current{true}, idle{true};
    std::function<void(const QString&)> loaded;
    AetherPDServiceRestartModel model;
    Fixture() : model(network, [this](const QString&, QObject*, auto done) { loaded = std::move(done); })
    {
        model.setContext(QStringLiteral("restart-fixture"), QHostAddress(QStringLiteral("192.168.50.100")),
            [this] { return current; }, [this] { return idle; });
    }
    void ready(int version = 1) { model.refresh(); network.last->complete(200, advertised(kOldInstance, version)); }
    void poll() { QMetaObject::invokeMethod(model.findChild<QTimer*>("pdServiceRestartPoll"), "timeout", Qt::DirectConnection); }
};
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    {
        Fixture f;
        if (!check(f.network.sent.empty() && !f.model.canRestart(), "construction never restarts or contacts a radio")) { return 1; }
        f.ready();
        if (!check(f.model.canRestart() && f.network.sent.size() == 1, "explicit support read permits restart")) { return 1; }
        f.idle = false;
        if (!check(!f.model.canRestart() && !f.model.restart(f.model.confirmationTarget()) && f.network.sent.size() == 1, "TX/setup/session busy blocks restart")) { return 1; }
        f.idle = true;
        if (!check(f.model.restart(f.model.confirmationTarget()) && !f.model.restart(f.model.confirmationTarget()) && !f.model.refresh(), "only one explicit restart is admitted")) { return 1; }
        f.loaded(QString(64, u'a'));
        if (!check(f.network.sent.size() == 2 && f.network.sent.back().method == QNetworkAccessManager::PostOperation
            && f.network.last->url().path() == "/v1/service/restart" && f.network.last->url().port() == 48995
            && f.network.sent.back().request.rawHeader("Authorization") == "Bearer " + QString(64, u'a').toLatin1()
            && QJsonDocument::fromJson(f.network.sent.back().body).object().size() == 2,
            "authenticated restart uses only the dedicated service identity endpoint")) { return 1; }
        f.network.last->complete(202, accepted());
        if (!check(f.model.busy() && !f.model.detail().contains("service restarted"), "HTTP acceptance is not success")) { return 1; }
        f.poll(); f.network.last->complete(200, advertised());
        if (!check(f.model.busy(), "old process identity cannot confirm restart")) { return 1; }
        f.poll(); f.network.last->complete(200, advertised(kNewInstance));
        if (!check(!f.model.busy() && f.model.canRestart() && f.model.detail().contains("Correction remains stopped"),
            "fresh process at same installation confirms restart without correction")) { return 1; }
        for (const auto& sent : f.network.sent) {
            if (!check(sent.request.url().path() == "/v1/status" || sent.request.url().path() == "/v1/service/restart",
                "restart sends no start, calibration, correction, Remote Access or waveform command")) { return 1; }
        }
    }
    for (int version : {0, 2}) {
        Fixture f; f.ready(version);
        if (!check(!f.model.canRestart() && !f.model.restart(f.model.confirmationTarget()) && f.network.sent.size() == 1,
            "older and unknown service contracts stay unavailable")) { return 1; }
    }
    for (int mode = 0; mode < 4; ++mode) {
        Fixture f; f.ready(); f.model.restart(f.model.confirmationTarget());
        if (mode == 0) { f.current = false; }
        if (mode == 1) { f.idle = false; }
        if (mode == 2) { QMetaObject::invokeMethod(f.model.findChild<QTimer*>("pdServiceRestartDeadline"), "timeout", Qt::DirectConnection); }
        f.loaded(mode == 3 ? QString{} : QString(64, u'a'));
        if (!check(f.network.sent.size() == 1 && !f.model.busy(), "stale session, late key, TX and missing credential never send restart")) { return 1; }
    }
    {
        Fixture f; f.ready(); f.model.restart(f.model.confirmationTarget()); f.loaded(QString(64, u'a'));
        f.network.last->complete(202, accepted(kNewInstance));
        if (!check(!f.model.busy() && !f.model.detail().contains("service restarted") && f.network.sent.size() == 2,
            "mismatched receipt fails without an automatic retry")) { return 1; }
    }
    {
        Fixture f; f.ready(); f.model.restart(f.model.confirmationTarget()); f.loaded(QString(64, u'a')); f.network.last->complete(202, accepted());
        f.poll(); f.network.last->complete(200, advertised(kNewInstance, 1, QString(64, u'f')));
        if (!check(!f.model.busy() && !f.model.detail().contains("service restarted"), "different installation cannot confirm restart")) { return 1; }
    }
    {
        Fixture f; f.ready(); f.model.restart(f.model.confirmationTarget()); f.loaded(QString(64, u'a')); f.network.last->complete(202, accepted());
        f.poll(); f.network.last->complete(503, "{}");
        if (!check(f.model.busy(), "temporary process outage is polled without repeating POST")) { return 1; }
        QMetaObject::invokeMethod(f.model.findChild<QTimer*>("pdServiceRestartDeadline"), "timeout", Qt::DirectConnection);
        if (!check(!f.model.busy() && f.model.detail().contains("not confirmed"), "bounded confirmation reports uncertainty")) { return 1; }
        int posts = 0; for (const auto& sent : f.network.sent) { posts += sent.method == QNetworkAccessManager::PostOperation; }
        if (!check(posts == 1, "uncertain restart never repeats the mutation")) { return 1; }
    }
    {
        Fixture f; f.ready(); f.model.restart(f.model.confirmationTarget()); f.loaded(QString(64, u'a')); f.network.last->complete(202, accepted());
        f.current = false; f.poll();
        if (!check(!f.model.busy() && f.network.sent.size() == 2,
            "radio replacement after acknowledgment stops confirmation without contacting the new radio")) { return 1; }
    }
    {
        Fixture first, second; first.ready(); second.ready();
        if (!check(first.model.restart(first.model.confirmationTarget()) && !second.model.restart(second.model.confirmationTarget()) && second.network.sent.size() == 1,
            "concurrent windows cannot restart the same radio while its credential authority is held")) { return 1; }
    }
    {
        Fixture f; f.ready();
        const QString confirmed = f.model.confirmationTarget();
        f.model.setContext(QStringLiteral("different-radio"), QHostAddress(QStringLiteral("192.168.50.100")),
            [&] { return f.current; }, [&] { return f.idle; });
        f.ready();
        if (!check(!f.model.restart(confirmed) && f.network.sent.size() == 2,
            "a confirmation for the old radio cannot restart a replacement with identical reported identities")) { return 1; }
    }
    return 0;
}
