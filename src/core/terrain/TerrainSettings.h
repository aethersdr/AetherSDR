#pragma once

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

    static constexpr int kSchemaVersion = 1;
};

} // namespace AetherSDR
