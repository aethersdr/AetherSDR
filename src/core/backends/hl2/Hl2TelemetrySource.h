#pragma once

#include "core/backends/IRadioBackend.h"
#include "core/backends/HealthSnapshotMerge.h"

#include <QString>

#include <utility>

namespace AetherSDR::hl2 {

inline const QString kTelemetrySourceInBand   = QStringLiteral("in-band");
inline const QString kTelemetrySourcePort1025 = QStringLiteral("port-1025");
inline const QString kTelemetrySourceNone     = QStringLiteral("none");

[[nodiscard]] inline QString hl2TelemetrySource(bool connected,
                                                bool haveInBand,
                                                bool haveStreamFree) noexcept
{
    if (connected && haveInBand)
        return kTelemetrySourceInBand;
    if (haveStreamFree)
        return kTelemetrySourcePort1025;
    return kTelemetrySourceNone;
}

[[nodiscard]] inline IRadioBackend::HealthSnapshot
hl2MergeHealth(IRadioBackend::HealthSnapshot base,
               const IRadioBackend::HealthSnapshot& winner)
{
    return mergeHealthSnapshots(std::move(base), winner);
}

}
