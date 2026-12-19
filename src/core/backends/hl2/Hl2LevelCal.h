#pragma once

#include <optional>

namespace AetherSDR {

class RadioSettingsScope;

class Hl2LevelCal {
public:
    static constexpr double kMinFullScaleDbm = -17.0;
    static constexpr double kMaxFullScaleDbm = 23.0;

    static std::optional<double> fullScaleFromReading(double currentFullScaleDbm,
                                                      double knownDbm,
                                                      double readDbm) noexcept;

    static constexpr const char* kFeature = "RxLevelCalibration";
    static constexpr const char* kFieldFullScaleDbm = "fullScaleDbm";
    static constexpr int kSchemaVersion = 1;

    static std::optional<double> loadFullScaleDbm(const RadioSettingsScope& scope);
    static bool saveFullScaleDbm(const RadioSettingsScope& scope,
                                 std::optional<double> fullScaleDbm);
};

}
