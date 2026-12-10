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
};

struct FakeDevice {
    std::map<unsigned, FakeElement> elements;
    std::optional<std::pair<float, float>> range;
    int writes{0};
};

class FakeProperties final : public InputVolumeProperties {
public:
    explicit FakeProperties(FakeDevice* device) : m_device(device) {}
    bool has(const QByteArray& id, Control control, unsigned element) const override
    {
        return get(id, control, element).has_value();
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
        if (id != kMic || it == m_device->elements.end()) {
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
        FakeElement& e = m_device->elements[element];
        (control == Control::Scalar ? e.scalar : e.decibels) = value;
        return true;
    }
    std::optional<std::pair<float, float>> decibelRange(const QByteArray&, unsigned) const override
    {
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

std::optional<MicPeakMeasurement> measuredAt(float peakDbfs, float inputDecibels)
{
    return MicPeakMeasurement{peakDbfs, inputDecibels, kMic};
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
    FakeDevice device = squareLawMic();
    OsInputVolume volume = volumeFor(device);
    check("a dB step is written in dB",
          volume.apply(kMic, {InputLevelRaise::Unit::Decibels, 48.0f, false}));
    check("the dB property holds it and the scalar was not written",
          near(device.elements[0].decibels, 48.0f) && near(device.elements[0].scalar, 0.2785f)
              && device.writes == 1);
    volume.apply(kMic, {InputLevelRaise::Unit::Decibels, 40.0f, false});
    check("a lower target is never written", device.writes == 1);

    FakeDevice channels;
    channels.elements[1] = {0.5f, 30.0f};
    channels.elements[2] = {0.9f, 50.0f};
    volumeFor(channels).apply(kMic, {InputLevelRaise::Unit::Decibels, 40.0f, false});
    check("each channel only goes up",
          near(channels.elements[1].decibels, 40.0f) && near(channels.elements[2].decibels, 50.0f));

    FakeDevice locked = squareLawMic();
    locked.elements[0].decibelsSettable = false;
    check("a locked control is refused",
          !volumeFor(locked).apply(kMic, {InputLevelRaise::Unit::Decibels, 48.0f, false})
              && locked.writes == 0);
}

void testUnsupported()
{
    OsInputVolume volume(nullptr);
    check("no backend is unsupported", !volume.supported());
    check("and reads nothing", !volume.read(kMic).readable());
    check("and writes nothing", !volume.apply(kMic, {InputLevelRaise::Unit::Scalar, 0.75f, false}));
    check("and proposes nothing",
          !proposeInputLevelRaise(volume.read(kMic), measuredAt(-38.0f, 37.0f), kMic));
}

void testProposal()
{
    FakeDevice device = squareLawMic();
    OsInputVolume volume = volumeFor(device);
    const OsInputVolumeReading reading = volume.read(kMic);

    auto raise = proposeInputLevelRaise(reading, measuredAt(-24.0f, 37.0f), kMic);
    check("a measured peak is raised to -12 dBFS, in dB",
          raise && raise->unit == InputLevelRaise::Unit::Decibels && near(raise->value, 49.0f)
              && !raise->toMaximum);
    raise = proposeInputLevelRaise(reading, measuredAt(-26.0f, 37.0f), kMic);
    check("one step is at most 12 dB",
          raise && raise->unit == InputLevelRaise::Unit::Decibels && near(raise->value, 49.0f)
              && !raise->toMaximum);
    raise = proposeInputLevelRaise(reading, measuredAt(-45.0f, 37.0f), kMic);
    check("a very quiet peak also gets 12 dB, not 33",
          raise && near(raise->value, 49.0f) && !raise->toMaximum);

    device.elements[0] = {0.7f, 49.0f};
    raise = proposeInputLevelRaise(volume.read(kMic), measuredAt(-33.0f, 49.0f), kMic);
    check("a later quiet over proposes the rest, capped at the device maximum",
          raise && near(raise->value, 54.0f) && raise->toMaximum);
    device.elements[0] = {0.2785f, 37.0f};

    raise = proposeInputLevelRaise(reading, std::nullopt, kMic);
    check("without a measurement the step is 75 %",
          raise && raise->unit == InputLevelRaise::Unit::Scalar && near(raise->value, 0.75f));
    raise = proposeInputLevelRaise(reading, measuredAt(-75.0f, 37.0f), kMic);
    check("a silent capture is no measurement",
          raise && raise->unit == InputLevelRaise::Unit::Scalar);
    raise = proposeInputLevelRaise(reading, measuredAt(-26.0f, 30.0f), kMic);
    check("a level changed since the measurement voids it",
          raise && raise->unit == InputLevelRaise::Unit::Scalar);
    raise = proposeInputLevelRaise(
        reading, MicPeakMeasurement{-26.0f, 37.0f, "other"}, kMic);
    check("a measurement of another device is not used",
          raise && raise->unit == InputLevelRaise::Unit::Scalar);

    device.elements[0] = {1.0f, 54.0f};
    check("at the maximum there is nothing to raise",
          !proposeInputLevelRaise(volume.read(kMic), measuredAt(-38.0f, 54.0f), kMic)
              && !proposeInputLevelRaise(volume.read(kMic), std::nullopt, kMic));
    device.elements[0] = {0.8f, std::nullopt};
    check("75 % never lowers a higher level",
          !proposeInputLevelRaise(volume.read(kMic), std::nullopt, kMic));
}

} // namespace

int main()
{
    testRead();
    testApply();
    testUnsupported();
    testProposal();
    return failures == 0 ? 0 : 1;
}
