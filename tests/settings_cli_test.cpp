// `AetherSDR --config` (SettingsCli) against an isolated settings profile.
//
// Each command runs the way the real CLI does: a fresh AppSettings load, then
// the change checked in the database FILE, so the assertions are about what
// persisted rather than what the cache holds.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/SettingsCli.h"
#include "core/SettingsDatabase.h"
#include "core/SettingsPaths.h"
#include "core/SettingsSanitizer.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void expect(bool condition, const char* description)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", description);
    if (!condition) {
        ++g_failures;
    }
}

struct Result {
    int code{-1};
    QString out;
    QString err;
};

// One `AetherSDR --config ...` invocation, as a fresh process would run it.
Result cli(const QStringList& args)
{
    AppSettings::instance().reset();
    Result result;
    result.code = SettingsCli::run(
        args, [&result](const QString& text) { result.out += text; },
        [&result](const QString& text) { result.err += text; });
    return result;
}

bool appRowOnDisk(const QString& key, QString* value = nullptr)
{
    QString stored;
    const bool present =
        SettingsDatabase::readAppValueFromFile(SettingsPaths::databasePath(), key, stored);
    if (value != nullptr) {
        *value = stored;
    }
    return present;
}

bool stationRowOnDisk(const QString& key)
{
    QString stored;
    return SettingsDatabase::readStationValueFromFile(SettingsPaths::databasePath(),
                                                      QStringLiteral("AetherSDR"), key, stored);
}

const QString kHl2 = QStringLiteral("hl2");
const QString kRadio = QStringLiteral("AA:BB:CC:DD:EE:02");

void seedStore()
{
    AppSettings& s = AppSettings::instance();
    s.load();
    s.setValue(QStringLiteral("AppDropCfg"), QStringLiteral("1"));
    // Rows the browser masks and will not delete: the CLI is their removal path.
    s.setStationValue(QStringLiteral("StationKeyedCfg"),
                      QStringLiteral("{\"token\":\"tok-STATION-PROBE\"}"));
    s.setStationValue(QStringLiteral("StationKeepCfg"), QStringLiteral("keep"));
    s.setValue(QStringLiteral("DamagedFlatCfg"),
               QStringLiteral("{\"enabled\":true,\"token\":\"tok-FLAT-PROBE\""));
    s.save();
    s.setRadioFeature(kHl2, kRadio, QStringLiteral("CleanDoc"), 1,
                      QJsonObject{{QStringLiteral("mode"), QStringLiteral("CW")}});
    s.setRadioFeature(kHl2, kRadio, QStringLiteral("SessionToken"), 1,
                      QJsonObject{{QStringLiteral("mode"), QStringLiteral("USB-PROBE")}});

    // Damaged rows only arrive from a damaged store or another build, so they
    // go straight into the file.
    SettingsDatabase raw;
    if (raw.open(SettingsPaths::databasePath())) {
        raw.upsertRadioFeature(kHl2, kRadio, QStringLiteral("DamagedKeyedDoc"), 1,
                               QStringLiteral("{\"mode\":\"CW\",\"api_token\":\"tok-DAMAGED-PROBE\""));
        // Damaged at its start too: a document is judged whatever it starts with.
        raw.upsertRadioFeature(kHl2, kRadio, QStringLiteral("HeadlessKeyedDoc"), 1,
                               QStringLiteral("\"MqttPass\":\"tok-HEADLESS-PROBE\"}"));
        raw.upsertRadioFeature(kHl2, kRadio, QStringLiteral("DamagedCleanDoc"), 1,
                               QStringLiteral("{\"frequencyHz\":710000"));
        raw.upsertRadioFeature(kHl2, kRadio, QStringLiteral("DamagedIdentityDoc"), 1,
                               QStringLiteral("{\"email\":\"op@example.invalid\""));
        raw.upsertRadioFeature(kHl2, kRadio, QStringLiteral("ConnectionWorkspace"), 1,
                               QStringLiteral(R"({"accounts":[{"id":"public-id","name":"alias@example.invalid","email":"alias@example.invalid"}]})"));
        raw.close();
    }
    s.reset();
}

