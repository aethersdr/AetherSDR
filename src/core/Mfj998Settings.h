#pragma once

#include "core/Mfj998Connection.h"
#include "core/PeripheralSettings.h"

#include <QString>

namespace AetherSDR {

// The MFJ-998's configuration: one object, Peripherals["Mfj998"]. Tune and
// control writes are off until the operator turns them on.
struct Mfj998Settings {
    QString serialPort;
    bool allowTune{false};
    bool reads{true};
    bool allowControl{false};
    // 0 = automatic (found at each connection); or 4800 to 57600
    // (Mfj998::kTunerBauds), which must match the tuner's own setting.
    int baud{0};
    // Power reports while keyed (auto-status): 0 leaves the tuner's setting
    // as found (nothing written); 100, 200 or 500 ms is written when it
    // differs and control writes are allowed.
    int telemetryMs{0};

    static constexpr const char* kGroup = "Mfj998";
    // Connect-automatically key, as the other peripherals use a lower-case id.
    static constexpr const char* kAutoConnectId = "mfj998";

    static Mfj998Settings load()
    {
        Mfj998Settings s;
        s.serialPort = PeripheralSettings::deviceString(kGroup, QStringLiteral("SerialPort")).trimmed();
        s.allowTune = PeripheralSettings::deviceInt(kGroup, QStringLiteral("AllowTune"), 0) != 0;
        s.reads = PeripheralSettings::deviceInt(kGroup, QStringLiteral("Reads"), 1) != 0;
        s.allowControl = PeripheralSettings::deviceInt(kGroup, QStringLiteral("AllowControl"), 0) != 0;
        const int baud = PeripheralSettings::deviceInt(kGroup, QStringLiteral("BaudRate"), 0);
        s.baud = baud == 0 ? 0 : Mfj998::tunerBaud(baud);
        const int t = PeripheralSettings::deviceInt(kGroup, QStringLiteral("TelemetryMs"), 0);
        s.telemetryMs = (t == 100 || t == 200 || t == 500) ? t : 0;
        return s;
    }

    void save() const
    {
        PeripheralSettings::setDeviceString(kGroup, QStringLiteral("SerialPort"), serialPort);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("AllowTune"), allowTune ? 1 : 0);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("Reads"), reads ? 1 : 0);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("AllowControl"), allowControl ? 1 : 0);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("BaudRate"), baud);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("TelemetryMs"), telemetryMs);
    }

    // The auto-status value for telemetryMs; -1 = leave as found.
    int telemetryValue() const
    {
        return telemetryMs == 100 ? Mfj998::kTelemetry100
            : telemetryMs == 200  ? Mfj998::kTelemetry200
            : telemetryMs == 500  ? Mfj998::kTelemetry500
                                  : -1;
    }

    // Everything but the port, which open() takes (the baud rate too takes
    // effect at the next open).
    void applyTo(Mfj998Connection& conn) const
    {
        conn.setTuneAllowed(allowTune);
        conn.setReadsEnabled(reads);
        conn.setControlAllowed(allowControl);
        conn.setBaudRate(baud);
        conn.setTelemetryPreference(telemetryValue());
    }
};

}  // namespace AetherSDR
