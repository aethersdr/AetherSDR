#include "core/terrain/TerrainSettings.h"

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QJsonObject>

namespace AetherSDR {

namespace {

const QString kRootKey = QStringLiteral("TerrainAnalysis");
const QString kDownloadsKey = QStringLiteral("elevationDownloads");
const QString kVersionKey = QStringLiteral("version");

QJsonObject readObject()
{
    const QString json = AppSettings::instance().value(kRootKey, QString{}).toString();
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

} // namespace

bool TerrainSettings::elevationDownloads()
{
    return readObject().value(kDownloadsKey).toBool(false);
}

void TerrainSettings::setElevationDownloads(bool enabled)
{
    QJsonObject object = readObject();
    // Keep what a later AetherSDR wrote, version included: refusing the write
    // would leave downloads on after the operator turned them off.
    if (object.value(kVersionKey).toInt(0) < kSchemaVersion) {
        object.insert(kVersionKey, kSchemaVersion);
    }
    object.insert(kDownloadsKey, enabled);
    AppSettings& settings = AppSettings::instance();
    settings.setValue(kRootKey,
                      QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    settings.save();
}

} // namespace AetherSDR