void testSetRefusesCredentialValues()
{
    const Result field = cli({QStringLiteral("set"), QStringLiteral("InnocentCfg"),
                              QStringLiteral("{\"enabled\":true,\"api_token\":\"tok-CLI-PROBE\"}")});
    expect(field.code == 1 && field.err.contains(QStringLiteral("refusing"))
               && field.err.contains(QStringLiteral("credential-shaped field")),
           "set refuses a JSON value holding a credential-shaped field under an ordinary key");
    expect(!appRowOnDisk(QStringLiteral("InnocentCfg")), "and nothing is stored");

    const Result nested = cli({QStringLiteral("set"), QStringLiteral("NestedCfg"),
                               QStringLiteral("[{\"inner\":{\"MqttPass\":\"x\"}}]")});
    expect(nested.code == 1 && !appRowOnDisk(QStringLiteral("NestedCfg")),
           "set refuses a credential field at depth inside an array");

    const Result damaged = cli({QStringLiteral("set"), QStringLiteral("DamagedCfg"),
                                QStringLiteral("{\"refresh_token\":\"tok")});
    expect(damaged.code == 1 && !appRowOnDisk(QStringLiteral("DamagedCfg")),
           "set refuses damaged JSON whose words name a credential");

    const Result key = cli({QStringLiteral("set"), QStringLiteral("SomeApiToken"), QStringLiteral("x")});
    expect(key.code == 1 && key.err.contains(QStringLiteral("credential-shaped key"))
               && !appRowOnDisk(QStringLiteral("SomeApiToken")),
           "set still refuses a credential-shaped key");

    const QString clean = QStringLiteral("{\"enabled\":true,\"zulu\":1}");
    const Result ok = cli({QStringLiteral("set"), QStringLiteral("CleanCfg"), clean});
    QString stored;
    expect(ok.code == 0 && ok.out == QStringLiteral("ok\n") && appRowOnDisk(QStringLiteral("CleanCfg"), &stored)
               && stored == clean,
           "control: set stores a clean JSON value verbatim");
}

void testUnsetReachesBothScopes()
{
    expect(stationRowOnDisk(QStringLiteral("StationKeyedCfg")) && appRowOnDisk(QStringLiteral("AppDropCfg")),
           "the probe rows start out in the station and app scopes");

    const Result station = cli({QStringLiteral("unset"), QStringLiteral("StationKeyedCfg")});
    expect(station.code == 0 && station.out == QStringLiteral("ok\n"),
           "unset reports success for a station row");
    expect(!stationRowOnDisk(QStringLiteral("StationKeyedCfg")),
           "unset removes a masked station row from the file");
    expect(stationRowOnDisk(QStringLiteral("StationKeepCfg")), "a station sibling survives");

    const Result app = cli({QStringLiteral("unset"), QStringLiteral("AppDropCfg")});
    expect(app.code == 0 && !appRowOnDisk(QStringLiteral("AppDropCfg")),
           "unset still removes an app row");

    const Result absent = cli({QStringLiteral("unset"), QStringLiteral("NeverWrittenCfg")});
    expect(absent.code == 0, "unset of a key that is nowhere succeeds");
}

void testFeaturesAndExportWithholdDamagedSecrets()
{
    const Result features = cli({QStringLiteral("features")});
    std::printf("       (features:\n%s       )\n", qPrintable(features.out));
    expect(features.code == 0, "features runs");
    expect(!features.out.contains(QStringLiteral("tok-DAMAGED-PROBE"))
               && !features.out.contains(QStringLiteral("tok-HEADLESS-PROBE")),
           "features withholds damaged documents whose words name a credential");
    expect(!features.out.contains(QStringLiteral("USB-PROBE")),
           "features masks a document whose feature name is credential-shaped");
    expect(features.out.contains(QStringLiteral("hl2/AA:BB:CC:DD:EE:02/DamagedCleanDoc@v1\t{\"frequencyHz\":710000")),
           "control: a damaged document naming no credential is printed as stored");
    expect(features.out.contains(QStringLiteral("hl2/AA:BB:CC:DD:EE:02/CleanDoc@v1\t{\"mode\":\"CW\"}")),
           "control: a clean document is printed as stored, under its label");

    expect(!features.out.contains(QStringLiteral("op@example.invalid")),
           "features masks an account identity in a damaged document, as export does");

    const Result family = cli({QStringLiteral("features"), QStringLiteral("hl")});
    expect(family.code == 0 && family.out.isEmpty(), "features filters by the whole family name");

    const Result exported = cli({QStringLiteral("export")});
    expect(exported.code == 0, "export runs");
    for (const QString& output : {features.out, exported.out}) {
        expect(output.contains(QStringLiteral("public-id"))
                   && !output.contains(QStringLiteral("alias@example.invalid")),
               "account labels containing an email are withheld without hiding the whole document");
    }
    for (const char* secret : {"tok-DAMAGED-PROBE", "tok-HEADLESS-PROBE", "tok-FLAT-PROBE",
                               "tok-STATION-PROBE", "USB-PROBE", "op@example.invalid"}) {
        if (exported.out.contains(QLatin1String(secret))) {
            std::printf("       (export leaks %s)\n", secret);
        }
    }
    expect(!exported.out.contains(QStringLiteral("tok-DAMAGED-PROBE"))
               && !exported.out.contains(QStringLiteral("tok-HEADLESS-PROBE"))
               && !exported.out.contains(QStringLiteral("tok-FLAT-PROBE"))
               && !exported.out.contains(QStringLiteral("USB-PROBE")),
           "the sanitized export withholds damaged and credential-named values");
    expect(!exported.out.contains(QStringLiteral("op@example.invalid")),
           "the sanitized export withholds an account identity in a damaged document");
    expect(exported.out.contains(QStringLiteral("{\"frequencyHz\":710000")),
           "control: the export keeps a damaged document naming nothing sensitive");
}

