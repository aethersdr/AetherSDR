#include "BundledRuntime.h"

#include <QDir>
#include <QFile>
#include <QChar>
#include <QtGlobal>

namespace AetherSDR::BundledRuntime {

namespace {

const QLatin1Char kSeparator(':');
const QString kVariable = QStringLiteral("LD_LIBRARY_PATH");

// Written once by detachFromEnvironment(), before main() starts any thread.
QStringList& detached()
{
    static QStringList entries;
    return entries;
}

} // namespace

bool isBundledEntry(const QString& entry)
{
    return !entry.isEmpty()
        && QDir::cleanPath(entry).endsWith(QStringLiteral("/usr/optional/libstdc++"));
}

Split split(const QString& ldLibraryPath)
{
    Split out;
    QStringList kept;
    // Empty entries are kept: in LD_LIBRARY_PATH they mean the working
    // directory, and that is the user's choice, not ours.
    for (const QString& entry : ldLibraryPath.split(kSeparator)) {
        if (isBundledEntry(entry)) {
            if (!out.bundled.contains(entry)) {
                out.bundled.append(entry);
            }
        } else {
            kept.append(entry);
        }
    }
    out.kept = kept.join(kSeparator);
    return out;
}

QString withBundled(const QString& ldLibraryPath, const QStringList& bundled)
{
    QStringList entries;
    for (const QString& entry : bundled) {
        if (!entry.isEmpty() && !entries.contains(entry)) {
            entries.append(entry);
        }
    }
    if (!ldLibraryPath.isEmpty()) {
        for (const QString& entry : ldLibraryPath.split(kSeparator)) {
            if (!entries.contains(entry)) {
                entries.append(entry);
            }
        }
    }
    return entries.join(kSeparator);
}

void detachFromEnvironment()
{
#ifdef Q_OS_LINUX
    if (!qEnvironmentVariableIsSet("LD_LIBRARY_PATH")) {
        return;
    }
    const Split parts = split(QFile::decodeName(qgetenv("LD_LIBRARY_PATH")));
    if (parts.bundled.isEmpty()) {
        return;   // not started through AppRun's bundled runtime: touch nothing
    }
    detached() = parts.bundled;
    if (parts.kept.isEmpty()) {
        qunsetenv("LD_LIBRARY_PATH");
    } else {
        qputenv("LD_LIBRARY_PATH", QFile::encodeName(parts.kept));
    }
#endif
}

QStringList detachedEntries()
{
    return detached();
}

QProcessEnvironment forOwnChild(QProcessEnvironment env)
{
    const QStringList entries = detached();
    if (entries.isEmpty()) {
        return env;
    }
    env.insert(kVariable, withBundled(env.value(kVariable), entries));
    return env;
}

} // namespace AetherSDR::BundledRuntime
