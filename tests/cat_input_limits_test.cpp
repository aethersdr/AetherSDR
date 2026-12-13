// A CAT port listens on every interface once enabled. A LAN peer must not grow
// AetherSDR's memory without bound: the port refuses a ninth client, and a
// client is disconnected once it sends more than kCatMaxPendingBytes without
// ending a command, or leaves that much of its replies unread
// (GHSA-7w4w-wfqm-wh93).
//
// Our CAT server is the subject. It binds an ephemeral TCP port on every
// interface and the test connects loopback clients; no radio peer exists. The
// only complete command sent is rigctld's dump_state, which needs no radio.

#include "TestSettingsProfile.h"
#include "core/CatPort.h"
#include "core/RigctlProtocol.h"

#include <QCoreApplication>
#include <QElapsedTimer>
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

    // Slots held by peers that vanished are eventually freed by the OS. The
    // option is set before the dialect branch, so OTRSP (which needs a radio
    // to start) shares it.
    void acceptedClientsUseKeepAlive()
    {
        for (CatDialect dialect : {CatDialect::Rigctld, CatDialect::TS2000, CatDialect::FlexCAT}) {
            CatPort port(nullptr);
            if (!startOrSkip(port, dialect)) { QSKIP("Cannot bind ephemeral TCP port"); }
            QTcpSocket client;
            client.connectToHost(QHostAddress::LocalHost, port.port());
            QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), 1, 2000);
            const QList<QTcpSocket*> accepted = port.findChildren<QTcpSocket*>();
            QCOMPARE(accepted.size(), 1);
            QCOMPARE(accepted.front()->socketOption(QAbstractSocket::KeepAliveOption).toInt(), 1);
            port.stop();
        }
    }

    void rigctldFloodWithoutLineEndDisconnects() { floodDisconnects(CatDialect::Rigctld); }
    void smartCatFloodWithoutTerminatorDisconnects() { floodDisconnects(CatDialect::TS2000); }

    // A client that stops reading is dropped once its replies back up; one
    // that reads the same traffic, or a burst past the limit, is kept.
    void clientNotReadingRepliesDisconnects()
    {
        CatPort port(nullptr);
        if (!startOrSkip(port, CatDialect::Rigctld)) { QSKIP("Cannot bind ephemeral TCP port"); }
        QTcpSocket client;
        // Stop draining the kernel so the server's replies back up.
        client.setReadBufferSize(4096);
        client.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 4096);
        client.connectToHost(QHostAddress::LocalHost, port.port());
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), 1, 2000);

        QElapsedTimer elapsed;
        elapsed.start();
        while (client.state() == QAbstractSocket::ConnectedState && elapsed.elapsed() < 30000) {
            client.write(smallBatch());
            QTest::qWait(1);
        }
        QCOMPARE(client.state(), QAbstractSocket::UnconnectedState);
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), 0, 2000);
        port.stop();
    }

    void readingClientKeepsSteadyReplies()
    {
        CatPort port(nullptr);
        if (!startOrSkip(port, CatDialect::Rigctld)) { QSKIP("Cannot bind ephemeral TCP port"); }
        QTcpSocket client;
        client.connectToHost(QHostAddress::LocalHost, port.port());
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), 1, 2000);

        qint64 received = 0;
        QElapsedTimer elapsed;
        elapsed.start();
        while (received < 1024 * 1024 && client.state() == QAbstractSocket::ConnectedState
               && elapsed.elapsed() < 30000) {
            client.write(smallBatch());
            QTest::qWait(1);
            received += client.readAll().size();
        }
        QVERIFY(received >= 1024 * 1024);
        QCOMPARE(client.state(), QAbstractSocket::ConnectedState);
        QCOMPARE(port.clientCount(), 1);
        port.stop();
    }

    void readingClientKeepsBurstPastLimit()
    {
        CatPort port(nullptr);
        if (!startOrSkip(port, CatDialect::Rigctld)) { QSKIP("Cannot bind ephemeral TCP port"); }
        QTcpSocket client;
        client.connectToHost(QHostAddress::LocalHost, port.port());
        QTRY_COMPARE_WITH_TIMEOUT(port.clientCount(), 1, 2000);

        // One read whose replies exceed the limit before the event loop sends
        // any of them.
        const qsizetype commands = (kCatMaxPendingBytes + 16 * 1024) / dumpStateBytes() + 1;
        const qint64 expected = commands * dumpStateBytes();
        client.write(QByteArray("\\dump_state\n").repeated(commands));
        qint64 received = 0;
        QElapsedTimer elapsed;
        elapsed.start();
        while (received < expected && client.state() == QAbstractSocket::ConnectedState
               && elapsed.elapsed() < 5000) {
            QTest::qWait(5);
            received += client.readAll().size();
        }
        QCOMPARE(received, expected);
        QCOMPARE(client.state(), QAbstractSocket::ConnectedState);
        port.stop();
    }

private:
    static qsizetype dumpStateBytes()
    {
        RigctlProtocol protocol(nullptr);
        return protocol.handleLine(QStringLiteral("\\dump_state")).toUtf8().size();
    }

    // A few commands per write, so no single read's replies approach the limit.
    static QByteArray smallBatch() { return QByteArray("\\dump_state\n").repeated(4); }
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
