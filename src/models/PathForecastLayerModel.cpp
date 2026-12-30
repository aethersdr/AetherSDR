#include "PathForecastLayerModel.h"

#include "core/PathForecastSettings.h"
#include "core/PathReportCollector.h"
#include "RadioModel.h"
#include "SliceModel.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFuture>
#include <QLoggingCategory>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <chrono>
#include <cmath>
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

PathForecastLayerModel::PathForecastLayerModel(RadioModel* radio, QObject* parent)
    : PathForecastLayerModel(radio, PathReportStore::defaultFilePath(), parent)
{
}

PathForecastLayerModel::PathForecastLayerModel(RadioModel* radio, const QString& historyPath,
                                               QObject* parent)
    : QObject(parent)
    , m_radio(radio)
    , m_collector(new PathReportCollector(historyPath, this))
    , m_destination(PathForecastSettings::destination())
    , m_band(PathForecast::bandIndex(PathForecastSettings::bandMeters()))
{
    nameDestination();
    applyPower();
    if (radio != nullptr) {
        connect(radio, &RadioModel::callsignChanged, m_collector,
                &PathReportCollector::setCallsign);
        // Discovery can fill the callsign in before connecting, and then no
        // callsignChanged follows, so read it on every connect too.
        connect(radio, &RadioModel::connectionStateChanged, m_collector,
                [this] { m_collector->setCallsign(m_radio->callsign()); });
        m_collector->setCallsign(radio->callsign());
        connect(radio, &RadioModel::radioTransmittingChanged, this,
                &PathForecastLayerModel::noteTransmit);
        connect(radio, &RadioModel::connectionStateChanged, this,
                &PathForecastLayerModel::noteTransmit);
    }
    connect(m_collector, &PathReportCollector::historyChanged, this, [this](qint64 hour) {
        if (hour == 0) {
            startForecast();  // another callsign, or the history was deleted
        } else if (m_active && hour < m_issueHour && !m_historyTimer.isActive()) {
            m_historyTimer.start();
        }
    });
    connect(m_collector, &PathReportCollector::fileChanged, this,
            &PathForecastLayerModel::historyStatusChanged);
    connect(m_collector, &PathReportCollector::fileChanged, this,
            &PathForecastLayerModel::checkInputs);
    connect(m_collector, &PathReportCollector::enabledChanged, this,
            &PathForecastLayerModel::historyStatusChanged);
    connect(m_collector, &PathReportCollector::enabledChanged, this,
            &PathForecastLayerModel::checkInputs);
    m_hourTimer.setInterval(kHourCheck);
    connect(&m_hourTimer, &QTimer::timeout, this, [this] {
        if (currentHour() != m_issueHour) {
            startForecast();
        }
        m_collector->lookAtFile();
    });
    m_historyTimer.setSingleShot(true);
    m_historyTimer.setInterval(kHistorySettle);
    connect(&m_historyTimer, &QTimer::timeout, this, &PathForecastLayerModel::startForecast);
}

PathForecastLayerModel::~PathForecastLayerModel()
{
    clearResults();
}

template <typename Work, typename Done>
void PathForecastLayerModel::run(Cancel& stage, Work work, Done done)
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

void PathForecastLayerModel::cancel(Cancel& stage)
{
    if (stage) {
        stage->store(true);
        stage.reset();
    }
}

bool PathForecastLayerModel::isAvailable()
{
    return !PathForecastWeights::installedPath().isEmpty();
}

bool PathForecastLayerModel::canKeepHistory()
{
    return PathReportCollector::isSupported();
}

bool PathForecastLayerModel::keepsHistory() const
{
    return m_collector->isEnabled();
}

void PathForecastLayerModel::setKeepsHistory(bool on)
{
    m_collector->setEnabled(on);
}

QFuture<bool> PathForecastLayerModel::deleteHistory()
{
    return m_collector->deleteHistory();
}

