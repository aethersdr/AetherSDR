#pragma once

#include "core/AppSettings.h"
#include "models/TransmitModel.h"

#include <QObject>
#include <QtGlobal>

#include <utility>

namespace AetherSDR {

// The client-side PC mic gain (0-100) for the connected radio's microphone
// path. A Flex PC input uses the saved PcMicGain; a hardware mic is unity. A
// host-modulating radio's MIC slider is the same attenuator, kept per radio as
// its mic level (Hl2Backend::setMicGain), so it never moves the saved value.
// RADE transmits the PC mic whatever input the radio has selected (radeHasMic).
inline int pcMicGainPercent(const TransmitModel& tx, bool radeHasMic = false)
{
    if (tx.hostModulation()) {
        return qBound(0, tx.micLevel(), 100);
    }
    if (!radeHasMic && tx.micSelection() != QLatin1String("PC")) {
        return 100;
    }
    return AppSettings::instance().value("PcMicGain", 100).toInt();
}

// Re-applies it on every mic state change and whenever host modulation begins
// or ends, so a family swap leaves neither radio with the other's gain. `tx`
// must outlive `context`.
template <typename Apply>
void bindPcMicGain(const TransmitModel& tx, const QObject* context, Apply apply)
{
    QObject::connect(&tx, &TransmitModel::micStateChanged, context,
                     [&tx, apply] { apply(pcMicGainPercent(tx)); });
    QObject::connect(&tx, &TransmitModel::hostModulationChanged, context,
                     [&tx, apply = std::move(apply)](bool) { apply(pcMicGainPercent(tx)); });
}

} // namespace AetherSDR
