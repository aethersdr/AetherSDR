// What FreeDvClient publishes to FreeDV Reporter (design §9.3): the mode and
// sideband, which received texts count as a callsign, and when a report goes
// out. The real client talks to a WebSocket server in this process, and the
// checks read the frames that server received. Nothing here can reach
// qso.freedv.org.

#include "TestSettingsProfile.h"
#include "core/FreeDvClient.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QWebSocket>
#include <QWebSocketServer>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const QString& detail = QString())
{
    std::printf("%s %-62s %s\n", ok ? "[ OK ]" : "[FAIL]", name, qPrintable(detail));
    if (!ok) ++g_failed;
}

// The client's report timer runs once a second.
constexpr int kOverOneTickMs = 1300;
constexpr int kWellUnderOneTickMs = 300;

// Enough of Engine.IO v4 / Socket.IO v4 to get the client connected.
class FakeReporter
{
public:
    FakeReporter()
        : m_server(QStringLiteral("fake-reporter"), QWebSocketServer::NonSecureMode)
    {
        m_server.listen(QHostAddress::LocalHost);
        QObject::connect(&m_server, &QWebSocketServer::newConnection, &m_server, [this] {
            m_socket = m_server.nextPendingConnection();
            QObject::connect(m_socket, &QWebSocket::textMessageReceived, &m_server,
                             [this](const QString& frame) { onFrame(frame); });
            m_socket->sendTextMessage(QStringLiteral(R"(0{"sid":"e","pingInterval":25000})"));
        });
    }

    QUrl url() const { return m_server.serverUrl(); }
    void dropClient() { m_socket->close(); }
    void clear() { m_events = {}; }

    // Payloads of every `name` event since clear().
    QList<QJsonObject> events(const QString& name) const
    {
        QList<QJsonObject> found;
        for (const QJsonArray& event : m_events) {
            if (event.at(0).toString() == name) found << event.at(1).toObject();
        }
        return found;
    }
    QList<QJsonObject> rxReports() const { return events(QStringLiteral("rx_report")); }

    QList<QJsonObject> auths;  // one for each Socket.IO connect

private:
    void onFrame(const QString& frame)
    {
        if (frame.startsWith(QLatin1String("40"))) {
            auths << QJsonDocument::fromJson(frame.mid(2).toUtf8()).object();
            m_socket->sendTextMessage(QStringLiteral(R"(40{"sid":"s"})"));
        } else if (frame.startsWith(QLatin1String("42"))) {
            m_events << QJsonDocument::fromJson(frame.mid(2).toUtf8()).array();
        }
    }

    QWebSocketServer m_server;
    QWebSocket* m_socket{nullptr};
    QList<QJsonArray> m_events;
};

QString dump(const QList<QJsonObject>& events)
{
    QString out;
    for (const QJsonObject& e : events) {
        out += QString::fromUtf8(QJsonDocument(e).toJson(QJsonDocument::Compact));
    }
    return out;
}

bool isRxReport(const QJsonObject& e, const QString& callsign, const QString& mode, int snr)
{
    return e == QJsonObject{{"callsign", callsign}, {"mode", mode}, {"snr", snr}};
}

// freedv-gui 3.0.0's own cases (CallsignTest.cpp).
void testCallsignRule()
{
    const QStringList valid{
        "W1AW", "w1aw", "K1A", "A1A", "2E0ABC", "3DA0RU", "4X1AB", "9A1A",
        "K1ABC/P", "K1ABC/7", "VE3/K1ABC", "EA8/G4ABC/P"};
    const QStringList invalid{
        "109HA2376", "14AT001", "350AT101", "", "AB1", "AAAA1A", "W1AW/P/MM", "DL1ABC-1",
        "W1AW ", " W1AW", "W1AW\n", QString::fromUtf8("W1AW\xC3\xA9"),
        QString::fromUtf8("\xD0\xA0" "1AB"), QString::fromUtf8("W\xEF\xBC\x91" "AW"),
        "W1AW is calling"};
    for (const QString& text : valid) {
        report("a callsign is accepted", FreeDvClient::isReportableCallsign(text), text);
    }
    for (const QString& text : invalid) {
        report("anything else is refused", !FreeDvClient::isReportableCallsign(text),
               text.toHtmlEscaped().trimmed());
    }
}

