#include "PathReportStore.h"

#include "MaidenheadLocator.h"
#include "SettingsPaths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <array>
#include <bit>
#include <tuple>
#include <utility>

namespace AetherSDR {

namespace {

constexpr int kSchemaVersion = 1;
constexpr qint64 kMaxFileBytes = 32 * 1024 * 1024;
constexpr qint64 kSecondsPerHour = 3600;
constexpr qint64 kMaxClockSkewSeconds = 10 * 60;
constexpr int kMinSnrDb = -60;
constexpr int kMaxSnrDb = 100;
constexpr quint64 kMinuteMask = (quint64{1} << 60) - 1;
constexpr std::array<int, 11> kBands{160, 80, 60, 40, 30, 20, 17, 15, 12, 10, 6};
constexpr std::array<int, 9> kForecastBands{80, 60, 40, 30, 20, 17, 15, 12, 10};
constexpr int kRowFields = 8;

QString normalizedCall(const QString& call)
{
    // Receive-only stations report under free-form names, so this checks the
    // characters rather than the shape of a callsign.
    static const QRegularExpression pattern(
        QStringLiteral("\\A(?=.*[A-Z])[A-Z0-9][A-Z0-9/_-]{2,19}\\z"));
    const QString upper = call.trimmed().toUpper();
    return pattern.match(upper).hasMatch() ? upper : QString();
}

QString normalizedLocator(const QString& locator)
{
    static const QRegularExpression pattern(
        QStringLiteral("\\A[A-R]{2}[0-9]{2}(?:[A-X]{2}(?:[0-9]{2}(?:[A-X]{2})?)?)?\\z"));
    const QString upper = locator.trimmed().toUpper();
    return pattern.match(upper).hasMatch() ? upper.left(6) : QString();
}

void setError(QString* error, const QString& text)
{
    if (error) {
        *error = text;
    }
}

} // namespace

bool PathReportStore::Key::operator<(const Key& other) const
{
    return std::tie(hour, bandMeters, direction, ownCall, farCall)
        < std::tie(other.hour, other.bandMeters, other.direction, other.ownCall,
                   other.farCall);
}

PathReportStore::PathReportStore(QString filePath, int retentionDays, int maxRecords)
    : m_filePath(std::move(filePath))
    , m_retentionDays(std::clamp(retentionDays, 1, kMaxRetentionDays))
    , m_maxRecords(std::max(maxRecords, 1))
{
}

QString PathReportStore::defaultFilePath()
{
    return SettingsPaths::pathReportsPath();
}

bool PathReportStore::normalize(Key& key, Value& value)
{
    key.ownCall = normalizedCall(key.ownCall);
    key.farCall = normalizedCall(key.farCall);
    value.locator = normalizedLocator(value.locator);
    const bool snrOk = !value.bestSnrDb
        || (*value.bestSnrDb >= kMinSnrDb && *value.bestSnrDb <= kMaxSnrDb);
    const bool directionOk = key.direction == PathReportDirection::HeardByFar
        || key.direction == PathReportDirection::HeardFar;
    return !key.ownCall.isEmpty() && !key.farCall.isEmpty() && key.ownCall != key.farCall
        && !value.locator.isEmpty() && snrOk && directionOk && key.hour > 0
        && std::ranges::find(kBands, key.bandMeters) != kBands.end()
        && value.minutes != 0 && (value.minutes & ~kMinuteMask) == 0;
}

PathReportStore::AddResult PathReportStore::merge(const Key& key, const Value& value)
{
    const auto [it, inserted] = m_records.try_emplace(key, value);
    if (inserted) {
        while (size() > m_maxRecords) {
            m_records.erase(m_records.begin());
        }
        m_dirty = true;
        return AddResult::Added;
    }

    Value& kept = it->second;
    Value merged = kept;
    merged.minutes |= value.minutes;
    if (value.bestSnrDb) {
        merged.bestSnrDb = std::max(kept.bestSnrDb.value_or(kMinSnrDb), *value.bestSnrDb);
    }
    if (value.locator.size() > kept.locator.size()) {
        merged.locator = value.locator;
    }
    if (merged.minutes == kept.minutes && merged.bestSnrDb == kept.bestSnrDb
        && merged.locator == kept.locator) {
        return AddResult::Duplicate;
    }
    kept = merged;
    m_dirty = true;
    return AddResult::Merged;
}

PathReportStore::AddResult PathReportStore::addReport(const PathReport& report,
                                                      qint64 nowEpochSeconds)
{
    if (report.epochSeconds <= 0
        || report.epochSeconds > nowEpochSeconds + kMaxClockSkewSeconds
        || report.epochSeconds < nowEpochSeconds - m_retentionDays * 24 * kSecondsPerHour) {
        return AddResult::Rejected;
    }
    Key key{report.epochSeconds / kSecondsPerHour, report.bandMeters, report.direction,
            report.ownCall, report.farCall};
    Value value{report.farLocator,
                quint64{1} << (report.epochSeconds % kSecondsPerHour / 60), report.snrDb};
    if (!normalize(key, value)) {
        return AddResult::Rejected;
    }
    prune(nowEpochSeconds);
    return merge(key, value);
}

void PathReportStore::prune(qint64 nowEpochSeconds)
{
    const qint64 firstHour = nowEpochSeconds / kSecondsPerHour - m_retentionDays * 24;
    while (!m_records.empty() && m_records.begin()->first.hour < firstHour) {
        m_records.erase(m_records.begin());
        m_dirty = true;
    }
}

void PathReportStore::clear()
{
    m_dirty = m_dirty || !m_records.empty();
    m_records.clear();
}

bool PathReportStore::load(qint64 nowEpochSeconds, QString* error)
{
    m_records.clear();
    m_dirty = false;
    m_saveBlocked = false;

    QFile file(m_filePath);
    if (!file.exists()) {
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        m_saveBlocked = true;
        setError(error, file.errorString());
        return false;
    }
    const QByteArray bytes = file.read(kMaxFileBytes + 1);
    const QJsonDocument document =
        bytes.size() > kMaxFileBytes ? QJsonDocument() : QJsonDocument::fromJson(bytes);
    const QJsonObject root = document.object();
    const int version = root.value(QLatin1String("version")).toInt();
    if (version > kSchemaVersion) {
        m_saveBlocked = true;
        setError(error, QStringLiteral("report history is from a newer version"));
        return false;
    }
    if (version != kSchemaVersion || !root.value(QLatin1String("records")).isArray()) {
        m_dirty = true;
        setError(error, QStringLiteral("report history is damaged"));
        return false;
    }

    // Rows in the future are kept: a computer without a clock battery can load
    // this before its time is set.
    const QJsonArray rows = root.value(QLatin1String("records")).toArray();
    for (const QJsonValue& rowValue : rows) {
        const QJsonArray row = rowValue.toArray();
        bool minutesOk = false;
        const quint64 minutes = row.at(5).toString().toULongLong(&minutesOk, 16);
        if (row.size() != kRowFields || !minutesOk
            || !(row.at(6).isNull() || row.at(6).isDouble())) {
            m_dirty = true;
            continue;
        }
        Key key{row.at(0).toInteger(), row.at(1).toInt(),
                static_cast<PathReportDirection>(row.at(2).toInt(-1)),
                row.at(3).toString(), row.at(4).toString()};
        Value value{row.at(7).toString(), minutes, std::nullopt};
        if (row.at(6).isDouble()) {
            value.bestSnrDb = row.at(6).toInt(kMaxSnrDb + 1);
        }
        if (!normalize(key, value)) {
            m_dirty = true;
            continue;
        }
        const bool wasDirty = m_dirty;
        const AddResult result = merge(key, value);
        m_dirty = wasDirty || result != AddResult::Added;
    }
    prune(nowEpochSeconds);
    return true;
}

bool PathReportStore::save(QString* error)
{
    if (m_saveBlocked) {
        setError(error, QStringLiteral("the existing report history must not be replaced"));
        return false;
    }
    if (!m_dirty) {
        return true;
    }
    QJsonArray rows;
    for (const auto& [key, value] : m_records) {
        rows.append(QJsonArray{
            key.hour, key.bandMeters, static_cast<int>(key.direction), key.ownCall,
            key.farCall, QString::number(value.minutes, 16),
            value.bestSnrDb ? QJsonValue(*value.bestSnrDb) : QJsonValue(QJsonValue::Null),
            value.locator});
    }
    const QByteArray bytes =
        QJsonDocument(QJsonObject{{QStringLiteral("version"), kSchemaVersion},
                                  {QStringLiteral("records"), rows}})
            .toJson(QJsonDocument::Compact);

    if (!QDir().mkpath(QFileInfo(m_filePath).absolutePath())) {
        setError(error, QStringLiteral("cannot create the settings folder"));
        return false;
    }
    QSaveFile file(m_filePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()
        || !file.commit()) {
        setError(error, file.errorString());
        return false;
    }
    m_dirty = false;
    return true;
}

template <typename Visitor>
void PathReportStore::visit(const QString& ownCall, int bandMeters,
                            PathReportDirection direction, qint64 fromHour, qint64 toHour,
                            Visitor visitor) const
{
    const QString own = normalizedCall(ownCall);
    if (own.isEmpty()) {
        return;
    }
    // One seek per hour, so other bands in the hour cost nothing.
    auto it = m_records.lower_bound(Key{fromHour, bandMeters, direction, own, {}});
    while (it != m_records.end() && it->first.hour < toHour) {
        const Key& key = it->first;
        if (key.bandMeters == bandMeters && key.direction == direction
            && key.ownCall == own) {
            visitor(key, it->second);
            ++it;
            continue;
        }
        const Key wanted{key.hour, bandMeters, direction, own, {}};
        it = m_records.lower_bound(
            key < wanted ? wanted : Key{key.hour + 1, bandMeters, direction, own, {}});
    }
}

QVector<PathHourRecord> PathReportStore::records(const QString& ownCall, int bandMeters,
                                                 PathReportDirection direction,
                                                 qint64 fromHour, qint64 toHour) const
{
    QVector<PathHourRecord> found;
    visit(ownCall, bandMeters, direction, fromHour, toHour,
          [&found](const Key& key, const Value& value) {
              found.append({key.ownCall, key.farCall, value.locator, key.bandMeters,
                            key.hour, std::popcount(value.minutes), value.bestSnrDb,
                            key.direction});
          });
    return found;
}

QVector<PathHourActivity> PathReportStore::activity(const QString& ownCall, int bandMeters,
                                                    PathReportDirection direction,
                                                    qint64 fromHour, qint64 toHour) const
{
    QVector<PathHourActivity> found;
    visit(ownCall, bandMeters, direction, fromHour, toHour,
          [&found](const Key& key, const Value& value) {
              if (found.isEmpty() || found.last().hour != key.hour) {
                  found.append({key.hour, 0, 0});
              }
              ++found.last().farStations;
              found.last().reports += std::popcount(value.minutes);
          });
    return found;
}

PathForecastHistory PathReportStore::forecastHistory(const QString& ownCall, double ownLat,
                                                     double ownLon, qint64 issueHour) const
{
    PathForecastHistory history;
    QHash<QString, int> indexOf;
    struct Place {
        QString locator;
        qint64 hour{0};
    };
    QVector<Place> places;  // of history.receivers: the longest locator, then the latest
    const qint64 fromHour = issueHour - PathForecastHistory::kHours;
    for (const int band : kForecastBands) {
        const qsizetype firstOfBand = history.airHours.size();
        visit(ownCall, band, PathReportDirection::HeardByFar, fromHour, issueHour,
              [&](const Key& key, const Value& value) {
                  if (history.airHours.size() == firstOfBand
                      || history.airHours.last().hour != key.hour) {
                      history.airHours.append({band, key.hour, 0});
                  }
                  ++history.airHours.last().listeners;

                  const auto known = indexOf.constFind(key.farCall);
                  const int index = known != indexOf.constEnd()
                      ? *known
                      : static_cast<int>(places.size());
                  if (known == indexOf.constEnd()) {
                      indexOf.insert(key.farCall, index);
                      places.append({value.locator, key.hour});
                      history.receivers.append({key.farCall, 0.0, 0.0});
                  } else if (Place& place = places[index];
                             value.locator.size() > place.locator.size()
                             || (value.locator.size() == place.locator.size()
                                 && key.hour > place.hour)) {
                      place = {value.locator, key.hour};
                  }
                  std::optional<double> snrDb;
                  if (value.bestSnrDb) {
                      snrDb = *value.bestSnrDb;
                  }
                  history.reports.append({index, band, key.hour, snrDb});
              });
    }

    // Drop the short paths and close the gaps they leave.
    QVector<PathForecastHistory::Receiver> kept;
    QVector<int> newIndex(history.receivers.size(), -1);
    for (int i = 0; i < history.receivers.size(); ++i) {
        PathForecastHistory::Receiver& receiver = history.receivers[i];
        if (MaidenheadLocator::toLatLon(places[i].locator, receiver.lat, receiver.lon)
            && PathForecastHistory::distanceKm(ownLat, ownLon, receiver.lat, receiver.lon)
                > PathForecastHistory::kMinDistanceKm) {
            newIndex[i] = static_cast<int>(kept.size());
            kept.append(receiver);
        }
    }
    history.receivers = kept;
    for (PathForecastHistory::Report& report : history.reports) {
        report.receiver = newIndex[report.receiver];
    }
    history.reports.removeIf(
        [](const PathForecastHistory::Report& report) { return report.receiver < 0; });
    return history;
}

} // namespace AetherSDR
