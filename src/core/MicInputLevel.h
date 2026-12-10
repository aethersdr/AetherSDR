#pragma once

#include <QByteArray>

#include <algorithm>
#include <optional>

namespace AetherSDR {

// The peak a raise aims for: 12 dB of headroom for louder speech.
inline constexpr float kMicPeakTargetDbfs = -12.0f;
// Below this the capture holds no speech to compute a raise from.
inline constexpr float kNoSpeechPeakDbfs = -60.0f;
inline constexpr float kUnmeasuredRaiseScalar = 0.75f;
inline constexpr float kSmallestRaiseDb = 1.0f;
// The largest single raise. The peak behind it may hold a hesitant start, so a
// quiet over that is still quiet after the step proposes the rest.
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
    float                peakDbfs{0.0f};
    std::optional<float> inputDecibels;   // at the time of the measurement
    QByteArray           deviceId;
};

struct InputLevelRaise {
    enum class Unit { Decibels, Scalar };
    Unit  unit{Unit::Scalar};
    float value{0.0f};
    bool  toMaximum{false};
};

// One step of at most kLargestRaiseDb, only upward. The scalar-to-dB taper differs per device, so a step
// computed in dB is set in dB; a scalar step is a fixed position, never computed.
inline std::optional<InputLevelRaise> proposeInputLevelRaise(
    const OsInputVolumeReading& reading, const std::optional<MicPeakMeasurement>& measured,
    const QByteArray& deviceId)
{
    // A level changed since the measurement, or another device, voids it.
    const bool usable = measured && measured->deviceId == deviceId
        && measured->peakDbfs > kNoSpeechPeakDbfs && reading.decibels && measured->inputDecibels
        && *reading.decibels - *measured->inputDecibels < 0.5f
        && *measured->inputDecibels - *reading.decibels < 0.5f;
    if (usable && reading.decibelsSettable && reading.maxDecibels) {
        const float wanted = *reading.decibels
            + std::min(kMicPeakTargetDbfs - measured->peakDbfs, kLargestRaiseDb);
        const float target = std::min(wanted, *reading.maxDecibels);
        if (target - *reading.decibels < kSmallestRaiseDb) {
            return std::nullopt;
        }
        return InputLevelRaise{InputLevelRaise::Unit::Decibels, target,
                               wanted >= *reading.maxDecibels};
    }
    if (!reading.scalar || !reading.scalarSettable) {
        return std::nullopt;
    }
    if (*reading.scalar < kUnmeasuredRaiseScalar) {
        return InputLevelRaise{InputLevelRaise::Unit::Scalar, kUnmeasuredRaiseScalar, false};
    }
    return std::nullopt;
}

} // namespace AetherSDR
