#include "TerrainAnalysisModel.h"

#include "RadioModel.h"
#include "core/aprs/AprsPacket.h"
#include "core/terrain/TerrainSettings.h"

#include <QFuture>
#include <QtConcurrent/QtConcurrentRun>

#include <chrono>
#include <utility>

namespace AetherSDR {

namespace {

using namespace std::chrono_literals;

// As far as a map profile reaches.
constexpr double kLevelDistanceFt =
    TerrainElevationSource::kStepMeters * (TerrainElevationSource::kPoints - 1) / 0.3048;
// Long enough to hold a spin box arrow down without a calculation per step.
constexpr auto kSettle = 150ms;
// For an elevation tile that stops arriving.
constexpr int kTransferTimeoutMs = 20000;

struct Patterns {
    std::optional<TerrainPattern> terrain;
    std::optional<TerrainPattern> level;
};

} // namespace

TerrainAnalysisModel::TerrainAnalysisModel(RadioModel* radio, QObject* parent)
    : QObject(parent)
    , m_radio(radio)
    , m_elevation(&m_network)
{
    m_network.setTransferTimeout(kTransferTimeoutMs);
    m_pool.setMaxThreadCount(1);
    m_settle.setSingleShot(true);
    m_settle.setInterval(kSettle);
    connect(&m_settle, &QTimer::timeout, this, &TerrainAnalysisModel::calculate);
    connect(&m_elevation, &TerrainElevationSource::profileReady, this,
            [this](const std::vector<TerrainPoint>& profile) {
                m_fetching = false;
                m_bearing = m_requestedBearing;
                setProfile(profile, Source::Map);
            });
    connect(&m_elevation, &TerrainElevationSource::failed, this,
            [this](TerrainElevationError error) {
                m_fetching = false;
                emit mapFailed(error);
            });
    if (radio != nullptr) {
        connect(radio, &RadioModel::gpsStatusChanged, this,
                &TerrainAnalysisModel::radioPositionChanged);
        connect(radio, &RadioModel::connectionStateChanged, this,
                &TerrainAnalysisModel::radioPositionChanged);
    }
    useLevelGround();
}

TerrainAnalysisModel::~TerrainAnalysisModel()
{
    cancelCalculation();
    if (m_openJob) {
        m_openJob->store(true);
    }
}

void TerrainAnalysisModel::setStation(const Station& station)
{
    m_station = station;
    schedule();
}

void TerrainAnalysisModel::openAntennaFile(const QByteArray& data, const QString& name)
{
    if (m_openJob) {
        m_openJob->store(true);
    }
    m_openJob = std::make_shared<std::atomic<bool>>(false);
    // The height is the file's own only while the file's antenna is chosen.
    const double heightFt = m_station.elements.empty() ? 0.0 : m_station.elements.front().heightFt;
    QtConcurrent::run(&m_pool, [job = m_openJob, data, station = m_station, heightFt] {
        return AetherSDR::openAntennaFile(data, station.frequencyMhz, station.ground, heightFt,
                                          station.options.turnedDegrees, job.get());
    }).then(this, [this, job = m_openJob, name](AntennaFileResult result) {
        if (job->load()) {
            return;
        }
        m_openJob.reset();
        if (result.error == AntennaFileError::None) {
            m_antennaModel = std::make_shared<const NecModel>(std::exchange(result.model, {}));
            m_antennaFileName = name;
            m_antennaFile = result;
            schedule();
        }
        emit antennaFileOpened(result);
    });
}

void TerrainAnalysisModel::useLevelGround()
{
    setProfile({{0.0, 0.0}, {kLevelDistanceFt, 0.0}}, Source::Level);
}

TerrainProfileResult TerrainAnalysisModel::useFile(const QByteArray& data,
                                                   std::optional<TerrainUnits> units)
{
    TerrainProfileResult result = parseTerrainProfile(data, units);
    if (result.error == TerrainProfileError::None) {
        setProfile(std::move(result.points), Source::File);
    }
    result.points.clear();
    return result;
}

void TerrainAnalysisModel::useMap(const Position& position, double bearingDegrees)
{
    m_fetching = true;
    m_requestedBearing = bearingDegrees;
    m_elevation.requestProfile(position.latitude, position.longitude, bearingDegrees);
}

bool TerrainAnalysisModel::mapDownloads() const
{
    return TerrainSettings::elevationDownloads();
}

void TerrainAnalysisModel::setMapDownloads(bool enabled)
{
    TerrainElevationSource::setDownloadsEnabled(enabled);
}

bool TerrainAnalysisModel::clearMapData()
{
    m_fetching = false;  // it cancels a download without a word
    return m_elevation.clearCache();
}

QString TerrainAnalysisModel::mapAttribution()
{
    return TerrainElevationSource::attribution();
}

bool TerrainAnalysisModel::metric() const
{
    return TerrainSettings::metric();
}

void TerrainAnalysisModel::setMetric(bool metric)
{
    TerrainSettings::setMetric(metric);
}

QString TerrainAnalysisModel::windowGeometry()
{
    return TerrainSettings::windowGeometry();
}

void TerrainAnalysisModel::setWindowGeometry(const QString& geometry)
{
    TerrainSettings::setWindowGeometry(geometry);
}

std::optional<TerrainAnalysisModel::Position> TerrainAnalysisModel::radioPosition() const
{
    Position position;
    if (!m_radio || !m_radio->gpsPositionValid()
        || !aprs::parseGpsCoordinate(m_radio->gpsLat(), position.latitude)
        || !aprs::parseGpsCoordinate(m_radio->gpsLon(), position.longitude)
        || (position.latitude == 0.0 && position.longitude == 0.0)) {
        return std::nullopt;
    }
    return position;
}

void TerrainAnalysisModel::setProfile(std::vector<TerrainPoint> profile, Source source)
{
    if (m_fetching) {  // the operator chose another terrain meanwhile
        m_fetching = false;
        m_elevation.cancel();
    }
    m_profile = std::move(profile);
    m_source = source;
    // The old patterns belong to other ground, which is no longer on show.
    m_pattern.reset();
    schedule();
    emit terrainChanged();
}

void TerrainAnalysisModel::schedule()
{
    cancelCalculation();
    m_calculating = true;
    m_settle.start();
    emit patternsChanged();
}

void TerrainAnalysisModel::cancelCalculation()
{
    if (m_job) {
        m_job->store(true);
        m_job.reset();
    }
}

void TerrainAnalysisModel::calculate()
{
    TerrainRequest request;
    request.profile = m_profile;
    request.frequencyMhz = m_station.frequencyMhz;
    request.ground = m_station.ground;
    request.antenna = m_station.antenna;
    request.options = m_station.options;
    request.options.model = m_antennaModel;
    request.elements = m_station.elements;
    request.model = m_station.method;

    m_job = std::make_shared<std::atomic<bool>>(false);
    const bool isLevel = m_source == Source::Level;
    QtConcurrent::run(&m_pool, [job = m_job, request = std::move(request), isLevel] {
        Patterns patterns;
        if (job->load()) {
            return patterns;
        }
        patterns.terrain = analyzeTerrain(request, job.get());
        if (isLevel) {
            patterns.level = patterns.terrain;
        } else {
            TerrainRequest level = request;
            level.profile = {{0.0, 0.0}, {request.profile.back().distanceFt, 0.0}};
            patterns.level = analyzeTerrain(level, job.get());
        }
        return patterns;
    }).then(this, [this, job = m_job](Patterns patterns) {
        if (job->load()) {
            return;
        }
        m_job.reset();
        m_calculating = false;
        m_pattern = std::move(patterns.terrain);
        m_levelPattern = std::move(patterns.level);
        emit patternsChanged();
    });
}

} // namespace AetherSDR
