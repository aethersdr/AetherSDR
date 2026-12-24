#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/DxClusterClient.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtTest>

#ifdef HAVE_WEBSOCKETS
#include "core/FreeDvClient.h"

#include <QNetworkProxy>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketServer>
#endif

using namespace AetherSDR;

namespace {

struct ClusterPeer {
    QTcpServer server;
    QTcpSocket* socket{nullptr};
    QByteArray received;
    int connections{0};

    bool listen()
    {
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            socket = server.nextPendingConnection();
            ++connections;
            QObject::connect(socket, &QTcpSocket::readyRead, socket,
                             [this, s = socket] { received += s->readAll(); });
        });
        return server.listen(QHostAddress::LocalHost);
    }

    void send(const QByteArray& data)
    {
        socket->write(data);
        socket->flush();
    }
};

void expireSilence(DxClusterClient& client)
{
    if (auto* timer = client.findChild<QTimer*>(QStringLiteral("silenceTimer"))) {
        timer->start(0);
    }
}

void verifyBackoffStaysCapped(QObject& client)
{
    auto* timer = client.findChild<QTimer*>(QStringLiteral("reconnectTimer"));
    QVERIFY(timer);
    for (int attempt = 0; attempt < 40; ++attempt) {
        QTRY_VERIFY(timer->isActive());
        QCOMPARE(timer->interval(), attempt < 4 ? 5000 << attempt : 60000);
        timer->start(0);
        QTRY_VERIFY(!timer->isActive() || timer->interval() > 0);
    }
}

} // namespace

class SpotFeedSilenceTest final : public QObject {
    Q_OBJECT

private slots:
    void silentClusterIsDroppedAndReconnected()
    {
        ClusterPeer peer;
        QVERIFY(peer.listen());
        DxClusterClient client;
        client.initialize();
        QSignalSpy errors(&client, &DxClusterClient::connectionError);
        QSignalSpy drops(&client, &DxClusterClient::disconnected);

        client.connectToCluster(QStringLiteral("127.0.0.1"), peer.server.serverPort(),
                                QStringLiteral("N0CALL"));
        QTRY_COMPARE(peer.connections, 1);
        peer.send("login: ");
        QTRY_COMPARE(peer.received, QByteArray("N0CALL\r\n"));
        peer.received.clear();

        expireSilence(client);
        QTRY_COMPARE(peer.received, QByteArray("sh/time\r\n"));
        QVERIFY(client.isConnected());

        expireSilence(client);
        QTRY_VERIFY2(!client.isConnected(), "silent feed still reports connected");
        QCOMPARE(drops.count(), 1);
        QCOMPARE(errors.count(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(peer.connections, 2, 10000);
        QTRY_VERIFY(client.isConnected());
        client.disconnect();
    }

    void answeredProbeKeepsTheLink()
    {
        ClusterPeer peer;
        QVERIFY(peer.listen());
        DxClusterClient client;
        client.initialize();
        QSignalSpy lines(&client, &DxClusterClient::rawLineReceived);
        QSignalSpy drops(&client, &DxClusterClient::disconnected);

        client.connectToCluster(QStringLiteral("127.0.0.1"), peer.server.serverPort(),
                                QStringLiteral("N0CALL"));
        QTRY_COMPARE(peer.connections, 1);
        peer.send("login: ");
        QTRY_COMPARE(peer.received, QByteArray("N0CALL\r\n"));

        auto* silence = client.findChild<QTimer*>(QStringLiteral("silenceTimer"));
        QVERIFY(silence);
        QVERIFY(silence->isActive());
        QCOMPARE(silence->interval(), 5 * 60 * 1000);
        for (int round = 1; round <= 3; ++round) {
            peer.received.clear();
            expireSilence(client);
            QTRY_COMPARE(peer.received, QByteArray("sh/time\r\n"));
            QVERIFY2(silence->isActive(), "no deadline for the answer");
            QCOMPARE(silence->interval(), 60 * 1000);
            peer.send("Unknown command\r\n");
            QTRY_COMPARE(lines.count(), round);
            QVERIFY2(silence->isActive(), "data does not restart the silence check");
            QCOMPARE(silence->interval(), 5 * 60 * 1000);
        }
        QVERIFY(client.isConnected());
        QCOMPARE(drops.count(), 0);
        client.disconnect();
    }

    void clusterBackoffStaysCapped()
    {
        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const quint16 port = closed.serverPort();
        closed.close();
        DxClusterClient client;
        client.initialize();
        client.connectToCluster(QStringLiteral("127.0.0.1"), port, QStringLiteral("N0CALL"));
        verifyBackoffStaysCapped(client);
        client.disconnect();
    }

    void probeIsNeverSentAsTheCallsign()
    {
        ClusterPeer peer;
        QVERIFY(peer.listen());
        DxClusterClient client;
        client.initialize();
        QSignalSpy lines(&client, &DxClusterClient::rawLineReceived);

        client.connectToCluster(QStringLiteral("127.0.0.1"), peer.server.serverPort(),
                                QStringLiteral("N0CALL"));
        QTRY_COMPARE(peer.connections, 1);
        peer.send("Welcome\r\n");
        QTRY_COMPARE(lines.count(), 1);

        expireSilence(client);
        QTest::qWait(100);
        QCOMPARE(peer.received, QByteArray());
        QVERIFY(client.isConnected());
        client.disconnect();
    }

#ifdef HAVE_WEBSOCKETS
    void silentFreeDvIsDropped()
    {
        QWebSocketServer server(QStringLiteral("feed"), QWebSocketServer::NonSecureMode);
        QVERIFY(server.listen(QHostAddress::LocalHost));

        FreeDvClient client;
        client.initialize();
        auto* ws = client.findChild<QWebSocket*>();
        QVERIFY(ws);
        ws->open(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(server.serverPort())));
        QVERIFY(QTest::qWaitFor([&] { return server.hasPendingConnections(); }));
        ws->setProxy(QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), 1));
        QWebSocket* peer = server.nextPendingConnection();
        peer->setParent(&server);

