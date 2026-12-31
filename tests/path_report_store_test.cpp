#include "TestSettingsProfile.h"
#include "core/PathReportStore.h"
#include "core/SqliteFile.h"

#include <QFile>
#include <QtTest>


#include <cmath>
#include <limits>

using namespace AetherSDR;

namespace {

constexpr qint64 kHour = 3600;
constexpr qint64 kNowHour = 24 * 20020;
constexpr qint64 kNow = kNowHour * kHour + 1800;
constexpr PathReportDirection kHeard = PathReportDirection::HeardByFar;

PathReport report(qint64 epochSeconds, const QString& far = QStringLiteral("Q1AAA"))
{
    return {QStringLiteral("Q0AAA"), far, QStringLiteral("JO59"), 20, epochSeconds, -10,
            kHeard};
}

void writeFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

// Runs SQL on the file and returns the first column of the first row.
QString sql(const QString& path, const char* text)
{
    SqliteFile db(path, SqliteFile::Mode::CreateIfMissing);
    SqliteStatement statement(db, text);
    switch (statement.step()) {
    case SqliteStatement::Step::Row:
        return statement.text(0);
    case SqliteStatement::Step::Done:
        return {};
    case SqliteStatement::Step::Failed:
        break;
    }
    return QStringLiteral("error: ") + db.error();
}

QByteArray contents(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class PathReportStoreTest : public QObject {
    Q_OBJECT

private slots:
    void mergesAndRejects()
    {
        using Result = PathReportStore::AddResult;
        PathReportStore store(m_dir.filePath("merge.db"));
        QCOMPARE(store.addReport(report(kNow), kNow), Result::Added);
        QCOMPARE(store.addReport(report(kNow), kNow), Result::Duplicate);
        PathReport next = report(kNow + 60);
        next.ownCall = QStringLiteral(" q0aaa ");
        next.farLocator = QStringLiteral("jo59jw");
        next.snrDb = -3;
        QCOMPARE(store.addReport(next, kNow + 60), Result::Merged);
        const auto records = store.records("Q0AAA", 20, kHeard, kNowHour, kNowHour + 1);
        QCOMPARE(records.size(), 1);
        QCOMPARE(records[0].count, 2);
        QCOMPARE(records[0].bestSnrDb, std::optional<int>(-3));
        QCOMPARE(records[0].farLocator, QStringLiteral("JO59JW"));

        QVector<PathReport> bad(11, report(kNow));
        bad[0].ownCall.clear();
        bad[1].farCall = QStringLiteral("Q1<B>");
        bad[2].farCall = bad[2].ownCall;
        bad[3].farLocator = QStringLiteral("ZZ99");
        bad[4].farLocator = QStringLiteral("JO5");
        bad[5].bandMeters = 21;
        bad[6].snrDb = -999;
        bad[7].epochSeconds = kNow + kHour;
        bad[8].epochSeconds = kNow - 31 * 24 * kHour;
        bad[9].epochSeconds = std::numeric_limits<qint64>::max();
        bad[10].direction = static_cast<PathReportDirection>(7);
        for (const PathReport& r : bad) {
            QCOMPARE(store.addReport(r, kNow), Result::Rejected);
        }
        QCOMPARE(store.size(), 1);
    }

    void staysBounded()
    {
        PathReportStore store(m_dir.filePath("bounded.db"), 2, 3);
        for (int h = 5; h >= 0; --h) {
            store.addReport(report(kNow - h * kHour), kNow);
        }
        QCOMPARE(store.size(), 3);
        QCOMPARE(store.activity("Q0AAA", 20, kHeard, 0, kNowHour + 1).first().hour,
                 kNowHour - 2);
        store.prune(kNow + 47 * kHour);
        QCOMPARE(store.size(), 2);
    }

    void survivesARestart()
    {
        const QString path = m_dir.filePath("sub/history.db");
        PathReportStore store(path);
        store.addReport(report(kNow), kNow);
        PathReport silent = report(kNow, QStringLiteral("SWL-FN20"));
        silent.snrDb.reset();
        store.addReport(silent, kNow);
        QVERIFY(store.save());
        QVERIFY(!store.hasUnsaved());

        const QByteArray before = contents(path);
        PathReportStore again(path);
        QVERIFY(again.load(kNow));
        const auto records = again.records("Q0AAA", 20, kHeard, 0, kNowHour + 1);
        QCOMPARE(records.size(), 2);
        QCOMPARE(records[0].bestSnrDb, std::optional<int>(-10));
        QVERIFY(!records[1].bestSnrDb);
        QCOMPARE(again.latestOwnCall(), QStringLiteral("Q0AAA"));
        QCOMPARE(again.addReport(report(kNow), kNow), PathReportStore::AddResult::Duplicate);
        QVERIFY(again.save());
        QVERIFY(contents(path) == before);  // reading, and saving nothing, change nothing

        // Bad rows are left out one by one.
        QCOMPARE(sql(path, "UPDATE reports SET minutes = 0 WHERE far_call = 'Q1AAA'"), QString());
        PathReportStore third(path);
        QVERIFY(third.load(kNow));
        QCOMPARE(third.size(), 1);

        // Old ones leave the file too.
        third.addReport(report(kNow + 31 * 24 * kHour), kNow + 31 * 24 * kHour);
        QVERIFY(third.save());
        QCOMPARE(sql(path, "SELECT count(*) FROM reports"), QStringLiteral("1"));
    }

    void keepsModesApartButNotForTheForecast()
    {
        const QString path = m_dir.filePath("modes.db");
        PathReportStore store(path);
        PathReport ft8 = report(kNow - kHour);
        ft8.farLocator = QStringLiteral("IO91");
        ft8.mode = QStringLiteral("ft8");
        PathReport ft4 = ft8;
        ft4.mode = QStringLiteral("FT4");
        ft4.snrDb = -4;
        PathReport odd = ft8;
        odd.mode = QStringLiteral("\u00e9\u00e9");
        for (const PathReport& r : {ft8, ft4, odd}) {
            QCOMPARE(store.addReport(r, kNow), PathReportStore::AddResult::Added);
        }
        QVERIFY(store.save());
        PathReportStore again(path);
        QVERIFY(again.load(kNow));
        const auto records = again.records("Q0AAA", 20, kHeard, 0, kNowHour);
        QCOMPARE(records.size(), 3);
        QCOMPARE(records[0].mode, QString());
        QCOMPARE(records[1].mode, QStringLiteral("FT4"));
        QCOMPARE(records[2].mode, QStringLiteral("FT8"));
        QCOMPARE(again.activity("Q0AAA", 20, kHeard, 0, kNowHour).first().farStations, 1);

        const PathForecastHistory h =
            again.forecastHistory(QStringLiteral("Q0AAA"), 59.5, 11.0, kNowHour);
        QCOMPARE(h.airHours.size(), 1);
        QCOMPARE(h.airHours[0].listeners, 1);
        QCOMPARE(h.reports.size(), 1);
        QCOMPARE(h.reports[0].snrDb, std::optional<double>(-4.0));
    }

    void twoCopiesOfTheAppShareTheFile()
    {
        const QString path = m_dir.filePath("shared.db");
        PathReportStore one(path);
        PathReportStore two(path);
        QVERIFY(one.load(kNow) && two.load(kNow));
        one.addReport(report(kNow), kNow);
        PathReport later = report(kNow + 60);
        later.snrDb.reset();
        later.farLocator = QStringLiteral("JO59JW");
        two.addReport(later, kNow + 60);
        two.addReport(report(kNow, QStringLiteral("Q2AAA")), kNow);
        const PathCoverage on{QStringLiteral("Q0AAA"), PathCoverage::Kind::Connected, 0, {}, kNow};
        PathCoverage next = on;
        next.epochSeconds = kNow + 60;
        QVERIFY(one.addCoverage(on, kNow) && two.addCoverage(next, kNow));
        QVERIFY(one.save() && two.save());

        PathReportStore both(path);
        QVERIFY(both.load(kNow));
        QCOMPARE(both.size(), 2);
        const auto records = both.records("Q0AAA", 20, kHeard, 0, kNowHour + 1);
        QCOMPARE(records[0].count, 2);
        QCOMPARE(records[0].bestSnrDb, std::optional<int>(-10));
        QCOMPARE(records[0].farLocator, QStringLiteral("JO59JW"));
        QCOMPARE(sql(path, "SELECT minutes FROM coverage").toULongLong(),
                 (quint64{3} << 30));
    }

    void savesWhenItListenedAndTransmitted()
    {
        const QString path = m_dir.filePath("coverage.db");
        PathReportStore store(path);
        PathCoverage sent{QStringLiteral("q0aaa"), PathCoverage::Kind::Transmitted, 20,
                          QStringLiteral("DIGU"), kNow};
        QVERIFY(store.addCoverage(sent, kNow));
        sent.bandMeters = 23;  // no band of ours: still a transmission
        QVERIFY(store.addCoverage(sent, kNow));
        sent.ownCall.clear();
        QVERIFY(!store.addCoverage(sent, kNow));
        QVERIFY(store.hasUnsaved());
        QVERIFY(store.save());
        QCOMPARE(sql(path, "SELECT group_concat(kind || ' ' || band || ' ' || own_call || ' ' ||"
                           " mode || ' ' || minutes, ';') FROM coverage"),
                 QStringLiteral("1 0 Q0AAA DIGU 1073741824;1 20 Q0AAA DIGU 1073741824"));
        // The forecast does not take it for a report.
        QVERIFY(store.forecastHistory("Q0AAA", 59.5, 11.0, kNowHour + 1).airHours.isEmpty());
    }

    void neverWritesOverWhatItCannotRead()
    {
        const QString newer = m_dir.filePath("newer.db");
        {
            PathReportStore store(newer);
            store.addReport(report(kNow), kNow);
            QVERIFY(store.save());
            QCOMPARE(sql(newer, "PRAGMA user_version=2"), QString());
            // Another copy moved the file on while this one was running.
            const QByteArray bytes = contents(newer);
            store.addReport(report(kNow, QStringLiteral("Q3AAA")), kNow);
            QVERIFY(!store.save());
            QCOMPARE(store.file().state, PathReportFile::State::Newer);
            QVERIFY(contents(newer) == bytes);
        }
        const QByteArray bytes = contents(newer);
        PathReportStore again(newer);
        QVERIFY(!again.load(kNow));
        QCOMPARE(again.file().state, PathReportFile::State::Newer);
        again.addReport(report(kNow), kNow);
        QVERIFY(!again.save());
        QVERIFY(contents(newer) == bytes);

        // Damage found by a save: what this copy knows moves to a new file.
        const QString path = m_dir.filePath("damage.db");
        PathReportStore store(path);
        store.addReport(report(kNow), kNow);
        QVERIFY(store.save());
        writeFile(path, QByteArray(8192, 'x'));
        store.addReport(report(kNow, QStringLiteral("Q3AAA")), kNow);
        QVERIFY(!store.save());
        QCOMPARE(store.file().state, PathReportFile::State::Damaged);
        QVERIFY(store.save());
        QVERIFY(contents(m_dir.filePath(store.file().keptAs)) == QByteArray(8192, 'x'));
        QCOMPARE(sql(path, "SELECT count(*) FROM reports"), QStringLiteral("2"));
    }

    void aDeletionReachesOtherCopiesOfTheApp_data()
    {
        // Seconds from the deletion to the time that reports carry: the arrival
        // counts, not that time.
        QTest::addColumn<int>("before");
        QTest::addColumn<int>("after");
        QTest::newRow("a minute apart") << -60 << 60;
        QTest::newRow("within one minute") << 0 << 20;
        QTest::newRow("sender's clock ahead") << 300 << 20;
        QTest::newRow("sender's clock behind") << -20 << -300;
    }

    void aDeletionReachesOtherCopiesOfTheApp()
    {
        QFETCH(int, before);
        QFETCH(int, after);
        QTemporaryDir dir;
        const QString path = dir.filePath("generation.db");
        const auto take = [](PathReportStore& store, int offset, int snr) {
            PathReport made = report(kNow + offset);
            made.snrDb = snr;
            store.addReport(made, kNow);
            QVERIFY(store.addCoverage({QStringLiteral("Q0AAA"), PathCoverage::Kind::Connected, 0,
                                       {}, kNow + offset}, kNow));
        };
        PathReportStore first(path);
        take(first, before, -10);
        QVERIFY(first.save());
        PathReportStore second(path);
        PathReportStore reader(path);
        QVERIFY(second.load(kNow) && reader.load(kNow));
        take(second, before, -5);
        QCOMPARE(reader.size(), 1);

        QVERIFY(first.clear());
        reader.refresh();
        QCOMPARE(reader.size(), 0);
        PathReportStore idle(path);  // saves what it took in before the deletion
        QVERIFY(idle.load(kNow));
        take(idle, before, -5);
        QVERIFY(first.clear());
        QVERIFY(idle.save());
        QCOMPARE(sql(path, "SELECT count(*) FROM reports"), QStringLiteral("0"));
        QCOMPARE(sql(path, "SELECT count(*) FROM coverage"), QStringLiteral("0"));

        take(second, after, -23);
        QVERIFY(second.save());
        QCOMPARE(second.size(), 1);
        QCOMPARE(sql(path, "SELECT count(*) FROM reports"), QStringLiteral("1"));
        QCOMPARE(sql(path, "SELECT snr FROM reports"), QStringLiteral("-23"));
        QCOMPARE(sql(path, "SELECT minutes & (minutes - 1) FROM reports"), QStringLiteral("0"));
        QCOMPARE(sql(path, "SELECT minutes & (minutes - 1) FROM coverage"), QStringLiteral("0"));
    }

    void aDeletionReachesACopyThatRepairedTheFile()
    {
        const QString path = m_dir.filePath("repaired.db");
        writeFile(path, "no database at all");
        PathReportStore first(path);
        QVERIFY(!first.load(kNow));
        first.addReport(report(kNow), kNow);
        QVERIFY(first.save());
        QCOMPARE(first.file().state, PathReportFile::State::Good);
        QVERIFY(!first.file().keptAs.isEmpty());
        PathReportStore second(path);
        QVERIFY(second.load(kNow) && second.clear());
        first.refresh();
        QCOMPARE(first.size(), 0);
    }

    void twoCopiesRepairOneDamagedFile()
    {
        const QString path = m_dir.filePath("repair.db");
        writeFile(path, "no database at all");
        PathReportStore first(path);
        PathReportStore second(path);
        QVERIFY(!first.load(kNow));
        QVERIFY(!second.load(kNow));
        first.addReport(report(kNow, QStringLiteral("Q1AAA")), kNow);
        second.addReport(report(kNow, QStringLiteral("Q2AAA")), kNow);
        QVERIFY(first.save());
        QVERIFY(second.save());
        QCOMPARE(sql(path, "SELECT group_concat(far_call) FROM"
                           " (SELECT far_call FROM reports ORDER BY far_call)"),
                 QStringLiteral("Q1AAA,Q2AAA"));
        QCOMPARE(QDir(m_dir.path()).entryList({"repair.db.damaged-*"}).size(), 1);
        QCOMPARE(second.size(), 2);

        // A newer version may have replaced it instead: that one stays.
        writeFile(path, "no database at all");
        PathReportStore third(path);
        QVERIFY(!third.load(kNow));
        QVERIFY(QFile::remove(path));
        sql(path, "PRAGMA user_version=99");
        third.addReport(report(kNow), kNow);
        QVERIFY(!third.save());
        QCOMPARE(third.file().state, PathReportFile::State::Newer);
        QCOMPARE(sql(path, "PRAGMA user_version"), QStringLiteral("99"));
    }

    void oldReportsLeaveTheDiskWithoutASave()
    {
        const QString path = m_dir.filePath("prune.db");
        const auto damaged = [&path](const char* name, qint64 when) {
            const QString copy = path + ".damaged-" + QLatin1String(name);
            writeFile(copy, "x");
            QFile file(copy);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::fromSecsSinceEpoch(when),
                                     QFileDevice::FileModificationTime));
        };
        constexpr qint64 day = 24 * kHour;
        PathReportStore store(path);
        QVERIFY(store.pruneFiles(kNow));
        QVERIFY(!QFile::exists(path));  // and makes no file
        store.addReport(report(kNow, QStringLiteral("Q9OLD")), kNow);
        store.addCoverage({QStringLiteral("Q0AAA"), PathCoverage::Kind::Connected, 0, {}, kNow},
                          kNow);
        store.addReport(report(kNow + 5 * day), kNow + 5 * day);
        QVERIFY(store.save());
        damaged("old", kNow);
        damaged("new", kNow + 5 * day);

        const QByteArray before = contents(path);
        QVERIFY(PathReportStore(path).pruneFiles(kNow + 29 * day));
        QVERIFY(contents(path) == before);
        QVERIFY(PathReportStore(path).pruneFiles(kNow + 31 * day));
        QCOMPARE(sql(path, "SELECT group_concat(far_call) FROM reports"), QStringLiteral("Q1AAA"));
        QCOMPARE(sql(path, "SELECT count(*) FROM coverage"), QStringLiteral("0"));
        QVERIFY(!contents(path).contains("Q9OLD"));
        QVERIFY(!QFile::exists(path + ".damaged-old") && QFile::exists(path + ".damaged-new"));
    }

