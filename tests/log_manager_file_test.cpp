#include "core/AppSettings.h"
#include "core/AsyncLogWriter.h"
#include "core/DeviceDiagnostics.h"
#include "core/LogManager.h"
#include "core/SettingsPaths.h"
#include "core/SupportBundle.h"
#include "core/ZipArchive.h"
#include "TestSettingsProfile.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QtCore/qlogging.h>

#include <cstdio>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

using namespace AetherSDR;

namespace {
int failures = 0;

void check(bool ok, const char* message)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", message);
    if (!ok) {
        ++failures;
    }
}

bool hasMarker(const QString& path, const QByteArray& marker)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && file.readAll().contains(marker);
}

int markerCount(const QString& path, const QByteArray& marker)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? static_cast<int>(file.readAll().count(marker)) : 0;
}

void checkAlias(const QString& dir, const QString& target)
{
    const QFileInfo alias(dir + QStringLiteral("/aethersdr.log"));
#ifdef Q_OS_UNIX
    check(alias.isSymLink(), "latest-log alias is a POSIX symlink");
    check(alias.symLinkTarget() == target, "alias points at the active timestamped log");
    check(!QFileInfo::exists(alias.filePath() + QStringLiteral(".new")),
          "atomic alias update leaves no temporary link");
#elif defined(Q_OS_WIN)
    Q_UNUSED(target);
    check(!alias.exists() && !alias.isSymLink(), "Windows has no aethersdr.log alias");
    check(!QFileInfo::exists(alias.filePath() + QStringLiteral(".lnk")),
          "Windows does not create a renamed shortcut");
#endif
}

