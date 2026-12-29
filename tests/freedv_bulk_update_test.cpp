// Which of FreeDV Reporter's bundled events make a spot. The server's frames are
// handed to FreeDvClient directly: nothing connects to qso.freedv.org.

#include "core/FreeDvClient.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const QString& detail = QString())
{
    std::printf("%s %-58s %s\n", ok ? "[ OK ]" : "[FAIL]", name, qPrintable(detail));
    if (!ok) { ++g_failed; }
}

QJsonValue event(const char* name, const QJsonObject& data)
{
    return QJsonArray{QString::fromLatin1(name), data};
}

void receive(FreeDvClient& client, const QString& name, const QJsonValue& data)
{
    const QString frame = QStringLiteral("42") + QString::fromUtf8(
        QJsonDocument(QJsonArray{name, data}).toJson(QJsonDocument::Compact));
    const bool delivered = QMetaObject::invokeMethod(
        &client, "onWsTextMessage", Qt::DirectConnection, Q_ARG(QString, frame));
    if (!delivered) { report("the frame reached the client", false); }
}

QJsonObject over(const char* sid, bool transmitting)
{
    return {{"sid", QString::fromLatin1(sid)}, {"mode", "RADEV1"}, {"transmitting", transmitting}};
}

} // namespace

int main(int argc, char** argv)
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication app(argc, argv);

    FreeDvClient client;
    client.initialize();
    QSignalSpy spots(&client, &FreeDvClient::spotReceived);

    const auto joins = [](const char* sid, const char* callsign) {
        return event("new_connection",
                     {{"sid", QString::fromLatin1(sid)}, {"callsign", QString::fromLatin1(callsign)},
                      {"grid_square", "EN91"}});
    };
    const auto tunes = [](const char* sid) {
        return event("freq_change", {{"sid", QString::fromLatin1(sid)}, {"freq", 14236000}});
    };

    receive(client, "bulk_update",
            QJsonArray{joins("a", "W1AW"), tunes("a"), event("tx_report", over("a", true)),
                       event("tx_report", over("a", false))});
    report("an over in the station list makes no spot", spots.isEmpty(),
           QString::number(spots.size()));

    receive(client, "bulk_update", QJsonArray{event("tx_report", over("a", true))});
    report("an over in a later bundle makes one", spots.size() == 1,
           QString::number(spots.size()));
    report("for the station that transmits",
           spots.size() == 1 && spots.at(0).at(0).value<DxSpot>().dxCall == "W1AW");

    receive(client, "bulk_update", QJsonArray{event("tx_report", over("a", false))});
    report("the end of an over makes none", spots.size() == 1, QString::number(spots.size()));

    spots.clear();
    receive(client, "bulk_update",
            QJsonArray{joins("b", "K1ABC"), tunes("b"), event("tx_report", over("b", true)),
                       event("tx_report", over("a", true))});
    report("a station that joins is told apart from one that was there",
           spots.size() == 1 && spots.at(0).at(0).value<DxSpot>().dxCall == "W1AW",
           QString::number(spots.size()));

    spots.clear();
    receive(client, "tx_report", over("b", true));
    report("an over sent by itself still makes a spot", spots.size() == 1,
           QString::number(spots.size()));

    std::printf("%s: %d failure(s)\n", g_failed ? "FAILED" : "passed", g_failed);
    return g_failed ? 1 : 0;
}
