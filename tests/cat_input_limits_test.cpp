// A CAT port listens on every interface once enabled. A LAN peer must not grow
// AetherSDR's memory without bound: the port refuses a ninth client, and a
// rigctld or SmartCAT client that sends more than kCatMaxPendingBytes without
// ending a command is disconnected (GHSA-7w4w-wfqm-wh93).
//
// Our CAT server is the subject. The test binds an ephemeral loopback port and
// connects to it; no radio peer exists, and no complete command is sent.

#include "TestSettingsProfile.h"
#include "core/CatPort.h"

#include <QCoreApplication>
#include <QTcpSocket>
#include <QTest>

#include <memory>
#include <vector>

using namespace AetherSDR;

class CatInputLimitsTest : public QObject {
    Q_OBJECT

public:
    bool bindSkipped() const { return m_bindSkipped; }

private:
    bool m_bindSkipped = false;

    bool startOrSkip(CatPort& port, CatDialect dialect)
    {
        port.setDialect(dialect);
        if (!port.start(0)) {
            m_bindSkipped = true;
            return false;
        }
        return true;
    }

    void floodDisconnects(CatDialect dialect)
    {
        CatPort port(nullptr);
        if (!startOrSkip(port, dialect)) { QSKIP("Cannot bind ephemeral TCP port"); }
        QTcpSocket client;
        client.connectToHost(QHostAddress::LocalHost, port.port());
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), 1, 2000);

        // Under the cap, an unfinished command just waits for its end.
        client.write(QByteArray(1000, 'x'));
        QTest::qWait(200);
        QCOMPARE(client.state(), QAbstractSocket::ConnectedState);
        QCOMPARE(port.clientCount(), 1);

        client.write(QByteArray(kCatMaxPendingBytes, 'x'));
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), QAbstractSocket::UnconnectedState, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), 0, 2000);
        port.stop();
    }

private slots:
    void ninthClientRefused()
    {
        CatPort port(nullptr);
        if (!startOrSkip(port, CatDialect::Rigctld)) { QSKIP("Cannot bind ephemeral TCP port"); }

        std::vector<std::unique_ptr<QTcpSocket>> clients;
        for (int i = 0; i < kCatMaxClients; ++i) {
            clients.push_back(std::make_unique<QTcpSocket>());
            clients.back()->connectToHost(QHostAddress::LocalHost, port.port());
        }
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), kCatMaxClients, 3000);

        QTcpSocket extra;
        extra.connectToHost(QHostAddress::LocalHost, port.port());
        QTRY_COMPARE_WITH_TIMEOUT(extra.state(), QAbstractSocket::UnconnectedState, 3000);
        QCOMPARE(port.clientCount(), kCatMaxClients);
        for (const auto& client : clients) {
            QCOMPARE(client->state(), QAbstractSocket::ConnectedState);
        }

        // A freed slot admits the next client.
        clients.front()->disconnectFromHost();
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), kCatMaxClients - 1, 2000);
        QTcpSocket next;
        next.connectToHost(QHostAddress::LocalHost, port.port());
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), kCatMaxClients, 2000);
        QTest::qWait(200);
        QCOMPARE(next.state(), QAbstractSocket::ConnectedState);
        port.stop();
    }

    void rigctldFloodWithoutLineEndDisconnects() { floodDisconnects(CatDialect::Rigctld); }
    void smartCatFloodWithoutTerminatorDisconnects() { floodDisconnects(CatDialect::TS2000); }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("cat-input-limits"));
    QCoreApplication app(argc, argv);
    if (!profile.isValid()) {
        return 2;
    }
    CatInputLimitsTest test;
    const int result = QTest::qExec(&test, argc, argv);
    return result == 0 && test.bindSkipped() ? 77 : result;
}

#include "cat_input_limits_test.moc"