void testRetention(const QString& root, LogManager& manager)
{
    auto& settings = AppSettings::instance();
    const auto defaults = manager.retentionConfig();
    check(defaults.activeLogMaxMb == 100 && defaults.retentionDays == 7
              && defaults.retentionMaxTotalMb == 500,
          "log retention uses its documented defaults with no saved configuration");

    const QString key = QStringLiteral("LogRetention");
    settings.setValue(key, QStringLiteral(
        "{\"ActiveLogMaxMb\":12,\"RetentionDays\":6,\"RetentionMaxTotalMb\":0}"));
    const auto ageConfig = manager.retentionConfig();
    check(ageConfig.activeLogMaxMb == 12 && ageConfig.retentionDays == 6
              && ageConfig.retentionMaxTotalMb == 0,
          "log retention reads each saved override");

    const QDateTime now = QDateTime::currentDateTime();
    const auto addFile = [&](const QDir& dir, const QString& name, int hoursAgo, qint64 bytes) {
        QFile file(dir.filePath(name));
        check(file.open(QIODevice::WriteOnly) && file.resize(bytes)
                  && file.setFileTime(now.addSecs(-3600LL * hoursAgo), QFileDevice::FileModificationTime),
              "create dated retention fixture");
    };
    const auto logName = [](int index) {
        return QStringLiteral("aethersdr-retention-%1.log").arg(index, 2, 10, QLatin1Char('0'));
    };
    const auto matchingLogs = [](const QDir& dir) {
        return dir.entryList({QStringLiteral("aethersdr-*.log")}, QDir::Files, QDir::Name);
    };

    check(QDir(root).mkdir(QStringLiteral("age")), "create age retention fixture directory");
    const QDir byAge(QDir(root).filePath(QStringLiteral("age")));
    // Names ascend with time, as real logs do, and the nearest fixtures sit
    // half a day either side of the six-day cutoff.
    const QList<int> ages{240, 156, 132, 24, 0};
    for (int i = 0; i < ages.size(); ++i) {
        addFile(byAge, logName(i), ages.at(i), 32);
    }
    const QString other = QStringLiteral("other.log");
    const QString readme = QStringLiteral("README.md");
    addFile(byAge, other, 240, 32);
    addFile(byAge, readme, 240, 32);
    manager.pruneOldLogs(byAge.absolutePath());
    check(matchingLogs(byAge) == QStringList({logName(2), logName(3), logName(4)}),
          "age pruning removes expired logs and preserves recent logs");
    check(byAge.exists(other) && byAge.exists(readme),
          "pruning ignores filenames outside the timestamped log pattern");

    settings.setValue(key, QStringLiteral("{\"RetentionDays\":0,\"RetentionMaxTotalMb\":5}"));
    check(QDir(root).mkdir(QStringLiteral("size")), "create size retention fixture directory");
    const QDir bySize(QDir(root).filePath(QStringLiteral("size")));
    constexpr qint64 kMiB = 1024 * 1024;
    for (int i = 0; i < 10; ++i) {
        addFile(bySize, logName(i), 24 * (19 - i), kMiB);
    }
    manager.pruneOldLogs(bySize.absolutePath());
    check(matchingLogs(bySize) == QStringList({logName(5), logName(6), logName(7),
                                              logName(8), logName(9)}),
          "size pruning keeps the newest five MiB even when the age cap is disabled");

    settings.setValue(key, QStringLiteral("{\"RetentionDays\":7,\"RetentionMaxTotalMb\":1}"));
    manager.pruneOldLogs(bySize.absolutePath());
    check(matchingLogs(bySize) == QStringList({logName(8), logName(9)}),
          "the newest two logs survive both limits");

    settings.setValue(key, QStringLiteral("{\"RetentionDays\":7,\"RetentionMaxTotalMb\":3}"));
    check(QDir(root).mkdir(QStringLiteral("both")), "create combined retention fixture directory");
    const QDir byBoth(QDir(root).filePath(QStringLiteral("both")));
    for (int i = 0; i < 5; ++i) {
        addFile(byBoth, logName(i), 24 * (4 - i) + 12, kMiB);
    }
    manager.pruneOldLogs(byBoth.absolutePath());
    check(matchingLogs(byBoth) == QStringList({logName(2), logName(3), logName(4)}),
          "the size cap still applies to logs inside the age limit");

    // The active log is the oldest by mtime here, as after a clock step.
    settings.setValue(key, QStringLiteral("{\"RetentionDays\":7,\"RetentionMaxTotalMb\":1}"));
    check(QDir(root).mkdir(QStringLiteral("active")), "create active-log retention fixture directory");
    const QDir withActive(QDir(root).filePath(QStringLiteral("active")));
    for (int i = 0; i < 4; ++i) {
        addFile(withActive, logName(i), i == 0 ? 240 : 24 * (4 - i), kMiB);
    }
    manager.pruneOldLogs(withActive.absolutePath(), withActive.filePath(logName(0)));
    check(matchingLogs(withActive) == QStringList({logName(0), logName(3)}),
          "the active log survives both limits and counts as one of the two always kept");

    check(QDir(root).mkdir(QStringLiteral("empty")), "create empty retention fixture directory");
    const QString empty = QDir(root).filePath(QStringLiteral("empty"));
    const QString missing = QDir(root).filePath(QStringLiteral("missing"));
    manager.pruneOldLogs(empty);
    manager.pruneOldLogs(missing);
    check(QDir(empty).isEmpty() && !QFileInfo::exists(missing),
          "pruning empty and missing directories has no filesystem effect");
    settings.remove(key);
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("log-manager-file-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    // A legacy settings file changed after migration leaves a load notice
    // naming its absolute path, which sits under the profile's HOME.
    const QString legacyXml = SettingsPaths::legacyXmlPath();
    const auto writeLegacyXml = [&legacyXml](const QByteArray& value) {
        QDir().mkpath(QFileInfo(legacyXml).absolutePath());
        QFile xml(legacyXml);
        const QByteArray doc = "<?xml version=\"1.0\"?>\n<Settings><Key000>" + value + "</Key000></Settings>\n";
        return xml.open(QIODevice::WriteOnly | QIODevice::Truncate) && xml.write(doc) == doc.size();
    };
    check(writeLegacyXml("original"), "seed a legacy settings file");
    AppSettings::instance().load();
    check(writeLegacyXml("downgraded"), "change the legacy settings file after migration");
    AppSettings::instance().reset();
    AppSettings::instance().load();
    check(AppSettings::instance().loadNotice().contains(legacyXml),
          "the settings load notice names the legacy file's absolute path");

    LogManager& manager = LogManager::instance();
    testRetention(profile.path(), manager);
    AppSettings::instance().setValue(QStringLiteral("LogRetention"),
        QStringLiteral("{\"ActiveLogMaxMb\":1}"));

    const QString dir = profile.path() + QStringLiteral("/logs é");
    check(QDir().mkpath(dir), "create isolated log directory");
    const QString previous = dir + QStringLiteral("/aethersdr-20000101-000000.log");
    {
        QFile oldLog(previous);
        check(oldLog.open(QIODevice::WriteOnly), "create previous session log");
        oldLog.write(QByteArray("previous session\n").repeated(20));
    }
    check(QFile::link(previous, dir + QStringLiteral("/aethersdr.log")),
          "seed legacy latest-log alias");

    const QString first = dir + QStringLiteral("/aethersdr-20000102-000000.log");
    if (!manager.startLogging(first, false)) {
        check(false, "start timestamped logging");
        return 1;
    }
    check(manager.logFilePath() == first, "active path is timestamped at startup");
    checkAlias(dir, first);

    const QMessageLogContext context(__FILE__, __LINE__, "main", "aether.test");
    manager.enqueueMessage(QtWarningMsg, context, QStringLiteral("startup-marker"));
    manager.flushLog();
    check(hasMarker(manager.logFilePath(), "startup-marker"), "active log is readable at startup");

    // Flush each batch so the real writer's size threshold drives rotation.
    const QString padding(64 * 1024, QLatin1Char('x'));
    for (int i = 0; i < 24 && manager.logCounters().rotationCount == 0; ++i) {
        manager.enqueueMessage(QtWarningMsg, context, padding);
        manager.flushLog();
    }
    check(manager.logCounters().rotationCount == 1, "real writer rotates at the configured cap");
    // Rotation runs after the batch that carried the last flush, so one more
    // flush waits until the writer has published the path and moved the alias.
    manager.flushLog();
    const QString rotated = manager.logFilePath();
    check(rotated != first && QFileInfo(rotated).fileName().startsWith("aethersdr-"),
          "rotation publishes a fresh timestamped path");
    manager.enqueueMessage(QtWarningMsg, context,
        QStringLiteral("after-rotation-marker ") + QString(256, QLatin1Char('y')));
    manager.flushLog();
    check(hasMarker(rotated, "after-rotation-marker"), "active log is readable after rotation");
    check(!hasMarker(first, "after-rotation-marker"), "rotation leaves the previous log intact");
    checkAlias(dir, rotated);

    const QString alias = dir + QStringLiteral("/aethersdr.log");
    QFile::remove(alias);
    const QByteArray shellLink = QByteArray::fromHex("4c0000000114020000000000c000000000000046")
        + QByteArray(492, '\0');
    {
        QFile staleAlias(alias);
        check(staleAlias.open(QIODevice::WriteOnly), "seed a stale shortcut newer than the real logs");
        staleAlias.write(shellLink);
    }
    const QString privateAddress = QStringLiteral("192.0.2.80");
    const QJsonObject radioSnapshot{
        {QStringLiteral("transmit"), QJsonObject{
            {QStringLiteral("mic"), QJsonObject{{QStringLiteral("selection"), QStringLiteral("PC")}}}
        }},
        {QStringLiteral("slices"), QJsonArray{QJsonObject{
            {QStringLiteral("slice_id"), 3},
            {QStringLiteral("mode"), QStringLiteral("DIGU")},
            {QStringLiteral("tx_slice"), true},
            {QStringLiteral("digital"), QJsonObject{{QStringLiteral("dax_channel"), 2}}},
        }}},
        {QStringLiteral("dax_tx"), QJsonObject{
            {QStringLiteral("applicable"), true},
            {QStringLiteral("connected"), true},
            {QStringLiteral("foreign_owner"), privateAddress},
        }},
    };
    const QJsonObject diagnostics = DeviceDiagnostics::buildAudioDevicesSnapshot(nullptr, radioSnapshot);
    const QString bundlePath = SupportBundle::createBundle({}, radioSnapshot);
    QFile bundle(bundlePath);
    check(bundle.open(QIODevice::ReadOnly), "create readable support bundle");
    QString zipError;
    const QMap<QString, QByteArray> entries = readZipEntries(bundle.readAll(), &zipError);
    check(zipError.isEmpty(), "support bundle ZIP is valid");
    const QByteArray audioEntry = entries.value(QStringLiteral("audio-devices.json"));
    const QJsonObject audio = QJsonDocument::fromJson(audioEntry).object();
    const QJsonObject txRoute = audio.value(QStringLiteral("tx_route")).toObject();
    const QJsonObject txChain = audio.value(QStringLiteral("tx_chain")).toObject();
    // selected_input_device is this host's default input name. The bundle
    // passes it through redactPii() and the builder does not.
    QJsonObject wantedRoute = diagnostics.value(QStringLiteral("tx_route")).toObject();
    wantedRoute.insert(QStringLiteral("selected_input_device"),
        redactPii(wantedRoute.value(QStringLiteral("selected_input_device")).toString()));
    check(txRoute == wantedRoute
              && txRoute.value(QStringLiteral("input")).toString() == QStringLiteral("PC audio input")
              && txRoute.value(QStringLiteral("tx_slice_dax_channel")).toInt() == 2,
          "bundle TX route matches Slice Troubleshooting and identifies the TX slice audio");
    const QJsonObject wantedChain = diagnostics.value(QStringLiteral("tx_chain")).toObject();
    check(txChain.value(QStringLiteral("applicable")).toBool()
              && txChain.value(QStringLiteral("first_missing")) == wantedChain.value(QStringLiteral("first_missing"))
              && txChain.value(QStringLiteral("first_missing")).toString() == QStringLiteral("stream_created")
              && txChain.value(QStringLiteral("stages")).toArray().size() == 5,
          "bundle carries the DAX TX chain verdict from Slice Troubleshooting");
    check(!txChain.value(QStringLiteral("foreign_owner")).toString().isEmpty()
              && !audioEntry.contains(privateAddress.toUtf8()),
          "bundle scrubs identifying strings from the DAX TX verdict and stage details");
    const QByteArray settingsEntry = entries.value(QStringLiteral("settings.txt"));
    const bool legacyUnderHome = legacyXml.startsWith(QDir::homePath() + QLatin1Char('/'));
#ifdef Q_OS_UNIX
    check(legacyUnderHome, "the legacy settings file sits under the profile's HOME");
#endif
    check(settingsEntry.contains("## load notice") && settingsEntry.contains("AetherSDR.settings")
              && (!legacyUnderHome || !settingsEntry.contains(legacyXml.toUtf8())),
          "bundle scrubs the home path from the settings load notice");
    int bundledLogs = 0;
    bool hasRotatedMarker = false;
    for (auto entry = entries.cbegin(); entry != entries.cend(); ++entry) {
        if (entry.key().endsWith(QStringLiteral(".log"))) {
            ++bundledLogs;
            check(!entry.value().startsWith(shellLink.left(4)), "bundle contains log text, never a shell shortcut");
            hasRotatedMarker |= entry.value().contains("after-rotation-marker");
        }
    }
    check(bundledLogs == 3 && hasRotatedMarker, "bundle retains three real logs including the active log");
    manager.shutdownLogging();

    const QString directDir = profile.path() + QStringLiteral("/direct");
    check(QDir().mkpath(directDir), "create direct-log directory");
    const QString direct = directDir + QStringLiteral("/aethersdr.log");
    check(manager.startLogging(direct, false), "legacy direct-log callers still start");
    manager.enqueueMessage(QtWarningMsg, context, QStringLiteral("direct-marker"));
    manager.flushLog();
    check(hasMarker(direct, "direct-marker") && !QFileInfo(direct).isSymLink(),
          "alias management never replaces a live direct log");
    manager.shutdownLogging();

    // Every timestamp the rotation can pick in the next two minutes is taken,
    // so the rotated log must take the -1 suffix instead of truncating one.
    const QString collisionDir = profile.path() + QStringLiteral("/collision");
    check(QDir().mkpath(collisionDir), "create same-second collision directory");
    const QByteArray seeded("seeded log\n");
    const QDateTime seedFrom = QDateTime::currentDateTime().addSecs(-5);
    bool seededAll = true;
    for (int s = 0; s <= 125; ++s) {
        QFile seed(collisionDir + QStringLiteral("/aethersdr-%1.log").arg(
            seedFrom.addSecs(s).toString(QStringLiteral("yyyyMMdd-HHmmss"))));
        seededAll = seededAll && seed.open(QIODevice::WriteOnly) && seed.write(seeded) == seeded.size();
    }
    check(seededAll, "seed a log for every timestamp the rotation can pick");
    check(manager.startLogging(collisionDir + QStringLiteral("/aethersdr-20000105-000000.log"), false),
          "start logging beside the seeded timestamps");
    for (int i = 0; i < 24 && manager.logCounters().rotationCount == 0; ++i) {
        manager.enqueueMessage(QtWarningMsg, context, padding);
        manager.flushLog();
    }
    manager.flushLog(); // wait for the rotation to publish its path
    const QString suffixed = manager.logFilePath();
    const QString suffix = QStringLiteral("-1.log");
    const QString taken = suffixed.left(suffixed.size() - suffix.size()) + QStringLiteral(".log");
    QFile takenLog(taken);
    check(manager.logCounters().rotationCount == 1 && suffixed.endsWith(suffix)
              && takenLog.open(QIODevice::ReadOnly) && takenLog.readAll() == seeded,
          "a same-second rotation takes the next suffix and leaves the existing log intact");
    manager.shutdownLogging();

    // The size cap must hold while the app runs, not only at the next launch. (#8086)
    const QString retentionKey = QStringLiteral("LogRetention");
    const QVariant savedRetention = AppSettings::instance().value(retentionKey);
    AppSettings::instance().setValue(retentionKey,
        QStringLiteral("{\"ActiveLogMaxMb\":1,\"RetentionMaxTotalMb\":3}"));
    const QString longDir = profile.path() + QStringLiteral("/long-session");
    check(QDir().mkpath(longDir), "create long-session log directory");
    const QString sessionStart = longDir + QStringLiteral("/aethersdr-20000106-000000.log");
    check(manager.startLogging(sessionStart, false), "start a long logging session");
    const quint64 rotationsBefore = manager.logCounters().rotationCount;
    for (int i = 0; i < 24 * 8 && manager.logCounters().rotationCount < rotationsBefore + 8; ++i) {
        manager.enqueueMessage(QtWarningMsg, context, padding);
        manager.flushLog();
    }
    manager.flushLog(); // wait for the last rotation to publish and prune
    check(manager.logCounters().rotationCount == rotationsBefore + 8, "a long session rotates repeatedly");
    qint64 retainedBytes = 0;
    const QFileInfoList retained = QDir(longDir).entryInfoList(
        {QStringLiteral("aethersdr-*.log")}, QDir::Files);
    for (const QFileInfo& log : retained) {
        retainedBytes += log.size();
    }
    check(retained.size() >= 2 && retainedBytes <= 3 * 1024 * 1024 + 256 * 1024,
          "rotation keeps the running session inside the total size cap");
    check(!QFileInfo::exists(sessionStart), "rotation removes the oldest log of the running session");
    manager.enqueueMessage(QtWarningMsg, context, QStringLiteral("after-prune-marker"));
    manager.flushLog();
    check(hasMarker(manager.logFilePath(), "after-prune-marker"),
          "the active log survives pruning and keeps receiving lines");
    checkAlias(longDir, manager.logFilePath());
    manager.shutdownLogging();
    AppSettings::instance().setValue(retentionKey, savedRetention);

#ifdef Q_OS_UNIX
    // No message handler is installed here, as in main() during startLogging():
    // an alias failure must still reach the log file itself.
    const QString blockedDir = profile.path() + QStringLiteral("/blocked");
    check(QDir().mkpath(blockedDir + QStringLiteral("/aethersdr.log.new/occupied")),
          "occupy the temporary alias name with a directory");
    const QString blocked = blockedDir + QStringLiteral("/aethersdr-20000103-000000.log");
    check(manager.startLogging(blocked, false), "logging starts when the alias cannot be made");
    manager.flushLog();
    check(hasMarker(blocked, "failed to create temp log symlink"),
          "startup alias failure is written to the active log");
    manager.shutdownLogging();

    // A rotation whose new file cannot be created must leave the active path
    // and the alias on the file that is still being written. Root ignores
    // directory permissions, so the case cannot be staged there.
    if (::geteuid() != 0) {
        const QString lockedDir = profile.path() + QStringLiteral("/locked");
        check(QDir().mkpath(lockedDir), "create a log directory to lock");
        const QString kept = lockedDir + QStringLiteral("/aethersdr-20000104-000000.log");
        check(manager.startLogging(kept, false), "start logging before the lock");
        const QFileDevice::Permissions writable = QFile::permissions(lockedDir);
        check(QFile::setPermissions(lockedDir, QFileDevice::ReadOwner | QFileDevice::ExeOwner),
              "make the log directory read-only");
        const QByteArray failedRotation("Log rotation could not open");
        for (int i = 0; i < 24 && !hasMarker(kept, failedRotation); ++i) {
            manager.enqueueMessage(QtWarningMsg, context, padding);
            manager.flushLog();
        }
        check(hasMarker(kept, failedRotation), "a failed rotation warns into the active log");
        check(manager.logFilePath() == kept, "a failed rotation keeps the active path");
        check(QFileInfo(lockedDir + QStringLiteral("/aethersdr.log")).symLinkTarget() == kept,
              "a failed rotation keeps the alias");
        manager.enqueueMessage(QtWarningMsg, context, QStringLiteral("after-failed-rotation-marker"));
        manager.flushLog();
        check(hasMarker(kept, "after-failed-rotation-marker"),
              "logging continues in the old file after a failed rotation");
        manager.enqueueMessage(QtWarningMsg, context, padding);
        manager.flushLog();
        check(markerCount(kept, failedRotation) == 1,
              "a failed rotation waits for another size limit");
        for (int i = 0; i < 24 && markerCount(kept, failedRotation) < 2; ++i) {
            manager.enqueueMessage(QtWarningMsg, context, padding);
            manager.flushLog();
        }
        check(markerCount(kept, failedRotation) == 2,
              "a failed rotation retries after another size limit");

        QFile::setPermissions(lockedDir, writable);
        for (int i = 0; i < 24 && manager.logFilePath() == kept; ++i) {
            manager.enqueueMessage(QtWarningMsg, context, padding);
            manager.flushLog();
        }
        // As after the first rotation: wait for the path and the alias.
        manager.flushLog();
        const QString recovered = manager.logFilePath();
        check(recovered != kept, "rotation recovers once the directory is writable");
        check(QFileInfo(lockedDir + QStringLiteral("/aethersdr.log")).symLinkTarget() == recovered,
              "a recovered rotation moves the alias");
        manager.enqueueMessage(QtWarningMsg, context, QStringLiteral("after-recovery-marker"));
        manager.flushLog();
        check(hasMarker(recovered, "after-recovery-marker"),
              "logging continues in the recovered file");
        for (int i = 0; i < 24 && manager.logFilePath() == recovered; ++i) {
            manager.enqueueMessage(QtWarningMsg, context, padding);
            manager.flushLog();
        }
        check(manager.logFilePath() != recovered, "a recovered log rotates at the normal limit");
        manager.shutdownLogging();
    }
#endif
    return failures == 0 ? 0 : 1;
}
