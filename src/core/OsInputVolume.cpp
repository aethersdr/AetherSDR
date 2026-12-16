#include "core/OsInputVolume.h"

#include <QtGlobal>

#include <array>
#include <cmath>

#ifdef Q_OS_MACOS
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace AetherSDR {

namespace {

#ifdef Q_OS_MACOS

// QAudioDevice::id() is the CoreAudio device UID in UTF-8 on macOS.
AudioObjectID deviceForUid(const QByteArray& uid)
{
    if (uid.isEmpty()) {
        return kAudioObjectUnknown;
    }
    CFStringRef uidString = CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(uid.constData()), uid.size(),
        kCFStringEncodingUTF8, false);
    if (!uidString) {
        return kAudioObjectUnknown;
    }
    const AudioObjectPropertyAddress address{kAudioHardwarePropertyTranslateUIDToDevice,
                                             kAudioObjectPropertyScopeGlobal,
                                             kAudioObjectPropertyElementMain};
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    const OSStatus status = AudioObjectGetPropertyData(
        kAudioObjectSystemObject, &address, sizeof(uidString), &uidString, &size, &device);
    CFRelease(uidString);
    return status == noErr ? device : AudioObjectID{kAudioObjectUnknown};
}

class CoreAudioInputVolume final : public InputVolumeProperties {
public:
    bool has(const QByteArray& deviceId, Control control, unsigned element) const override
    {
        const AudioObjectID device = deviceForUid(deviceId);
        const AudioObjectPropertyAddress address = addressFor(control, element);
        return device != kAudioObjectUnknown && AudioObjectHasProperty(device, &address);
    }

    bool settable(const QByteArray& deviceId, Control control, unsigned element) const override
    {
        const AudioObjectID device = deviceForUid(deviceId);
        const AudioObjectPropertyAddress address = addressFor(control, element);
        Boolean canSet = false;
        return device != kAudioObjectUnknown && AudioObjectHasProperty(device, &address)
            && AudioObjectIsPropertySettable(device, &address, &canSet) == noErr && canSet;
    }

    std::optional<float> get(const QByteArray& deviceId, Control control,
                             unsigned element) const override
    {
        return getData<Float32>(deviceId, addressFor(control, element));
    }

    bool set(const QByteArray& deviceId, Control control, unsigned element, float value) override
    {
        const AudioObjectID device = deviceForUid(deviceId);
        const AudioObjectPropertyAddress address = addressFor(control, element);
        const Float32 data = value;
        return device != kAudioObjectUnknown
            && AudioObjectSetPropertyData(device, &address, 0, nullptr, sizeof(data), &data)
                == noErr;
    }

    std::optional<std::pair<float, float>> decibelRange(const QByteArray& deviceId,
                                                        unsigned element) const override
    {
        const auto range = getData<AudioValueRange>(
            deviceId, {kAudioDevicePropertyVolumeRangeDecibels, kAudioObjectPropertyScopeInput,
                       element});
        if (!range) {
            return std::nullopt;
        }
        return std::pair{static_cast<float>(range->mMinimum), static_cast<float>(range->mMaximum)};
    }

private:
    static AudioObjectPropertyAddress addressFor(Control control, unsigned element)
    {
        return {control == Control::Scalar ? kAudioDevicePropertyVolumeScalar
                                           : kAudioDevicePropertyVolumeDecibels,
                kAudioObjectPropertyScopeInput, element};
    }

    template <typename T>
    static std::optional<T> getData(const QByteArray& deviceId,
                                    const AudioObjectPropertyAddress& address)
    {
        const AudioObjectID device = deviceForUid(deviceId);
        if (device == kAudioObjectUnknown || !AudioObjectHasProperty(device, &address)) {
            return std::nullopt;
        }
        T value{};
        UInt32 size = sizeof(value);
        if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &value) != noErr
            || size != sizeof(value)) {
            return std::nullopt;
        }
        return value;
    }
};

#endif // Q_OS_MACOS

} // namespace

OsInputVolume::OsInputVolume(std::unique_ptr<InputVolumeProperties> properties)
    : m_properties(std::move(properties))
{
}

std::unique_ptr<OsInputVolume> OsInputVolume::createForPlatform()
{
#ifdef Q_OS_MACOS
    return std::make_unique<OsInputVolume>(std::make_unique<CoreAudioInputVolume>());
#else
    return std::make_unique<OsInputVolume>(nullptr);
#endif
}

