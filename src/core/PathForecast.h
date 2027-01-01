#pragma once

#include "PathForecastHistory.h"
#include "PathForecastModel.h"

#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <vector>

namespace AetherSDR {

// The last values published before the issue hour.
struct PathForecastSolar {
    double f107{0.0};     // daily F10.7
    double dailyAp{0.0};  // daily Ap
    double ap3h{0.0};     // 3-hour ap
};

struct PathForecastStation {
    static constexpr int kMaxPowerDbm = 60;  // the most a WSPR message can say, 1 kW

    double lat{0.0};
    double lon{0.0};
    double powerDbm{23.0};
};

struct PathForecastPlace {
    double lat{0.0};
    double lon{0.0};
    // A receiver of the history. It then counts with its own past and its place
    // in the history. Empty or not in the history: a receiver without a past.
    QString receiverId;
};

struct PathForecastValue {
    float chance{0.0f};  // of at least one report in the hour, 0-1
    float snrDb{0.0f};   // median if there are reports, dB in 2500 Hz
};

// The best receiver of an area in each hour.
struct PathForecastArea {
    int receivers{0};  // of the history within kAreaKm; 0: one without a past
    QVector<PathForecastValue> values;  // as from pathTable()
};

// The forecast of one operator at one issue time. The math is a port of
// tools/path_forecast/feats.py and must stay in step with it. Immutable, so
// const methods may run on any thread. prepare() and the grid block for up to
// seconds: call them from a worker. All of them stop early when `cancel`
// becomes true and then return nothing.
class PathForecast {
public:
    static constexpr int kBandCount = 9;
    static constexpr std::array<int, kBandCount> kBandMeters{80, 60, 40, 30, 20,
                                                             17, 15, 12, 10};
    // The model is trained on targets 1 and 24 hours after the issue hour.
    static constexpr int kMaxLeadHours = 48;
    static constexpr double kAreaKm = 500.0;

    // Only history before issueHour counts. nullptr if canceled or if an input
    // is invalid.
    static std::shared_ptr<const PathForecast> prepare(
        std::shared_ptr<const PathForecastModel> model, const PathForecastStation& station,
        const PathForecastHistory& history, qint64 issueHour,
        const PathForecastSolar& solar, const std::atomic_bool* cancel = nullptr,
        QString* error = nullptr);

    static int bandIndex(int bandMeters);  // -1 if the model does not cover it
    qint64 issueHour() const { return m_issueHour; }

    // kBandMeters rows of `hours` values. Empty if the place or an hour is
    // invalid. Paths of up to PathForecastHistory::kMinDistanceKm get a value
    // too, but the model has never seen one.
    QVector<PathForecastValue> pathTable(const PathForecastPlace& place, qint64 firstHour,
                                         int hours = 24,
                                         const std::atomic_bool* cancel = nullptr) const;

    // The highest chance over the receivers of the history near the place, on
    // whichever band they reported, each with its own past. Without any, the
    // chance of a receiver without a past at the place. The chances are not
    // combined: receivers near each other hear the same openings.
    PathForecastArea areaTable(double lat, double lon, qint64 firstHour, int hours = 24,
                               const std::atomic_bool* cancel = nullptr) const;

    // What the trees see, by PathForecastInput. Empty if invalid.
    QVector<float> inputs(const PathForecastPlace& place, int bandMeters,
                          qint64 hour) const;

private:
    friend class PathForecastGrid;

    static constexpr int kDayHours = 24;
    static constexpr int kWindowCount = 4;
    static constexpr std::array<int, kWindowCount> kWindowHours{1, 3, 6, 24};

    template <typename T>
    using Slots = std::array<std::array<T, kDayHours>, kBandCount>;  // [band][hour of day]
    template <typename T>
    using Windows = std::array<std::array<T, kBandCount>, kWindowCount>;
    using Row = std::array<float, PathForecastInput::Count>;

    struct Vec {
        double x{0.0};
        double y{0.0};
        double z{0.0};
    };
    // What depends on the hour only.
    struct HourContext {
        qint64 hour{0};
        Vec sunNow;
        Vec sun3hAgo;
        Vec sunIn1h;
        Vec sunIn3h;
        double seasonSin{0.0};
        double seasonCos{0.0};
    };
    // Flat sums, and sums that weigh recent hours more.
    enum Weighting { Flat, Recent, WeightingCount };

