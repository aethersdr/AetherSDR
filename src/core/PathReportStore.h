#pragma once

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

// Bounded local history of the operator's own reports, for the path forecast.
// Not thread-safe: use it on one thread. The clock is always passed in.
class PathReportStore {
public:
    enum class AddResult { Rejected, Duplicate, Merged, Added };

    static constexpr int kDefaultRetentionDays = 30;
    static constexpr int kMaxRetentionDays = 90;
    static constexpr int kDefaultMaxRecords = 100'000;
    static constexpr int kHistoryHours = 14 * 24;

    explicit PathReportStore(QString filePath = defaultFilePath(),
                             int retentionDays = kDefaultRetentionDays,
                             int maxRecords = kDefaultMaxRecords);

    static QString defaultFilePath();

    // The same report delivered twice changes nothing. Also prunes.
    AddResult addReport(const PathReport& report, qint64 nowEpochSeconds);
    void prune(qint64 nowEpochSeconds);
    void clear();
    int size() const { return static_cast<int>(m_records.size()); }

    // Replaces the contents. A missing file is an empty history. A damaged file
    // returns false and the next save() replaces it; a file that cannot be read
    // or is from a newer version returns false and is never overwritten.
    bool load(qint64 nowEpochSeconds, QString* error = nullptr);
    bool save(QString* error = nullptr);

    // Records with fromHour <= hour < toHour, oldest first.
    QVector<PathHourRecord> records(const QString& ownCall, int bandMeters,
                                    PathReportDirection direction, qint64 fromHour,
                                    qint64 toHour) const;
    // Hours in the same range with at least one report on the band.
    QVector<PathHourActivity> activity(const QString& ownCall, int bandMeters,
                                       PathReportDirection direction, qint64 fromHour,
                                       qint64 toHour) const;
    // The one-ended history inputs of the forecast (or*, on*, po*, psnr*,
    // plast), from the 14 days before issueHour only.
    QHash<QString, double> historyInputs(const QString& ownCall, const QString& farCall,
                                         int bandMeters, PathReportDirection direction,
                                         qint64 issueHour, qint64 targetHour) const;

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

    static bool normalize(Key& key, Value& value);
    AddResult merge(const Key& key, const Value& value);
    template <typename Visitor>
    void visit(const QString& ownCall, int bandMeters, PathReportDirection direction,
               qint64 fromHour, qint64 toHour, Visitor visitor) const;

    QString m_filePath;
    int m_retentionDays;
    int m_maxRecords;
    std::map<Key, Value> m_records;
    bool m_dirty{false};
    bool m_saveBlocked{false};
};

} // namespace AetherSDR