void connectReporting(FreeDvClient& client, FakeReporter& server, const char* mode,
                      const QString& sideband)
{
    client.initialize();
    client.setServerUrl(server.url());
    client.setReportingMode(QString::fromLatin1(mode), sideband);
    client.startConnection();
    client.enableReporting("N0CALL", "EM00", "hello", "AetherSDR test", 14.236);
    (void)QTest::qWaitFor([&] { return !server.events("message_update").isEmpty(); }, 5000);
}

void testRadeV2()
{
    FakeReporter server;
    FreeDvClient client;
    connectReporting(client, server, FreeDvClient::ModeRadeV2, "USB");
    const QString v2 = QStringLiteral("RADEV2");

    // Connecting
    report("connects as a reporting station",
           server.auths.size() == 1 && server.auths.at(0).value("role") == "report"
               && server.auths.at(0).value("callsign") == "N0CALL",
           dump(server.auths));
    const QJsonObject freq14{{"freq", 14236000}, {"sideband", "USB"}};
    report("sends frequency and sideband on connect",
           server.events("freq_change") == QList<QJsonObject>{freq14},
           dump(server.events("freq_change")));
    const QJsonObject idle{{"mode", v2}, {"transmitting", false}};
    report("sends its mode on connect, before ever transmitting",
           server.events("tx_report") == QList<QJsonObject>{idle},
           dump(server.events("tx_report")));

    // Text before the first SNR estimate
    server.clear();
    client.updateRxText("K1ABC");
    QTest::qWait(kWellUnderOneTickMs);
    report("a callsign with no SNR yet is not reported", server.rxReports().isEmpty(),
           dump(server.rxReports()));
    client.updateRxSnr(7.6f);
    QTest::qWait(kOverOneTickMs);
    report("the timer reports it once the SNR is known",
           !server.rxReports().isEmpty()
               && isRxReport(server.rxReports().at(0), "K1ABC", v2, 8),
           dump(server.rxReports()));

    // Losing sync, then sync alone
    client.updateRxSynced(false);
    server.clear();
    client.updateRxSynced(true);
    client.updateRxSnr(12.0f);
    client.updateRxText("109HA2376");
    client.updateRxText("K1ABC testing");
    QTest::qWait(kOverOneTickMs);
    report("sync is reported, and other text is not taken for a callsign",
           !server.rxReports().isEmpty() && isRxReport(server.rxReports().at(0), "", v2, 12)
               && !dump(server.rxReports()).contains("109HA")
               && !dump(server.rxReports()).contains("K1ABC"),
           dump(server.rxReports()));

    // A decoded callsign belongs to one station, so it ends with its sync
    client.updateRxText("K1ABC");
    client.updateRxSynced(false);
    QTest::qWait(kWellUnderOneTickMs);  // for the report sent at once to arrive
    server.clear();
    QTest::qWait(kOverOneTickMs);
    report("nothing is reported without sync", server.rxReports().isEmpty(),
           dump(server.rxReports()));
    client.updateRxSynced(true);
    client.updateRxSnr(3.0f);
    QTest::qWait(kOverOneTickMs);
    report("the next signal is reported without the last one's callsign",
           !server.rxReports().isEmpty() && isRxReport(server.rxReports().at(0), "", v2, 3),
           dump(server.rxReports()));

    // Cadence. The report timer runs freely, so one of these short windows can
    // contain a tick, but three spread over less than a second cannot all do so.
    int atOnce = 0;
    qsizetype total = 0;
    QList<QJsonObject> first;
    for (int i = 0; i < 3; ++i) {
        client.updateRxSynced(false);
        server.clear();
        client.updateRxSynced(true);
        client.updateRxSnr(12.0f);
        client.updateRxText("k1abc");
        client.updateRxText("K1ABC");
        QTest::qWait(kWellUnderOneTickMs);
        first = server.rxReports();
        total += first.size();
        if (!first.isEmpty() && isRxReport(first.at(0), "K1ABC", v2, 12)) ++atOnce;
    }
    report("the first callsign after sync is reported at once", atOnce == 3, dump(first));
    // Three, plus at most one tick. Six would mean each repeat sent its own.
    report("a repeat of it is left to the timer", total <= 4, QString::number(total));
    server.clear();
    QTest::qWait(3 * 1000 + kWellUnderOneTickMs);
    report("then once a second", server.rxReports().size() >= 3 && server.rxReports().size() <= 4,
           QString::number(server.rxReports().size()));

    // A new frequency
    client.reportFreqChange(7.1775);
    server.clear();
    QTest::qWait(kOverOneTickMs);
    report("nothing heard before a retune is reported after it", server.rxReports().isEmpty(),
           dump(server.rxReports()));
    client.updateRxSnr(12.0f);
    QTest::qWait(kOverOneTickMs);
    report("a signal on the new frequency is, without the old callsign",
           !server.rxReports().isEmpty() && isRxReport(server.rxReports().at(0), "", v2, 12),
           dump(server.rxReports()));
    server.clear();
    client.updateRxText("K1ABC");
    QTest::qWait(kWellUnderOneTickMs);
    report("and is reported there once decoded again", !server.rxReports().isEmpty());

    // Transmitting, with the receiver's sync left up
    server.clear();
    client.reportTxState(true);
    client.reportTxState(true);
    client.updateRxSnr(12.0f);  // an estimate still on its way from the engine
    QTest::qWait(kOverOneTickMs);
    const QJsonObject keyed{{"mode", v2}, {"transmitting", true}};
    report("keying is reported once", server.events("tx_report") == QList<QJsonObject>{keyed},
           dump(server.events("tx_report")));
    report("nothing is reported as received while transmitting", server.rxReports().isEmpty(),
           dump(server.rxReports()));

    // A dropped connection (the client waits 5 s before reconnecting)
    server.clear();
    server.dropClient();
    (void)QTest::qWaitFor([&] { return !server.events("message_update").isEmpty(); }, 9000);
    const QJsonObject freq7{{"freq", 7177500}, {"sideband", "USB"}};
    report("a reconnect sends frequency and TX state again",
           server.events("freq_change") == QList<QJsonObject>{freq7}
               && server.events("tx_report") == QList<QJsonObject>{keyed},
           dump(server.events("freq_change")) + dump(server.events("tx_report")));

    // Leaving
    client.reportTxState(false);
    client.updateRxText("K1ABC");
    server.clear();
    const qsizetype connects = server.auths.size();
    client.disableReporting();
    (void)QTest::qWaitFor([&] { return server.auths.size() > connects; }, 5000);
    report("leaving clears the message and frequency",
           server.events("freq_change").size() == 1
               && server.events("freq_change").at(0).value("freq") == 0
               && server.events("message_update").size() == 1
               && server.events("message_update").at(0).value("message") == "");
    report("and reconnects as a viewer", server.auths.last().value("role") == "view",
           dump(server.auths));
    server.clear();
    client.updateRxSnr(12.0f);
    client.updateRxSynced(true);
    client.updateRxText("K1ABC");
    client.reportTxState(true);
    client.reportFreqChange(14.236);
    QTest::qWait(kOverOneTickMs);
    report("nothing is published while not reporting",
           server.rxReports().isEmpty() && server.events("tx_report").isEmpty()
               && server.events("freq_change").isEmpty());

    client.stopConnection();
}

