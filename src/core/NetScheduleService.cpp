#include "core/NetScheduleService.h"
#include "core/NetRecurrence.h"
#include "core/NetSchedulePlanner.h"
#include "core/NetScheduleStore.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include <QTimeZone>
#include <QUuid>
#include <cmath>

namespace AetherSDR {
namespace {
QJsonObject refused(const QString& reason, const QString& detail = {})
{
    return { { "ok", false }, { "outcome", "refused" }, { "reason", reason },
        { "error", detail.isEmpty() ? reason : detail } };
}

QJsonObject describe(const NetEntry& entry, const QDateTime& now)
{
    QJsonObject out = NetScheduleStore::entryToJson(entry);
    const QDateTime next = NetRecurrence::nextOccurrence(entry, now);
    out["nextOccurrenceLocal"] = next.isValid() ? QJsonValue(next.toString(Qt::ISODate)) : QJsonValue();
    out["nextOccurrenceUtc"] = next.isValid() ? QJsonValue(next.toUTC().toString(Qt::ISODate)) : QJsonValue();
    const PendingReminder pending = nextReminderAcross({ entry }, now);
    out["nextReminderUtc"]
        = pending.isValid() ? QJsonValue(pending.reminderUtc.toString(Qt::ISODate)) : QJsonValue();
    return out;
}

bool integer(const QJsonValue& v, int low, int high)
{
    return v.isDouble() && v.toDouble() >= low && v.toDouble() <= high
        && v.toDouble() == std::floor(v.toDouble());
}

bool supportedRule(const QString& ruleText, const NetRecurrence::ParsedRule& rule)
{
    if (ruleText.isEmpty()) {
        return true;
    }
    if (!rule.isValid()) {
        return false;
    }
    QSet<QString> seen;
    for (const auto& part : ruleText.toUpper().split(';')) {
        const auto pair = part.split('=');
        if (pair.size() != 2 || pair[1].isEmpty() || seen.contains(pair[0])) {
            return false;
        }
        seen.insert(pair[0]);
        if (pair[0] == "FREQ") {
            continue;
        }
        if (pair[0] == "INTERVAL") {
            bool ok = false;
            if (pair[1].toInt(&ok) <= 0 || !ok) {
                return false;
            }
            continue;
        }
        if (pair[0] != "BYDAY" || rule.freq == NetRecurrence::ParsedRule::Freq::Daily) {
            return false;
        }
        if (rule.freq == NetRecurrence::ParsedRule::Freq::Weekly
            && pair[1].split(',').size() != rule.weekdays.size()) {
            return false;
        }
        if (rule.freq == NetRecurrence::ParsedRule::Freq::Monthly
            && (rule.monthlyOrdinal < -1 || rule.monthlyOrdinal > 5)) {
            return false;
        }
    }
    return true;
}

QString validateFields(const QJsonObject& fields, const QJsonObject& merged)
{
    const QSet<QString> strings { "name", "rrule", "startDate", "timeOfDay", "timezone", "notes",
        "sourceUrl" };
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (strings.contains(it.key()) && it->isString()) {
            continue;
        }
        if (it.key() == "enabled" && it->isBool()) {
            continue;
        }
        if ((it.key() == "reminderLeadMinutes" || it.key() == "durationMinutes") && integer(*it, 0, 525600)) {
            continue;
        }
        if (it.key() == "preset" && it->isObject()) {
            continue;
        }
        return it.key();
    }
    for (const QString& field :
        { "name", "rrule", "timeOfDay", "timezone", "reminderLeadMinutes", "preset" }) {
        if (!merged.contains(field)) {
            return field;
        }
    }
    const NetEntry e = NetScheduleStore::entryFromJson(merged);
    if (e.name.trimmed().isEmpty()) {
        return "name";
    }
    if (!NetScheduleStore::safeSourceUrl(e.sourceUrl)) {
        return "sourceUrl";
    }
    if (!QTimeZone::isTimeZoneIdAvailable(e.timezone.toUtf8())) {
        return "timezone";
    }
    if (!QTime::fromString(e.timeOfDay, "HH:mm").isValid() || e.timeOfDay.size() != 5) {
        return "timeOfDay";
    }
    const NetRecurrence::ParsedRule rule = NetRecurrence::parseRule(e.rrule);
    if (!supportedRule(e.rrule, rule)) {
        return "rrule";
    }
    if (!e.startDate.isEmpty() || e.rrule.isEmpty() || rule.interval > 1) {
        const QDate date = QDate::fromString(e.startDate, Qt::ISODate);
        if (!date.isValid() || date.toString(Qt::ISODate) != e.startDate) {
            return "startDate";
        }
    }
    const QJsonObject preset = merged["preset"].toObject();
    if (!preset["freq"].isDouble() || e.preset.freq <= 0 || e.preset.freq > 10000) {
        return "preset.freq";
    }
    if (!preset["mode"].isString() || e.preset.mode.isEmpty()) {
        return "preset.mode";
    }
    for (auto it = preset.begin(); it != preset.end(); ++it) {
        const QString key = it.key();
        if (key == "freq") {
            continue;
        }
        if (key == "mode" || key == "toneMode" || key == "offsetDir") {
            if (it->isString() && NetScheduleStore::safePresetToken(it->toString())) {
                continue;
            }
        } else if (key == "step" && integer(*it, 0, 10000000)) {
            continue;
        } else if ((key == "rxFilterLow" || key == "rxFilterHigh") && integer(*it, -100000, 100000)) {
            continue;
        } else if ((key == "toneValue" || key == "repeaterOffset") && it->isDouble() && it->toDouble() >= 0) {
            continue;
        } else if (key == "squelch" && it->isBool()) {
            continue;
        } else if (key == "squelchLevel" && integer(*it, 0, 100)) {
            continue;
        }
        return "preset." + key;
    }
    return {};
}
} // namespace

