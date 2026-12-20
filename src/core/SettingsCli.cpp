#include "SettingsCli.h"

#include "AppSettings.h"
#include "SettingsDatabase.h"
#include "SettingsPaths.h"
#include "SettingsSanitizer.h"

namespace AetherSDR::SettingsCli {

namespace {

const char* const kUsage =
    "usage: AetherSDR --config <command>\n"
    "  list [prefix]      print key<TAB>value for every setting (optionally\n"
    "                     only keys starting with prefix)\n"
    "  get <key>          print the value (exit 2 if the key is absent)\n"
    "  set <key> <value>  create or change a setting\n"
    "  unset <key>        delete a setting, from the app settings and from\n"
    "                     the current station's settings\n"
    "  export             sanitized dump of the whole store (secrets,\n"
    "                     home paths and serials redacted; diagnostic\n"
    "                     output, not a backup)\n"
    "  features [family]  list radio-scoped feature documents\n"
    "                     (sanitized; written by the app's own\n"
    "                     features — HL2 state, nicknames, band stacks)\n"
    "  path               print the settings database path\n";

} // namespace

int run(const QStringList& args, const Sink& out, const Sink& err)
{
    const QString op = args.value(0);
    const QString key = args.value(1);
    const auto usage = [&err] {
        err(QString::fromUtf8(kUsage));
        return 1;
    };

    if (op == QStringLiteral("path")) {
        out(SettingsPaths::databasePath() + QLatin1Char('\n'));
        return 0;
    }

    auto& settings = AppSettings::instance();
    settings.load();  // runs the one-time XML import exactly like the GUI would
    const QString notice = settings.loadNotice();
    if (!notice.isEmpty()) {
        err(QStringLiteral("notice: %1\n").arg(notice));
    }

    if (op == QStringLiteral("list")) {
        const QString prefix = args.value(1);
        QStringList keys = settings.allKeysForDiagnostics();
        keys.sort();
        for (const QString& k : keys) {
            if (!prefix.isEmpty() && !k.startsWith(prefix)) {
                continue;
            }
            out(k + QLatin1Char('\t') + settings.value(k).toString() + QLatin1Char('\n'));
        }
        return 0;
    }
    if (op == QStringLiteral("get")) {
        if (key.isEmpty()) {
            return usage();
        }
        if (!settings.contains(key)) {
            err(QStringLiteral("%1: no such key\n").arg(key));
            return 2;
        }
        out(settings.value(key).toString() + QLatin1Char('\n'));
        return 0;
    }
    if (op == QStringLiteral("export")) {
        out(SettingsSanitizer::dump());
        return 0;
    }
    if (op == QStringLiteral("features")) {
        const QString family = args.value(1);
        const QList<AppSettings::RadioFeatureEntry> rows =
            settings.radioFeatureEntriesForDiagnostics();
        for (const auto& row : rows) {
            if (!family.isEmpty() && row.family != family) {
                continue;
            }
            out(SettingsSanitizer::documentLabel(row.family, row.radioId, row.feature,
                                                 row.schemaVersion)
                + QLatin1Char('\t') + SettingsSanitizer::sanitizedDocument(row.feature, row.value)
                + QLatin1Char('\n'));
        }
        return 0;
    }
    if (op == QStringLiteral("set") || op == QStringLiteral("unset")) {
        const bool set = op == QStringLiteral("set");
        if (key.isEmpty() || (set && args.size() < 3)) {
            return usage();
        }
        const QString value = args.value(2);
        // What the Settings Browser would mask is a credential, by its name or
        // its value, and credentials are never stored here. Deleting one is
        // always allowed.
        if (set && SettingsSanitizer::hidesSecret(key, value)) {
            err(QStringLiteral("refusing: '%1' %2, and credentials are never stored in "
                                  "the settings database (RFC #4603). Use the app's own "
                                  "UI, which stores it in the OS keychain.\n")
                       .arg(key, SettingsSanitizer::isSecretKey(key)
                                     ? QStringLiteral("is a credential-shaped key")
                                     : QStringLiteral("has a value holding a "
                                                      "credential-shaped field")));
            return 1;
        }
        if (!settings.storeWritable()) {
            err(QStringLiteral("error: the settings store is read-only this session (see "
                               "warnings above); nothing was changed\n"));
            return 1;
        }
        if (set) {
            settings.setValue(key, value);
        } else {
            settings.remove(key);
            settings.removeStationValue(key);
        }
        settings.save();
        // Evidence over assertion: confirm the change from the database file,
        // not the cache.
        // An unreadable file is not evidence that a row is gone.
        const QString path = SettingsPaths::databasePath();
        QString persisted;
        bool appRead = false;
        const bool inApp = SettingsDatabase::readAppValueFromFile(path, key, persisted, &appRead);
        bool ok = set && inApp && persisted == value;
        if (!set) {
            QString stationValue;
            bool stationRead = false;
            const bool inStation = SettingsDatabase::readStationValueFromFile(
                path, settings.stationName(), key, stationValue, &stationRead);
            ok = appRead && stationRead && !inApp && !inStation;
        }
        if (!ok) {
            err(QStringLiteral("error: change did not persist (see warnings above — "
                               "store may be read-only)\n"));
            return 1;
        }
        out(QStringLiteral("ok\n"));
        return 0;
    }
    return usage();
}

} // namespace AetherSDR::SettingsCli
