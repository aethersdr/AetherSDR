// The quiet-microphone notice is fed by AudioEngine::micCapturePeakMeasured.
// Capture also runs on receive (for the PC-mic meter), so the peak is measured
// only while we transmit, and the first window of an over starts at the key.
// Real engine through the friend seam; no capture device, socket or radio.
#include "TestSettingsProfile.h"
#include "core/AudioEngine.h"
#include "core/TxMicChannelNormalizer.h"

#include <QCoreApplication>

#include <cmath>
#include <cstdio>

namespace AetherSDR {

class AudioEngineMicCapturePeakTestAccess {
public:
    // One 25 ms mono block at 48 kHz: two make one 50 ms window.
    static void block(AudioEngine& engine, float peak)
    {
        TxMicChannelNormalizer::Diagnostics d;
        d.leftPeak = peak;
        d.rightPeak = peak;
        d.inputChannels = 1;
        d.inputSampleRate = 48000;
        d.frames = 1200;
        engine.accumulateMicCapturePeak(d);
    }
};

} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int checks = 0;
int failures = 0;

void check(bool condition, const char* message)
{
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", message);
    } else {
        std::printf("PASS: %s\n", message);
    }
}

struct Window {
    float peakDbfs;
    int   durationMs;
};

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("audio-engine-mic-capture-peak"));
    QCoreApplication app(argc, argv);
    check(settings.isValid(), "isolated settings profile");

    AudioEngine audio;
    QList<Window> windows;
    QObject::connect(&audio, &AudioEngine::micCapturePeakMeasured,
                     [&windows](float peakDbfs, int durationMs, TxAudioSource) {
        windows << Window{peakDbfs, durationMs};
    });
    using Access = AudioEngineMicCapturePeakTestAccess;

    for (int i = 0; i < 40; ++i) {
        Access::block(audio, 0.5f);
    }
    check(windows.isEmpty(), "receiving emits no capture peak");

    // A loud half window just before the key must not reach the first window.
    Access::block(audio, 0.5f);
    audio.setTransmitting(true);
    Access::block(audio, 0.01f);
    check(windows.isEmpty(), "the first window starts at the key");
    Access::block(audio, 0.01f);
    check(windows.size() == 1 && windows.first().durationMs == 50
              && std::fabs(windows.first().peakDbfs - (-40.0f)) < 0.1f,
          "a full window while transmitting is measured, without the pre-key audio");

    // A half window left at unkey is dropped, not carried into the next over.
    windows.clear();
    Access::block(audio, 0.5f);
    audio.setTransmitting(false);
    for (int i = 0; i < 4; ++i) {
        Access::block(audio, 0.5f);
    }
    check(windows.isEmpty(), "nothing is emitted after the unkey");
    audio.setTransmitting(true);
    Access::block(audio, 0.01f);
    Access::block(audio, 0.01f);
    check(windows.size() == 1 && std::fabs(windows.first().peakDbfs - (-40.0f)) < 0.1f,
          "the next over starts with an empty window");

    audio.setTransmitting(false);
    std::printf("AudioEngine mic capture peak: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