// The predicate pair the browser, the CLI and the dump share.
void testPredicatePair()
{
    struct Case {
        const char* key;
        const char* value;
        bool hides;
    };
    const Case cases[] = {
        {"PlainCfg", "{\"zulu\":1}", false},
        {"PlainCfg", "{\"api_key\":\"x\"}", true},
        {"PlainCfg", "[{\"inner\":{\"AG_AuthCode\":\"x\"}}]", true},
        {"PlainCfg", "{\"tgxl_auth_code\":\"x\"", true},
        {"PlainCfg", "{12345678-aaaa-bbbb-cccc-1234567890ab}", false},
        {"PlainCfg", "plain words with a token in them", false},
        {"MqttPass", "x", true},
        {"RefreshRateHz", "30", true},
    };
    bool agree = true;
    for (const Case& c : cases) {
        const QString key = QLatin1String(c.key);
        const QString value = QLatin1String(c.value);
        const bool hides = SettingsSanitizer::hidesSecret(key, value);
        const bool shownMasked = SettingsSanitizer::redactedValue(key, value).contains(QStringLiteral("[REDACTED]"));
        if (hides != c.hides || shownMasked != hides) {
            std::printf("       (%s = %s: hides %d, display masked %d, expected %d)\n", c.key, c.value, hides,
                        shownMasked, c.hides);
            agree = false;
        }
    }
    expect(agree, "hidesSecret() flags exactly the flat values redactedValue() masks");

    expect(SettingsSanitizer::documentHidesSecret(QStringLiteral("Clean"),
                                                  QStringLiteral("\"MqttPass\":\"x\"}"))
               && !SettingsSanitizer::hidesSecret(QStringLiteral("Clean"),
                                                  QStringLiteral("\"MqttPass\":\"x\"}")),
           "a document is judged by its words even when its damage hides the leading brace; "
           "a flat scalar is not");
}

void testPathAndUsage()
{
    const Result path = cli({QStringLiteral("path")});
    expect(path.code == 0 && path.out == SettingsPaths::databasePath() + QLatin1Char('\n'),
           "path prints the database path");
    const Result usage = cli({QStringLiteral("frobnicate")});
    expect(usage.code == 1 && usage.err.contains(QStringLiteral("unset <key>")),
           "an unknown command prints the usage");
    const Result setMissing = cli({QStringLiteral("set"), QStringLiteral("OnlyKey")});
    expect(setMissing.code == 1 && setMissing.err.startsWith(QStringLiteral("usage:")),
           "set without a value prints the usage");
}

// A store the CLI cannot write must not report success. Runs last: it takes
// the profile's database away from this process.
void testUnwritableStoreIsNotOk()
{
#ifdef Q_OS_WIN
    std::printf("[SKIP] POSIX permission fixture is not available on Windows\n");
#else
    const Result seeded = cli({QStringLiteral("set"), QStringLiteral("LockedCfg"), QStringLiteral("1")});
    expect(seeded.code == 0, "the locked-store probe row is written");
    const QString db = SettingsPaths::databasePath();
    QFile::setPermissions(db, QFileDevice::Permissions());
    if (QFileInfo(db).isReadable()) {
        QFile::setPermissions(db, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        std::printf("[SKIP] this process can bypass file permissions\n");
        return;
    }
    const Result unset = cli({QStringLiteral("unset"), QStringLiteral("LockedCfg")});
    std::printf("       (unset on an unreadable store: exit %d, %s)\n", unset.code,
                qPrintable(unset.err.trimmed().section(QLatin1Char('\n'), -1)));
    expect(unset.code == 1 && unset.out.isEmpty(),
           "unset on a store it cannot open or read fails instead of reporting ok");
    QFile::setPermissions(db, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-settings-cli-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "[FAIL] could not create settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);

    seedStore();
    testSetRefusesCredentialValues();
    testUnsetReachesBothScopes();
    testFeaturesAndExportWithholdDamagedSecrets();
    {
        const QString missing = SettingsPaths::databasePath() + QStringLiteral("/missing");
        QString value;
        bool readOk = true;
        expect(!SettingsDatabase::readAppValueFromFile(missing, "key", value, &readOk) && !readOk,
               "a failed app reader distinguishes an unreadable file from a missing key");
        readOk = true;
        expect(!SettingsDatabase::readStationValueFromFile(missing, "station", "key", value, &readOk) && !readOk,
               "a failed station reader distinguishes an unreadable file from a missing key");
    }
    testPredicatePair();
    testPathAndUsage();
    testUnwritableStoreIsNotOk();

    std::printf("\n%s\n", g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}
