// The main RX's NNR runs WDSP's CW-trained slots (2/3) while setRxModeCw()
// says the audible main mix is all CW (AetherDspMixState::mainRxCw) and the
// voice slots (0/1) otherwise, as PowerSDR's NR5/NR6 do. The operator's Standard/Premium choice is what nnrModel() reports and
// what NnrSettings persists; the CW offset never leaks into either. A managed
// Kiwi source follows its own slice's CW flag, independent of the main RX.
//
// Socket-free: drives the real processMixedRxAudioData() against a QBuffer
// sink. No audio device, socket, radio transport, hardware or transmitter.
#include "TestSettingsProfile.h"
#include "core/AudioEngine.h"
#include "core/NnrFilter.h"
#include "core/NnrSettings.h"

#include <QBuffer>
#include <QByteArray>
#include <QCoreApplication>
#include <QString>
#include <QTimer>

#include <cstdio>
#include <mutex>

namespace AetherSDR {

// Same friend seam as nnr_model_publication_test, carrying only what this
// test needs.
class AudioEngineRatesTestAccess {
public:
    static void stopTimer(AudioEngine& engine) { engine.m_rxTimer->stop(); }

    static void attachMemoryOutput(AudioEngine& engine, QBuffer& output)
    {
        engine.m_audioDevice = &output;
        engine.setRxDeviceRate(24000);
    }

    static void detachMemoryOutput(AudioEngine& engine)
    {
        engine.m_audioDevice = nullptr;
    }

    static void waitInitialization(AudioEngine& engine)
    {
        engine.m_dspInitializationTasks.waitForFinished();
    }

    static int mainNnrAppliedSlot(AudioEngine& engine)
    {
        std::lock_guard<std::recursive_mutex> lock(engine.m_dspMutex);
        return engine.m_nnr ? engine.m_nnr->modelSlot() : -1;
    }

    static void processMainBlock(AudioEngine& engine, const QByteArray& pcm)
    {
        engine.processMixedRxAudioData(pcm, AudioEngine::RxDspSource::Main, nullptr);
    }

    // Brings up a managed Kiwi source's NNR, then runs one block through it
    // so its pending model request is applied. Returns its live slot.
    static int externalSourceSlot(AudioEngine& engine, const QString& id,
                                  const QByteArray& pcm)
    {
        {
            std::lock_guard<std::recursive_mutex> lock(engine.m_dspMutex);
            engine.externalKiwiSource(id, true)->enabled = true;
        }
        if (!engine.ensureExternalKiwiSourceDspState(id)) {
            return -1;
        }
        std::lock_guard<std::recursive_mutex> lock(engine.m_dspMutex);
        AudioEngine::ExternalRxAudioSourceState* source =
            engine.externalKiwiSource(id, false);
        if (!source || !source->nnr) {
            return -1;
        }
        source->nnr->process(pcm);
        return source->nnr->modelSlot();
    }
};

} // namespace AetherSDR

