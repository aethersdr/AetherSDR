#pragma once

#include "core/FldigiRttyMod.h"

#include <QJsonObject>

namespace AetherSDR {

class RadioSettingsScope;

// What transmitting adds to the RTTY pane (#7814), stored per radio as the
// "RttyTransmit" feature document. Baud, Mark, Shift and REV are the pane's own
// (the slice and RttyDecodeSettings), so receive and transmit cannot disagree.
struct RttyTxConfig {
    static constexpr int kSchemaVersion = 1;
    // Peak of the audio sent to the radio, not output power. The default is
    // where a FLEX-8400 reaches its power with the ALC still below its knee.
    static constexpr int kDefaultDriveDbFs = -4;
    static constexpr int kMinimumDriveDbFs = -60;
    static constexpr int kMaximumDriveDbFs = 0;
    // Keyed with nothing to send, the radio unkeys after this long. There is no
    // value that means "never".
    static constexpr int kDefaultIdleLimitS = 30;
    static constexpr int kMinimumIdleLimitS = 5;
    static constexpr int kMaximumIdleLimitS = 180;

    // The modulator's settings; ranges are fldigi's dialog limits.
    static constexpr int kMinimumAutoCrLfCount = 68;
    static constexpr int kMaximumAutoCrLfCount = 80;
    static constexpr int kMaximumPreambleLtrs = 10;
    static constexpr int kMaximumSoftStartMs = 500;

    FldigiRttyMod::Settings modem;
    int driveDbFs{kDefaultDriveDbFs};
    int idleLimitS{kDefaultIdleLimitS};

    // Missing or mistyped fields read as their defaults, numbers outside a
    // range as its nearest end.
    [[nodiscard]] static RttyTxConfig fromJson(const QJsonObject& doc);
    [[nodiscard]] QJsonObject toJson() const;
    [[nodiscard]] RttyTxConfig clamped() const;
    bool operator==(const RttyTxConfig&) const = default;

    // The defaults when the radio has no document, or one this build cannot read.
    [[nodiscard]] static RttyTxConfig load(const RadioSettingsScope& scope);
    // False, and nothing written, without a radio identity or over a document
    // that is damaged or from a newer version.
    [[nodiscard]] bool save(const RadioSettingsScope& scope) const;
};

} // namespace AetherSDR