NetScheduleService::NetScheduleService(const QString& path, QObject* parent)
    : QObject(parent)
    , m_path(path)
{
    QFile file(path);
    if (!file.exists()) {
        return;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        m_loadError = file.errorString();
        return;
    }
    const auto parsed = NetScheduleStore::parse(file.readAll());
    // Preserve valid siblings from older schedules while protecting an unreadable
    // file from being overwritten by a partial list.
    if (!parsed.ok()) {
        m_loadError = parsed.errors.join('\n');
    }
    m_entries = parsed.nets;
    QSet<QString> ids;
    for (NetEntry& e : m_entries) {
        if (ids.contains(e.id))
            m_loadError = QStringLiteral("The saved schedule contains duplicate reminder IDs.");
        ids.insert(e.id);
        if (e.revision.isEmpty()) {
            // Assign a stable revision to legacy rows without rewriting on read.
            const QByteArray fields = QJsonDocument(NetScheduleStore::entryToJson(e)).toJson(QJsonDocument::Compact);
            e.revision = QString::fromLatin1(QCryptographicHash::hash(fields, QCryptographicHash::Sha256).toHex());
        }
    }
}

int NetScheduleService::indexOf(const QString& id) const
{
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries.at(i).id == id) {
            return i;
        }
    }
    return -1;
}

QJsonObject NetScheduleService::write(const QString& action, NetEntry entry, const QString& expectedRevision)
{
    if (!m_loadError.isEmpty()) {
        return refused("persist_failed", m_loadError);
    }
    if (action != "delete" && !NetScheduleStore::safeSourceUrl(entry.sourceUrl)) {
        return refused("invalid_field", "sourceUrl");
    }
    const int index = indexOf(entry.id);
    QList<NetEntry> proposed = m_entries;
    if (action == "add") {
        if (entry.id.isEmpty()) {
            return refused("invalid_field", "id");
        }
        if (index >= 0) {
            const NetEntry& existing = m_entries.at(index);
            entry.revision = existing.revision;
            if (NetScheduleStore::entryToJson(existing) != NetScheduleStore::entryToJson(entry)) {
                return refused("id_conflict");
            }
            return { { "ok", true }, { "outcome", "confirmed" }, { "id", existing.id },
                { "entry", describe(existing, QDateTime::currentDateTimeUtc()) } };
        }
        entry.revision = NetScheduleStore::newId();
        proposed.append(entry);
    } else {
        if (index < 0) {
            return refused("not_found");
        }
        if (expectedRevision != m_entries.at(index).revision) {
            return refused("stale_revision");
        }
        if (action == "edit") {
            entry.revision = NetScheduleStore::newId();
            proposed[index] = entry;
        } else if (action == "delete") {
            proposed.removeAt(index);
        } else {
            return refused("invalid_action");
        }
    }
    QJsonObject result = commit(proposed);
    if (result["ok"].toBool()) {
        result["id"] = entry.id;
        if (action != "delete")
            result["entry"] = describe(entry, QDateTime::currentDateTimeUtc());
    }
    return result;
}

