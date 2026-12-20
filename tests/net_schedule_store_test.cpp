#include "core/NetSchedulePlanner.h"
#include "core/NetScheduleService.h"
#include "core/NetScheduleStore.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>

#include <iostream>

using namespace AetherSDR;

namespace {

bool expect(bool condition, const char* message)
{
    if (!condition)
        std::cerr << "FAIL: " << message << '\n';
    return condition;
}

NetEntry sampleNet()
{
    NetEntry e;
    e.id = "fixed-id-1";
    e.name = "Tuesday County ARES Net";
    e.enabled = true;
    e.rrule = "FREQ=WEEKLY;BYDAY=TU";
    e.startDate = "2026-06-02";
    e.timeOfDay = "20:00";
    e.timezone = "America/Chicago";
    e.reminderLeadMinutes = 10;
    e.durationMinutes = 45;
    e.notes = "NCS W1ABC";
    e.preset.freq = 146.94;
    e.preset.mode = "FM";
    e.preset.step = 5000;
    e.preset.rxFilterLow = -8000;
    e.preset.rxFilterHigh = 8000;
    e.preset.offsetDir = "down";
    e.preset.repeaterOffset = 0.6;
    e.preset.toneMode = "ctcss_tx";
    e.preset.toneValue = 103.5;
    e.preset.squelch = true;
    e.preset.squelchLevel = 20;
    return e;
}

bool sharedSchedule()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("shared.json");
    NetScheduleService first(path);
    bool ok = expect(first.write("add", sampleNet())["ok"].toBool(), "seed shared schedule");
    NetScheduleService second(path);
    const QList<NetEntry> reviewed = second.entries();
    if (reviewed.isEmpty()) {
        return false;
    }
    const NetEntry original = reviewed.first();
    const QJsonObject stale{{"id", original.id}, {"revision", original.revision}};
    NetEntry edited = original;
    edited.name = "Changed in the first window";
    ok &= expect(first.write("edit", edited, original.revision)["ok"].toBool(), "first edit succeeds");
    NetEntry extra = sampleNet();
    extra.id = NetScheduleStore::newId();
    ok &= expect(first.write("add", extra)["ok"].toBool(), "first window adds another net");

    ok &= expect(second.execute("delete", stale)["reason"] == "stale_revision",
                 "a second instance cannot delete with a cached revision");
    const NetScheduleService afterDelete(path);
    ok &= expect(afterDelete.entries().size() == 2 && afterDelete.entries().first().name == edited.name,
                 "stale delete preserves both saved rows");
    ok &= expect(second.execute("get", {{"id", original.id}})["entry"].toObject()["name"] == edited.name,
                 "get returns the current saved version after a conflict");

    NetScheduleService importer(path);
    const QList<NetEntry> beforeImport = importer.entries();
    NetEntry replacement = beforeImport.value(0);
    replacement.name = "Imported name";
    NetEntry other = sampleNet();
    other.id = NetScheduleStore::newId();
    ok &= expect(first.write("add", other)["ok"].toBool(), "concurrent addition succeeds");
    ok &= expect(importer.importEntries(beforeImport, {replacement})["ok"].toBool()
                     && NetScheduleService(path).entries().size() == 3,
                 "import preserves unrelated additions from another process");
    ok &= expect(first.write("edit", edited, beforeImport.value(0).revision)["reason"] == "stale_revision",
                 "GUI write validates against the imported revision");
    ok &= expect(second.importEntries(beforeImport, {edited})["reason"] == "stale_revision",
                 "stale import is refused across instances");

    QLockFile busy(path + ".lock");
    ok &= expect(busy.tryLock(0), "no lock remains between writes");
    ok &= expect(first.write("add", sampleNet())["reason"] == "persist_failed",
                 "a busy writer refuses the operation before inspecting cached rows");
    busy.unlock();