void PathForecastLayerModel::lookAtHistory()
{
    m_collector->lookAtFile();
}

QString PathForecastLayerModel::historyProblem() const
{
    return PathForecastText::file(m_collector->file());
}

void PathForecastLayerModel::noteTransmit()
{
    // A tuning carrier has no message that anyone could report. When another
    // client transmits, its band is not known here.
    const SliceModel* slice = m_radio->txOwnedByUs() ? m_radio->txSlice() : nullptr;
    m_collector->setTransmitting(
        m_radio->isRadioTransmitting() && !m_radio->transmitModel().isTuning(),
        slice ? std::llround(m_radio->transmitFrequencyMhz(slice) * 1e6) : 0,
        slice ? slice->mode() : QString());
}

void PathForecastLayerModel::setPropForecast(PropForecastClient* client)
{
    m_client = client;
    if (client != nullptr) {
        connect(client, &PropForecastClient::forecastUpdated, this,
                &PathForecastLayerModel::checkInputs);
        connect(client, &PropForecastClient::detailUpdated, this,
                &PathForecastLayerModel::checkInputs);
    }
    checkInputs();
}

void PathForecastLayerModel::setActive(bool active)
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
        emit chancesChanged();
        emit changed();
    }
}

void PathForecastLayerModel::setStation(const std::optional<PathForecastPosition>& station)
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
        emit chancesChanged();
        startForecast();
    }
}

bool PathForecastLayerModel::isShown() const
{
    return PathForecastSettings::layerShown();
}

void PathForecastLayerModel::setShown(bool shown)
{
    PathForecastSettings::setLayerShown(shown);
}

void PathForecastLayerModel::setDestination(
    const std::optional<PathForecastPosition>& destination, bool showBest)
{
    if (m_destination != destination) {
        m_destination = destination;
        PathForecastSettings::setDestination(destination);
        nameDestination();
        m_showBest = showBest;
        startTable();
        emit changed();
    }
}

void PathForecastLayerModel::nameDestination()
{
    m_destinationName.clear();
    if (m_destination) {
        if (m_countries.isEmpty()) {
            CtyDatParser parser;
            parser.loadFromResource(QStringLiteral(":/cty.dat"));
            m_countries = parser.entities();
        }
        m_destinationName = PathForecastPlaces::name(*m_destination, m_countries);
    }
}

void PathForecastLayerModel::setPower(int dbm)
{
    PathForecastSettings::setPowerDbm(dbm == m_beaconPowerDbm ? std::nullopt : std::optional(dbm));
    applyPower();
}

void PathForecastLayerModel::setBeaconPower(int dbm)
{
    m_beaconPowerDbm = dbm;
    applyPower();
}

bool PathForecastLayerModel::powerFollowsBeacon() const
{
    return !PathForecastSettings::powerDbm();
}

void PathForecastLayerModel::applyPower()
{
    const int dbm = PathForecastSettings::powerDbm().value_or(m_beaconPowerDbm);
    if (m_powerDbm != dbm) {
        m_powerDbm = dbm;
        startForecast();
    }
    emit changed();
}

void PathForecastLayerModel::setBand(int row)
{
    m_showBest = false;
    const int band = std::clamp(row, 0, PathForecast::kBandCount - 1);
    if (m_band != band) {
        m_band = band;
        PathForecastSettings::setBandMeters(PathForecast::kBandMeters[static_cast<size_t>(band)]);
        startChances();
        emit changed();
    }
}

void PathForecastLayerModel::setHour(qint64 hour)
{
    m_showBest = false;
    const qint64 kept =
        std::clamp(hour, firstHour(), firstHour() + PathForecastTable::kHours - 1);
    if (m_hour != kept) {
        m_hour = kept;
        startChances();
        emit changed();
    }
}

