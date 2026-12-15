#include "core/backends/hl2/Hl2LevelCal.h"

#include "core/AppSettings.h"
#include "core/RadioSettingsScope.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QtGlobal>

#include <cmath>

namespace AetherSDR {

namespace {
bool inRange(double dbm) noexcept
{
    return std::isfinite(dbm) && dbm >= Hl2LevelCal::kMinFullScaleDbm
           && dbm <= Hl2LevelCal::kMaxFullScaleDbm;
}
}

std::optional<double> Hl2LevelCal::fullScaleFromReading(double currentFullScaleDbm,
                                                        double knownDbm,
                                                        double readDbm) noexcept
{
    const double fullScale = currentFullScaleDbm + (knownDbm - readDbm);
    if (!inRange(fullScale)) {
        return std::nullopt;
    }
    return fullScale;
}

std::optional<double> Hl2LevelCal::loadFullScaleDbm(const RadioSettingsScope& scope)
{
    if (!scope.isValid() || scope.radioId().isEmpty()) {
        return std::nullopt;
    }
    const QJsonValue v =
        scope.featureExact(QLatin1String(kFeature)).value(QLatin1String(kFieldFullScaleDbm));
    if (!v.isDouble() || !inRange(v.toDouble())) {
        return std::nullopt;
    }
    return v.toDouble();
}

bool Hl2LevelCal::saveFullScaleDbm(const RadioSettingsScope& scope,
                                   std::optional<double> fullScaleDbm)
{
    if (!scope.isValid()) {
        return false;
    }
    bool ok = false;
    if (!fullScaleDbm) {
        ok = scope.removeFeature(QLatin1String(kFeature));
    } else if (inRange(*fullScaleDbm)) {
        int storedVersion = 0;
        QJsonObject doc = scope.featureExact(QLatin1String(kFeature), &storedVersion);
        if (storedVersion > kSchemaVersion) {
            qWarning("Hl2LevelCal: stored RX level calibration is schema %d, newer than %d; "
                     "not overwriting", storedVersion, kSchemaVersion);
            return false;
        }
        doc[QLatin1String(kFieldFullScaleDbm)] = *fullScaleDbm;
        ok = scope.setFeature(QLatin1String(kFeature), kSchemaVersion, doc);
    }
    if (!ok) {
        qWarning("Hl2LevelCal: RX level calibration did not persist");
        return false;
    }
    AppSettings::instance().save();
    return true;
}

}