    const QByteArray mixed = R"({"nets":[false,{"name":"Imported net"}]})";
    const auto imported = NetScheduleStore::parse(mixed);
    ok &= expect(imported.ok() && imported.nets.size() == 1 && imported.nets.first().name == "Imported net",
                 "manual imports still skip non-object rows");
    const QByteArray valid = NetScheduleStore::serialize({sampleNet()});
    const QByteArray duplicate = NetScheduleStore::serialize({sampleNet(), sampleNet()});
    QFile file(path);
    const auto replaceFile = [&file](const QByteArray& data) {
        const bool saved = file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        file.close();
        return saved;
    };
    for (const QByteArray& damaged : {duplicate, QByteArray("{"), QByteArray(R"({"nets":{}})"),
                                      mixed}) {
        ok &= expect(replaceFile(damaged), "replace saved file with a damaged schedule");
        const QJsonObject result = first.execute("list", {});
        ok &= expect(result["reason"] == "persist_failed" && result["error"].toString().contains(path),
                     "damaged schedule reports the file to repair");
        ok &= expect(first.write("add", other)["reason"] == "persist_failed"
                         && file.open(QIODevice::ReadOnly) && file.readAll() == damaged,
                     "refuse to overwrite a damaged schedule");
        file.close();
    }
    ok &= expect(replaceFile(valid) && first.execute("list", {})["entries"].toArray().size() == 1,
                 "a repaired schedule is readable without restarting");
    return ok;
}

