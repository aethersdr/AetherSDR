// The quiet-microphone notice is fed by AudioEngine::micCapturePeakMeasured.
// Capture also runs on receive (for the PC-mic meter), so the peak is measured
// only while we transmit, and the first window of an over starts at the key.
// Real engine through the friend seam; no capture device, socket or radio.
#include "TestSettingsProfile.h"
#include "core/AudioEngine.h"
#include "core/TxMicChannelNormalizer.h"

#include <QAudioDevice>
#include <QCoreApplication>

#include <cmath>
#include <cstdio>

namespace AetherSDR {

class AudioEngineMicCapturePeakTestAccess {
public:
    // One 25 ms stereo block at 48 kHz of two 1 kHz sines, right phaseDeg behind
    // left, through the real channel normalizer: two make one 50 ms window.
    static void block(AudioEngine& engine, float peak, double phaseDeg = 0.0,
                      TxMicChannelNormalizer::ChannelMode mode =
                          TxMicChannelNormalizer::ChannelMode::Average)
    {
        constexpr int kRate = 48000;
        constexpr int kFrames = 1200;
        constexpr double kPi = 3.14159265358979323846;
        QByteArray raw(kFrames * 2 * int(sizeof(float)), Qt::Uninitialized);
        auto* samples = reinterpret_cast<float*>(raw.data());
        for (int i = 0; i < kFrames; ++i) {
            const double w = 2.0 * kPi * 1000.0 * i / kRate;
            samples[i * 2] = float(peak * std::sin(w));
            samples[i * 2 + 1] = float(peak * std::sin(w - phaseDeg * kPi / 180.0));
        }
        TxMicChannelNormalizer::AutoState state;
        TxMicChannelNormalizer::Diagnostics d;
        const QByteArray canonical = TxMicChannelNormalizer::canonicalizeFloat32ToMonoStereo(
            raw, 2, kRate, mode, &state, &d);
        engine.accumulateMicCapturePeak(canonical, true, d);
    }

    static void captureFrom(AudioEngine& engine, const QByteArray& id)
    {
        engine.m_micCaptureDevice.id = id;
    }

    static void publish(AudioEngine& engine, const QAudioDevice& device)
    {
        engine.publishMicCaptureDevice(device);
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
                     [&windows](float peakDbfs, int durationMs, TxAudioSource,
                                const QByteArray&, const QString&, quint64) {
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

    // The transmitted mono, not the louder raw channel: two -22 dBFS inputs.
    const float minus22 = std::pow(10.0f, -22.0f / 20.0f);
    windows.clear();
    Access::block(audio, minus22, 90.0);
    Access::block(audio, minus22, 90.0);
    check(windows.size() == 1 && std::fabs(windows.first().peakDbfs - (-25.01f)) < 0.1f,
          "inputs 90 degrees apart are measured as their -25 dBFS average");
    windows.clear();
    Access::block(audio, minus22, 180.0);
    Access::block(audio, minus22, 180.0);
    check(windows.size() == 1 && windows.first().peakDbfs < -100.0f,
          "inputs 180 degrees apart are measured as the silence they transmit");

    // A partial window ends with the transmission even without a block between.
    windows.clear();
    Access::block(audio, 0.5f);
    audio.setTransmitting(false);
    audio.setTransmitting(true);
    Access::block(audio, 0.01f);
    check(windows.isEmpty(), "an unkey and rekey with no block between starts a new window");
    Access::block(audio, 0.01f);
    check(windows.size() == 1 && std::fabs(windows.first().peakDbfs - (-40.0f)) < 0.1f,
          "the new window holds only audio after the rekey");

    audio.setTransmitting(false);

    QList<QByteArray> published;
    QObject::connect(&audio, &AudioEngine::micCaptureDeviceChanged,
                     [&audio, &published] { published << audio.micCaptureDevice().id; });
    Access::captureFrom(audio, "removed-mic");
    Access::publish(audio, QAudioDevice{});
    check(published == QList<QByteArray>{QByteArray()},
          "a capture stream on another device announces the new device");
    Access::publish(audio, QAudioDevice{});
    check(published.size() == 1, "a new stream on the same device announces nothing");
    Access::captureFrom(audio, "removed-mic");
    audio.setInputDevice(QAudioDevice{}, AudioDeviceSelection::Fallback);
    check(published.size() == 2 && published.last() != "removed-mic",
          "selecting another input device announces it once");

    std::printf("AudioEngine mic capture peak: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