QJsonObject NetScheduleService::importEntries(const QList<NetEntry>& original, const QList<NetEntry>& merged)
{
    if (!m_loadError.isEmpty())
        return refused("persist_failed", m_loadError);

    QHash<QString, NetEntry> reviewed;
    for (const auto& entry : original)
        reviewed.insert(entry.id, entry);

    QList<NetEntry> proposed = m_entries;
    bool changedAny = false;
    for (NetEntry entry : merged) {
        const auto old = reviewed.constFind(entry.id);
        if (old != reviewed.cend()
            && NetScheduleStore::entryToJson(*old) == NetScheduleStore::entryToJson(entry))
            continue;
        if (!NetScheduleStore::safeSourceUrl(entry.sourceUrl))
            return refused("invalid_field", "sourceUrl");
        const int index = indexOf(entry.id);
        if (old == reviewed.cend()) {
            if (index >= 0)
                return refused("id_conflict");
            entry.revision = NetScheduleStore::newId();
            proposed.append(entry);
        } else {
            if (index < 0)
                return refused("not_found");
            if (m_entries.at(index).revision != old->revision)
                return refused("stale_revision");
            entry.revision = NetScheduleStore::newId();
            proposed[index] = entry;
        }
        changedAny = true;
    }
    return changedAny ? commit(proposed) : QJsonObject { { "ok", true }, { "outcome", "confirmed" } };
}

QJsonObject NetScheduleService::commit(const QList<NetEntry>& proposed)
{
    QSaveFile file(m_path);
    const QByteArray bytes
        = NetScheduleStore::serialize(proposed, QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return refused("persist_failed", file.errorString());
    m_entries = proposed;
    Q_EMIT changed();
    return { { "ok", true }, { "outcome", "confirmed" } };
}

QJsonObject NetScheduleService::execute(const QString& action, const QJsonObject& params)
{
    if (!m_loadError.isEmpty()) {
        return refused("persist_failed", m_loadError);
    }
    const QDateTime now = QDateTime::currentDateTimeUtc();
    if (action == "list") {
        if (!params.isEmpty()) {
            return refused("invalid_field", params.keys().first());
        }
        QJsonArray nets;
        for (const auto& e : m_entries) {
            nets.append(describe(e, now));
        }
        return { { "ok", true }, { "outcome", "confirmed" }, { "entries", nets } };
    }
    const QString id = params["id"].toString();
    if (id.isEmpty()) {
        return refused("invalid_field", "id");
    }
    const int index = indexOf(id);
    if (action != "add" && index < 0) {
        return refused("not_found");
    }
    QSet<QString> allowed { "id" };
    if (action == "edit" || action == "delete") {
        allowed.insert("revision");
    }
    if (action == "add" || action == "edit") {
        allowed.insert("fields");
    }
    for (const auto& key : params.keys()) {
        if (!allowed.contains(key)) {
            return refused("invalid_field", key);
        }
    }
    if (action == "edit" || action == "delete") {
        if (params["revision"].toString().isEmpty()) {
            return refused("invalid_field", "revision");
        }
        if (params["revision"].toString() != m_entries.at(index).revision) {
            return refused("stale_revision");
        }
    }
    if (action == "get") {
        return { { "ok", true }, { "outcome", "confirmed" },
            { "entry", describe(m_entries.at(index), now) } };
    }
    if (action == "delete") {
        return write(action, m_entries.at(index), params["revision"].toString());
    }
    if (action != "add" && action != "edit") {
        return refused("invalid_action");
    }
    if (action == "add" && (QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id)) {
        return refused("invalid_field", "id must be a lowercase UUID without braces");
    }
    const QJsonObject fields = params["fields"].toObject();
    if (fields.isEmpty()) {
        return refused("invalid_field", "fields");
    }
    QJsonObject merged
        = action == "edit" ? NetScheduleStore::entryToJson(m_entries.at(index)) : QJsonObject();
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (it.key() == "preset" && it->isObject()) {
            QJsonObject preset = merged["preset"].toObject();
            const auto patch = it->toObject();
            for (auto field = patch.begin(); field != patch.end(); ++field) {
                preset[field.key()] = field.value();
            }
            merged["preset"] = preset;
        } else {
            merged[it.key()] = it.value();
        }
    }
    const QString error = validateFields(fields, merged);
    if (!error.isEmpty()) {
        return refused("invalid_field", error);
    }
    NetEntry e = NetScheduleStore::entryFromJson(merged);
    e.id = id;
    // A retry of an already saved one-time net still identifies the entry
    // after its occurrence has passed. write() compares its normalized fields.
    if (!(action == "add" && index >= 0) && !NetRecurrence::nextOccurrence(e, now).isValid()) {
        return refused("invalid_field", "schedule has no upcoming occurrence");
    }
    return write(action, e, params["revision"].toString());
}
} // namespace AetherSDR
