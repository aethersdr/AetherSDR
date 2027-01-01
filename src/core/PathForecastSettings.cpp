#include "PathForecastSettings.h"

#include "AppSettings.h"
#include "PathForecast.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>

namespace AetherSDR::PathForecastSettings {

namespace {

const QString kKey = QStringLiteral("PathForecast");
const QString kCollect = QStringLiteral("CollectReports");
const QString kShown = QStringLiteral("ShowLayer");
const QString kBand = QStringLiteral("BandMeters");
const QString kPower = QStringLiteral("PowerDbm");
const QString kDestination = QStringLiteral("Destination");
const QString kLat = QStringLiteral("Lat");
const QString kLon = QStringLiteral("Lon");
constexpr int kDefaultBand = 20;

QJsonObject read()
{
    const QString json = AppSettings::instance().value(kKey, QString()).toString();
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

void write(const QString& field, const QJsonValue& value)
{
    QJsonObject settings = read();
    if (value.isNull()) {
        settings.remove(field);
    } else {
        settings.insert(field, value);
    }
    AppSettings::instance().setValue(
        kKey, QString::fromUtf8(QJsonDocument(settings).toJson(QJsonDocument::Compact)));
    AppSettings::instance().save();
}

} // namespace

bool collectReports()
{
    return read().value(kCollect).toBool(false);
}

void setCollectReports(bool on)
{
    write(kCollect, on);
}

bool layerShown()
{
    return read().value(kShown).toBool(false);
}

void setLayerShown(bool on)
{
    write(kShown, on);
}

int bandMeters()
{
    const int band = read().value(kBand).toInt(kDefaultBand);
    return PathForecast::bandIndex(band) >= 0 ? band : kDefaultBand;
}

void setBandMeters(int meters)
{
    write(kBand, meters);
}

std::optional<int> powerDbm()
{
    const QJsonValue saved = read().value(kPower);
    const int dbm = saved.toInt(-1);
    return dbm >= 0 && dbm <= PathForecastStation::kMaxPowerDbm ? std::optional(dbm)
                                                                : std::nullopt;
}

void setPowerDbm(const std::optional<int>& dbm)
{
    write(kPower, dbm ? QJsonValue(*dbm) : QJsonValue(QJsonValue::Null));
}

std::optional<PathForecastPosition> destination()
{
    const QJsonObject place = read().value(kDestination).toObject();
    if (!place.value(kLat).isDouble() || !place.value(kLon).isDouble()) {
        return std::nullopt;
    }
    const PathForecastPosition found{place.value(kLat).toDouble(), place.value(kLon).toDouble()};
    if (std::abs(found.lat) > 90.0 || std::abs(found.lon) > 180.0) {
        return std::nullopt;
    }
    return found;
}

void setDestination(const std::optional<PathForecastPosition>& place)
{
    write(kDestination, place ? QJsonValue(QJsonObject{{kLat, place->lat}, {kLon, place->lon}})
                              : QJsonValue(QJsonValue::Null));
}

} // namespace AetherSDR::PathForecastSettings
