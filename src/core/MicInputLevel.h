#pragma once

#include <QByteArray>

#include <algorithm>
#include <optional>

namespace AetherSDR {

// At or below this the capture held no speech: the operator was not talking.
inline constexpr float kNoSpeechPeakDbfs = -60.0f;
inline constexpr float kSmallestRaiseDb = 1.0f;
// Every raise, up to the device maximum. The peak behind it may hold a
// hesitant start, so a quiet over that is still quiet after the step proposes the rest.
inline constexpr float kLargestRaiseDb = 12.0f;

// What the operating system reports for one capture device. A device may offer
// the scalar, the decibels, both or neither, each with its own writability.
struct OsInputVolumeReading {
    std::optional<float> scalar;   // 0..1, the system slider position
    std::optional<float> decibels;
    std::optional<float> minDecibels;
    std::optional<float> maxDecibels;
    bool scalarSettable{false};
    bool decibelsSettable{false};

    bool readable() const { return scalar.has_value() || decibels.has_value(); }
};

struct MicPeakMeasurement {
    float      peakDbfs{0.0f};
    QByteArray deviceId;
};

struct InputLevelRaise {
    float decibels{0.0f};
    bool  toMaximum{false};
    // The level the step was computed from; apply() writes nothing if it moved.
    float fromDecibels{0.0f};
};

// One upward step of kLargestRaiseDb, capped at the device maximum, set in dB.
// The scalar-to-dB taper differs per device, so a device without a settable dB
// control gets no step: no scalar position can be held to kLargestRaiseDb.
// A silent over of this device proposes nothing.
inline std::optional<InputLevelRaise> proposeInputLevelRaise(
    const OsInputVolumeReading& reading, const std::optional<MicPeakMeasurement>& measured,
    const QByteArray& deviceId)
{
    if (measured && measured->deviceId == deviceId && measured->peakDbfs <= kNoSpeechPeakDbfs) {
        return std::nullopt;
    }
    if (!reading.decibels || !reading.decibelsSettable || !reading.maxDecibels) {
        return std::nullopt;
    }
    const float wanted = *reading.decibels + kLargestRaiseDb;
    const float target = std::min(wanted, *reading.maxDecibels);
    if (target - *reading.decibels < kSmallestRaiseDb) {
        return std::nullopt;
    }
    return InputLevelRaise{target, wanted >= *reading.maxDecibels, *reading.decibels};
}

} // namespace AetherSDR
