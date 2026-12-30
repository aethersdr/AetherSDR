#include "PathForecastController.h"

#include "core/PathReportCollector.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFuture>
#include <QLoggingCategory>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <chrono>
#include <type_traits>
#include <utility>

namespace AetherSDR {

Q_LOGGING_CATEGORY(lcPathForecast, "aether.pathforecast")

namespace {

using namespace std::chrono_literals;

constexpr auto kHourCheck = 10s;
constexpr double kSameStationKm = 5.0;
// Reports about an hour that has ended arrive in bursts for a few minutes.
constexpr auto kHistorySettle = 60s;

qint64 currentHour()
{
    return QDateTime::currentSecsSinceEpoch() / 3600;
}

struct Prepared {
    PathForecastWeights weights;
    std::shared_ptr<const PathForecast> forecast;
};

} // namespace

PathForecastController::PathForecastController(QObject* parent)
    : QObject(parent)
{
    m_hourTimer.setInterval(kHourCheck);
    connect(&m_hourTimer, &QTimer::timeout, this, [this] {
        if (currentHour() != m_issueHour) {
            startForecast();
        }
    });
    m_historyTimer.setSingleShot(true);
    m_historyTimer.setInterval(kHistorySettle);
    connect(&m_historyTimer, &QTimer::timeout, this, &PathForecastController::startForecast);
}

PathForecastController::~PathForecastController()
{
    clearResults();
}

template <typename Work, typename Done>
void PathForecastController::run(Cancel& stage, Work work, Done done)
{
    cancel(stage);
    stage = std::make_shared<std::atomic_bool>(false);
    QtConcurrent::run([job = stage, work = std::move(work)] { return work(job.get()); })
        .then(this, [job = stage, done = std::move(done)](
                        std::invoke_result_t<Work, const std::atomic_bool*> result) {
            if (!job->load()) {
                done(std::move(result));
            }
        });
}

void PathForecastController::cancel(Cancel& stage)
{
    if (stage) {
        stage->store(true);
        stage.reset();
    }
}

void PathForecastController::setCollector(PathReportCollector* collector)
{
    m_collector = collector;
    if (collector != nullptr) {
        connect(collector, &PathReportCollector::historyChanged, this, [this](qint64 hour) {
            if (hour == 0) {
                startForecast();  // another callsign, or the history was deleted
            } else if (m_active && hour < m_issueHour && !m_historyTimer.isActive()) {
                m_historyTimer.start();
            }
        });
        connect(collector, &PathReportCollector::enabledChanged, this,
                &PathForecastController::checkInputs);
        connect(collector, &PathReportCollector::fileChanged, this,
                &PathForecastController::checkInputs);
    }
    checkInputs();
}

void PathForecastController::setPropForecast(PropForecastClient* client)
{
    m_client = client;
    if (client != nullptr) {
        connect(client, &PropForecastClient::forecastUpdated, this,
                &PathForecastController::checkInputs);
        connect(client, &PropForecastClient::detailUpdated, this,
                &PathForecastController::checkInputs);
    }
    checkInputs();
}

void PathForecastController::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    if (active) {
        // The file may have been installed since the last look.
        m_weightsRead = m_weights.status == PathForecastWeights::Status::Loaded;
        m_hourTimer.start();
        startForecast();
    } else {
        m_hourTimer.stop();
        m_historyTimer.stop();
        clearResults();
        emit heatChanged();
        emit changed();
    }
}

void PathForecastController::setStation(const std::optional<PathForecastPosition>& station)
{
    // GPS readings wander by meters and arrive every second.
    if (m_station && station
        && PathForecastHistory::distanceKm(m_station->lat, m_station->lon, station->lat,
                                           station->lon) < kSameStationKm) {
        return;
    }
    if (m_station != station) {
        m_station = station;
        clearResults();
        emit heatChanged();
        startForecast();
    }
}

void PathForecastController::setDestination(const std::optional<PathForecastPosition>& destination,
                                            bool showBest)
{
    if (m_destination != destination) {
        m_destination = destination;
        m_showBest = showBest;
        startTable();
        emit changed();
    }
}

void PathForecastController::setPower(double dbm)
{
    if (m_powerDbm != dbm) {
        m_powerDbm = dbm;
        startForecast();
    }
}

