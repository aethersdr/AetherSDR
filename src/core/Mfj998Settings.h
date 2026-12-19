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
    // The match BYPASS saved (step counts, side 0 transmitter / 1 antenna),
    // for RESTORE after a restart; -1 = none.
    int savedCSteps{-1};
    int savedLSteps{-1};
    int savedCSide{-1};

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
        s.savedCSteps = PeripheralSettings::deviceInt(kGroup, QStringLiteral("SavedCSteps"), -1);
        s.savedLSteps = PeripheralSettings::deviceInt(kGroup, QStringLiteral("SavedLSteps"), -1);
        s.savedCSide = PeripheralSettings::deviceInt(kGroup, QStringLiteral("SavedCSide"), -1);
        return s;
    }

    void save() const
    {
        PeripheralSettings::setDeviceString(kGroup, QStringLiteral("SerialPort"), serialPort);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("AllowTune"), allowTune ? 1 : 0);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("Reads"), reads ? 1 : 0);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("AllowControl"), allowControl ? 1 : 0);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("SavedCSteps"), savedCSteps);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("SavedLSteps"), savedLSteps);
        PeripheralSettings::setDeviceInt(kGroup, QStringLiteral("SavedCSide"), savedCSide);
    }

    // Everything but the port, which open() takes.
    void applyTo(Mfj998Connection& conn) const
    {
        conn.setTuneAllowed(allowTune);
        conn.setReadsEnabled(reads);
        conn.setControlAllowed(allowControl);
        conn.setSavedMatch(savedCSteps, savedLSteps, savedCSide);
    }
};

}  // namespace AetherSDR
