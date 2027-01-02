#include "core/terrain/TerrainSettings.h"

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocale>

namespace AetherSDR {

namespace {

const QString kRootKey = QStringLiteral("TerrainAnalysis");
const QString kDownloadsKey = QStringLiteral("elevationDownloads");
const QString kMetricKey = QStringLiteral("metric");
const QString kGeometryKey = QStringLiteral("windowGeometry");
const QString kVersionKey = QStringLiteral("version");

QJsonObject readObject()
{
    const QString json = AppSettings::instance().value(kRootKey, QString{}).toString();
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

void store(const QString& key, const QJsonValue& value)
{
    QJsonObject object = readObject();
    // Keep what a later AetherSDR wrote, version included: refusing the write
    // would leave downloads on after the operator turned them off.
    if (object.value(kVersionKey).toInt(0) < TerrainSettings::kSchemaVersion) {
        object.insert(kVersionKey, TerrainSettings::kSchemaVersion);
    }
    object.insert(key, value);
    AppSettings::instance().setValue(
        kRootKey, QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
}

} // namespace

bool TerrainSettings::elevationDownloads()
{
    return readObject().value(kDownloadsKey).toBool(false);
}

void TerrainSettings::setElevationDownloads(bool enabled)
{
    store(kDownloadsKey, enabled);
    AppSettings::instance().save();
}

bool TerrainSettings::metric()
{
    return readObject().value(kMetricKey).toBool(
        QLocale::system().measurementSystem() == QLocale::MetricSystem);
}

void TerrainSettings::setMetric(bool metric)
{
    store(kMetricKey, metric);
    AppSettings::instance().save();
}

QString TerrainSettings::windowGeometry()
{
    return readObject().value(kGeometryKey).toString();
}

void TerrainSettings::setWindowGeometry(const QString& geometry)
{
    store(kGeometryKey, geometry);
}

} // namespace AetherSDR
