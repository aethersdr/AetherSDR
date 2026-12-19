#include "FloatingRestoreMarkers.h"

#include "LockFileReclaim.h"

#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QSaveFile>
#include <QUuid>

#include <utility>

namespace AetherSDR {

namespace {

QString ownerLockPath(const QString& marker)
{
    return marker + QStringLiteral(".lock");
}

} // namespace

FloatingRestoreMarkers::FloatingRestoreMarkers(QString directory)
    : m_directory(std::move(directory))
{
}

FloatingRestoreMarkers::~FloatingRestoreMarkers()
{
    retire();
}

QStringList FloatingRestoreMarkers::otherMarkers() const
{
    const QDir directory(m_directory);
    QStringList markers;
    const QStringList names = directory.entryList({QStringLiteral("*.pending")},
                                                  QDir::Files | QDir::NoSymLinks);
    for (const QString& name : names) {
        const QString path = directory.filePath(name);
        if (path != m_marker) {
            markers.append(path);
        }
    }
    return markers;
}

FloatingRestoreMarkers::Scan FloatingRestoreMarkers::scan() const
{
    Scan result;
    for (const QString& marker : otherMarkers()) {
        const QString lockPath = ownerLockPath(marker);
        QLockFile owner(lockPath);
        owner.setStaleLockTime(0);
        if (tryLockReclaimingDeadHolder(owner, lockPath, 0)) {
            // An owner removes its marker before releasing its lock, so a marker
            // still present under a lock this process now holds was abandoned.
            if (QFile::exists(marker)) {
                result.stale.append(marker);
            }
        } else if (owner.error() == QLockFile::LockFailedError) {
            result.liveOwner = true;
        } else {
            result.failed = true;
            return result;
        }
    }
    return result;
}

void FloatingRestoreMarkers::retireStale(const QStringList& stale)
{
    for (const QString& marker : stale) {
        QFile::remove(marker);
    }
}

bool FloatingRestoreMarkers::arm()
{
    if (m_owner) {
        return true;
    }
    if (!QDir().mkpath(m_directory)) {
        return false;
    }
    const QString marker = QDir(m_directory).filePath(
        QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".pending"));
    auto owner = std::make_unique<QLockFile>(ownerLockPath(marker));
    owner->setStaleLockTime(0);
    if (!owner->tryLock(0)) {
        return false;
    }
    // Published under the held lock, so no reader sees a marker without its
    // owner, and written whole so no reader sees a partial one.
    QSaveFile pending(marker);
    if (!pending.open(QIODevice::WriteOnly) || !pending.commit()) {
        return false;
    }
    m_owner = std::move(owner);
    m_marker = marker;
    return true;
}

bool FloatingRestoreMarkers::retire()
{
    if (!m_owner) {
        return true;
    }
    if (!QFile::remove(m_marker) && QFile::exists(m_marker)) {
        return false;
    }
    m_owner.reset();
    m_marker.clear();
    return true;
}

} // namespace AetherSDR
