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
    return post([this, report, nowEpochSeconds] {
        load();
        const PathReportStore::AddResult result = m_store.addReport(report, nowEpochSeconds);
        m_unsaved = m_unsaved || result == PathReportStore::AddResult::Added
            || result == PathReportStore::AddResult::Merged;
        return result;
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
    m_loaded = true;
    QElapsedTimer timer;
    timer.start();
    QString error;
    if (!m_store.load(QDateTime::currentSecsSinceEpoch(), &error)) {
        qCWarning(lcPathReportFile) << "could not read the report history:" << error;
    }
    qCDebug(lcPathReportFile) << "read" << m_store.size() << "records in" << timer.elapsed()
                              << "ms";
}

void PathReportHistory::saveNow()
{
    if (!m_unsaved) {
        return;
    }
    QElapsedTimer timer;
    timer.start();
    QString error;
    if (!m_store.save(&error)) {
        qCWarning(lcPathReportFile) << "could not save the report history:" << error;
        return;
    }
    m_unsaved = false;
    qCDebug(lcPathReportFile) << "saved" << m_store.size() << "records in" << timer.elapsed()
                              << "ms";
}

} // namespace AetherSDR
