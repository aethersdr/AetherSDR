#pragma once

#include <QLockFile>
#include <QString>

namespace AetherSDR {

// QLockFile judges staleness by the PID and executable name in the file, which a
// PID namespace (Flatpak), PID reuse or a copied settings folder defeats.
// removeStaleLockFile() succeeds only when no process holds the OS lock (flock on
// Unix, the open handle on Windows), so it is the liveness test used here.
inline bool tryLockReclaimingDeadHolder(QLockFile& lock, const QString& path, int timeoutMs)
{
    if (lock.tryLock(timeoutMs)) {
        return true;
    }
    if (lock.error() != QLockFile::LockFailedError) {
        return false;
    }
    QLockFile reclaim(path + QStringLiteral(".rmlock"));  // the name Qt's own reclaim uses
    if (!reclaim.tryLock(0)) {
        return false;
    }
    // A holder writes its info only after taking the OS lock, so an unreadable
    // file may still be mid-creation: leave it alone.
    qint64 pid = 0;
    QString host;
    QString app;
    return lock.getLockInfo(&pid, &host, &app) && lock.removeStaleLockFile()
        && lock.tryLock(0);
}

} // namespace AetherSDR
