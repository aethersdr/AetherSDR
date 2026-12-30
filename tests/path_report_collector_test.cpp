#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "core/PathReportCollector.h"
#include "core/PskReporterClient.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>
#include <utility>

using namespace AetherSDR;

namespace AetherSDR {

class PskReporterClientTestAccess {
public:
    static void receive(PskReporterClient& client, const QByteArray& payload)
    {
        client.handleMqttMessage(QString(), payload);
    }
    static void saveCache(PskReporterClient& client) { client.saveCache(); }
    static QString cacheFilePath(const PskReporterClient& client) { return client.cacheFilePath(); }
};

} // namespace AetherSDR

namespace {

int g_failures = 0;
void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

constexpr qint64 kNow = 24LL * 20020 * 3600 + 1800;

PskReporterSpot spot(const QString& sender, const QString& receiver)
{
    PskReporterSpot s;
    s.senderCallsign = sender;
    s.senderLocator = QStringLiteral("JO59");
    s.receiverCallsign = receiver;
    s.receiverLocator = QStringLiteral("IO91");
    s.mode = QStringLiteral("FT8");
    s.frequencyHz = 14'075'200;
    s.snr = -12;
    s.flowStartSeconds = kNow - 60;
    return s;
}

} // namespace

// Collection is never on together with a callsign here, so no socket is opened.
int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("path-report-collector-test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("reports.json"));

    // ---- which reports are kept, and as what -------------------------------
    const auto kept = PathReportCollector::ownReport(spot("q0aaa", "Q1AAA"), "Q0AAA");
    check(kept.has_value(), "a report of the operator's signal is kept");
    if (kept) {
        check(kept->bandMeters == 20 && kept->snrDb == -12
                  && kept->direction == PathReportDirection::HeardByFar
                  && kept->farLocator == QStringLiteral("IO91")
                  && kept->epochSeconds == kNow - 60,
              "band, signal, direction, place and time are carried over");
        PathReportStore store(path);
        check(store.addReport(*kept, kNow) == PathReportStore::AddResult::Added,
              "the history accepts it");
    }
    check(!PathReportCollector::ownReport(spot("Q1AAA", "Q0AAA"), "Q0AAA"),
          "stations the operator heard are not kept");
    check(!PathReportCollector::ownReport(spot("Q0AAA", "Q1AAA"), QString()),
          "nothing is kept without a callsign");
    for (const auto& [hz, meters] : {std::pair<qint64, int>{5'287'200, 60},
                                     {3'573'000, 80}, {432'174'000, 0}, {11'000'000, 0}}) {
        PskReporterSpot s = spot("Q0AAA", "Q1AAA");
        s.frequencyHz = hz;
        const auto r = PathReportCollector::ownReport(s, "Q0AAA");
        check(r && r->bandMeters == meters, "frequencies map to the right band");
    }
    PskReporterSpot noSnr = spot("Q0AAA", "Q1AAA");
    noSnr.snr = -999;
    const auto unknownSnr = PathReportCollector::ownReport(noSnr, "Q0AAA");
    check(unknownSnr && !unknownSnr->snrDb, "a missing signal report stays missing");

    // ---- the feed passes on every report, not only the latest per pair -----
    {
        PskReporterClient client;
        client.setCacheEnabled(false);
        client.setCallsign(QStringLiteral("Q0AAA"));
        int received = 0;
        QObject::connect(&client, &PskReporterClient::liveSpotReceived,
                         [&received](const PskReporterSpot&) { ++received; });
        for (const char* f : {"14075200", "7075200", "14075200"}) {
            PskReporterClientTestAccess::receive(
                client, QByteArray("{\"sc\":\"Q0AAA\",\"sl\":\"JO59\",\"rc\":\"Q1AAA\","
                                   "\"rl\":\"IO91\",\"md\":\"FT8\",\"rp\":-12,\"t\":")
                            + QByteArray::number(QDateTime::currentSecsSinceEpoch())
                            + ",\"f\":" + f + "}");
        }
        check(received == 3 && client.spots().size() == 1, "every live report is passed on");
        PskReporterClientTestAccess::saveCache(client);
        check(!QFile::exists(PskReporterClientTestAccess::cacheFilePath(client)),
              "the map's spot cache is left alone");
    }

    // ---- the opt-in ---------------------------------------------------------
    {
        PathReportCollector off(path);
        check(!off.isEnabled(), "collection is off until the operator turns it on");
        off.setCallsign(QStringLiteral(" q0aaa "));
        off.setCallsign(QString());
        check(off.callsign() == QStringLiteral("Q0AAA"),
              "a disconnected radio does not clear the callsign");
        check(!off.isCollecting(), "a callsign alone does not start the feed");
    }
    check(!QFile::exists(path), "no history file is written while collection is off");
    {
        PathReportCollector on(path);
        on.setEnabled(true);
        check(on.isEnabled() == PathReportCollector::isSupported(),
              "collection needs a build with the live feed");
        check(!on.isCollecting(), "the feed waits for a callsign");
    }
    {
        PathReportCollector again(path);
        check(again.isEnabled() == PathReportCollector::isSupported(),
              "the choice survives a restart");
        again.setEnabled(false);
    }
    check(!PathReportCollector(path).isEnabled(), "turning it off survives a restart");

    // ---- kept reports while collection is off --------------------------------
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        PathReportStore store(path);
        store.addReport({"Q0AAA", "Q1AAA", "IO91", 20, now - 3600, -12,
                         PathReportDirection::HeardByFar}, now);
        check(store.save(), "a history to read");
        QFile file(path);
        const bool opened = file.open(QIODevice::ReadWrite);
        // An old report, which loading leaves out.
        QByteArray before = file.readAll();
        before.replace("[[", "[[1000,20,0,\"Q0AAA\",\"Q2AAA\",\"1\",-5,\"IO91\"],[");
        file.seek(0);
        check(opened && file.write(before) == before.size(), "the file has an old report");
        file.close();
        {
            PathReportCollector off(path);
            const auto known = off.forecastHistory(59.5, 11.0, now / 3600 + 1).result();
            check(!off.isEnabled() && known.history.reports.size() == 1,
                  "saved reports are still read");
            check(!off.isEnabled() && !off.isCollecting(), "reading them starts nothing");
        }
        check(file.open(QIODevice::ReadOnly) && file.readAll() == before,
              "reading leaves the file alone");
    }
    return g_failures == 0 ? 0 : 1;
}