bool serviceRoundTrip()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("schedule.json");
    NetScheduleService service(path);
    const QString id = NetScheduleStore::newId();
    const QJsonObject fields{{"name","Test club"},{"rrule","FREQ=WEEKLY;BYDAY=TU"},{"timeOfDay","19:30"},
        {"timezone","America/Los_Angeles"},{"reminderLeadMinutes",15},{"sourceUrl","https://example.org/schedule"},
        {"preset",QJsonObject{{"freq",146.52},{"mode","FM"}}}};
    const QJsonObject params{{"id",id},{"fields",fields}};
    const auto added = service.execute("add",params);
    const auto entry = added["entry"].toObject();
    const auto revision = entry["revision"].toString();
    bool ok = expect(added["ok"].toBool() && !revision.isEmpty(), "confirmed weekly schedule has revision");
    ok &= expect(entry["nextOccurrenceUtc"] != entry["nextReminderUtc"], "start and announcement differ");
    ok &= expect(service.execute("add",params)["entry"] == entry && service.entries().size() == 1, "retry preserves entry");
    ok &= expect(service.execute("get", {{"id", id}, {"unexpected", 1}})["reason"] == "invalid_field",
                 "unknown request parameter refused");
    auto invalid = fields;
    invalid["sourceUrl"] = "file:///tmp/test";
    ok &= expect(!service.execute("add",{{"id",NetScheduleStore::newId()},{"fields",invalid}})["ok"].toBool(),
                 "file URLs are refused");
    for (const QString& missing : {"timezone","timeOfDay","rrule","reminderLeadMinutes","preset"}) {
        invalid = fields;
        invalid.remove(missing);
        ok &= expect(!service.execute("add",{{"id",NetScheduleStore::newId()},{"fields",invalid}})["ok"].toBool(),
                     "missing schedule field refused");
    }
    for (const auto& patch : QList<QJsonObject>{
             {{"sourceUrl", "ftp://example.org/schedule"}},
             {{"rrule", "FREQ=WEEKLY;INTERVAL=53;BYDAY=TU"}, {"startDate", "2026-01-06"}},
             {{"preset", QJsonObject{{"freq", 146.52}, {"mode", "FM"}, {"rxFilterLow", -12001}}}},
             {{"preset", QJsonObject{{"freq", 146.52}, {"mode", "FM"}, {"rxFilterHigh", 12001}}}},
             {{"rrule", "FREQ=WEEKLY;BYDAY=TU,XX"}},
             {{"rrule", "FREQ=DAILY;COUNT=3"}},
             {{"rrule", "FREQ=DAILY;INTERVAL=2"}},
             {{"rrule", ""}},
             {{"rrule", ""}, {"startDate", "2001-01-01"}},
             {{"timezone", "Unknown/City"}},
             {{"timeOfDay", "9:30"}},
             {{"preset", QJsonObject{{"freq", 146.52}, {"mode", "FM bad"}}}},
         }) {
        QJsonObject rejected = fields;
        for (auto it = patch.begin(); it != patch.end(); ++it)
            rejected.insert(it.key(), it.value());
        const auto result = service.execute("add", {{"id", NetScheduleStore::newId()}, {"fields", rejected}});
        ok &= expect(result["reason"] == "invalid_field", "malformed schedule refused before saving");
    }
    QJsonObject changedFields = fields;
    changedFields["name"] = "another club at the same repeater";
    ok &= expect(service.execute("add", {{"id", id}, {"fields", changedFields}})["reason"] == "id_conflict",
                 "an idempotency conflict cannot replace the original");
    const QString legacyPath = dir.filePath("legacy.json");
    QFile legacyFile(legacyPath);
    ok &= expect(legacyFile.open(QIODevice::WriteOnly), "open legacy fixture");
    legacyFile.write(NetScheduleStore::serialize({sampleNet()}));
    legacyFile.close();
    const NetScheduleService legacy(legacyPath);
    const NetScheduleService legacyReopened(legacyPath);
    ok &= expect(!legacy.entries().first().revision.isEmpty()
                 && legacy.entries().first().revision == legacyReopened.entries().first().revision,
                 "legacy revisions survive read-only restarts");
    const QList<NetEntry> reviewed = service.entries();
    auto updated = service.execute("edit",{{"id",id},{"revision",revision},{"fields",QJsonObject{{"name","City net"}}}});
    ok &= expect(updated["ok"].toBool() && updated["entry"].toObject()["revision"] != revision, "edit bumps revision");
    ok &= expect(service.execute("delete",{{"id",id},{"revision",revision}})["reason"] == "stale_revision",
                 "stale revision cannot delete edited row");
    NetEntry imported = reviewed.first();
    imported.name = "Name from imported file";
    NetEntry sibling = imported;
    sibling.id = NetScheduleStore::newId();
    const auto conflict = service.importEntries(reviewed, {sibling, imported});
    ok &= expect(conflict["reason"] == "stale_revision" && service.entries().size() == 1,
                 "a stale import rejects every proposed entry");

    // The notification planner uses the club's wall-clock time on both sides of DST.
    const auto winter = nextReminderAcross(service.entries(), QDateTime::fromString("2026-03-01T00:00:00Z", Qt::ISODate));
    const auto summer = nextReminderAcross(service.entries(), QDateTime::fromString("2026-03-08T00:00:00Z", Qt::ISODate));
    ok &= expect(winter.reminderUtc.toString(Qt::ISODate) == "2026-03-04T03:15:00Z"
                 && summer.reminderUtc.toString(Qt::ISODate) == "2026-03-11T02:15:00Z",
                 "saved 19:30 Pacific net announces at 19:15 on either side of DST");
    NetScheduleService reopened(path);
    ok &= expect(reopened.entries().size() == 1 && reopened.entries().first().name == "City net"
                 && reopened.entries().first().sourceUrl == "https://example.org/schedule", "survives restart");
    const QString current = updated["entry"].toObject()["revision"].toString();
    ok &= expect(service.execute("delete",{{"id",id},{"revision",current}})["ok"].toBool()
                 && service.entries().isEmpty(), "delete removes saved entry");
    ok &= expect(!nextReminderAcross(service.entries(), QDateTime::currentDateTimeUtc()).isValid(),
                 "a deleted net has no pending notification");
    QJsonObject oneTime = fields;
    oneTime["rrule"] = "";
    oneTime["startDate"] = QDate::currentDate().addDays(3).toString(Qt::ISODate);
    const auto once = service.execute("add", {{"id", id}, {"fields", oneTime}});
    const auto pending = nextReminderAcross(service.entries(), QDateTime::currentDateTimeUtc());
    ok &= expect(once["ok"].toBool() && pending.isValid()
                 && once["entry"].toObject()["nextReminderUtc"] == pending.reminderUtc.toString(Qt::ISODate),
                 "one-time net uses the same planner as a recurring net");
    const NetEntry beforeFailure = service.entries().first();
    int changes = 0;
    QObject::connect(&service, &NetScheduleService::changed, [&changes] { ++changes; });
    // Moving the schedule aside and occupying its pathname with a directory
    // forces QSaveFile::commit to fail regardless of test-user privileges.
    ok &= expect(QFile::rename(path, path + ".saved") && QDir().mkdir(path), "force an unwritable destination");
    ok &= expect(service.write("delete", beforeFailure, beforeFailure.revision)["reason"] == "persist_failed"
                 && service.entries().size() == 1 && changes == 0, "failed delete cannot disarm a scheduled net");
    NetScheduleService broken(dir.filePath("absent/subdir/schedule.json"));
    ok &= expect(broken.execute("add",params)["reason"] == "persist_failed" && broken.entries().isEmpty(),
                 "save failure leaves scheduler state untouched");
    return ok;
}

} // namespace

