#pragma once

#include <QString>

namespace AetherSDR {

// The IQ recorder's own settings: one versioned JSON object under the
// "IqRecording" key. App-wide, not per radio.
class IqRecordingSettings {
public:
    static QString defaultFolder();
    // Where recordings go: the operator's choice, or defaultFolder().
    static QString folder();
    static void setFolder(const QString& folder);

    static constexpr int kSchemaVersion = 1;
};

} // namespace AetherSDR
