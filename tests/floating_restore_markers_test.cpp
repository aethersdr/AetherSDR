// Pins the file and lock layer of the floating-panadapter crash-loop guard
// (#4617, #4901): which pop-out markers belong to a live process, which were
// abandoned by a crash, and that the liveness test is the OS lock rather than
// the PID written in the lock file.
//
// A second QLockFile held in this process stands in for a live sibling: the OS
// lock conflicts between open file descriptions, so the probe sees a holder. A
// lock file written here with no holder stands in for a crashed one. Writing it
// with this process's own PID and executable name reproduces a PID namespace,
// where the relaunch reuses the crashed process's PID.

#include "LockFileReclaim.h"
#include "gui/FloatingRestoreMarkers.h"
#include "gui/FloatingRestorePolicy.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QIODevice>
#include <QLockFile>
#include <QTemporaryDir>

#include <cstdio>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[PASS]" : "[FAIL]", what);
    if (!ok) {
        ++failures;
    }
}

bool writeFile(const QString& path, const QByteArray& contents)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

// What this process writes into a lock it holds, captured and released, so it
// can be left on disk with no holder.
QByteArray ownLockContents(const QString& scratch)
{
    const QString path = QDir(scratch).filePath(QStringLiteral("capture.lock"));
    QByteArray contents;
    QLockFile capture(path);
    capture.setStaleLockTime(0);
    if (capture.tryLock(0)) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            contents = file.readAll();
        }
    }
    return contents;
}

void testReclaimHelper(const QString& scratch)
{
    const QDir dir(scratch);

    const QString live = dir.filePath(QStringLiteral("live.lock"));
    QLockFile holder(live);
    holder.setStaleLockTime(0);
    QLockFile contender(live);
    contender.setStaleLockTime(0);
    check(holder.tryLock(0), "a holder takes the lock");
    check(!tryLockReclaimingDeadHolder(contender, live, 0)
              && contender.error() == QLockFile::LockFailedError,
          "a lock with a live holder is not reclaimed");
    check(QFile::exists(live), "probing a live holder leaves its lock file in place");

    const QByteArray own = ownLockContents(scratch);
    check(!own.isEmpty(), "captured this process's lock-file contents");
    const QString reused = dir.filePath(QStringLiteral("reused.lock"));
    check(writeFile(reused, own), "wrote a dead holder's lock naming this process's PID");
    QLockFile afterReuse(reused);
    afterReuse.setStaleLockTime(0);
    check(tryLockReclaimingDeadHolder(afterReuse, reused, 0),
          "a dead holder whose PID was reused is reclaimed");

    const QString foreign = dir.filePath(QStringLiteral("foreign.lock"));
    check(writeFile(foreign, QByteArrayLiteral("4242\nAetherSDR\notherhost\n"
                                               "00000000000000000000000000000000\n"
                                               "11111111-2222-3333-4444-555555555555\n")),
          "wrote a lock left by another machine");
    QLockFile fromElsewhere(foreign);
    fromElsewhere.setStaleLockTime(0);
    check(tryLockReclaimingDeadHolder(fromElsewhere, foreign, 0),
          "a lock copied from another machine with no holder is reclaimed");

    const QString empty = dir.filePath(QStringLiteral("empty.lock"));
    check(writeFile(empty, QByteArray()), "wrote an empty lock file");
    QLockFile midCreation(empty);
    midCreation.setStaleLockTime(0);
    check(!tryLockReclaimingDeadHolder(midCreation, empty, 0) && QFile::exists(empty),
          "an unreadable lock may be mid-creation and is left alone");
}

void testArmScanRetire(const QString& scratch)
{
    const QString markers = QDir(scratch).filePath(QStringLiteral("markers"));
    FloatingRestoreMarkers self(markers);
    FloatingRestoreMarkers sibling(markers);

    check(self.arm() && self.isArmed(), "arming publishes this process's marker");
    const QString marker = self.markerPath();
    check(QFile::exists(marker) && QFile::exists(marker + QStringLiteral(".lock")),
          "the marker and its owner lock are on disk");
    check(self.arm() && self.markerPath() == marker
              && QDir(markers).entryList({QStringLiteral("*.pending")}, QDir::Files).size() == 1,
          "arming again reuses the one marker");

    check(self.otherMarkers().isEmpty(), "a process does not list its own marker");
    const FloatingRestoreMarkers::Scan own = self.scan();
    check(!own.liveOwner && own.stale.isEmpty() && !own.failed,
          "a process's own marker is neither a live sibling nor stale");

    const FloatingRestoreMarkers::Scan seen = sibling.scan();
    check(seen.liveOwner && seen.stale.isEmpty() && !seen.failed,
          "a sibling sees a settling process as a live owner, not a crash");
    check(evaluateFloatingRestore(true, !seen.stale.isEmpty(), seen.liveOwner)
              == FloatingRestoreAction::Replay,
          "a live sibling alone cannot trigger crash recovery");
    check(QFile::exists(marker), "probing a live marker leaves it in place");

    check(self.retire() && !self.isArmed(), "retiring releases the marker");
    check(!QFile::exists(marker) && !QFile::exists(marker + QStringLiteral(".lock")),
          "retiring removes the marker and its lock");
    check(sibling.otherMarkers().isEmpty(), "a sibling no longer sees a retired marker");
}

