#include "core/OsInputVolume.h"

#include <QByteArray>

#include <cmath>
#include <cstdio>
#include <map>
#include <memory>

using namespace AetherSDR;

// The OS input level helper against an injected property backend: no audio
// device is opened and no system level is read or set.
namespace {

int failures = 0;

void check(const char* name, bool passed)
{
    std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
    if (!passed) {
        ++failures;
    }
}

using Control = InputVolumeProperties::Control;
const QByteArray kMic = "mic-uid";

struct FakeElement {
    std::optional<float> scalar;
    std::optional<float> decibels;
    bool scalarSettable{true};
    bool decibelsSettable{true};
    bool readFails{false};
};

struct FakeDevice {
    std::map<unsigned, FakeElement> elements;
    std::optional<std::pair<float, float>> range;
    int writes{0};
    bool ignoreWrites{false};
    bool secondRangeMissing{false};
};

class FakeProperties final : public InputVolumeProperties {
public:
    explicit FakeProperties(FakeDevice* device) : m_device(device) {}
    bool has(const QByteArray& id, Control control, unsigned element) const override
    {
        const auto it = m_device->elements.find(element);
        if (id != kMic || it == m_device->elements.end()) {
            return false;
        }
        return (control == Control::Scalar ? it->second.scalar : it->second.decibels).has_value();
    }
    bool settable(const QByteArray& id, Control control, unsigned element) const override
    {
        if (!has(id, control, element)) {
            return false;
        }
        const FakeElement& e = m_device->elements.at(element);
        return control == Control::Scalar ? e.scalarSettable : e.decibelsSettable;
    }
    std::optional<float> get(const QByteArray& id, Control control, unsigned element) const override
    {
        const auto it = m_device->elements.find(element);
        if (id != kMic || it == m_device->elements.end() || it->second.readFails) {
            return std::nullopt;
        }
        return control == Control::Scalar ? it->second.scalar : it->second.decibels;
    }
    bool set(const QByteArray& id, Control control, unsigned element, float value) override
    {
        if (!settable(id, control, element)) {
            return false;
        }
        ++m_device->writes;
        if (m_device->ignoreWrites) {
            return true;
        }
        FakeElement& e = m_device->elements[element];
        (control == Control::Scalar ? e.scalar : e.decibels) = value;
        return true;
    }
    std::optional<std::pair<float, float>> decibelRange(const QByteArray&, unsigned element) const override
    {
        if (element == 2 && m_device->secondRangeMissing) {
            return std::nullopt;
        }
        return m_device->range;
    }

private:
    FakeDevice* m_device;
};

OsInputVolume volumeFor(FakeDevice& device)
{
    return OsInputVolume(std::make_unique<FakeProperties>(&device));
}

bool near(std::optional<float> a, float b)
{
    return a && std::fabs(*a - b) < 0.01f;
}

// Scalar 0.2785 at 37 dB of 18..54: a square-law taper, not a linear one.
FakeDevice squareLawMic()
{
    FakeDevice device;
    device.elements[0] = {0.2785f, 37.0f};
    device.range = {18.0f, 54.0f};
    return device;
}

std::optional<MicPeakMeasurement> measuredAt(float peakDbfs)
{
    return MicPeakMeasurement{peakDbfs, kMic};
}

void testRead()
{
    FakeDevice device = squareLawMic();
    OsInputVolume volume = volumeFor(device);
    const OsInputVolumeReading reading = volume.read(kMic);
    check("scalar is the device's", near(reading.scalar, 0.2785f));
    check("dB is read, not computed from the scalar (linear would be 28)",
          near(reading.decibels, 37.0f));
    check("range is read", near(reading.minDecibels, 18.0f) && near(reading.maxDecibels, 54.0f));
    check("both are settable", reading.scalarSettable && reading.decibelsSettable);
    check("another device reads as nothing", !volume.read("other").readable());
    check("no device reads as nothing", !volume.read({}).readable());
    check("reading writes nothing", device.writes == 0);

    FakeDevice channels;
    channels.elements[1] = {0.5f, 30.0f};
    channels.elements[2] = {0.3f, 25.0f};
    const OsInputVolumeReading perChannel = volumeFor(channels).read(kMic);
    check("without a device control the lowest channel is read", near(perChannel.decibels, 25.0f));

    FakeDevice locked = squareLawMic();
    locked.elements[0].scalarSettable = false;
    locked.elements[0].decibelsSettable = false;
    const OsInputVolumeReading readOnly = volumeFor(locked).read(kMic);
    check("a locked level is readable and not settable",
          readOnly.readable() && !readOnly.scalarSettable && !readOnly.decibelsSettable);
}

void testApply()
{
    using Result = InputLevelApplyResult;
    FakeDevice device = squareLawMic();
    OsInputVolume volume = volumeFor(device);
    check("a dB step is written in dB",
          volume.apply(kMic, {48.0f, false, 37.0f}) == Result::Applied);
    check("the dB property holds it and the scalar was not written",
          near(device.elements[0].decibels, 48.0f) && near(device.elements[0].scalar, 0.2785f)
              && device.writes == 1);
    check("a lower target is never written",
          volume.apply(kMic, {40.0f, false, 48.0f}) == Result::Applied && device.writes == 1);

    FakeDevice channels;
    channels.range = {18.0f, 54.0f};
    channels.elements[1] = {0.5f, 30.0f};
    channels.elements[2] = {0.9f, 50.0f};
    volumeFor(channels).apply(kMic, {40.0f, false, 30.0f});
    check("each channel only goes up",
          near(channels.elements[1].decibels, 40.0f) && near(channels.elements[2].decibels, 50.0f));

    FakeDevice locked = squareLawMic();
    locked.elements[0].decibelsSettable = false;
    check("a locked control is refused",
          volumeFor(locked).apply(kMic, {48.0f, false, 37.0f}) == Result::Unreadable
              && locked.writes == 0);

    FakeDevice moved = squareLawMic();
    moved.elements[0].decibels = 18.0f;
    check("a level changed since the proposal is not written",
          volumeFor(moved).apply(kMic, {49.0f, false, 37.0f}) == Result::Changed
              && moved.writes == 0 && near(moved.elements[0].decibels, 18.0f));

    FakeDevice gone = squareLawMic();
    gone.elements[0].decibels.reset();
    check("an unreadable level is not written",
          volumeFor(gone).apply(kMic, {49.0f, false, 37.0f}) == Result::Unreadable
              && gone.writes == 0);

    FakeDevice oneGone;
    oneGone.range = {18.0f, 54.0f};
    oneGone.elements[1] = {0.5f, 37.0f};
    oneGone.elements[2] = {0.5f, 53.0f};
    oneGone.elements[2].readFails = true;
    check("an unreadable channel stops the write before the first channel",
          volumeFor(oneGone).apply(kMic, {49.0f, false, 37.0f}) == Result::Unreadable
              && oneGone.writes == 0);

    oneGone.elements[2].readFails = false;
    oneGone.elements[2].decibels = 38.0f;
    oneGone.secondRangeMissing = true;
    check("validate the second channel range before writing the first",
          volumeFor(oneGone).apply(kMic, {49.0f, false, 37.0f}) == Result::Unreadable
              && oneGone.writes == 0);

    FakeDevice drift = squareLawMic();
    drift.elements[0].decibels = 36.75f;
    check("a small decrease cannot turn a confirmed step into more than 12 dB",
          volumeFor(drift).apply(kMic, {49.0f, false, 37.0f}) == Result::Changed
              && drift.writes == 0);

    FakeDevice noRange = squareLawMic();
    noRange.range.reset();
    check("an unreadable range is not written",
          volumeFor(noRange).apply(kMic, {49.0f, false, 37.0f}) == Result::Unreadable
              && noRange.writes == 0);

    FakeDevice small = squareLawMic();
    check("a target above the device maximum is not written",
          volumeFor(small).apply(kMic, {60.0f, false, 37.0f}) == Result::Unreadable
              && small.writes == 0);
}

void testApplyVerifies()
{
    FakeDevice device = squareLawMic();
    device.ignoreWrites = true;
    check("a write that does not read back is not reported as done",
          volumeFor(device).apply(kMic, {49.0f, false, 37.0f})
              == InputLevelApplyResult::NotVerified);
}

void testUnsupported()
{
    OsInputVolume volume(nullptr);
    check("no backend is unsupported", !volume.supported());
    check("and reads nothing", !volume.read(kMic).readable());
    check("and writes nothing",
          volume.apply(kMic, {48.0f, false, 37.0f}) == InputLevelApplyResult::Unreadable);
    check("and proposes nothing",
          !proposeInputLevelRaise(volume.read(kMic), measuredAt(-38.0f), kMic));
}

void testProposal()
{
    FakeDevice device = squareLawMic();
    OsInputVolume volume = volumeFor(device);
    const OsInputVolumeReading reading = volume.read(kMic);

    auto raise = proposeInputLevelRaise(reading, measuredAt(-26.0f), kMic);
    check("a quiet over is raised 12 dB, in dB",
          raise && near(raise->decibels, 49.0f) && !raise->toMaximum);
    raise = proposeInputLevelRaise(reading, measuredAt(-45.0f), kMic);
    check("a very quiet peak also gets 12 dB, not 33",
          raise && near(raise->decibels, 49.0f) && !raise->toMaximum);
    raise = proposeInputLevelRaise(reading, std::nullopt, kMic);
    check("before any over the step is also 12 dB",
          raise && near(raise->decibels, 49.0f) && !raise->toMaximum);

    device.elements[0] = {0.7f, 49.0f};
    raise = proposeInputLevelRaise(volume.read(kMic), measuredAt(-33.0f), kMic);
    check("a later quiet over proposes the rest, capped at the device maximum",
          raise && near(raise->decibels, 54.0f) && raise->toMaximum);
    device.elements[0] = {0.2785f, 37.0f};

    // The "I was not speaking" over: nothing to raise from.
    check("a silent over proposes nothing",
          !proposeInputLevelRaise(reading, measuredAt(-75.0f), kMic)
              && !proposeInputLevelRaise(reading, measuredAt(kNoSpeechPeakDbfs), kMic));
    check("a silent over of another device does not hold this one back",
          proposeInputLevelRaise(reading, MicPeakMeasurement{-75.0f, "other"}, kMic).has_value());

    // Every position of the square-law taper, measured or not: never more than 12 dB.
    bool capped = true;
    for (int percent = 1; percent < 100; ++percent) {
        const float scalar = percent / 100.0f;
        device.elements[0] = {scalar, 18.0f + 36.0f * std::sqrt(scalar)};
        const OsInputVolumeReading at = volume.read(kMic);
        for (const auto& measured : {measuredAt(-45.0f), std::optional<MicPeakMeasurement>{}}) {
            const auto step = proposeInputLevelRaise(at, measured, kMic);
            // Within 1 dB of the maximum there is no step to take.
            capped = capped
                && (step ? step->decibels - *at.decibels <= kLargestRaiseDb + 0.001f
                               && step->decibels <= 54.0f
                         : 54.0f - *at.decibels < kSmallestRaiseDb);
        }
    }
    check("no step from any level exceeds 12 dB", capped);
    device.elements[0] = {0.1f, 18.0f + 36.0f * std::sqrt(0.1f)};
    raise = proposeInputLevelRaise(volume.read(kMic), std::nullopt, kMic);
    check("from 10 % the step is 12 dB, not to a fixed 75 %",
          raise && near(raise->decibels, 18.0f + 36.0f * std::sqrt(0.1f) + 12.0f));

    // Without a settable dB control the taper is unknown, so no scalar step is offered.
    device.elements[0] = {0.1f, 29.38f};
    device.elements[0].decibelsSettable = false;
    check("a scalar-only level gets no step",
          !proposeInputLevelRaise(volume.read(kMic), std::nullopt, kMic));
    device.elements[0] = {0.1f, std::nullopt};
    check("a device without dB gets no step",
          !proposeInputLevelRaise(volume.read(kMic), std::nullopt, kMic));

    device.elements[0] = {1.0f, 54.0f};
    check("at the maximum there is nothing to raise",
          !proposeInputLevelRaise(volume.read(kMic), measuredAt(-38.0f), kMic)
              && !proposeInputLevelRaise(volume.read(kMic), std::nullopt, kMic));
}

} // namespace

int main()
{
    testRead();
    testApply();
    testApplyVerifies();
    testUnsupported();
    testProposal();
    return failures == 0 ? 0 : 1;
}
