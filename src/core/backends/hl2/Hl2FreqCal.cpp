#include "core/backends/hl2/Hl2FreqCal.h"

#include "core/RadioSettingsScope.h"

#include <QJsonObject>
#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

double Hl2FreqCal::scaleForPpb(int ppb) noexcept
{
    return 1.0 / (1.0 + static_cast<double>(clampPpb(ppb)) / 1.0e9);
}

int Hl2FreqCal::clampPpb(int ppb) noexcept
{
    return std::clamp(ppb, kMinPpb, kMaxPpb);
}

int Hl2FreqCal::ppbFromZeroBeat(double referenceHz, double dialledHz) noexcept
{
    if (!(referenceHz > 0.0) || !(dialledHz > 0.0))
        return 0;
    const double e = referenceHz / dialledHz - 1.0;
    if (!std::isfinite(e))
        return 0;
    return clampPpb(static_cast<int>(std::llround(e * 1.0e9)));
}

double Hl2FreqCal::effectiveClockHz(int ppb) noexcept
{
    return kNominalClockHz * (1.0 + static_cast<double>(clampPpb(ppb)) / 1.0e9);
}

double Hl2FreqCal::errorHzAt(double rfHz, int ppb) noexcept
{
    return rfHz * (scaleForPpb(ppb) - 1.0);
}

std::uint32_t Hl2FreqCal::ncoCommandHz(double trueHz, double scale) noexcept
{
    const double cmd = trueHz * scale;
    if (!(cmd > 0.0))
        return 0;
    if (cmd >= 4'294'967'295.0)
        return 4'294'967'295u;
    return static_cast<std::uint32_t>(std::llround(cmd));
}

double Hl2FreqCal::dspShiftHz(double sliceTrueHz, std::uint32_t ncoCommand,
                              double scale) noexcept
{
    return sliceTrueHz * scale - static_cast<double>(ncoCommand);
}

int Hl2FreqCal::loadPpb(const RadioSettingsScope& scope)
{
    if (!scope.isValid())
        return 0;
    const QJsonObject doc = scope.feature(QLatin1String(kFeature));
    const QJsonValue v = doc.value(QLatin1String(kFieldPpb));
    if (!v.isDouble())
        return 0;
    return clampPpb(static_cast<int>(std::llround(v.toDouble(0.0))));
}

void Hl2FreqCal::savePpb(const RadioSettingsScope& scope, int ppb)
{
    if (!scope.isValid())
        return;
    const int clamped = clampPpb(ppb);
    if (clamped == 0) {
        if (!scope.removeFeature(QLatin1String(kFeature)))
            qWarning("Hl2FreqCal: calibration reset did not persist");
        AppSettings::instance().save();
        return;
    }
    QJsonObject doc = scope.featureExact(QLatin1String(kFeature));
    doc[QLatin1String(kFieldPpb)] = clamped;
    if (!scope.setFeature(QLatin1String(kFeature), kSchemaVersion, doc))
        qWarning("Hl2FreqCal: %d ppb did not persist", clamped);
    AppSettings::instance().save();
}

}
