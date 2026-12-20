#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace AetherSDR::BundledRuntime {

// The Linux AppImage and release tree carry GCC 16's C++ runtime in
// usr/optional/libstdc++, and their AppRun puts that folder on LD_LIBRARY_PATH
// when the host's libstdc++ is older (packaging/linux/AppRun). Inherited as
// is, that entry would reach every program AetherSDR starts: a browser that
// xdg-open launches, pactl, pkexec. They would load the image's libstdc++, and
// one that outlives AetherSDR would fault once the AppImage is unmounted.
//
// So the process takes the entry out of its own environment as it starts
// (detachFromEnvironment), and gives it back only to its own binaries
// (forOwnChild). The dynamic loader reads LD_LIBRARY_PATH once, at exec, so
// this process's own later dlopen() calls still search the bundled folder.

// An LD_LIBRARY_PATH value split into AppRun's bundled-runtime entries and
// everything else, each in its original order.
struct Split {
    QString kept;          // the value without the bundled entries; empty if none remain
    QStringList bundled;   // the bundled entries, each once
};

// True for an entry naming a folder called usr/optional/libstdc++.
bool isBundledEntry(const QString& entry);

Split split(const QString& ldLibraryPath);

// ldLibraryPath with bundled put first, each once; an entry already in
// ldLibraryPath is not repeated.
QString withBundled(const QString& ldLibraryPath, const QStringList& bundled);

// Takes the bundled entries out of this process's LD_LIBRARY_PATH (removing
// the variable if nothing else is in it) and remembers them. Call once, early
// in main(), before anything can start a process. A no-op off Linux and when
// AppRun added nothing.
void detachFromEnvironment();

// The entries detachFromEnvironment() took out; empty if none.
QStringList detachedEntries();

// env with the detached entries put back, for a binary that ships in this
// tree (AetherSDR itself, aether-dv-waveform, aetherd). Unchanged when
// nothing was detached.
QProcessEnvironment forOwnChild(QProcessEnvironment env = QProcessEnvironment::systemEnvironment());

} // namespace AetherSDR::BundledRuntime
