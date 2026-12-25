#pragma once

#include "core/RadioSettingsScope.h"

#include <QJsonObject>
#include <QLatin1String>

namespace AetherSDR {

// Per-radio opt-out for automatic LAN/WLAN modulation input routing (#7658).
// Stores only the client preference (default on); never stores radio registers.
struct NetworkModulationSettings {
    static constexpr int kSchemaVersion = 1;
    static constexpr const char* kFeatureName = "ModulationRouting";
    static constexpr const char* kFieldAutoSelect = "autoSelectNetworkInput";

    [[nodiscard]] static bool autoSelectEnabled(const RadioSettingsScope& scope)
    {
        if (!scope.isValid()) {
            return true;
        }
        int version = 0;
        const QJsonObject doc = scope.feature(QLatin1String(kFeatureName), &version);
        if (doc.isEmpty() || version > kSchemaVersion) {
            return true;
        }
        return doc.value(QLatin1String(kFieldAutoSelect)).toBool(true);
    }

    [[nodiscard]] static bool setAutoSelectEnabled(const RadioSettingsScope& scope, bool enabled)
    {
        if (!scope.isValid() || !scope.hasRadioIdentity()) {
            return false;
        }
        int version = 0;
        AppSettings::FeatureReadStatus status = AppSettings::FeatureReadStatus::Missing;
        QJsonObject doc = scope.featureExact(QLatin1String(kFeatureName), &version, &status);
        if (version > kSchemaVersion
            || status == AppSettings::FeatureReadStatus::Corrupt
            || status == AppSettings::FeatureReadStatus::Unavailable) {
            return false;
        }
        doc.insert(QLatin1String(kFieldAutoSelect), enabled);
        return scope.setFeature(QLatin1String(kFeatureName), kSchemaVersion, doc);
    }
};

} // namespace AetherSDR