        QSignalSpy errors(&client, &FreeDvClient::connectionError);
        peer->sendTextMessage(
            QStringLiteral("0{\"sid\":\"a\",\"pingInterval\":400,\"pingTimeout\":400}"));
        peer->sendTextMessage(QStringLiteral("40{\"sid\":\"b\"}"));
        QTRY_VERIFY(client.isConnected());

        for (int i = 0; i < 6; ++i) {
            QTest::qWait(300);
            peer->sendTextMessage(QStringLiteral("2"));
        }
        QVERIFY(client.isConnected());
        QCOMPARE(errors.count(), 0);

        const bool dropped = QTest::qWaitFor([&] { return !client.isConnected(); }, 4000);
        const int errorCount = errors.count();
        client.stopConnection();
        QVERIFY2(dropped, "silent feed still reports connected");
        QCOMPARE(errorCount, 1);
    }

    void freeDvWithoutAnOpenPacketIsDropped()
    {
        QWebSocketServer server(QStringLiteral("feed"), QWebSocketServer::NonSecureMode);
        QVERIFY(server.listen(QHostAddress::LocalHost));

        FreeDvClient client;
        client.initialize();
        auto* ws = client.findChild<QWebSocket*>();
        QVERIFY(ws);
        QSignalSpy errors(&client, &FreeDvClient::connectionError);
        ws->open(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(server.serverPort())));
        QTRY_COMPARE(ws->state(), QAbstractSocket::ConnectedState);
        ws->setProxy(QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), 1));

        auto* silence = client.findChild<QTimer*>(QStringLiteral("silenceTimer"));
        QVERIFY(silence);
        QVERIFY2(silence->isActive(), "no deadline before the open packet");
        QCOMPARE(silence->interval(), 45000);
        silence->start(0);
        QTRY_COMPARE(ws->state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(errors.count(), 1);
        auto* reconnect = client.findChild<QTimer*>(QStringLiteral("reconnectTimer"));
        QVERIFY(reconnect);
        QVERIFY(reconnect->isActive());
        client.stopConnection();
    }

    void freeDvBackoffStaysCapped()
    {
        FreeDvClient client;
        client.initialize();
        auto* ws = client.findChild<QWebSocket*>();
        QVERIFY(ws);
        ws->setProxy(QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), 1));
        ws->open(QUrl(QStringLiteral("ws://127.0.0.1:1")));
        verifyBackoffStaysCapped(client);
        client.stopConnection();
    }
#endif
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("spot-feed-silence-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    SpotFeedSilenceTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "spot_feed_silence_test.moc"
