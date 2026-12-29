#include "core/AetherPDServiceClient.h"
#include "core/AetherPDTokenStore.h"
#include "core/TailnetShimTokenStore.h"
#include "AetherPDTestTransport.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <cstdio>

using namespace AetherSDR;
int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    const QString owner(64, u'a'), remoteOwner(64, u'b');
    const QString serial = QStringLiteral("independent-control-fixture");
    TailnetShimTokenStore::save(serial, remoteOwner);
    AetherPDTokenStore::save(serial, owner);
    QString local, remote;
    AetherPDTokenStore::load(serial, &application, [&](const QString& value) { local = value; });
    TailnetShimTokenStore::load(serial, &application, [&](const QString& value) { remote = value; });
    QCoreApplication::processEvents();
    if (local != owner || remote != remoteOwner) { std::fprintf(stderr, "credential namespaces overlap\n"); return 1; }
    AetherPDTokenStore::save(serial, QString(64, u'c'));
    TailnetShimTokenStore::load(serial, &application, [&](const QString& value) { remote = value; });
    QCoreApplication::processEvents();
    if (remote != remoteOwner) { std::fprintf(stderr, "AetherPD rotation changed remote-access key\n"); return 1; }
    AetherPDTest::Network network;
    AetherPDServiceClient client(network);
    client.setRadioAddress(QHostAddress(QStringLiteral("192.168.50.100")));
    int statusCount = 0, failures = 0;
    QObject::connect(&client, &AetherPDServiceClient::statusReceived, &application,
                     [&](const AetherPDServiceStatus&) { ++statusCount; });
    QObject::connect(&client, &AetherPDServiceClient::requestFailed, &application,
                     [&](auto...) { ++failures; });
    client.fetchStatus();
    if (network.sent.size() != 1 || network.last->url().port() != 48995) { return 1; }
    network.last->complete(200, R"({"version":"0.5.3","state":"running","provisioned":true})");
    if (statusCount != 0 || failures != 1 || network.sent.size() != 1) { return 1; }
    client.fetchStatus();
    network.last->complete(200, QJsonDocument(QJsonObject{{"service", "aetherpd"}, {"version", "0.1.0"},
        {"state", "ready"}, {"control_version", 1}, {"owner_key_version", 1},
        {"installation_id", QString(64, u'd')}}).toJson());
    if (statusCount != 1 || failures != 1) { return 1; }
    for (const auto& request : network.sent) {
        if (request.request.url().port() != 48995 || request.method != QNetworkAccessManager::GetOperation) { return 1; }
    }
    return 0;
}
