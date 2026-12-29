#include "PathReportCollector.h"

#include "AppSettings.h"
#include "PskReporterClient.h"
#include "models/BandSettings.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>

#include <chrono>
#include <utility>

Q_LOGGING_CATEGORY(lcPathReports, "aether.pathreports")

namespace AetherSDR {

namespace {

using namespace std::chrono_literals;

constexpr auto kSaveInterval = 5min;
constexpr int kNoSnr = -999;  // PskReporterSpot's "not reported"

// All path forecast settings live in one object under one key.
const QString kSettingsKey = QStringLiteral("PathForecast");
const QString kCollectField = QStringLiteral("CollectReports");

QJsonObject readSettings()
{
    const QString json = AppSettings::instance().value(kSettingsKey, QString()).toString();
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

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
    , m_store(std::move(filePath))
    , m_client(new PskReporterClient(this))
    , m_enabled(isSupported() && readSettings().value(kCollectField).toBool(false))
{
    m_client->setHttpPollingEnabled(false);
    m_client->setCacheEnabled(false);
    connect(m_client, &PskReporterClient::liveSpotReceived,
            this, &PathReportCollector::onSpot);
    m_saveTimer.setInterval(kSaveInterval);
    connect(&m_saveTimer, &QTimer::timeout, this, &PathReportCollector::save);
}

PathReportCollector::~PathReportCollector()
{
    m_client->stop();
    save();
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
    QJsonObject settings = readSettings();
    settings.insert(kCollectField, enabled);
    AppSettings::instance().setValue(
        kSettingsKey, QString::fromUtf8(QJsonDocument(settings).toJson(QJsonDocument::Compact)));
    AppSettings::instance().save();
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
    const PathReportStore::AddResult result =
        m_store.addReport(*report, QDateTime::currentSecsSinceEpoch());
    if (result == PathReportStore::AddResult::Added
        || result == PathReportStore::AddResult::Merged) {
        emit historyChanged();
    }
}

void PathReportCollector::save()
{
    QString error;
    if (m_loaded && !m_store.save(&error)) {
        qCWarning(lcPathReports) << "could not save the report history:" << error;
    }
}

void PathReportCollector::restart()
{
    m_client->stop();
    m_saveTimer.stop();
    save();
    if (!m_enabled || m_callsign.isEmpty()) {
        return;
    }
    if (!m_loaded) {
        QString error;
        if (!m_store.load(QDateTime::currentSecsSinceEpoch(), &error)) {
            qCWarning(lcPathReports) << "could not read the report history:" << error;
        }
        m_loaded = true;
        emit historyChanged();
    }
    m_client->setCallsign(m_callsign);
    m_client->start(PskReporterClient::kLiveMqtt);
    m_saveTimer.start();
    qCInfo(lcPathReports) << "collecting own reports," << m_store.size() << "records kept";
}

} // namespace AetherSDR
