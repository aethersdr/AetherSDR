#pragma once

#include "core/CtyDatParser.h"
#include "core/PathForecastView.h"
#include "core/PathForecastWeights.h"

#include <QFuture>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <atomic>
#include <memory>
#include <optional>

namespace AetherSDR {

class PathReportCollector;
class RadioModel;

// The chance everywhere for one band and hour: rows from north to south, columns
// eastward from 180 W.
struct PathForecastChances {
    QVector<float> values;  // 0-1; empty while there is no forecast
    int columns{0};
    int rows{0};
    PathForecastPosition station;
};

// AetherMap's path forecast without its looks: the saved history of who
// reported this station, the operator's choices, and the calculations. It only
// reads from the radio: nothing here can tune or key one. The history is kept
// whether or not the map is open. The stages run on the thread pool, and each
// starts again only when one of its own inputs changes:
//   forecast  station, history, solar values, power, UTC hour  -> table, grid
//   table     destination
//   grid      (serves every band and hour)                     -> chances
//   chances   band, hour
class PathForecastLayerModel : public QObject {
    Q_OBJECT

public:
    // `radio` may be null.
    PathForecastLayerModel(RadioModel* radio, const QString& historyPath,
                           QObject* parent = nullptr);
    explicit PathForecastLayerModel(RadioModel* radio, QObject* parent = nullptr);
    ~PathForecastLayerModel() override;

    // Whether this copy of AetherSDR has the trained forecast. History can be
    // kept without it.
    static bool isAvailable();
    // Whether this build can receive the live feed that the history needs.
    static bool canKeepHistory();
    bool keepsHistory() const;
    void setKeepsHistory(bool on);
    QFuture<bool> deleteHistory();
    void lookAtHistory();  // for what other running copies of the app did to it
    QString historyProblem() const;  // in words; empty if there is none

    void setPropForecast(PropForecastClient* client);  // may be null

    // Nothing is calculated while inactive, and what was is dropped.
    void setActive(bool active);
    void setStation(const std::optional<PathForecastPosition>& station);

    // The operator's choices, saved at once.
    bool isShown() const;
    void setShown(bool shown);
    // With `showBest`, the band and hour move to its best opening, if any, once
    // that is known, unless the operator chooses one first.
    void setDestination(const std::optional<PathForecastPosition>& destination, bool showBest);
    void setBand(int row);
    void setHour(qint64 hour);  // since the Unix epoch; kept within the table
    // The power follows the WSPR beacon's until another one is set; the
    // beacon's own value means to follow it again.
    void setPower(int dbm);
    void setBeaconPower(int dbm);
    int power() const { return m_powerDbm; }
    bool powerFollowsBeacon() const;

    PathForecastState state() const;
    const std::optional<PathForecastPosition>& station() const { return m_station; }
    const std::optional<PathForecastPosition>& destination() const { return m_destination; }
    const QString& destinationName() const { return m_destinationName; }
    int band() const { return m_band; }
    qint64 hour() const { return m_hour; }
    qint64 firstHour() const { return m_issueHour + 1; }
    // Until the state is Ready, the table of the last destination.
    const std::optional<PathForecastTable>& table() const { return m_table; }
    const PathForecastChances& chances() const { return m_chances; }
    const PathForecastConditions& conditions() const { return m_conditions; }
    const PathForecastLearning& learning() const { return m_learning; }

signals:
    void historyStatusChanged();  // keepsHistory() or historyProblem()
    void chancesChanged();
    void changed();  // anything else

private:
    friend class PathForecastLayerModelTestAccess;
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
    void startChances();
    void clearChances();
    void clearResults();
    void checkInputs();  // starts the forecast again if one of them changed
    void prepareForecast(PathForecastHistory past);
    void showBest();
    void applyPower();
    void noteTransmit();
    void nameDestination();

    QPointer<RadioModel> m_radio;
    PathReportCollector* m_collector;
    QPointer<PropForecastClient> m_client;
    QTimer m_hourTimer;
    QTimer m_historyTimer;

    bool m_active{false};
    std::optional<PathForecastPosition> m_station;
    std::optional<PathForecastPosition> m_destination;
    bool m_showBest{false};
    QString m_destinationName;
    QList<DxccEntity> m_countries;  // read when the first place needs a name
    int m_beaconPowerDbm{0};
    int m_powerDbm{0};
    int m_band{0};
    qint64 m_issueHour{0};
    qint64 m_hour{0};
    PathForecastConditions m_conditions;
    PathForecastLearning m_learning;

    PathForecastWeights m_weights;
    bool m_weightsRead{false};
    std::shared_ptr<const PathForecast> m_forecast;
    std::shared_ptr<const PathForecastGrid> m_grid;
    std::optional<PathForecastTable> m_table;
    PathForecastChances m_chances;

    Cancel m_checkJob;
    Cancel m_forecastJob;  // reading the history, then the forecast
    Cancel m_tableJob;
    Cancel m_gridJob;
    Cancel m_chancesJob;
};

} // namespace AetherSDR