// First and last element that carries the control: the device as a whole when
// it has one, otherwise its channels. An empty range has first > last.
std::pair<unsigned, unsigned> OsInputVolume::elements(const QByteArray& deviceId,
                                                      Control control) const
{
    if (m_properties->has(deviceId, control, 0)) {
        return {0, 0};
    }
    unsigned first = 1;
    while (first <= 2 && !m_properties->has(deviceId, control, first)) {
        ++first;
    }
    const unsigned last = m_properties->has(deviceId, control, 2) ? 2 : 1;
    return {first, last};
}

bool OsInputVolume::settable(const QByteArray& deviceId, Control control) const
{
    const auto [first, last] = elements(deviceId, control);
    if (first > last) {
        return false;
    }
    for (unsigned element = first; element <= last; ++element) {
        if (!m_properties->settable(deviceId, control, element)) {
            return false;
        }
    }
    return true;
}

OsInputVolumeReading OsInputVolume::read(const QByteArray& deviceId) const
{
    OsInputVolumeReading reading;
    if (!m_properties || deviceId.isEmpty()) {
        return reading;
    }
    const auto value = [&](Control control) -> std::optional<float> {
        const auto [first, last] = elements(deviceId, control);
        // Channels can differ; the lowest is the one that needs raising.
        std::optional<float> lowest;
        for (unsigned element = first; element <= last; ++element) {
            const std::optional<float> current = m_properties->get(deviceId, control, element);
            if (current && (!lowest || *current < *lowest)) {
                lowest = current;
            }
        }
        return lowest;
    };
    reading.scalar = value(Control::Scalar);
    reading.decibels = value(Control::Decibels);
    if (reading.decibels) {
        const unsigned element = elements(deviceId, Control::Decibels).first;
        if (const auto range = m_properties->decibelRange(deviceId, element)) {
            reading.minDecibels = range->first;
            reading.maxDecibels = range->second;
        }
    }
    reading.scalarSettable = reading.scalar && settable(deviceId, Control::Scalar);
    reading.decibelsSettable = reading.decibels && settable(deviceId, Control::Decibels);
    return reading;
}

InputLevelApplyResult OsInputVolume::apply(const QByteArray& deviceId,
                                           const InputLevelRaise& raise)
{
    constexpr float kSameLevelDb = 0.5f;
    if (!m_properties || deviceId.isEmpty()) {
        return InputLevelApplyResult::Unreadable;
    }
    const Control control = Control::Decibels;
    const auto [first, last] = elements(deviceId, control);
    if (first > last) {
        return InputLevelApplyResult::Unreadable;
    }
    if (!std::isfinite(raise.decibels) || !std::isfinite(raise.fromDecibels)) {
        return InputLevelApplyResult::Unreadable;
    }
    std::array<float, 3> before{};
    std::optional<float> lowest;
    for (unsigned element = first; element <= last; ++element) {
        const std::optional<float> current = m_properties->get(deviceId, control, element);
        const auto range = m_properties->decibelRange(deviceId, element);
        if (!current || !std::isfinite(*current) || !range
            || !std::isfinite(range->first) || !std::isfinite(range->second)
            || *current < range->first || *current > range->second
            || raise.decibels < range->first || raise.decibels > range->second
            || !m_properties->settable(deviceId, control, element)) {
            return InputLevelApplyResult::Unreadable;
        }
        before[element] = *current;
        if (!lowest || *current < *lowest) {
            lowest = current;
        }
    }
    // Read-back tolerance must not enlarge the operator's confirmed step.
    if (std::fabs(*lowest - raise.fromDecibels) >= kSameLevelDb
        || raise.decibels > *lowest + kLargestRaiseDb) {
        return InputLevelApplyResult::Changed;
    }
    for (unsigned element = first; element <= last; ++element) {
        if (before[element] >= raise.decibels) {
            continue;
        }
        if (!m_properties->set(deviceId, control, element, raise.decibels)) {
            return InputLevelApplyResult::Refused;
        }
    }
    for (unsigned element = first; element <= last; ++element) {
        const std::optional<float> now = m_properties->get(deviceId, control, element);
        if (!now || !std::isfinite(*now) || *now < raise.decibels - kSameLevelDb) {
            return InputLevelApplyResult::NotVerified;
        }
    }
    return InputLevelApplyResult::Applied;
}

} // namespace AetherSDR
