#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "core/PathReportCollector.h"
#include "core/PskReporterClient.h"
#include "core/SqliteFile.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QThread>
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
    static QStringList mqttTopics(const QString& callsign)
    {
        return PskReporterClient::mqttTopics(callsign);
    }
    static void saveCache(PskReporterClient& client) { client.saveCache(); }
    static QString cacheFilePath(const PskReporterClient& client) { return client.cacheFilePath(); }
};

class PathReportCollectorTestAccess {
public:
    // As after setCallsign() and setEnabled(), but without opening the feed.
    static void turnOn(PathReportCollector& collector, const QString& callsign)
    {
        collector.m_callsign = callsign;
        collector.m_enabled = true;
    }
    static PskReporterClient& feed(PathReportCollector& collector) { return *collector.m_client; }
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
    const QString path = dir.filePath(QStringLiteral("reports.db"));

    // ---- which reports are kept, and as what -------------------------------
    const auto kept = PathReportCollector::ownReport(spot("q0aaa", "Q1AAA"), "Q0AAA");
    check(kept.has_value(), "a report of the operator's signal is kept");
    if (kept) {
        check(kept->bandMeters == 20 && kept->snrDb == -12
                  && kept->direction == PathReportDirection::HeardByFar
                  && kept->farLocator == QStringLiteral("IO91")
                  && kept->epochSeconds == kNow - 60,
              "band, signal, direction, place and time are carried over");
        check(kept->mode == QStringLiteral("FT8"), "the mode is carried over");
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

    check(PskReporterClientTestAccess::mqttTopics(QStringLiteral("Q0AAA/P"))
              == QStringList{QStringLiteral("pskr/filter/v2/+/+/Q0AAA.P/#"),
                             QStringLiteral("pskr/filter/v2/+/+/+/Q0AAA.P/#")},
          "a slash in the callsign is a dot in the feed's topics");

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

    // ---- from the feed's own message to the file ----------------------------
    const QString live = dir.filePath(QStringLiteral("live.db"));
    {
        PathReportCollector collector(live);
        PathReportCollectorTestAccess::turnOn(collector, QStringLiteral("Q0AAA"));
        PskReporterClient& feed = PathReportCollectorTestAccess::feed(collector);
        // The shape PSK Reporter publishes, extra fields included.
        const auto message = [](const char* sender, const char* receiver, const char* mode) {
            return QStringLiteral("{\"sq\":30142870791,\"f\":14075657,\"md\":\"%1\",\"rp\":-5,"
                                  "\"t\":%2,\"sc\":\"%3\",\"sl\":\"JO59jw\",\"rc\":\"%4\","
                                  "\"rl\":\"IO91wm12\",\"sa\":266,\"ra\":223,\"b\":\"20m\"}")
                .arg(QLatin1String(mode)).arg(QDateTime::currentSecsSinceEpoch())
                .arg(QLatin1String(sender), QLatin1String(receiver)).toUtf8();
        };
        PskReporterClientTestAccess::receive(feed, message("Q0AAA", "Q1AAA", "FT8"));
        PskReporterClientTestAccess::receive(feed, message("Q0AAA", "Q1AAA", "FT4"));
        PskReporterClientTestAccess::receive(feed, message("Q1AAA", "Q0AAA", "FT8"));
        collector.setTransmitting(true, 14'074'000, QStringLiteral("DIGU"));
        collector.setTransmitting(false);
    }
    {
        SqliteFile db(live, SqliteFile::Mode::Existing);
        QString rows;
        const auto read = [&db, &rows](const char* sql) {
            SqliteStatement select(db, sql);
            auto step = select.step();
            for (; step == SqliteStatement::Step::Row; step = select.step()) {
                rows += select.text(0) + QLatin1Char(';');
            }
            return step == SqliteStatement::Step::Done;
        };
        const bool complete =
            read("SELECT band || ' ' || direction || ' ' || own_call || ' ' || far_call || ' ' ||"
                 " mode || ' ' || snr || ' ' || locator FROM reports ORDER BY mode")
            && read("SELECT DISTINCT kind || ' ' || band || ' ' || own_call || ' ' || mode"
                    " FROM coverage");
        check(complete && rows == QStringLiteral("20 0 Q0AAA Q1AAA FT4 -5 IO91WM;"
                                             "20 0 Q0AAA Q1AAA FT8 -5 IO91WM;1 20 Q0AAA DIGU;"),
              "reports and transmissions reach the file, and an unconnected feed is not claimed");
    }
    {
        PathReportCollector off(live);
        off.setCallsign(QStringLiteral("Q0AAA"));
        off.setTransmitting(true, 7'074'000, QStringLiteral("DIGU"));
        off.setTransmitting(false);
        bool deleted = false;
        bool told = false;
        QObject::connect(&off, &PathReportCollector::historyChanged, [&told] { told = true; });
        off.deleteHistory().then(&off, [&deleted](bool ok) { deleted = ok; });
        for (int i = 0; i < 500 && !deleted; ++i) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(10);
        }
        check(deleted && told, "the history can be deleted while collection is off");
    }
    {
        PathReportStore store(live);
        check(store.load(QDateTime::currentSecsSinceEpoch()) && store.size() == 0
                  && !store.hasUnsaved(), "nothing is left, and nothing was noted while off");
    }

    // ---- a file this version cannot use --------------------------------------
    {
        const QString newer = dir.filePath(QStringLiteral("newer.db"));
        SqliteFile(newer, SqliteFile::Mode::CreateIfMissing).exec("PRAGMA user_version=99");
        PathReportCollector off(newer);
        int told = 0;
        QObject::connect(&off, &PathReportCollector::fileChanged, [&told] { ++told; });
        const auto waitFor = [&told](int count) {
            for (int i = 0; i < 500 && told < count; ++i) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(10);
            }
            return told == count;
        };
        check(waitFor(1) && off.file().state == PathReportFile::State::Newer,
              "a newer file is reported while collection is off");
        off.deleteHistory();
        check(waitFor(2) && off.file() == PathReportFile{},
              "deleting it takes the warning back");

        int deletions = 0;
        QObject::connect(&off, &PathReportCollector::historyChanged,
                         [&deletions](qint64 hour) { deletions += hour == 0; });
        const auto look = [&] {
            deletions = 0;
            off.lookForDeletion();
            for (int i = 0; i < 20; ++i) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            return deletions;
        };
        look();
        check(look() == 0, "a deletion is told once");
        PathReportStore(newer).clear();
        check(look() == 1, "the deletion by another copy of the app is noticed");
    }

    // ---- kept reports while collection is off --------------------------------
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        PathReportStore store(path);
        store.addReport({"Q0AAA", "Q1AAA", "IO91", 20, now - 3600, -12,
                         PathReportDirection::HeardByFar}, now);
        check(store.save(), "a history to read");
        QFile file(path);
        check(file.open(QIODevice::ReadOnly), "the history can be read");
        const QByteArray before = file.readAll();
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