void PathForecastController::setBand(int row)
{
    m_showBest = false;
    const int band = std::clamp(row, 0, PathForecast::kBandCount - 1);
    if (m_band != band) {
        m_band = band;
        startHeat();
        emit changed();
    }
}

void PathForecastController::setHour(qint64 hour)
{
    m_showBest = false;
    const qint64 kept =
        std::clamp(hour, firstHour(), firstHour() + PathForecastTable::kHours - 1);
    if (m_hour != kept) {
        m_hour = kept;
        startHeat();
        emit changed();
    }
}

void PathForecastController::setColors(const QVector<PathForecastHeat::Stop>& stops)
{
    m_stops = stops;
    startHeat();
}

PathForecastState PathForecastController::state() const
{
    if (!m_active) {
        return PathForecastState::Off;
    }
    if (m_weightsRead && m_weights.status == PathForecastWeights::Status::Missing) {
        return PathForecastState::NoWeights;
    }
    if (m_weightsRead && m_weights.status == PathForecastWeights::Status::Rejected) {
        return PathForecastState::WrongWeights;
    }
    if (!m_station) {
        return PathForecastState::NoStation;
    }
    if (!m_forecast) {
        return PathForecastState::Calculating;
    }
    if (!m_destination) {
        return PathForecastState::NoDestination;
    }
    if (PathForecastHistory::distanceKm(m_station->lat, m_station->lon, m_destination->lat,
                                        m_destination->lon)
        <= PathForecastHistory::kMinDistanceKm) {
        return PathForecastState::TooClose;
    }
    return m_table && m_table->place == *m_destination ? PathForecastState::Ready
                                                       : PathForecastState::Calculating;
}

template <typename Done>
void PathForecastController::readHistory(Cancel& stage, Done done)
{
    cancel(stage);
    stage = std::make_shared<std::atomic_bool>(false);
    m_collector->forecastHistory(m_station->lat, m_station->lon, m_issueHour)
        .then(this, [this, job = stage, issueHour = m_issueHour,
                     done = std::move(done)](PathReportHistory::Known known) {
            if (!job->load()) {
                const auto learning = PathForecastLearning::from(
                    known.history, known.file, issueHour, m_collector && m_collector->isEnabled());
                done(std::move(known.history), learning);
            }
        });
}

void PathForecastController::checkInputs()
{
    if (!m_active) {
        return;
    }
    const auto conditions = m_client
        ? PathForecastConditions::from(m_client->lastForecast(), m_client->isEnabled(),
                                       m_client->lastDetail())
        : PathForecastConditions{};
    m_learning.collecting = m_collector && m_collector->isEnabled();
    if (conditions != m_conditions) {
        startForecast();
        return;
    }
    if (m_collector && m_station) {
        // A forecast that is still reading its own history answers first.
        readHistory(m_checkJob, [this](const PathForecastHistory&,
                                       const PathForecastLearning& learning) {
            if (learning != m_learning) {
                startForecast();
            }
        });
    }
    emit changed();
}

void PathForecastController::startForecast()
{
    if (!m_active) {
        return;
    }
    cancel(m_checkJob);
    cancel(m_forecastJob);
    cancel(m_tableJob);
    cancel(m_gridJob);
    cancel(m_heatJob);
    const qint64 issueHour = currentHour();
    if (m_issueHour != issueHour) {
        m_issueHour = issueHour;
        m_hour = std::clamp(m_hour, firstHour(), firstHour() + PathForecastTable::kHours - 1);
    }
    m_conditions = m_client
        ? PathForecastConditions::from(m_client->lastForecast(), m_client->isEnabled(),
                                       m_client->lastDetail())
        : PathForecastConditions{};
    // Results of the last forecast stay up until the new ones replace them.
    if (m_collector && m_station) {
        readHistory(m_forecastJob, [this](PathForecastHistory past,
                                          const PathForecastLearning& learning) {
            m_learning = learning;
            prepareForecast(std::move(past));
            emit changed();
        });
    } else {
        m_learning = {};
        m_learning.collecting = m_collector && m_collector->isEnabled();
        prepareForecast({});
    }
    emit changed();
}

