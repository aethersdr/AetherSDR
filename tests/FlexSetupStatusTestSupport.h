#pragma once

#include "core/backends/flex/FlexSetupStatus.h"
#include "models/UsbCableModel.h"

namespace AetherSDR {
inline void applyCableStatus(UsbCableModel& model, const QString& serial, const QMap<QString, QString>& fields)
{
    const auto observation = decodeFlexSetupStatus(QStringLiteral("usb_cable ") + serial, fields);
    if (observation) { model.applyObservation(observation->usbCable); }
}
} // namespace AetherSDR
