#pragma once

#include <QString>
#include <optional>
#include <variant>

namespace AetherSDR {

// Runtime control of a registered local helper, separate from installing
// a waveform or hosting a media session.
enum class DigitalVoiceControl { DStar };

struct DStarHeader {
    QString myCall;
    QString suffix;
    QString urCall;
    QString rpt1;
    QString rpt2;
    QString message;
};

struct DigitalVoiceSelection {
    std::optional<int> selectedSlice;
    bool active{false};
    bool operator==(const DigitalVoiceSelection&) const = default;
};

struct DigitalVoiceRequest {
    int controlledSlice;
    quint32 owner;
    std::variant<DStarHeader, DigitalVoiceSelection> payload;
};

} // namespace AetherSDR
