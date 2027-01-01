#include "PathReportCollector.h"

#include "PathForecastSettings.h"
#include "PskReporterClient.h"
#include "models/BandSettings.h"

#include <QDateTime>
#include <QLoggingCategory>

#include <chrono>
#include <utility>

Q_LOGGING_CATEGORY(lcPathReports, "aether.pathreports")

namespace AetherSDR {

namespace {

using namespace std::chrono_literals;

constexpr auto kSaveInterval = 5min;
constexpr auto kPruneInterval = 6h;
constexpr auto kMinuteCheck = 15s;  // often enough to miss no minute
constexpr int kNoSnr = -999;  // PskReporterSpot's "not reported"

int bandMeters(qint64 frequencyHz)
{
    const double mhz = static_cast<double>(frequencyHz) / 1e6;
    // The band table's 60 m entry is the US channel range; other countries'
    // allocations are wider.
    if (mhz >= 5.0 && mhz <= 5.5) {
        return 60;
    }
    QString band = BandSettings::bandForFrequency(mhz);
    if (!band.endsWith(QLatin1Char('m'))) {
        return 0;
    }
    band.chop(1);
    return band.toInt();  // 0 for the centimeter bands
}

} // namespace

PathReportCollector::PathReportCollector(QString filePath, QObject* parent)
    : QObject(parent)
    , m_history(std::move(filePath))
    , m_client(new PskReporterClient(this))
    , m_enabled(isSupported() && PathForecastSettings::collectReports())
{
    m_client->setHttpPollingEnabled(false);
    m_client->setCacheEnabled(false);
    connect(m_client, &PskReporterClient::liveSpotReceived,
            this, &PathReportCollector::onSpot);
    m_saveTimer.setInterval(kSaveInterval);
    connect(&m_saveTimer, &QTimer::timeout, this, &PathReportCollector::save);
    m_minuteTimer.setInterval(kMinuteCheck);
    connect(&m_minuteTimer, &QTimer::timeout, this, &PathReportCollector::noteMinute);
    connect(&m_pruneTimer, &QTimer::timeout, this, [this] { checkFile(); });
    m_pruneTimer.start(kPruneInterval);
    checkFile();
    lookAtFile();
}

PathReportCollector::~PathReportCollector()
{
    m_client->stop();  // m_history then saves what came before this
}

bool PathReportCollector::isSupported()
{
#ifdef HAVE_MQTT
    return true;
#else
    return false;
#endif
}

void PathReportCollector::setEnabled(bool enabled)
{
    enabled = enabled && isSupported();
    if (enabled == m_enabled) {
        return;
    }
    m_enabled = enabled;
    PathForecastSettings::setCollectReports(enabled);
    restart();
    emit enabledChanged(enabled);
}

void PathReportCollector::setCallsign(const QString& callsign)
{
    const QString normalized = callsign.trimmed().toUpper();
    if (normalized.isEmpty() || normalized == m_callsign) {
        return;
    }
    m_callsign = normalized;
    restart();
    emit historyChanged(0);  // another station's reports count now
}

void PathReportCollector::setTransmitting(bool transmitting, qint64 frequencyHz,
                                          const QString& mode)
{
    if (m_transmitting) {
        noteMinute();  // the last minute of the one that ends
    }
    m_transmitting = transmitting;
    m_transmitBand = transmitting ? bandMeters(frequencyHz) : 0;
    m_transmitMode = transmitting ? mode : QString();
    if (m_transmitting) {
        noteMinute();
    }
}

void PathReportCollector::noteMinute()
{
    if (!m_enabled || m_callsign.isEmpty()) {
        return;
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (m_client->isMqttConnected()) {
        m_history.addCoverage({m_callsign, PathCoverage::Kind::Connected, 0, {}, now}, now);
    }
    if (m_transmitting) {
        m_history.addCoverage({m_callsign, PathCoverage::Kind::Transmitted, m_transmitBand,
                               m_transmitMode, now}, now);
    }
}

QFuture<bool> PathReportCollector::deleteHistory()
{
    return m_history.clear().then(this, [this](bool cleared) {
        if (cleared) {
            setFile({});
        }
        m_deletion.reset();  // this one is announced here
        lookAtFile();
        emit historyChanged(0);
        return cleared;
    });
}

bool PathReportCollector::isCollecting() const
{
    return m_client->isRunning();
}

std::optional<PathReport> PathReportCollector::ownReport(const PskReporterSpot& spot,
                                                         const QString& ownCall)
{
    if (ownCall.isEmpty()
        || spot.senderCallsign.compare(ownCall, Qt::CaseInsensitive) != 0) {
        return std::nullopt;
    }
    PathReport report;
    report.ownCall = ownCall;
    report.farCall = spot.receiverCallsign;
    report.farLocator = spot.receiverLocator;
    report.bandMeters = bandMeters(spot.frequencyHz);
    report.epochSeconds = spot.flowStartSeconds;
    report.mode = spot.mode;
    if (spot.snr != kNoSnr) {
        report.snrDb = spot.snr;
    }
    return report;
}

void PathReportCollector::onSpot(const PskReporterSpot& spot)
{
    const std::optional<PathReport> report = ownReport(spot, m_callsign);
    if (!m_enabled || !report) {
        return;
    }
    m_history.add(*report, QDateTime::currentSecsSinceEpoch())
        .then(this, [this, hour = report->epochSeconds / 3600](PathReportStore::AddResult result) {
            if (result == PathReportStore::AddResult::Added
                || result == PathReportStore::AddResult::Merged) {
                emit historyChanged(hour);
            }
        });
}

void PathReportCollector::lookAtFile()
{
    m_history.status().then(this, [this](const PathReportHistory::Status& status) {
        setFile(status.file);
        if (std::exchange(m_deletion, status.deletion).value_or(status.deletion)
            != status.deletion) {
            emit historyChanged(0);
        }
    });
}

void PathReportCollector::checkFile()
{
    m_history.check().then(this, [this](const PathReportFile& file) { setFile(file); });
}

void PathReportCollector::setFile(const PathReportFile& file)
{
    if (m_file != file) {
        m_file = file;
        emit fileChanged();
    }
}

void PathReportCollector::save()
{
    m_history.save().then(this, [this](const PathReportFile& file) { setFile(file); });
}

QFuture<PathReportHistory::Known> PathReportCollector::forecastHistory(double ownLat,
                                                                       double ownLon,
                                                                       qint64 issueHour)
{
    return m_history.forecastHistory(m_callsign, ownLat, ownLon, issueHour);
}

void PathReportCollector::restart()
{
    m_client->stop();
    m_saveTimer.stop();
    m_minuteTimer.stop();
    save();
    if (!m_enabled || m_callsign.isEmpty()) {
        return;
    }
    m_client->setCallsign(m_callsign);
    m_client->start(PskReporterClient::kLiveMqtt);
    m_saveTimer.start();
    m_minuteTimer.start();
    qCInfo(lcPathReports) << "collecting own reports";
}

} // namespace AetherSDR
