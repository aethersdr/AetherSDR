#include "PathReportStore.h"

#include "MaidenheadLocator.h"
#include "SettingsPaths.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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
constexpr int kMaxKnownCalls = 20'000;

QString normalizedCall(const QString& call)
{
    // Receive-only stations report under free-form names, so this checks the
    // characters rather than the shape of a callsign.
    const QString upper = call.trimmed().toUpper();
    if (upper.size() < 3 || upper.size() > 20) {
        return {};
    }
    bool hasLetter = false;
    for (qsizetype i = 0; i < upper.size(); ++i) {
        const QChar c = upper.at(i);
        const bool letter = c >= u'A' && c <= u'Z';
        const bool digit = c >= u'0' && c <= u'9';
        const bool mark = i > 0 && (c == u'/' || c == u'_' || c == u'-');
        if (!letter && !digit && !mark) {
            return {};
        }
        hasLetter = hasLetter || letter;
    }
    return hasLetter ? upper : QString();
}

QString normalizedLocator(const QString& locator)
{
    const QString upper = locator.trimmed().toUpper();
    if (upper.size() < 4 || upper.size() > 10 || upper.size() % 2 != 0) {
        return {};
    }
    // Pairs of letters and digits in turn; only the first letters end at R.
    for (qsizetype i = 0; i < upper.size(); ++i) {
        const bool digits = i / 2 % 2 == 1;
        const QChar last = digits ? u'9' : (i < 2 ? u'R' : u'X');
        if (upper.at(i) < (digits ? u'0' : u'A') || upper.at(i) > last) {
            return {};
        }
    }
    return upper.left(6);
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

QString PathReportStore::callFrom(const QString& text)
{
    const auto known = m_calls.constFind(text);
    if (known != m_calls.constEnd()) {
        return *known;
    }
    const QString call = normalizedCall(text);
    if (!call.isEmpty()) {
        if (m_calls.size() >= kMaxKnownCalls) {
            m_calls.clear();
        }
        m_calls.insert(text, call);
    }
    return call;
}

bool PathReportStore::normalize(Key& key, Value& value)
{
    key.ownCall = callFrom(key.ownCall);
    key.farCall = callFrom(key.farCall);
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
    m_file = {};

    const auto fail = [&](PathReportFile::State state, const QString& text) {
        m_file.state = state;
        setError(error, text);
        return false;
    };
    QFile file(m_filePath);
    if (!file.exists()) {
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return fail(PathReportFile::State::Unreadable, file.errorString());
    }
    const QByteArray bytes = file.read(kMaxFileBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        return fail(PathReportFile::State::Unreadable, file.errorString());
    }
    if (bytes.size() > kMaxFileBytes) {
        return fail(PathReportFile::State::TooLarge,
                    QStringLiteral("report history is too large"));
    }
    const QJsonObject root = QJsonDocument::fromJson(bytes).object();
    const int version = root.value(QLatin1String("version")).toInt();
    if (version > kSchemaVersion) {
        return fail(PathReportFile::State::Newer,
                    QStringLiteral("report history is from a newer version"));
    }
    if (version != kSchemaVersion || !root.value(QLatin1String("records")).isArray()) {
        return fail(PathReportFile::State::Damaged,
                    QStringLiteral("report history is damaged"));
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

bool PathReportStore::keepAside(QString* error)
{
    const QString stem = m_filePath + QStringLiteral(".damaged-")
        + QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString name = stem;
    for (int next = 2; QFile::exists(name); ++next) {
        name = stem + QLatin1Char('-') + QString::number(next);
    }
    QFile file(m_filePath);
    if (!file.rename(name)) {
        setError(error, file.errorString());
        return false;
    }
    m_file.keptAs = QFileInfo(name).fileName();
    return true;
}

bool PathReportStore::save(QString* error)
{
    m_file.saveFailed = m_dirty && !write(error);
    return !m_file.saveFailed;
}

bool PathReportStore::write(QString* error)
{
    switch (m_file.state) {
    case PathReportFile::State::Unreadable:
    case PathReportFile::State::Newer:
        setError(error, QStringLiteral("the existing report history must not be replaced"));
        return false;
    case PathReportFile::State::Damaged:
    case PathReportFile::State::TooLarge:
        if (m_file.keptAs.isEmpty() && QFile::exists(m_filePath) && !keepAside(error)) {
            return false;
        }
        break;
    case PathReportFile::State::Good:
        break;
    }
    // Written by hand, newest first: this runs every few minutes, and building
    // a QJsonDocument takes much longer. The texts hold only characters that
    // JSON does not escape; see normalize().
    constexpr qsizetype kMaxRowBytes = 128;
    QByteArray bytes = "{\"version\":" + QByteArray::number(kSchemaVersion) + ",\"records\":[";
    bytes.reserve(std::min<qint64>(kMaxFileBytes, qint64{64} * size() + kMaxRowBytes));
    const char* separator = "";
    for (auto it = m_records.crbegin(); it != m_records.crend(); ++it) {
        if (bytes.size() > kMaxFileBytes - 2 * kMaxRowBytes) {
            break;
        }
        const auto& [key, value] = *it;
        bytes += separator;
        bytes += '[' + QByteArray::number(key.hour) + ',' + QByteArray::number(key.bandMeters)
            + ',' + QByteArray::number(static_cast<int>(key.direction)) + ",\""
            + key.ownCall.toLatin1() + "\",\"" + key.farCall.toLatin1() + "\",\""
            + QByteArray::number(value.minutes, 16) + "\","
            + (value.bestSnrDb ? QByteArray::number(*value.bestSnrDb) : QByteArray("null"))
            + ",\"" + value.locator.toLatin1() + "\"]";
        separator = ",";
    }
    bytes += "]}";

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

QString PathReportStore::latestOwnCall() const
{
    return m_records.empty() ? QString() : m_records.crbegin()->first.ownCall;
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