    void deletesEverything()
    {
        const QString path = m_dir.filePath("delete.db");
        writeFile(path + ".damaged-20260101-000000", "old");
        writeFile(m_dir.filePath("other.db.damaged-1"), "not ours");
        PathReportStore store(path);
        store.addReport(report(kNow, QStringLiteral("Q9SECRET")), kNow);
        store.addCoverage({QStringLiteral("Q0AAA"), PathCoverage::Kind::Connected, 0, {}, kNow},
                          kNow);
        QVERIFY(store.save());
        QVERIFY(contents(path).contains("Q9SECRET"));
        store.addReport(report(kNow), kNow);
        QVERIFY(store.clear());
        QCOMPARE(store.size(), 0);
        QVERIFY(!store.hasUnsaved());
        QVERIFY(!contents(path).contains("Q9SECRET") && !contents(path).contains("Q0AAA"));
        QCOMPARE(sql(path, "SELECT count(*) FROM coverage"), QStringLiteral("0"));
        QVERIFY(!QFile::exists(path + ".damaged-20260101-000000"));
        QVERIFY(QFile::exists(m_dir.filePath("other.db.damaged-1")));

        store.addReport(report(kNow), kNow);
        QVERIFY(store.save());
        QCOMPARE(sql(path, "SELECT count(*) FROM reports"), QStringLiteral("1"));

        writeFile(path, "no database at all");
        QVERIFY(!store.load(kNow));
        QVERIFY(store.clear());
        QVERIFY(!contents(path).contains("no database"));
        QCOMPARE(sql(path, "SELECT count(*) FROM reports"), QStringLiteral("0"));
        QCOMPARE(store.file(), PathReportFile{});
    }

