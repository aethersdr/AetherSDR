#pragma once

#include "core/Mfj998Protocol.h"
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
        return s;
    }

    void save() const
    {
        PeripheralSettings::setDeviceString(kGroup, QStringLiteral("SerialPort"), serialPort);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("AllowTune"), allowTune ? 1 : 0);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("Reads"), reads ? 1 : 0);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("AllowControl"), allowControl ? 1 : 0);
    }

    // Everything but the port, which open() takes. The serial speed is fixed
    // at 4800 8N1; an old BaudRate entry is ignored. The tuner's power-report
    // rate (11 16) is never written: it is a front-panel setting, and any
    // settings write takes the tuner out of bypass (an old TelemetryMs entry
    // is ignored).
    // Mfj998Link in AetherSDR; Mfj998Connection in the harness.
    template <typename Conn>
    void applyTo(Conn& conn) const
    {
        conn.setTuneAllowed(allowTune);
        conn.setReadsEnabled(reads);
        conn.setControlAllowed(allowControl);
    }
};

}  // namespace AetherSDR
