#include "SatelliteSettings.h"

#include "AppSettings.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace AetherSDR {

namespace {
const QString kRootKey = QStringLiteral("Satellite");
}

QJsonObject SatelliteSettings::readObj()
{
    const QString json = AppSettings::instance().value(kRootKey, QString{}).toString();
    return json.isEmpty() ? QJsonObject{} : QJsonDocument::fromJson(json.toUtf8()).object();
}

void SatelliteSettings::writeObj(QJsonObject obj)
{
    obj.insert(QStringLiteral("version"), kSchemaVersion);
    auto& settings = AppSettings::instance();
    settings.setValue(kRootKey, QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    settings.save();
}

int SatelliteSettings::minElevation()
{
    return std::clamp(readObj().value(QStringLiteral("minElevation")).toInt(0), 0, kMaxMinElevation);
}

void SatelliteSettings::setMinElevation(int degrees)
{
    QJsonObject obj = readObj();
    obj.insert(QStringLiteral("minElevation"), std::clamp(degrees, 0, kMaxMinElevation));
    writeObj(obj);
}

QString SatelliteSettings::station()
{
    return readObj().value(QStringLiteral("station")).toString().left(kMaxStationLength);
}

void SatelliteSettings::setStation(const QString& text)
{
    QJsonObject obj = readObj();
    obj.insert(QStringLiteral("station"), text.trimmed().left(kMaxStationLength));
    writeObj(obj);
}

} // namespace AetherSDR
