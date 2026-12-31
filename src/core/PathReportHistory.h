#pragma once

#include "PathReportStore.h"

#include <QFuture>
#include <QThreadPool>

namespace AetherSDR {

// The saved report history, on a thread of its own. Every call returns at once
// and the work runs in the order of the calls, so reports that arrive while the
// file is read or written wait for it, and two saves never overlap. The file is
// read when something first needs it. Destroying this saves and waits.
class PathReportHistory {
public:
    struct Known {
        PathForecastHistory history;
        PathReportFile file;
    };

    explicit PathReportHistory(QString filePath);
    ~PathReportHistory();
    PathReportHistory(const PathReportHistory&) = delete;
    PathReportHistory& operator=(const PathReportHistory&) = delete;

    QFuture<PathReportStore::AddResult> add(const PathReport& report, qint64 nowEpochSeconds);
    void addCoverage(const PathCoverage& coverage, qint64 nowEpochSeconds);
    // Does nothing unless something was added since the last save, so only
    // reading the history never changes the file.
    QFuture<PathReportFile> save();
    // Deletes what is past its time from disk, whether or not anything is
    // collected, and says what is wrong with the file, if anything. Reads none
    // of the reports.
    QFuture<PathReportFile> check();
    struct Status {
        qint64 deletion{0};  // changes when any running copy of the app deletes the history
        PathReportFile file;
    };
    // Notices what other running copies did to the file.
    QFuture<Status> status();
    // Deletes everything saved so far; false if a file could not be removed.
    QFuture<bool> clear();
    // See PathReportStore::forecastHistory(). An empty callsign means the one in
    // the newest report.
    QFuture<Known> forecastHistory(const QString& ownCall, double ownLat, double ownLon,
                                   qint64 issueHour);

private:
    friend class PathReportHistoryTestAccess;

    template <typename Work>
    auto post(Work work);
    void load();
    void saveNow();

    // Used only by the pool's one thread.
    PathReportStore m_store;
    bool m_loaded{false};

    QThreadPool m_thread;
};

} // namespace AetherSDR
