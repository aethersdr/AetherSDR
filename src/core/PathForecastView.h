#pragma once

#include "PathForecast.h"
#include "PathForecastSettings.h"
#include "PathReportStore.h"
#include "PropForecastClient.h"

#include <QCoreApplication>
#include <QList>
#include <QString>

#include <optional>

namespace AetherSDR {

struct DxccEntity;

// The solar values the forecast runs on, and which of them were really known.
struct PathForecastConditions {
    // Quiet values, used for whatever is missing. Ap 7 and ap 6 are the ones
    // the forecast's own climatology runs on.
    static constexpr PathForecastSolar kQuiet{100.0, 7.0, 6.0};
    static constexpr double kStormK = 5.0;

    PathForecastSolar solar{kQuiet};
    bool f107Known{false};
    bool dailyApKnown{false};
    double latestK{-1.0};  // negative: unknown

    bool storm() const { return latestK >= kStormK; }
    bool operator==(const PathForecastConditions& other) const;

    // WWV gives the solar flux, the A index of the day before (the daily Ap)
    // and the last 3-hour K, which the standard Kp table turns into the 3-hour
    // ap. `current` counts only while the client is polling.
    static PathForecastConditions from(const PropForecast& current, bool polling,
                                       const PropForecastDetail& detail);
};

// What the forecast could learn from.
struct PathForecastLearning {
    bool collecting{false};
    int reports{0};  // one station, one band, one hour counts once
    int days{0};     // 24-hour periods back from the issue hour with any report
    qint64 newestHour{0};
    bool read{false};  // the saved history was looked at
    PathReportFile file;

    bool operator==(const PathForecastLearning&) const = default;

    static PathForecastLearning from(const PathForecastHistory& history,
                                       const PathReportFile& file, qint64 issueHour,
                                       bool collecting);
};

// One destination, every band, 24 hours.
struct PathForecastTable {
    static constexpr int kBands = PathForecast::kBandCount;
    static constexpr int kHours = 24;
    // Below this no hour is called an opening.
    static constexpr float kLowestOpening = 0.03f;  // the type of `chance`
    // An opening lasts while the chance stays above this share of its peak.
    static constexpr double kOpeningShare = 0.6;

    struct Opening {
        int band{0};       // row
        int firstHour{0};  // column
        int lastHour{0};   // column, inclusive
        int peakHour{0};
        double chance{0.0};
    };

    PathForecastPosition place;
    int receivers{0};     // near the place, of the history; see PathForecast::areaTable()
    qint64 firstHour{0};  // hours since the Unix epoch, column 0
    std::array<std::array<float, kHours>, kBands> chance{};  // 0-1

    Opening best() const;  // around the highest chance, however low

    // Empty if canceled or if the place or an hour is invalid.
    static std::optional<PathForecastTable> forDestination(
        const PathForecast& forecast, const PathForecastPosition& place, qint64 firstHour,
        const std::atomic_bool* cancel = nullptr);
};

enum class PathForecastState {
    Off,
    NoWeights,
    WrongWeights,
    NoStation,
    Calculating,
    NoDestination,
    TooClose,
    Ready
};

// Every sentence the layer shows. No widgets, so the words can be tested.
class PathForecastText {
    Q_DECLARE_TR_FUNCTIONS(PathForecastText)

public:
    struct Headline {
        QString what;
        QString when;
        QString plain() const;  // one line, for screen readers
    };

    static constexpr double kLowestPercent = 0.01;  // below: "under 1%"

    static QString band(int row);
    static QString hour(qint64 hour);          // "22:00"
    static QString percent(double chance);     // "38%", "under 1%"
    static QString cell(int row, qint64 hour, std::optional<double> chance);
    static Headline headline(const PathForecastTable& table, const QString& place);
    // Why there is nothing to show; empty when there is.
    static QString problem(PathForecastState state, const QString& weightsPath);
    // What is wrong with the saved history; empty if nothing is.
    static QString file(const PathReportFile& file);
    static QString learning(const PathForecastLearning& learning, qint64 issueHour);
    static QString conditions(const PathForecastConditions& conditions);
    static QString watts(double dbm);  // "0.2 W"
    // What the numbers in the table are, and whether anybody there is known.
    static QString area(const PathForecastTable& table);
    static QString colors();
    static QString power(double dbm, bool fromBeacon);
};

namespace PathForecastPlaces {
// "PM95", "PM95uq", "35.7, 139.7" or "35.7 139.7".
std::optional<PathForecastPosition> parse(const QString& text);
QString locator(const PathForecastPosition& place);
// The country's name if the place is clearly nearest to that country's center,
// otherwise the locator.
QString name(const PathForecastPosition& place, const QList<DxccEntity>& countries);
} // namespace PathForecastPlaces

} // namespace AetherSDR
