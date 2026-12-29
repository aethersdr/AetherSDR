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

        const QByteArray newer = "{\"version\":2,\"records\":{}}";
        writeFile(path, newer);
        QVERIFY(!again.load(kNow));
        again.addReport(report(kNow), kNow);
        QVERIFY(!again.save());
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), newer);
    }

    void historyMatchesPython()
    {
        QFile file(QStringLiteral(PATH_FORECAST_FIXTURE_DIR "/history.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        const QString own = root.value("own").toString();
        PathReportStore store(m_dir.filePath("golden.json"));
        for (const QJsonValue& value : root.value("reports").toArray()) {
            const QJsonArray r = value.toArray();
            const qint64 epoch = r.at(2).toInteger() * kHour;
            PathReport in{own, r.at(0).toString(), r.at(1).toString(), 20, epoch,
                          r.at(3).toInt(), kHeard};
            QCOMPARE(store.addReport(in, epoch), PathReportStore::AddResult::Added);
            // The same report on another band or in the other direction is not mixed in.
            in.bandMeters = 40;
            store.addReport(in, epoch);
            in.bandMeters = 20;
            in.direction = PathReportDirection::HeardFar;
            store.addReport(in, epoch);
        }
        const QJsonArray cases = root.value("cases").toArray();
        QVERIFY(cases.size() >= 40);
        for (const QJsonValue& value : cases) {
            const QJsonObject c = value.toObject();
            const QHash<QString, double> actual = store.historyInputs(
                own, c.value("far").toString(), 20, kHeard, c.value("issue").toInteger(),
                c.value("target").toInteger());
            const QJsonObject expected = c.value("inputs").toObject();
            QCOMPARE(actual.size(), expected.size());
            for (auto it = expected.begin(); it != expected.end(); ++it) {
                QVERIFY2(std::abs(actual.value(it.key(), qQNaN()) - it.value().toDouble())
                             < 1e-9,
                         qPrintable(it.key()));
            }
        }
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