void testAbandonedMarkers(const QString& scratch)
{
    const QString markers = QDir(scratch).filePath(QStringLiteral("abandoned"));
    QDir().mkpath(markers);
    const QDir dir(markers);

    const QString reused = dir.filePath(QStringLiteral("reused.pending"));
    check(writeFile(reused, QByteArray())
              && writeFile(reused + QStringLiteral(".lock"), ownLockContents(scratch)),
          "left a marker whose dead owner's PID this process now has");
    const QString unlocked = dir.filePath(QStringLiteral("unlocked.pending"));
    check(writeFile(unlocked, QByteArray()), "left a marker with no owner lock at all");

    FloatingRestoreMarkers next(markers);
    const FloatingRestoreMarkers::Scan scan = next.scan();
    check(!scan.failed && !scan.liveOwner, "no live owner among abandoned markers");
    check(scan.stale.contains(reused), "a dead owner with a reused PID is stale");
    check(scan.stale.contains(unlocked), "a marker without an owner lock is stale");
    check(scan.stale.size() == 2, "exactly the abandoned markers are stale");
    check(evaluateFloatingRestore(true, !scan.stale.isEmpty(), scan.liveOwner)
              == FloatingRestoreAction::DropSavedIds,
          "an abandoned marker with saved IDs drops them");
    check(QFile::exists(reused) && QFile::exists(unlocked),
          "scanning alone retires nothing");

    FloatingRestoreMarkers live(markers);
    check(live.arm(), "a live sibling arms beside the abandoned markers");
    const FloatingRestoreMarkers::Scan mixed = next.scan();
    check(mixed.liveOwner && mixed.stale.size() == 2,
          "a live owner and stale markers are both reported");
    check(evaluateFloatingRestore(true, !mixed.stale.isEmpty(), mixed.liveOwner)
              == FloatingRestoreAction::Defer,
          "recovery waits while a sibling is still settling");

    FloatingRestoreMarkers::retireStale(mixed.stale);
    check(!QFile::exists(reused) && !QFile::exists(unlocked),
          "retiring stale markers removes them");
    check(QFile::exists(live.markerPath()), "retiring stale markers leaves a live one");
}

void testTeardownAndRetireFailure(const QString& scratch)
{
    const QString markers = QDir(scratch).filePath(QStringLiteral("teardown"));
    QString marker;
    {
        FloatingRestoreMarkers scoped(markers);
        check(scoped.arm(), "armed before an orderly teardown");
        marker = scoped.markerPath();
    }
    check(!QFile::exists(marker), "an orderly teardown retires the marker");

#ifdef Q_OS_UNIX
    // A directory this process cannot write stops the removal on Unix. Root
    // ignores the permission bits, so the case only runs where they apply.
    FloatingRestoreMarkers stuck(markers);
    check(stuck.arm(), "armed before the directory is locked down");
    const auto permissions = QFile::permissions(markers);
    QFile::setPermissions(markers, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    if (!QFileInfo(markers).isWritable()) {
        check(!stuck.retire() && stuck.isArmed() && QFile::exists(stuck.markerPath()),
              "a marker that cannot be removed keeps its owner lock");
    } else {
        std::printf("[SKIP] permission bits do not stop removal here\n");
    }
    QFile::setPermissions(markers, permissions);
    check(stuck.retire() && !stuck.isArmed(), "retiring succeeds once removal works");
#endif
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir scratch;
    check(scratch.isValid(), "scratch directory");
    if (!scratch.isValid()) {
        return 1;
    }

    testReclaimHelper(scratch.path());
    testArmScanRetire(scratch.path());
    testAbandonedMarkers(scratch.path());
    testTeardownAndRetireFailure(scratch.path());

    std::printf("floating_restore_markers_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
