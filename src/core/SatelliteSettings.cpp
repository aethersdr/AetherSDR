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
    // An object written by a later AetherSDR is left as it is: writing it
    // back as this version could drop what that release added.
    if (obj.value(QStringLiteral("version")).toInt(0) > kSchemaVersion) {
        return;
    }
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

// The field is named "locator" because that is a name the log and settings
// redaction rules know (LogRedactionPolicy.h): the position, as a locator or
// as coordinates, is then masked in a support bundle's settings dump. A name
// they do not know would leave it readable there.
QString SatelliteSettings::station()
{
    return readObj().value(QStringLiteral("locator")).toString().left(kMaxStationLength);
}

void SatelliteSettings::setStation(const QString& text)
{
    QJsonObject obj = readObj();
    obj.insert(QStringLiteral("locator"), text.trimmed().left(kMaxStationLength));
    writeObj(obj);
}

} // namespace AetherSDR