namespace {

int failures = 0;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

QByteArray stereoBlock(int frames)
{
    QByteArray pcm(frames * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* s = reinterpret_cast<float*>(pcm.data());
    for (int i = 0; i < frames; ++i) {
        const float v = 0.05f * static_cast<float>((i % 64) - 32) / 32.0f;
        s[2 * i] = v;
        s[2 * i + 1] = v;
    }
    return pcm;
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("nnr-cw-model-test"));
    QCoreApplication app(argc, argv);

    using Access = AetherSDR::AudioEngineRatesTestAccess;

    QBuffer sink;
    sink.open(QIODevice::ReadWrite);

    AetherSDR::AudioEngine engine;
    Access::stopTimer(engine);
    Access::attachMemoryOutput(engine, sink);

    const QByteArray block = stereoBlock(480);
    const auto pump = [&]() {
        for (int i = 0; i < 4; ++i) {
            Access::processMainBlock(engine, block);
        }
    };

    struct Case {
        bool cw;
        int choice;
        int slot;
        const char* applied;
        const char* reported;
    };
    const Case cases[] = {
        {false, 0, 0, "voice Standard runs slot 0", "voice Standard reports 0"},
        {false, 1, 1, "voice Premium runs slot 1", "voice Premium reports 1"},
        {true, 1, 3, "CW Premium runs slot 3", "CW Premium still reports 1"},
        {true, 0, 2, "CW Standard runs slot 2", "CW Standard still reports 0"},
        {false, 0, 0, "leaving CW returns to slot 0", "leaving CW reports 0"},
    };

    engine.setNnrModel(0);
    engine.setRxModeCw(false);
    engine.setNnrEnabled(true);
    Access::waitInitialization(engine);
    check(engine.nnrEnabled(), "NNR enables on the main RX path");

    for (const Case& c : cases) {
        engine.setRxModeCw(c.cw);
        engine.setNnrModel(c.choice);
        pump();
        check(Access::mainNnrAppliedSlot(engine) == c.slot, c.applied);
        check(engine.nnrAppliedSlot() == c.slot, c.applied);
        check(engine.nnrModel() == c.choice, c.reported);
        check(AetherSDR::NnrSettings::model() == c.choice,
              "the persisted choice never carries the CW offset");
    }

    // Off, the applied slot is the one the next enable will seed with, so it
    // still follows the CW flag.
    engine.setNnrEnabled(false);
    engine.setRxModeCw(true);
    check(engine.nnrAppliedSlot() == 2, "NNR off in CW reports the CW Standard slot");
    engine.setRxModeCw(false);
    check(engine.nnrAppliedSlot() == 0, "NNR off in voice reports the voice slot");
    engine.setRxModeCw(true);
    engine.setNnrEnabled(true);
    Access::waitInitialization(engine);
    pump();
    check(engine.nnrAppliedSlot() == 2, "NNR enabled in CW runs the CW Standard slot");
    // Disabling before a block applied a pending switch must not leave the
    // pre-switch slot behind.
    engine.setNnrModel(1);
    engine.setNnrEnabled(false);
    check(engine.nnrAppliedSlot() == 3,
          "disabling NNR with a switch pending reports the slot it was moving to");

    // A filter built while the slice is already in CW is seeded with the CW
    // slot, which it applies on its first block like any pending request.
    engine.setNnrEnabled(false);
    engine.setNnrModel(1);
    engine.setRxModeCw(true);
    engine.setNnrEnabled(true);
    Access::waitInitialization(engine);
    pump();
    check(Access::mainNnrAppliedSlot(engine) == 3,
          "an NNR enabled in CW is built on the CW Premium slot");
    check(engine.nnrModel() == 1, "and reports Premium");

    // A managed Kiwi source follows its own slice, not the main RX.
    const QString kiwi = QStringLiteral("cw-kiwi");
    check(Access::externalSourceSlot(engine, kiwi, block) == 1,
          "a Kiwi source on a voice slice stays on voice Premium while the main RX is in CW");
    engine.setKiwiSdrAudioSourceCwMode(kiwi, true);
    check(Access::externalSourceSlot(engine, kiwi, block) == 3,
          "its slice entering CW moves the Kiwi source to CW Premium");
    engine.setRxModeCw(false);
    pump();
    check(Access::mainNnrAppliedSlot(engine) == 1, "the main RX back in voice runs voice Premium");
    check(Access::externalSourceSlot(engine, kiwi, block) == 3,
          "while the Kiwi source on its CW slice stays on CW Premium");
    engine.setNnrModel(0);
    pump();
    check(Access::mainNnrAppliedSlot(engine) == 0, "Standard puts the voice main RX on slot 0");
    check(Access::externalSourceSlot(engine, kiwi, block) == 2,
          "and the CW Kiwi source on CW Standard");
    engine.setKiwiSdrAudioSourceCwMode(kiwi, false);
    check(Access::externalSourceSlot(engine, kiwi, block) == 0,
          "its slice leaving CW returns the Kiwi source to voice Standard");

    // A source whose slice is already CW gets the CW slot when its filter is
    // first installed.
    const QString kiwiCw = QStringLiteral("cw-kiwi-preset");
    engine.setKiwiSdrAudioSourceCwMode(kiwiCw, true);
    check(Access::externalSourceSlot(engine, kiwiCw, block) == 2,
          "a Kiwi source flagged CW before its NNR exists starts on CW Standard");

    Access::detachMemoryOutput(engine);
    engine.setNnrEnabled(false);

    if (failures == 0) {
        std::printf("nnr_cw_model_test: all checks passed\n");
    }
    return failures == 0 ? 0 : 1;
}