    void givesTheForecastItsHistory()
    {
        // The operator is in JO59; IO91 is 1100 km away and JO59, JP50 are near.
        PathReportStore store(m_dir.filePath("forecast.db"));
        const auto add = [&store](const char* far, const char* locator, int band,
                                  qint64 hour, std::optional<int> snr,
                                  PathReportDirection direction = kHeard) {
            store.addReport({QStringLiteral("Q0AAA"), QString::fromLatin1(far),
                             QString::fromLatin1(locator), band, hour * kHour, snr, direction},
                            kNow);
        };
        constexpr qint64 first = kNowHour - PathForecastHistory::kHours;
        add("Q1AAA", "IO91", 20, first - 1, -1);  // too old
        add("Q1AAA", "IO91", 20, first, -2);
        add("Q1AAA", "IO91WM", 20, kNowHour - 1, -3);
        add("Q2AAA", "JP50", 20, kNowHour - 1, -4);
        add("Q3AAA", "FN31", 20, kNowHour - 1, std::nullopt);
        add("Q2AAA", "JP50", 40, kNowHour - 2, -5);
        add("Q1AAA", "IO91", 20, kNowHour, -6);  // the hour that is still running
        add("Q1AAA", "IO91", 160, kNowHour - 1, -7);
        add("Q1AAA", "IO91", 6, kNowHour - 1, -7);
        add("Q1AAA", "IO91", 15, kNowHour - 1, -8, PathReportDirection::HeardFar);
        const PathForecastHistory h =
            store.forecastHistory(QStringLiteral("Q0AAA"), 59.5, 11.0, kNowHour);

        // Near stations make an hour count, but are no path of their own.
        QCOMPARE(h.airHours.size(), 3);
        QCOMPARE(h.airHours[0].bandMeters, 40);
        QCOMPARE(h.airHours[0].listeners, 1);
        QCOMPARE(h.airHours[1].hour, first);
        QCOMPARE(h.airHours[2].hour, kNowHour - 1);
        QCOMPARE(h.airHours[2].listeners, 3);
        QCOMPARE(h.receivers.size(), 2);
        QCOMPARE(h.receivers[0].id, QStringLiteral("Q1AAA"));
        QVERIFY(std::abs(h.receivers[0].lat - 51.5208) < 0.001);  // the longer locator
        QCOMPARE(h.receivers[1].id, QStringLiteral("Q3AAA"));
        QCOMPARE(h.reports.size(), 3);
        QCOMPARE(h.reports[0].snrDb, std::optional<double>(-2.0));
        QCOMPARE(h.reports[1].receiver, 0);
        QCOMPARE(h.reports[2].receiver, 1);
        QVERIFY(!h.reports[2].snrDb);
    }

private:
    QTemporaryDir m_dir;
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("path_report_store_test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    PathReportStoreTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "path_report_store_test.moc"
