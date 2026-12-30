#pragma once

#include "PathForecastHistory.h"

#include <QHash>
#include <QString>
#include <QVector>

#include <map>
#include <optional>

namespace AetherSDR {

class SqliteFile;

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

    State state{State::Good};  // of the file in use
    QString keptAs;            // the name of a damaged file that a new one replaced
    bool saveFailed{false};    // the last save

    bool operator==(const PathReportFile&) const = default;
};

// Bounded local history of the operator's own reports, for the path forecast.
// Not thread-safe: use it on one thread. The clock is always passed in.
// The reports are kept in memory, and saved in an SQLite file of their own. The
// file is open only during a call, and a save adds only what was newly observed,
// so two running copies of the app can share it. Each deletion gets a number in
// the file. A copy looks at it before it takes anything in, so what it holds
// when it finds a new number is from before that deletion, and is dropped. What
// still waited for its turn then is told by when it was received, see uptime().
// The time in a report cannot tell: that is the time of the signal.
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

    // Nanoseconds on a clock that all programs on this computer share. It never
    // goes back and does not follow the time of day, but starts again at a boot.
    static qint64 uptime();

    // The same report delivered twice changes nothing. Also prunes. `received` is
    // the uptime() of its arrival: one from before the last deletion is rejected.
    AddResult addReport(const PathReport& report, qint64 nowEpochSeconds,
                        qint64 received = uptime());
    // False for a minute that is out of range, not valid or from before the last
    // deletion.
    bool addCoverage(const PathCoverage& coverage, qint64 nowEpochSeconds,
                     qint64 received = uptime());
    void prune(qint64 nowEpochSeconds);
    // Deletes the history from memory and from disk, damaged copies included.
    bool clear(QString* error = nullptr);
    int size() const { return static_cast<int>(m_records.size()); }

    // Adds what is saved. A missing file is an empty history. A file that returns
    // false is never overwritten: the next save() first renames a damaged one,
    // and fails if it cannot be read or is from a newer version.
    bool load(qint64 nowEpochSeconds, QString* error = nullptr);
    // What is wrong with the file, without load(). Reads only its header, or all
    // of it if something was wrong before.
    void inspectFile(QString* error = nullptr);
    // Notices that another copy of the app deleted the history or replaced a file
    // that this one could not use.
    void refresh();
    qint64 deletion() const { return m_deletion; }  // the last one known; 0: none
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
    bool readRows(SqliteFile& db);
    bool isDeleted(qint64 received) const;
    // False if the file cannot say. Drops everything if there was a deletion.
    bool reconcile(SqliteFile& db);
    bool write(QString* error);
    bool recover(QString* error);
    bool writeRows(SqliteFile& db) const;
    QStringList damagedFiles() const;
    bool keepAside(QString* error);
    template <typename Visitor>
    void visit(const QString& ownCall, int bandMeters, PathReportDirection direction,
               qint64 fromHour, qint64 toHour, Visitor visitor) const;

    QString m_filePath;
    int m_retentionDays;
    int m_maxRecords;
    std::map<Key, Value> m_records;
    std::map<Key, Value> m_unsavedReports;  // only what was newly observed
    std::map<CoverageKey, quint64> m_unsavedCoverage;  // minutes, as in Value
    bool m_rewrite{false};   // the file was damaged: save every record again
    bool m_loaded{false};
    bool m_reread{false};    // what is in memory lacks the rows of the file
    qint64 m_deletion{0};
    qint64 m_deletedAt{0};   // its uptime()
    qint64 m_firstHour{0};   // older ones go; set by prune()
    QHash<QString, QString> m_calls;  // as received -> as stored, which shares the text
    QHash<QString, QString> m_modes;  // likewise
    PathReportFile m_file;
};

} // namespace AetherSDR
