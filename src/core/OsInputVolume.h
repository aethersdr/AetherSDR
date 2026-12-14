#pragma once

#include "core/MicInputLevel.h"

#include <QByteArray>

#include <memory>
#include <optional>
#include <utility>

namespace AetherSDR {

// The operating system's per-device volume controls, one element at a time:
// element 0 is the whole device, 1 and 2 its channels.
class InputVolumeProperties {
public:
    enum class Control { Scalar, Decibels };

    virtual ~InputVolumeProperties() = default;
    virtual bool has(const QByteArray& deviceId, Control control, unsigned element) const = 0;
    virtual bool settable(const QByteArray& deviceId, Control control, unsigned element) const = 0;
    virtual std::optional<float> get(const QByteArray& deviceId, Control control,
                                     unsigned element) const = 0;
    virtual bool set(const QByteArray& deviceId, Control control, unsigned element,
                     float value) = 0;
    virtual std::optional<std::pair<float, float>> decibelRange(const QByteArray& deviceId,
                                                                unsigned element) const = 0;
};

enum class InputLevelApplyResult {
    Applied,     // written, and every channel read back at or above the target
    Unreadable,  // the device, its range or a channel could not be read; nothing written
    Changed,     // the level is no longer the one the raise was computed from; nothing written
    Refused,     // the system refused a write
    NotVerified, // written, but a channel did not read back at the target
};

// Reads and sets a capture device's system input level. A platform without a
// property backend is unsupported(): nothing is read and nothing is set.
// apply() is the only write and runs on a confirmed operator action only.
class OsInputVolume {
public:
    explicit OsInputVolume(std::unique_ptr<InputVolumeProperties> properties);
    // CoreAudio on macOS, unsupported elsewhere.
    static std::unique_ptr<OsInputVolume> createForPlatform();

    bool supported() const { return m_properties != nullptr; }
    OsInputVolumeReading read(const QByteArray& deviceId) const;
    InputLevelApplyResult apply(const QByteArray& deviceId, const InputLevelRaise& raise);

private:
    using Control = InputVolumeProperties::Control;
    std::pair<unsigned, unsigned> elements(const QByteArray& deviceId, Control control) const;
    bool settable(const QByteArray& deviceId, Control control) const;

    std::unique_ptr<InputVolumeProperties> m_properties;
};

} // namespace AetherSDR