void PathForecastController::prepareForecast(PathForecastHistory past)
{
    run(m_forecastJob,
        [weights = m_weights, path = PathForecastWeights::installedPath(),
         station = m_station, power = m_powerDbm, past = std::move(past),
         issueHour = m_issueHour,
         solar = m_conditions.solar](const std::atomic_bool* canceled) {
            QElapsedTimer timer;
            timer.start();
            Prepared prepared{weights, nullptr};
            if (!prepared.weights.model) {
                prepared.weights = PathForecastWeights::load(path);
            }
            if (prepared.weights.model && station) {
                QString error;
                prepared.forecast =
                    PathForecast::prepare(prepared.weights.model,
                                          {station->lat, station->lon, power}, past, issueHour, solar, canceled, &error);
                if (!prepared.forecast && !canceled->load()) {
                    qCWarning(lcPathForecast) << "no forecast:" << error;
                }
            }
            qCDebug(lcPathForecast) << "forecast prepared in" << timer.elapsed() << "ms";
            return prepared;
        },
        [this](Prepared prepared) {
            m_weights = std::move(prepared.weights);
            m_weightsRead = true;
            m_forecast = std::move(prepared.forecast);
            startTable();
            startGrid();
            emit changed();
        });
}

void PathForecastController::startTable()
{
    cancel(m_tableJob);
    if (!m_forecast || !m_destination || state() == PathForecastState::TooClose) {
        m_table.reset();
        return;
    }
    run(m_tableJob,
        [forecast = m_forecast, place = *m_destination,
         first = firstHour()](const std::atomic_bool* canceled) {
            QElapsedTimer timer;
            timer.start();
            auto table = PathForecastTable::forDestination(*forecast, place, first, canceled);
            qCDebug(lcPathForecast) << "table in" << timer.elapsed() << "ms";
            return table;
        },
        [this](std::optional<PathForecastTable> table) {
            m_table = std::move(table);
            showBest();
            emit changed();
        });
}

void PathForecastController::showBest()
{
    if (!m_table || !m_showBest) {
        return;
    }
    const PathForecastTable::Opening best = m_table->best();
    if (best.chance >= PathForecastTable::kLowestOpening) {
        setBand(best.band);
        setHour(m_table->firstHour + best.peakHour);
        emit bestShown(best.band);
    }
    m_showBest = false;
}

void PathForecastController::startGrid()
{
    m_grid.reset();
    if (!m_forecast) {
        clearHeat();
        return;
    }
    run(m_gridJob,
        [forecast = m_forecast](const std::atomic_bool* canceled) {
            QElapsedTimer timer;
            timer.start();
            auto grid = PathForecastGrid::prepare(forecast, 90, 36, canceled);
            qCDebug(lcPathForecast) << "grid prepared in" << timer.elapsed() << "ms";
            return grid;
        },
        [this](std::shared_ptr<const PathForecastGrid> grid) {
            m_grid = std::move(grid);
            startHeat();
        });
}

void PathForecastController::startHeat()
{
    cancel(m_heatJob);
    if (!m_grid || !m_station || m_stops.isEmpty()) {
        return;
    }
    QElapsedTimer sinceAsked;
    sinceAsked.start();
    run(m_heatJob,
        [grid = m_grid, band = PathForecast::kBandMeters[static_cast<size_t>(m_band)],
         hour = m_hour, station = *m_station, stops = m_stops](const std::atomic_bool* canceled) {
            const QVector<PathForecastValue> values = grid->values(band, hour, canceled);
            QVector<float> chances(values.size());
            std::ranges::transform(values, chances.begin(), &PathForecastValue::chance);
            return PathForecastHeat::render(chances, grid->columns(), grid->rows(), station,
                                            stops, canceled);
        },
        [this, sinceAsked](QImage heat) {
            m_heat = std::move(heat);
            emit heatChanged();
            qCDebug(lcPathForecast) << "heat for a band and hour shown after"
                                    << sinceAsked.elapsed() << "ms";
        });
}

void PathForecastController::clearHeat()
{
    cancel(m_heatJob);
    if (!m_heat.isNull()) {
        m_heat = QImage();
        emit heatChanged();
    }
}

void PathForecastController::clearResults()
{
    cancel(m_checkJob);
    cancel(m_forecastJob);
    cancel(m_tableJob);
    cancel(m_gridJob);
    cancel(m_heatJob);
    m_forecast.reset();
    m_grid.reset();
    m_table.reset();
    m_heat = QImage();
}

} // namespace AetherSDR
