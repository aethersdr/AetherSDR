#pragma once

#include <QLockFile>
#include <QString>
#include <QStringList>

#include <memory>

namespace AetherSDR {

// Per-process "a pop-out is in flight" markers for the crash-loop guard (#4617).
// A marker is <directory>/<uuid>.pending, published while its owner holds
// <uuid>.pending.lock, so a marker whose lock nobody holds was left by a process
// that died inside a float. QtCore only, so the file and lock handling is
// testable without a GPU stack.
class FloatingRestoreMarkers {
public:
    explicit FloatingRestoreMarkers(QString directory);
    // An orderly teardown proves this process's floats held up.
    ~FloatingRestoreMarkers();

    FloatingRestoreMarkers(const FloatingRestoreMarkers&) = delete;
    FloatingRestoreMarkers& operator=(const FloatingRestoreMarkers&) = delete;

    struct Scan {
        QStringList stale;      // owner gone; retire with retireStale() once handled
        bool liveOwner{false};  // another process is still settling a pop-out
        bool failed{false};     // a lock could not be probed; decide later
    };

    // Markers other processes left, without probing their locks.
    QStringList otherMarkers() const;
    // Probe the owner lock of every marker except this process's own.
    Scan scan() const;
    static void retireStale(const QStringList& stale);

    // Publish this process's marker; true when one is in place.
    bool arm();
    // Remove the marker, then release its lock. False, and still armed, when
    // the file could not be removed.
    bool retire();
    bool isArmed() const { return m_owner != nullptr; }
    QString markerPath() const { return m_marker; }

private:
    QString m_directory;
    std::unique_ptr<QLockFile> m_owner;
    QString m_marker;
};

} // namespace AetherSDR
