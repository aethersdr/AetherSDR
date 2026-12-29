#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <optional>
#include <vector>

namespace AetherSDR {

// Values already published at the time the forecast is made.
struct PathForecastSolar {
    double f107{0.0};  // mean of the last 7 daily F10.7 values
    double ap24{0.0};  // mean of the last 8 three-hour ap values
    double ap3{0.0};   // latest three-hour ap value
};

// What a single path and a whole grid have in common.
struct PathForecastConditions {
    int bandMeters{20};
    qint64 epochSeconds{0};  // any time inside the forecast UTC hour
    double powerDbm{23.0};
    PathForecastSolar solar;
    // Inputs the engine cannot compute, by the name in the weights file
    // (e.g. PathReportStore::historyInputs()).
    QHash<QString, double> extraInputs;
};

struct PathForecastQuery {
    double fromLat{0.0};  // transmitter, degrees
    double fromLon{0.0};
    double toLat{0.0};  // receiver, degrees
    double toLon{0.0};
    PathForecastConditions conditions;
};

struct PathForecastGridQuery {
    double stationLat{0.0};
    double stationLon{0.0};
    bool stationTransmits{true};  // false: every cell transmits to the station
    int columns{90};
    int rows{36};
    PathForecastConditions conditions;
};

// Gradient-boosted trees over closed-form geography and sun inputs. The math
// is a port of tools/path_forecast/features.py and must stay in step with it.
// Immutable once loaded, so const methods may run on any thread.
class PathForecastModel {
public:
    // The model is trained on paths longer than this.
    static constexpr double kMinTrainedDistanceKm = 500.0;

    // File layout: tools/path_forecast/export_weights.py.
    static std::optional<PathForecastModel> fromBytes(const QByteArray& bytes,
                                                      QString* error = nullptr);
    static std::optional<PathForecastModel> fromFile(const QString& path,
                                                     QString* error = nullptr);

    static bool supportsBand(int bandMeters);

    // Every input the engine computes itself; empty if the query is invalid.
    static QHash<QString, double> computedInputs(const PathForecastQuery& query);

    // Input names the caller must supply in extraInputs.
    const QStringList& requiredExtraInputs() const { return m_extraNames; }

    // Chance of a report, 0-1. nullopt if the query is invalid or a required
    // extra input is missing.
    std::optional<double> probability(const PathForecastQuery& query) const;

    // Row-major cell centers, north to south and west to east from 180 W.
    // Empty if the query is invalid, an extra input is missing or `cancel`
    // becomes true. Blocking: call it from a worker.
    QVector<float> probabilityGrid(const PathForecastGridQuery& query,
                                   const std::atomic_bool* cancel = nullptr) const;

private:
    struct Node {
        double value{0.0};  // threshold, or the output of a leaf
        qint32 slot{-1};    // index into m_sources; -1 marks a leaf
        quint32 left{0};    // taken when input <= threshold
        quint32 right{0};
    };
    // Where a named input comes from: the engine's table or m_extraNames.
    struct Source {
        bool computed{false};
        int index{0};
    };

    PathForecastModel() = default;
    std::optional<std::vector<double>> resolveExtras(
        const QHash<QString, double>& extras) const;
    double evaluate(const std::vector<double>& values) const;

    std::vector<Source> m_sources;
    std::vector<quint32> m_roots;
    std::vector<Node> m_nodes;
    QStringList m_extraNames;
    double m_bias{0.0};
};

} // namespace AetherSDR
