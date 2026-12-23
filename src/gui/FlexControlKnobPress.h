#pragma once

#include <QString>

namespace AetherSDR {

inline bool flexKnobTapReturnsToTuning(const QString& tapAction, bool selectsActiveWheelMode)
{
    return selectsActiveWheelMode
        || tapAction == QLatin1String("StepUp")
        || tapAction == QLatin1String("None");
}

} // namespace AetherSDR
