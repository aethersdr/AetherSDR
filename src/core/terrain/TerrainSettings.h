#pragma once

#include <QString>

namespace AetherSDR {

// The terrain analysis feature's own settings: one versioned JSON object under
// the "TerrainAnalysis" key (Constitution Principle V).
class TerrainSettings {
public:
    // Off until the operator turns it on: a download tells the map server the
    // station's rough location. Change it through
    // TerrainElevationSource::setDownloadsEnabled, which also stops downloads.
    static bool elevationDownloads();
    static void setElevationDownloads(bool enabled);

    // Whether the terrain window shows meters; the system's units until chosen.
    static bool metric();
    static void setMetric(bool metric);

    // The setter runs on every move and resize, so it does not write to disk.
    static QString windowGeometry();
    static void setWindowGeometry(const QString& geometry);

    static constexpr int kSchemaVersion = 1;
};

} // namespace AetherSDR