    // The past of one receiver that has reported the operator.
    struct Receiver {
        std::array<Slots<double>, WeightingCount> smoothReports{};
        std::array<std::array<double, kBandCount>, WeightingCount> reports{};
        Slots<quint32> days{};  // bit n: a report n days before the issue hour
        std::array<quint32, kBandCount> bandDays{};
        quint32 anyDays{0};
        std::array<qint64, kBandCount> lastHour{};
        Windows<double> windowReports{};
        // Signal against the climatology.
        Slots<double> smoothOffset{};
        Slots<double> smoothOffsetWeight{};
        std::array<double, kBandCount> offsetSum{};
        std::array<int, kBandCount> offsetCount{};
        double pathOffsetSum{0.0};
        int pathOffsetCount{0};
    };
    // One far place, with everything that does not depend on the target hour.
    struct Target {
        double lat{0.0};
        double lon{0.0};
        Vec position;
        int receiver{-1};  // index into m_receivers
        Slots<float> chance{};  // climatology
        std::array<std::array<double, kBandCount>, WeightingCount> expected{};
        Windows<double> windowExpected{};
        Windows<double> nearReports{};
        Windows<double> nearExpected{};
    };

    PathForecast() = default;

    static Vec unitVector(double latRadians, double lonRadians);
    static HourContext hourContext(qint64 hour);
    static bool validPlace(double lat, double lon);

    void fillPathInputs(Row& row, const Vec& far, int band, const HourContext& hour,
                        const PathForecastSolar& solar) const;
    double reach(int band, const HourContext& hour) const;
    Target makeTarget(double lat, double lon, int receiver) const;
    void addNeighbors(Target& target) const;
    std::optional<Target> targetFor(const PathForecastPlace& place) const;
    std::vector<int> receiversNear(const Vec& position) const;  // indices into m_heard
    bool validHours(qint64 firstHour, int hours) const;
    bool validHour(qint64 hour) const;
    void fillInputs(Row& row, const Target& target, int band,
                    const HourContext& hour) const;
    PathForecastValue evaluate(const Target& target, int band,
                               const HourContext& hour) const;

    bool readHistory(const PathForecastHistory& history, const std::atomic_bool* cancel,
                     QString* error);

    std::shared_ptr<const PathForecastModel> m_model;
    PathForecastStation m_station;
    Vec m_position;
    qint64 m_issueHour{0};
    PathForecastSolar m_solar;
    PathForecastSolar m_tableSolar;  // of the climatology: quiet, F10.7 in steps of 20
    std::array<HourContext, kDayHours / 3> m_tableHours{};

    // The operator's own hours on the air.
    std::array<Slots<double>, WeightingCount> m_air{};
    std::array<Slots<double>, WeightingCount> m_smoothAir{};
    std::array<Slots<double>, kWindowCount> m_windowAir{};
    Slots<quint32> m_airDays{};
    std::array<bool, kBandCount> m_onBand{};
    std::array<int, kBandCount> m_airBandDays{};
    std::array<qint64, kBandCount> m_lastAir{};
    std::array<double, kBandCount> m_airHours{};
    int m_airDayCount{0};
    int m_distinctAirHours{0};
    double m_spanDays{0.0};

    // Every receiver that has reported the operator, and sums over all of them.
    std::vector<Receiver> m_receivers;
    std::vector<Target> m_heard;  // same order as m_receivers
    // The part of both that addNeighbors() reads for every pair of receivers,
    // packed: in the full structures it is spread over many megabytes.
    struct Neighbor {
        Vec position;
        Windows<double> reports{};
        Windows<double> expected{};
    };
    std::vector<Neighbor> m_neighbors;
    QStringList m_receiverIds;
    std::array<std::array<double, kBandCount>, WeightingCount> m_bandRatio{};
    std::array<double, WeightingCount> m_allRatio{};
    Windows<double> m_windowBandRatio{};
    std::array<double, kWindowCount> m_windowAllRatio{};
    double m_stationOffset{0.0};
    std::array<double, kBandCount> m_bandOffset{};
    int m_offsetCount{0};
    std::array<int, kBandCount> m_bandOffsetCount{};
    double m_stationReach{0.0};
    std::array<double, kBandCount> m_bandReach{};
    std::array<double, kBandCount> m_dayReach{};
};

// Map cells prepared for one forecast, with the rule of areaTable() for the
// center of each. prepare() is the slow part and serves every band and hour.
class PathForecastGrid {
public:
    // Cells run north to south, and west to east from 180 W. Up to 360 a side.
    static std::shared_ptr<const PathForecastGrid> prepare(
        std::shared_ptr<const PathForecast> forecast, int columns = 90, int rows = 36,
        const std::atomic_bool* cancel = nullptr);

    int columns() const { return m_columns; }
    int rows() const { return m_rows; }

    // One value per cell, row by row. Empty if the band or hour is invalid.
    QVector<PathForecastValue> values(int bandMeters, qint64 hour,
                                      const std::atomic_bool* cancel = nullptr) const;

private:
    PathForecastGrid() = default;

    std::shared_ptr<const PathForecast> m_forecast;
    std::vector<PathForecast::Target> m_known;  // the receivers of the history
    std::vector<std::vector<int>> m_near;       // per cell, indices into m_known
    std::vector<PathForecast::Target> m_new;    // for the cells without any, in order
    int m_columns{0};
    int m_rows{0};
};

} // namespace AetherSDR
