#pragma once

#include "core/PathForecastView.h"
#include "core/PathForecastWeights.h"
#include "map/PathForecastHeat.h"

#include <QImage>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <atomic>
#include <memory>
#include <optional>

namespace AetherSDR {

class PathReportCollector;

// Everything behind AetherMap's path forecast except its widgets. It only
// reads: nothing here can tune or key a radio. The stages run on the thread
// pool, and each starts again only when one of its own inputs changes:
//   forecast  station, history, solar values, UTC hour   -> table, grid
//   table     destination
//   grid      (serves every band and hour)               -> heat
//   heat      band, hour, colors
class PathForecastController : public QObject {
    Q_OBJECT

public:
    explicit PathForecastController(QObject* parent = nullptr);
    ~PathForecastController() override;

    void setCollector(PathReportCollector* collector);  // may be null
    void setPropForecast(PropForecastClient* client);   // may be null

    // Nothing is calculated while inactive, and what was is dropped.
    void setActive(bool active);
    void setStation(const std::optional<PathForecastPosition>& station);
    // With `showBest`, the band and hour move to its best opening, if any, once
    // that is known, unless the operator chooses one first.
    void setDestination(const std::optional<PathForecastPosition>& destination, bool showBest);
    void setPower(double dbm);
    void setBand(int row);
    void setHour(qint64 hour);  // since the Unix epoch; kept within the table
    void setColors(const QVector<PathForecastHeat::Stop>& stops);

    PathForecastState state() const;
    const std::optional<PathForecastPosition>& station() const { return m_station; }
    const std::optional<PathForecastPosition>& destination() const { return m_destination; }
    int band() const { return m_band; }
    qint64 hour() const { return m_hour; }
    qint64 firstHour() const { return m_issueHour + 1; }
    // Until the state is Ready, the table of the last destination.
    const std::optional<PathForecastTable>& table() const { return m_table; }
    const QImage& heat() const { return m_heat; }
    const PathForecastConditions& conditions() const { return m_conditions; }
    const PathForecastLearning& learning() const { return m_learning; }

signals:
    void heatChanged();
    void changed();  // anything else
    void bestShown(int band);  // the band and hour moved to the best opening

private:
    friend class PathForecastControllerTestAccess;
    using Cancel = std::shared_ptr<std::atomic_bool>;

    // Asks for the history before m_issueHour. `done` runs as described for run().
    template <typename Done>
    void readHistory(Cancel& stage, Done done);

    // Replaces the stage's running job, if any. `done` runs on this thread,
    // and only if the job was not replaced or canceled meanwhile.
    template <typename Work, typename Done>
    void run(Cancel& stage, Work work, Done done);
    static void cancel(Cancel& stage);

    void startForecast();
    void startTable();
    void startGrid();
    void startHeat();
    void clearHeat();
    void clearResults();
    void checkInputs();  // starts the forecast again if one of them changed
    void prepareForecast(PathForecastHistory past);
    void showBest();

    QPointer<PathReportCollector> m_collector;
    QPointer<PropForecastClient> m_client;
    QTimer m_hourTimer;
    QTimer m_historyTimer;

    bool m_active{false};
    std::optional<PathForecastPosition> m_station;
    std::optional<PathForecastPosition> m_destination;
    bool m_showBest{false};
    double m_powerDbm{PathForecastStation{}.powerDbm};
    int m_band{0};
    qint64 m_issueHour{0};
    qint64 m_hour{0};
    QVector<PathForecastHeat::Stop> m_stops;
    PathForecastConditions m_conditions;
    PathForecastLearning m_learning;

    PathForecastWeights m_weights;
    bool m_weightsRead{false};
    std::shared_ptr<const PathForecast> m_forecast;
    std::shared_ptr<const PathForecastGrid> m_grid;
    std::optional<PathForecastTable> m_table;
    QImage m_heat;

    Cancel m_checkJob;
    Cancel m_forecastJob;  // reading the history, then the forecast
    Cancel m_tableJob;
    Cancel m_gridJob;
    Cancel m_heatJob;
};

} // namespace AetherSDR