PathForecastState PathForecastLayerModel::state() const
{
    if (!m_active) {
        return PathForecastState::Off;
    }
    if (m_weightsRead && m_weights.status != PathForecastWeights::Status::Loaded) {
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
void PathForecastLayerModel::readHistory(Cancel& stage, Done done)
{
    cancel(stage);
    stage = std::make_shared<std::atomic_bool>(false);
    m_collector->forecastHistory(m_station->lat, m_station->lon, m_issueHour)
        .then(this, [this, job = stage, issueHour = m_issueHour,
                     done = std::move(done)](PathReportHistory::Known known) {
            if (!job->load()) {
                const auto learning = PathForecastLearning::from(
                    known.history, known.file, issueHour, m_collector->isEnabled());
                done(std::move(known.history), learning);
            }
        });
}

void PathForecastLayerModel::checkInputs()
{
    if (!m_active) {
        return;
    }
    const auto conditions = m_client
        ? PathForecastConditions::from(m_client->lastForecast(), m_client->isEnabled(),
                                       m_client->lastDetail())
        : PathForecastConditions{};
    m_learning.collecting = m_collector->isEnabled();
    if (conditions != m_conditions) {
        startForecast();
        return;
    }
    if (m_station) {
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

void PathForecastLayerModel::startForecast()
{
    if (!m_active) {
        return;
    }
    cancel(m_checkJob);
    cancel(m_forecastJob);
    cancel(m_tableJob);
    cancel(m_gridJob);
    cancel(m_chancesJob);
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
    if (m_station) {
        readHistory(m_forecastJob, [this](PathForecastHistory past,
                                          const PathForecastLearning& learning) {
            m_learning = learning;
            prepareForecast(std::move(past));
            emit changed();
        });
    } else {
        m_learning = {};
        m_learning.collecting = m_collector->isEnabled();
        prepareForecast({});
    }
    emit changed();
}

void PathForecastLayerModel::prepareForecast(PathForecastHistory past)
{
    run(m_forecastJob,
        [weights = m_weights, path = PathForecastWeights::installedPath(),
         station = m_station, power = double(m_powerDbm), past = std::move(past),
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

void PathForecastLayerModel::startTable()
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

void PathForecastLayerModel::showBest()
{
    if (!m_table || !m_showBest) {
        return;
    }
    const PathForecastTable::Opening best = m_table->best();
    if (best.chance >= PathForecastTable::kLowestOpening) {
        setBand(best.band);
        setHour(m_table->firstHour + best.peakHour);
    }
    m_showBest = false;
}

void PathForecastLayerModel::startGrid()
{
    m_grid.reset();
    if (!m_forecast) {
        clearChances();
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
            startChances();
        });
}

void PathForecastLayerModel::startChances()
{
    cancel(m_chancesJob);
    if (!m_grid || !m_station) {
        return;
    }
    run(m_chancesJob,
        [grid = m_grid, band = PathForecast::kBandMeters[static_cast<size_t>(m_band)],
         hour = m_hour, station = *m_station](const std::atomic_bool* canceled) {
            const QVector<PathForecastValue> values = grid->values(band, hour, canceled);
            PathForecastChances chances{QVector<float>(values.size()), grid->columns(),
                                        grid->rows(), station};
            std::ranges::transform(values, chances.values.begin(), &PathForecastValue::chance);
            return chances;
        },
        [this](PathForecastChances chances) {
            m_chances = std::move(chances);
            emit chancesChanged();
        });
}

void PathForecastLayerModel::clearChances()
{
    cancel(m_chancesJob);
    if (!m_chances.values.isEmpty()) {
        m_chances = {};
        emit chancesChanged();
    }
}

void PathForecastLayerModel::clearResults()
{
    cancel(m_checkJob);
    cancel(m_forecastJob);
    cancel(m_tableJob);
    cancel(m_gridJob);
    cancel(m_chancesJob);
    m_forecast.reset();
    m_grid.reset();
    m_table.reset();
    m_chances = {};
}

} // namespace AetherSDR
