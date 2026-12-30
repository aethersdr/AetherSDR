#pragma once

#include "PathForecastHistory.h"

#include <QHash>
#include <QString>
#include <QVector>

#include <map>
#include <optional>

namespace AetherSDR {

enum class PathReportDirection {
    HeardByFar = 0,  // the far station reported the operator
    HeardFar = 1,    // the operator reported the far station
};

// One report as received.
struct PathReport {
    QString ownCall;
    QString farCall;
    QString farLocator;
    int bandMeters{0};
    qint64 epochSeconds{0};
    std::optional<int> snrDb;
    PathReportDirection direction{PathReportDirection::HeardByFar};
};

// All reports of one path, band, direction and UTC hour.
struct PathHourRecord {
    QString ownCall;
    QString farCall;
    QString farLocator;
    int bandMeters{0};
    qint64 hour{0};  // hours since the Unix epoch
    int count{0};    // distinct minutes with a report
    std::optional<int> bestSnrDb;
    PathReportDirection direction{PathReportDirection::HeardByFar};
};

struct PathHourActivity {
    qint64 hour{0};
    int farStations{0};
    int reports{0};
};

// What became of the saved history file.
struct PathReportFile {
    enum class State { Good, Damaged, TooLarge, Unreadable, Newer };

    State state{State::Good};  // as it was loaded
    QString keptAs;            // the name a damaged or too large file now has
    bool saveFailed{false};    // the last save

    bool operator==(const PathReportFile&) const = default;
};

// Bounded local history of the operator's own reports, for the path forecast.
// Not thread-safe: use it on one thread. The clock is always passed in.
class PathReportStore {
public:
    enum class AddResult { Rejected, Duplicate, Merged, Added };

    static constexpr int kDefaultRetentionDays = 30;
    static constexpr int kMaxRetentionDays = 90;
    // 28 days of 600 records in every hour. A station heard by 250 others on
    // two bands for 14 hours a day needs less than half.
    static constexpr int kDefaultMaxRecords = 400'000;

    explicit PathReportStore(QString filePath = defaultFilePath(),
                             int retentionDays = kDefaultRetentionDays,
                             int maxRecords = kDefaultMaxRecords);

    static QString defaultFilePath();

    // The same report delivered twice changes nothing. Also prunes.
    AddResult addReport(const PathReport& report, qint64 nowEpochSeconds);
    void prune(qint64 nowEpochSeconds);
    void clear();
    int size() const { return static_cast<int>(m_records.size()); }

    // Replaces the contents. A missing file is an empty history. A file that
    // returns false is never overwritten: the next save() first renames a damaged
    // or too large one, and fails if it cannot be read or is from a newer version.
    // Earlier builds call a file over 32 MiB damaged, so save() leaves out the
    // oldest records that do not fit.
    bool load(qint64 nowEpochSeconds, QString* error = nullptr);
    bool save(QString* error = nullptr);
    const PathReportFile& file() const { return m_file; }

    // The operator's callsign in the newest record; empty without records.
    QString latestOwnCall() const;

    // Records with fromHour <= hour < toHour, oldest first.
    QVector<PathHourRecord> records(const QString& ownCall, int bandMeters,
                                    PathReportDirection direction, qint64 fromHour,
                                    qint64 toHour) const;
    // Hours in the same range with at least one report on the band.
    QVector<PathHourActivity> activity(const QString& ownCall, int bandMeters,
                                       PathReportDirection direction, qint64 fromHour,
                                       qint64 toHour) const;
    // What the path forecast may know at issueHour: the 28 days before it, on
    // the forecast's bands. Stations at any distance make an hour count as on
    // the air, but only paths long enough for the forecast are listed.
    PathForecastHistory forecastHistory(const QString& ownCall, double ownLat,
                                        double ownLon, qint64 issueHour) const;

private:
    struct Key {
        qint64 hour{0};  // first, so the oldest records sort first
        int bandMeters{0};
        PathReportDirection direction{PathReportDirection::HeardByFar};
        QString ownCall;
        QString farCall;
        bool operator<(const Key& other) const;
    };
    struct Value {
        QString locator;
        quint64 minutes{0};  // bit n: a report in minute n of the hour
        std::optional<int> bestSnrDb;
    };

    bool normalize(Key& key, Value& value);
    QString callFrom(const QString& text);
    AddResult merge(const Key& key, const Value& value);
    bool write(QString* error);
    bool keepAside(QString* error);
    template <typename Visitor>
    void visit(const QString& ownCall, int bandMeters, PathReportDirection direction,
               qint64 fromHour, qint64 toHour, Visitor visitor) const;

    QString m_filePath;
    int m_retentionDays;
    int m_maxRecords;
    std::map<Key, Value> m_records;
    QHash<QString, QString> m_calls;  // as received -> as stored, which shares the text
    bool m_dirty{false};
    PathReportFile m_file;
};

} // namespace AetherSDR