int main()
{
    bool ok = true;

    // --- round-trip -----------------------------------------------------
    {
        const QList<NetEntry> nets = {sampleNet()};
        const QByteArray json = NetScheduleStore::serialize(nets, "2026-06-19T14:00:00Z");
        const auto result = NetScheduleStore::parse(json);
        ok &= expect(result.ok(), "round-trip parses without errors");
        ok &= expect(result.version == NetScheduleStore::kFormatVersion, "version preserved");
        ok &= expect(result.nets.size() == 1, "one net round-tripped");

        const NetEntry& g = result.nets.first();
        const NetEntry s = sampleNet();
        ok &= expect(g.id == s.id && g.name == s.name && g.enabled == s.enabled,
                     "scalar fields preserved");
        ok &= expect(g.rrule == s.rrule && g.startDate == s.startDate
                         && g.timeOfDay == s.timeOfDay && g.timezone == s.timezone,
                     "recurrence fields preserved");
        ok &= expect(g.reminderLeadMinutes == s.reminderLeadMinutes
                         && g.durationMinutes == s.durationMinutes && g.notes == s.notes,
                     "reminder/notes preserved");
        ok &= expect(g.preset.freq == s.preset.freq && g.preset.mode == s.preset.mode
                         && g.preset.step == s.preset.step,
                     "preset freq/mode/step preserved");
        ok &= expect(g.preset.rxFilterLow == s.preset.rxFilterLow
                         && g.preset.rxFilterHigh == s.preset.rxFilterHigh,
                     "preset filter preserved");
        ok &= expect(g.preset.offsetDir == s.preset.offsetDir
                         && g.preset.repeaterOffset == s.preset.repeaterOffset
                         && g.preset.toneMode == s.preset.toneMode
                         && g.preset.toneValue == s.preset.toneValue,
                     "preset repeater/tone preserved");
        ok &= expect(g.preset.squelch == s.preset.squelch
                         && g.preset.squelchLevel == s.preset.squelchLevel,
                     "preset squelch preserved");
    }

    // --- tolerant parsing ----------------------------------------------
    {
        // Unknown future field ignored; missing optionals take defaults; missing
        // id gets assigned.
        const QByteArray json = R"({
            "format": "aether.netschedule",
            "version": 1,
            "nets": [
                { "name": "Minimal Net", "rrule": "FREQ=DAILY", "futureField": 42 }
            ]
        })";
        const auto result = NetScheduleStore::parse(json);
        ok &= expect(result.ok(), "tolerant parse of minimal entry");
        ok &= expect(result.nets.size() == 1, "minimal entry parsed");
        ok &= expect(!result.nets.first().id.isEmpty(), "missing id assigned");
        ok &= expect(result.nets.first().timeOfDay == "20:00", "missing timeOfDay defaulted");
        ok &= expect(result.nets.first().enabled, "missing enabled defaults true");
    }

    // --- error handling -------------------------------------------------
    {
        const auto bad = NetScheduleStore::parse("{ not json ");
        ok &= expect(!bad.ok(), "malformed JSON reports an error");

        const QByteArray future = R"({"format":"aether.netschedule","version":999,"nets":[]})";
        const auto fr = NetScheduleStore::parse(future);
        ok &= expect(!fr.ok(), "newer-than-supported version reports an error");
    }

    // Imported preset tokens must remain safe even when callers use nets
    // without checking errors (the startup schedule loader does this).
    {
        const QStringList fields = {"mode", "offsetDir", "toneMode"};
        QStringList invalid = {"USB C2|xmit 1", "USB\nC2|xmit 1", " USB", "USB ",
                               " fdvl ", "F\nD\rV\tU",
                               "USB=FM", "USB|FM", QString(65, QLatin1Char('A')),
                               QStringLiteral("USB") + QChar(0x7f),
                               QStringLiteral("USB") + QChar(0xa0),
                               QStringLiteral("USB") + QChar(0x2028)};
        for (ushort control = 0; control < 0x20; ++control) {
            invalid.append(QStringLiteral("USB") + QChar(control));
        }
        for (const QString& field : fields) {
            for (const QString& value : invalid) {
                QJsonObject bad{{"name", "Unsafe net"}, {"preset", QJsonObject{{field, value}}}};
                QJsonObject good{{"name", "Safe net"}, {"preset", QJsonObject{{"mode", "FDVU"}}}};
                const QJsonObject root{{"nets", QJsonArray{good, bad}}};
                const auto parsed = NetScheduleStore::parse(QJsonDocument(root).toJson());
                const QByteArray context = (field + ": " + value.toHtmlEscaped()).toUtf8();
                ok &= expect(!parsed.ok(), context.constData());
                ok &= expect(parsed.nets.size() == 1 && parsed.nets.first().name == "Safe net",
                             "unsafe entry omitted, valid sibling retained");
                ok &= expect(parsed.errors.join(' ').contains(field)
                                 && parsed.errors.join(' ').contains("2"),
                             "error identifies the preset field and one-based net position");
            }
        }
        for (const QString& mode : QStringList{"FDVU", "FDVL", "FDV", "DSTR",
                                               "Future_Waveform-1.2/Test", QString(64, QLatin1Char('A')), ""}) {
            NetEntry net = sampleNet();
            net.preset.mode = mode;
            net.preset.offsetDir.clear();
            net.preset.toneMode.clear();
            const auto parsed = NetScheduleStore::parse(NetScheduleStore::serialize({net}));
            ok &= expect(parsed.ok() && parsed.nets.size() == 1
                             && parsed.nets.first().preset.mode == mode,
                         "safe, future, maximum-length and empty optional tokens preserved");
        }
    }

    // --- merge policies -------------------------------------------------
    {
        QList<NetEntry> existing = {sampleNet()};   // id = fixed-id-1
        NetEntry incoming = sampleNet();            // same id
        incoming.name = "Renamed Net";

        const auto skipped = NetScheduleStore::merge(existing, {incoming},
                                                     NetScheduleStore::MergePolicy::Skip);
        ok &= expect(skipped.size() == 1 && skipped.first().name == "Tuesday County ARES Net",
                     "Skip keeps the existing entry");

        const auto overwritten = NetScheduleStore::merge(existing, {incoming},
                                                         NetScheduleStore::MergePolicy::Overwrite);
        ok &= expect(overwritten.size() == 1 && overwritten.first().name == "Renamed Net",
                     "Overwrite replaces the existing entry");

        const auto duplicated = NetScheduleStore::merge(existing, {incoming},
                                                        NetScheduleStore::MergePolicy::Duplicate);
        ok &= expect(duplicated.size() == 2, "Duplicate adds a second entry");
        ok &= expect(duplicated.at(0).id != duplicated.at(1).id,
                     "Duplicate assigns a fresh id");

        NetEntry brandNew = sampleNet();
        brandNew.id = "different-id";
        const auto added = NetScheduleStore::merge(existing, {brandNew},
                                                   NetScheduleStore::MergePolicy::Skip);
        ok &= expect(added.size() == 2, "new id is inserted regardless of policy");
    }

    ok &= sharedSchedule();
    ok &= serviceRoundTrip();
    return ok ? 0 : 1;
}