// V1 gets its callsign only when the over ends.
void testRadeV1()
{
    FakeReporter server;
    FreeDvClient client;
    connectReporting(client, server, FreeDvClient::ModeRadeV1, QString());
    const QString v1 = QStringLiteral("RADEV1");

    server.clear();
    client.updateRxSynced(true);
    client.updateRxSnr(5.2f);
    QTest::qWait(kOverOneTickMs);
    report("V1 reports a signal without a callsign",
           !server.rxReports().isEmpty() && isRxReport(server.rxReports().at(0), "", v1, 5),
           dump(server.rxReports()));
    server.clear();
    client.updateRxCallsign("K1ABC");
    QTest::qWait(kWellUnderOneTickMs);
    report("V1 reports the end-of-over callsign at once",
           !server.rxReports().isEmpty() && isRxReport(server.rxReports().at(0), "K1ABC", v1, 5),
           dump(server.rxReports()));

    client.stopConnection();
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("freedv-reporter-wire"));
    QCoreApplication app(argc, argv);
    if (!profile.isValid()) {
        std::printf("[FAIL] could not create a settings sandbox\n");
        return 1;
    }

    testCallsignRule();
    testRadeV2();
    testRadeV1();

    std::printf("%s: %d failure(s)\n", g_failed ? "FAILED" : "passed", g_failed);
    return g_failed ? 1 : 0;
}
