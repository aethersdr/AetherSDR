#pragma once

#include <QString>

class QJsonObject;

namespace AetherSDR {

// The satellite feature's own settings: one versioned JSON object under the
// "Satellite" key (Constitution Principle V). App-wide, not per radio: where
// the station is and which passes are worth listing do not change with the
// radio that happens to be connected.
class SatelliteSettings {
public:
    // The list of later passes leaves out any that stay below this, degrees.
    static int minElevation();
    static void setMinElevation(int degrees);
    static constexpr int kMaxMinElevation = 45;

    // A locator, or "latitude, longitude", as the operator typed it. Used when
    // the radio reports no position of its own.
    static QString station();
    static void setStation(const QString& text);
    static constexpr int kMaxStationLength = 40;

    static constexpr int kSchemaVersion = 1;

private:
    static QJsonObject readObj();
    static void writeObj(QJsonObject obj);
};

} // namespace AetherSDR
