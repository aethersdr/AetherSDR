#include "core/PathReportHistory.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

using namespace AetherSDR;

namespace {

constexpr qint64 kHour = 3600;

PathReport report(int far, qint64 when)
{
    PathReport report;
    report.ownCall = QStringLiteral("Q0AAA");
    report.farCall = QStringLiteral("Q1A%1").arg(far);
    report.farLocator = QStringLiteral("IO91");
    report.bandMeters = 20;
    report.epochSeconds = when;
    report.snrDb = -12;
    return report;
}

QByteArray contents(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class PathReportHistoryTest : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        m_path = m_dir->filePath(QStringLiteral("reports.db"));
        m_now = QDateTime::currentSecsSinceEpoch();
    }

    void reportsDuringALoadOrSaveReachTheFile()
    {
        constexpr int kSaved = 20'000;
        {
            PathReportStore store(m_path);
            for (int far = 0; far < kSaved; ++far) {
                store.addReport(report(far, m_now - kHour), m_now);
            }
            QVERIFY(store.save());
        }
        {
            // Each call returns at once, so the first load is still running
            // when the rest is asked for, and nothing waits for the last save.
            PathReportHistory history(m_path);
            auto known = history.forecastHistory({}, 59.5, 11.0, m_now / kHour + 1);
            QFuture<PathReportFile> saved;
            for (int batch = 1; batch <= 5; ++batch) {
                for (int far = 0; far < 100; ++far) {
                    history.add(report(batch * kSaved + far, m_now), m_now);
                }
                saved = history.save();
            }
            history.add(report(6 * kSaved, m_now), m_now);
            QCOMPARE(known.result().history.reports.size(), kSaved);
            QVERIFY(!saved.result().saveFailed);
        }
        PathReportStore store(m_path);
        QVERIFY(store.load(m_now));
        QCOMPARE(store.size(), kSaved + 501);
    }

    void aDamagedFileIsKeptAside_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<PathReportFile::State>("state");
        QTest::newRow("cut off") << QByteArray("SQLite format 3\0\x10", 17)
                                 << PathReportFile::State::Damaged;
        QTest::newRow("not a database") << QByteArray(100'000, ' ')
                                        << PathReportFile::State::Damaged;
    }

    void aDamagedFileIsKeptAside()
    {
        QFETCH(const QByteArray, bytes);
        QFETCH(const PathReportFile::State, state);
        write(bytes);
        {
            PathReportHistory history(m_path);
            QCOMPARE(history.forecastHistory({}, 59.5, 11.0, m_now / kHour).result().file,
                     (PathReportFile{state, {}, false}));
        }
        QCOMPARE(files().size(), 1);  // reading alone changes nothing
        QVERIFY(contents(m_path) == bytes);

        PathReportFile file;
        {
            PathReportHistory history(m_path);
            history.add(report(1, m_now), m_now);
            file = history.save().result();
        }
        QCOMPARE(file.state, PathReportFile::State::Good);
        QVERIFY(!file.saveFailed && !file.keptAs.isEmpty());
        QCOMPARE(files().size(), 2);
        QVERIFY(contents(m_dir->filePath(file.keptAs)) == bytes);
        PathReportStore store(m_path);
        QVERIFY(store.load(m_now));
        QCOMPARE(store.size(), 1);
    }

    void deletingStartsAgain()
    {
        {
            PathReportHistory history(m_path);
            history.add(report(1, m_now), m_now);
            history.save();
            QVERIFY(history.clear().result());
            QVERIFY(history.forecastHistory({}, 59.5, 11.0, m_now / kHour + 1)
                        .result().history.reports.isEmpty());
            history.add(report(2, m_now), m_now);
        }
        PathReportStore store(m_path);
        QVERIFY(store.load(m_now));
        QCOMPARE(store.size(), 1);
    }

private:
    void write(const QByteArray& bytes)
    {
        QFile file(m_path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
    }
    QStringList files() const { return QDir(m_dir->path()).entryList(QDir::Files); }

    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_path;
    qint64 m_now{0};
};

QTEST_GUILESS_MAIN(PathReportHistoryTest)
#include "path_report_history_test.moc"
