#include "TestSettingsProfile.h"
#include "core/PathReportStore.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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

} // namespace

class PathReportStoreTest : public QObject {
    Q_OBJECT

private slots:
    void mergesAndRejects()
    {
        using Result = PathReportStore::AddResult;
        PathReportStore store(m_dir.filePath("merge.json"));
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
        PathReportStore store(m_dir.filePath("bounded.json"), 2, 3);
        for (int h = 5; h >= 0; --h) {
            store.addReport(report(kNow - h * kHour), kNow);
        }
        QCOMPARE(store.size(), 3);
        QCOMPARE(store.activity("Q0AAA", 20, kHeard, 0, kNowHour + 1).first().hour,
                 kNowHour - 2);
        store.prune(kNow + 47 * kHour);
        QCOMPARE(store.size(), 2);
    }

    void survivesRestartAndDamage()
    {
        const QString path = m_dir.filePath("sub/history.json");
        PathReportStore store(path);
        store.addReport(report(kNow), kNow);
        PathReport silent = report(kNow, QStringLiteral("SWL-FN20"));
        silent.snrDb.reset();
        store.addReport(silent, kNow);
        QVERIFY(store.save());

        PathReportStore again(path);
        QVERIFY(again.load(kNow));
        const auto records = again.records("Q0AAA", 20, kHeard, 0, kNowHour + 1);
        QCOMPARE(records.size(), 2);
        QCOMPARE(records[0].bestSnrDb, std::optional<int>(-10));
        QVERIFY(!records[1].bestSnrDb);
        QCOMPARE(again.addReport(report(kNow), kNow), PathReportStore::AddResult::Duplicate);

        // Bad rows are dropped one by one; the good one stays.
        writeFile(path, QStringLiteral("{\"version\":1,\"records\":[5,[],"
                                       "[%1,20,0,\"Q0AAA\",\"Q1AAA\",\"1\",-5,\"JO59\"],"
                                       "[%1,20,9,\"Q0AAA\",\"Q2AAA\",\"1\",-5,\"JO59\"],"
                                       "[%1,20,0,\"Q0AAA\",\"Q3AAA\",\"0\",-5,\"JO59\"]]}")
                            .arg(kNowHour).toUtf8());
        QVERIFY(again.load(kNow));
        QCOMPARE(again.size(), 1);

        writeFile(path, "{\"version\":1,\"rec");
        QVERIFY(!again.load(kNow));
        QCOMPARE(again.size(), 0);
        QVERIFY(again.save());
        QVERIFY(again.load(kNow));

        // A row as the first builds wrote it, and what they need to read back.
        writeFile(path, QStringLiteral("{\"records\":[[%1,20,0,\"Q0AAA\",\"Q1AAA/P\",\"8000000000000f1\","
                                       "null,\"JO59JW\"]],\"version\":1}").arg(kNowHour).toUtf8());
        QVERIFY(again.load(kNow));
        QCOMPARE(again.latestOwnCall(), QStringLiteral("Q0AAA"));
        again.addReport(report(kNow - kHour), kNow);
        QVERIFY(again.save());
        QFile saved(path);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(saved.readAll()).object();
        QCOMPARE(root.value("version").toInt(), 1);
        const QJsonArray rows = root.value("records").toArray();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows[0].toArray(),
                 (QJsonArray{kNowHour, 20, 0, "Q0AAA", "Q1AAA/P", "8000000000000f1",
                             QJsonValue::Null, "JO59JW"}));
        QCOMPARE(rows[1].toArray(),
                 (QJsonArray{kNowHour - 1, 20, 0, "Q0AAA", "Q1AAA", "40000000", -10, "JO59"}));

        const QByteArray newer = "{\"version\":2,\"records\":{}}";
        writeFile(path, newer);
        QVERIFY(!again.load(kNow));
        again.addReport(report(kNow), kNow);
        QVERIFY(!again.save());
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), newer);
    }

    void givesTheForecastItsHistory()
    {
        // The operator is in JO59; IO91 is 1100 km away and JO59, JP50 are near.
        PathReportStore store(m_dir.filePath("forecast.json"));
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
