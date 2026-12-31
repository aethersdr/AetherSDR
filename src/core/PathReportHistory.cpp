#include "PathReportHistory.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QPromise>

#include <memory>
#include <type_traits>
#include <utility>

Q_LOGGING_CATEGORY(lcPathReportFile, "aether.pathreports.file")

namespace AetherSDR {

PathReportHistory::PathReportHistory(QString filePath)
    : m_store(std::move(filePath))
{
    m_thread.setMaxThreadCount(1);
}

PathReportHistory::~PathReportHistory()
{
    save();
    m_thread.waitForDone();
}

template <typename Work>
auto PathReportHistory::post(Work work)
{
    // Not QtConcurrent::run(): waiting for its future can run the job on the
    // waiting thread, ahead of the jobs before it.
    auto promise = std::make_shared<QPromise<std::invoke_result_t<Work>>>();
    promise->start();
    auto future = promise->future();
    m_thread.start([promise, work = std::move(work)] {
        promise->addResult(work());
        promise->finish();
    });
    return future;
}

QFuture<PathReportStore::AddResult> PathReportHistory::add(const PathReport& report,
                                                           qint64 nowEpochSeconds)
{
    // Before it waits for its turn: another copy may delete the history meanwhile.
    return post([this, report, nowEpochSeconds, received = PathReportStore::uptime()] {
        load();
        return m_store.addReport(report, nowEpochSeconds, received);
    });
}

void PathReportHistory::addCoverage(const PathCoverage& coverage, qint64 nowEpochSeconds)
{
    m_thread.start([this, coverage, nowEpochSeconds, received = PathReportStore::uptime()] {
        load();
        m_store.addCoverage(coverage, nowEpochSeconds, received);
    });
}

QFuture<PathReportFile> PathReportHistory::check()
{
    return post([this] {
        QString error;
        if (!m_store.pruneFiles(QDateTime::currentSecsSinceEpoch(), &error)) {
            qCWarning(lcPathReportFile) << "could not delete old reports:" << error;
        }
        if (m_store.file().state != PathReportFile::State::Good) {
            m_loaded = false;  // another copy may have replaced it
        }
        if (!m_loaded) {
            m_store.inspectFile(&error);
        }
        return m_store.file();
    });
}

QFuture<PathReportHistory::Status> PathReportHistory::status()
{
    return post([this] {
        m_store.refresh();
        return Status{m_store.deletion(), m_store.file()};
    });
}

QFuture<bool> PathReportHistory::clear()
{
    return post([this] {
        QString error;
        const bool cleared = m_store.clear(&error);
        if (!cleared) {
            qCWarning(lcPathReportFile) << "could not delete the report history:" << error;
        }
        return cleared;
    });
}

QFuture<PathReportFile> PathReportHistory::save()
{
    return post([this] {
        saveNow();
        return m_store.file();
    });
}

QFuture<PathReportHistory::Known> PathReportHistory::forecastHistory(const QString& ownCall,
                                                                     double ownLat,
                                                                     double ownLon,
                                                                     qint64 issueHour)
{
    return post([this, ownCall, ownLat, ownLon, issueHour] {
        load();
        m_store.refresh();
        return Known{m_store.forecastHistory(
                         ownCall.isEmpty() ? m_store.latestOwnCall() : ownCall, ownLat, ownLon,
                         issueHour),
                     m_store.file()};
    });
}

void PathReportHistory::load()
{
    if (m_loaded) {
        return;
    }
    QElapsedTimer timer;
    timer.start();
    QString error;
    if (!m_store.load(QDateTime::currentSecsSinceEpoch(), &error)) {
        qCWarning(lcPathReportFile) << "could not read the report history:" << error;
    }
    // A file that could not be read, perhaps because it was busy, is tried again.
    m_loaded = m_store.file().state != PathReportFile::State::Unreadable;
    qCDebug(lcPathReportFile) << "read" << m_store.size() << "records in" << timer.elapsed()
                              << "ms";
}

void PathReportHistory::saveNow()
{
    if (!m_store.hasUnsaved()) {
        return;
    }
    load();
    QElapsedTimer timer;
    timer.start();
    QString error;
    if (!m_store.save(&error)) {
        qCWarning(lcPathReportFile) << "could not save the report history:" << error;
        return;
    }
    qCDebug(lcPathReportFile) << "saved" << m_store.size() << "records in" << timer.elapsed()
                              << "ms";
}

} // namespace AetherSDR
