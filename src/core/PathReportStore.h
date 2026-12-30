#pragma once

#include "PathForecastHistory.h"

#include <QHash>
#include <QString>
#include <QVector>

#include <map>
#include <optional>

struct sqlite3;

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
    QString mode;  // as PSK Reporter names it, such as FT8; may be empty
};

// All reports of one path, band, mode, direction and UTC hour.
struct PathHourRecord {
    QString ownCall;
    QString farCall;
    QString farLocator;
    int bandMeters{0};
    qint64 hour{0};  // hours since the Unix epoch
    int count{0};    // distinct minutes with a report
    std::optional<int> bestSnrDb;
    PathReportDirection direction{PathReportDirection::HeardByFar};
    QString mode;
};

// A minute in which a report could have come in, or in which the station
// transmitted. Without these, a missing report has no meaning. They are saved
// for checking the forecast; the forecast itself does not read them.
struct PathCoverage {
    enum class Kind {
        Connected = 0,    // the live feed was connected
        Transmitted = 1,  // the radio was transmitting
    };

    QString ownCall;
    Kind kind{Kind::Connected};
    int bandMeters{0};  // of a transmission; 0 if unknown
    QString mode;       // of a transmission: the radio's own mode, such as DIGU
    qint64 epochSeconds{0};
};

struct PathHourActivity {
    qint64 hour{0};
    int farStations{0};
    int reports{0};
};

// What became of the saved history file.
struct PathReportFile {
    enum class State { Good, Damaged, Unreadable, Newer };

    State state{State::Good};  // as it was loaded
    QString keptAs;            // the name a damaged file now has
    bool saveFailed{false};    // the last save

    bool operator==(const PathReportFile&) const = default;
};

// Bounded local history of the operator's own reports, for the path forecast.
// Not thread-safe: use it on one thread. The clock is always passed in.
// The reports are kept in memory, and saved in an SQLite file of their own. The
// file is open only during a call, and a save adds only what was newly observed,
// so two running copies of the app can share it. Each deletion gets a number in
// the file: a copy that finds a new one drops what it knew from before.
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
    // False for a minute that is out of range or not valid.
    bool addCoverage(const PathCoverage& coverage, qint64 nowEpochSeconds);
    void prune(qint64 nowEpochSeconds);
    // Deletes the history from memory and from disk, damaged copies included.
    bool clear(qint64 nowEpochSeconds, QString* error = nullptr);
    int size() const { return static_cast<int>(m_records.size()); }

    // Adds what is saved. A missing file is an empty history. A file that returns
    // false is never overwritten: the next save() first renames a damaged one,
    // and fails if it cannot be read or is from a newer version.
    bool load(qint64 nowEpochSeconds, QString* error = nullptr);
    // Notices that another copy of the app deleted the history.
    void refresh();
    // Deletes what is past its time from disk, reports and damaged files alike.
    // Needs no load(), and leaves a file without old rows as it is.
    bool pruneFiles(qint64 nowEpochSeconds, QString* error = nullptr);
    bool save(QString* error = nullptr);
    bool hasUnsaved() const
    {
        return m_rewrite || !m_unsavedReports.empty() || !m_unsavedCoverage.empty();
    }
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
        QString mode;  // last, so the modes of one path are neighbors
        bool operator<(const Key& other) const;
    };
    struct Value {
        QString locator;
        quint64 minutes{0};  // bit n: a report in minute n of the hour
        std::optional<int> bestSnrDb;
    };

    // One minute of a record: a deletion may fall within its hour.
    struct ReportKey {
        Key key;
        int minute{0};
        bool operator<(const ReportKey& other) const;
    };
    struct CoverageKey {
        qint64 hour{0};
        int kind{0};
        int bandMeters{0};
        QString ownCall;
        QString mode;
        bool operator<(const CoverageKey& other) const;
    };

    bool normalize(Key& key, Value& value);
    QString modeFrom(const QString& text);
    QString callFrom(const QString& text);
    AddResult merge(const Key& key, const Value& value);
    bool inRange(qint64 epochSeconds, qint64 nowEpochSeconds) const;
    PathReportFile::State read(QString* error);
    bool readRows(sqlite3* db);
    // False if the file cannot say. Drops what a deletion covers.
    bool reconcile(sqlite3* db, bool* deleted);
    bool write(QString* error);
    bool recover(QString* error);
    bool writeRows(sqlite3* db) const;
    QStringList damagedFiles() const;
    bool keepAside(QString* error);
    template <typename Visitor>
    void visit(const QString& ownCall, int bandMeters, PathReportDirection direction,
               qint64 fromHour, qint64 toHour, Visitor visitor) const;

    QString m_filePath;
    int m_retentionDays;
    int m_maxRecords;
    std::map<Key, Value> m_records;
    std::map<ReportKey, Value> m_unsavedReports;  // only what was newly observed
    std::map<CoverageKey, quint64> m_unsavedCoverage;  // minutes, as in Value
    bool m_rewrite{false};   // the file was damaged: save every record again
    qint64 m_deletion{0};    // the last one this copy knows; 0: none
    qint64 m_firstHour{0};   // older ones go; set by prune()
    QHash<QString, QString> m_calls;  // as received -> as stored, which shares the text
    QHash<QString, QString> m_modes;  // likewise
    PathReportFile m_file;
};

} // namespace AetherSDR
