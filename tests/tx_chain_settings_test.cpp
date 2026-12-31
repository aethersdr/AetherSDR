// The TX chain order between AudioEngine, the audio thread and the settings
// file: the audio thread gets the 4-bit layout, what is persisted is exactly
// what it runs, a stored list or a preset keeps its order and gains the
// canonical stages it lacks, and a repeated name in a hand-edited file or an
// imported preset is dropped rather than packed. AetherTX's gate and de-esser
// are retired: a saved order that names them loads without them, an operator
// who had the gate on gets RN2 instead, once, and both stages' keys go.
// The final limiter: one object under ClientFinalLimiterTx; a fresh install
// gets it on at -0.5 dB with 1.5 ms of look-ahead, the legacy flat keys are
// folded into the object once and removed with their values kept, and a TX
// profile carries the look-ahead. Isolated settings, no audio device, no radio.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientCfc.h"
#include "core/ChannelStripPresets.h"
#include "core/ClientClarity.h"
#include "core/ClientComp.h"
#include "core/ClientFinalLimiter.h"
#include "core/ClientMultiband.h"
#include "core/ClientQuindarTone.h"
#include "core/RNNoiseFilter.h"
#include "core/SettingsPaths.h"
#include "core/TxChainLayout.h"
#include "core/TxOffDelaySettings.h"
#include "core/TxProcessingPolicy.h"
#include "core/TxVoiceProcessor.h"

#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QStringList>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

using namespace AetherSDR;
using Stage = AudioEngine::TxChainStage;

namespace AetherSDR {

class AudioEngineRatesTestAccess {
public:
    static TxVoiceProcessor& voiceProcessor(AudioEngine& engine)
    {
        return *engine.m_txVoiceProcessor;
    }
    // Microphone audio through the real capture handler, no device involved.
    static void capture(AudioEngine& engine, QByteArray stereoFloat48k)
    {
        QBuffer device(&stereoFloat48k);
        device.open(QIODevice::ReadOnly);
        engine.m_hostModulation = true;
        engine.m_txInputRate = 48000;
        engine.m_txInputChannels = 2;
        engine.m_txInputFormat = QAudioFormat::Float;
        if (engine.m_txVoiceProcessor->inputRate() != 48000) {
            engine.m_txVoiceProcessor->prepare(48000, 480);  // as opening a device does
        }
        engine.m_micDevice = &device;
        engine.onTxAudioReady();
        engine.m_micDevice = nullptr;
    }
    // Lets the microphone through to the radio, as a FLEX's continuous stream.
    static void openTransport(AudioEngine& engine, const TxCoordinator::Context& context)
    {
        engine.m_microphoneContext = context;
        engine.m_hostMicrophoneContext = context;
    }
    static RNNoiseFilter* rn2Tx(AudioEngine& engine) { return engine.m_rn2Tx.get(); }
};

} // namespace AetherSDR

namespace {
constexpr auto kKey = "ClientCompTxChainStages";

QString stored()
{
    return AppSettings::instance().value(kKey, "").toString();
}

QByteArray stereoTone48k(int frames, double frequencyHz)
{
    QByteArray block(frames * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* samples = reinterpret_cast<float*>(block.data());
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int frame = 0; frame < frames; ++frame) {
        const float sample =
            0.25f * static_cast<float>(std::sin(kTwoPi * frequencyHz * frame / 48000.0));
        samples[frame * 2] = sample;
        samples[frame * 2 + 1] = sample;
    }
    return block;
}
}  // namespace

class TxChainSettingsTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
#ifndef Q_OS_MACOS  // its capture is pushed into a buffer, not read
    void theTailIsOnlyWhatTheStageHoldsNow();
    void theTailCoversTheCfcWhileItRuns();
    void theLastWordAirsInsideTheHoldAndNothingAfterIt_data();
    void theLastWordAirsInsideTheHoldAndNothingAfterIt();
    void aStageSwitchedAroundTheKeyBringsNothingBack();
    void nothingFromBeforeTheKeyGoesOut_data();
    void nothingFromBeforeTheKeyGoesOut();
    void aPressInsideTheHoldKeepsTheLastWord();
    void theKeyChangesNothingWithoutADelayOrWithVox();
    void theQuindarToneIsNotMuted();
#endif
    void theCeilingHoldsInTheRealAudio_data();
    void theCeilingHoldsInTheRealAudio();
    void theAudioThreadGetsTheNibbleLayout();
    void publishesVoiceControlsBeforeCapture();
    void rn2ReenableLeavesTheFilterToTheAudioThread();
    void persistsExactlyWhatRuns();
    void loadKeepsTheSavedOrderAndAppendsTheRest();
    void loadDropsRepeatedNames();
    void aPresetWithRepeatsCannotOverflowTheChain();
    void freshInstallGetsTheCanonicalOrder();
    void theOldDefaultBecomesTheNewDefault();
    void aGateThatWasOnBecomesRn2Once();
    void aGateThatWasOffLeavesRn2Alone();
    void aCompressorUsedWhileOffKeepsItsSoundOnce_data();
    void aCompressorUsedWhileOffKeepsItsSoundOnce();
    void anUntouchedCompressorStaysOff();
    void aFreshInstallGetsTheLookaheadLimiterOn();
    void aSavedFinalLimiterIsKept();
    void aTxProfileCarriesTheLookahead();
    void aetherVoiceIsOffOnAFreshInstall();
    void aetherVoiceSettingsRoundTrip();
    void bypassSwitchesAetherVoiceOffAndBack();
    void aetherVoiceWithoutItsDataStaysOutAndSaysWhy();
    void aTxProfileCarriesAetherVoice();
    void newStagesGoBehindTheEqualizer_data();
    void newStagesGoBehindTheEqualizer();
    void multibandSettingsRoundTripWithoutSolo();
    void soloNeverGoesOnTheAir();
    void cfcSettingsRoundTrip();
    void cfcSettingsRejectMalformedAndClampRanges();
};

void TxChainSettingsTest::initTestCase()
{
    const QString isolatedDir = qEnvironmentVariable("AETHER_SETTINGS_DIR");
    QVERIFY(!isolatedDir.isEmpty());
    QCOMPARE(SettingsPaths::configDir(), isolatedDir);
    QVERIFY(QStandardPaths::isTestModeEnabled());
}

// The word the audio thread loads, not the engine's own decode of it: an
// engine that packed bytes would round-trip through its own unpack and still
// hand TxVoiceProcessor an order it reads as one stage.
void TxChainSettingsTest::theAudioThreadGetsTheNibbleLayout()
{
    AudioEngine engine;
    const QVector<Stage> order{Stage::Reverb, Stage::Enh, Stage::Tube, Stage::Comp,
                               Stage::Eq, Stage::Cfc, Stage::Multiband};
    engine.setTxChainStages(order);
    uint64_t expected = 0;
    QVERIFY(TxChainLayout::pack(order, expected));
    QCOMPARE(engine.txChainPackedForTest(), expected);
}

void TxChainSettingsTest::publishesVoiceControlsBeforeCapture()
{
    AppSettings::instance().setValue(kKey, "Reverb,Eq,Tube,Comp,Enh");
    AudioEngine engine;
    TxVoiceProcessor& voice = AudioEngineRatesTestAccess::voiceProcessor(engine);
    QCOMPARE(TxChainLayout::slot<Stage>(voice.stageOrder(), 0), Stage::Reverb);

    engine.setTxChainStages({Stage::Comp, Stage::Tube});
    QCOMPARE(TxChainLayout::slot<Stage>(voice.stageOrder(), 0), Stage::Comp);
    engine.setPcMicGain(35);
    QCOMPARE(voice.micGain(), 0.35f);
    QCOMPARE(engine.pcMicGain(), 35);

    engine.setRn2TxEnabled(false);
    QVERIFY(voice.prepare(48000, 480));
    const int baselineLatency = voice.latencyFrames();
    engine.setRn2TxEnabled(true);
    QVERIFY(voice.rnnoiseEnabled());
    QCOMPARE(voice.latencyFrames(), baselineLatency + 480);

    QVERIFY(voice.prepare(48000, 480));
    voice.reset();
    QCOMPARE(TxChainLayout::slot<Stage>(voice.stageOrder(), 0), Stage::Comp);
    QCOMPARE(voice.micGain(), 0.35f);
    QVERIFY(voice.rnnoiseEnabled());
    engine.setRn2TxEnabled(false);
    QVERIFY(!voice.rnnoiseEnabled());
    QCOMPARE(voice.latencyFrames(), baselineLatency);
}

// The enable path asks the voice processor to clear RN2 instead of resetting
// the filter itself: after a quick off/on, a block that loaded the pointer
// before the disable may still be inside the filter. The next block clears it.
void TxChainSettingsTest::rn2ReenableLeavesTheFilterToTheAudioThread()
{
    const auto runBlock = [](TxVoiceProcessor& voice, const QByteArray& stereo) {
        QByteArray transport;
        return voice.processFloat48(reinterpret_cast<const float*>(stereo.constData()),
                                    480, transport);
    };
    AudioEngine engine;
    TxVoiceProcessor& voice = AudioEngineRatesTestAccess::voiceProcessor(engine);
    // No strip stages, so the post-strip measurement is exactly RN2's output.
    voice.setStageOrder(0);
    voice.setMeasurementCaptureEnabled(true);
    QVERIFY(voice.prepare(48000, 480));
    QVERIFY(!engine.rn2TxEnabled());
    engine.setRn2TxEnabled(true);
    RNNoiseFilter* filter = AudioEngineRatesTestAccess::rn2Tx(engine);
    QVERIFY(filter && filter->isValid());

    const auto twinFilter = [] {
        return std::make_unique<RNNoiseFilter>(RNNoiseFilter::OutputMode::ProcessedMono,
                                               RNNoiseFilter::RateDomain::Native48k);
    };
    auto twin = twinFilter();
    QByteArray out;
    QByteArray twinOut;
    QVERIFY(runBlock(voice, stereoTone48k(480, 1900.0)));
    twin->process48kStereo(stereoTone48k(480, 1900.0), twinOut);

    engine.setRn2TxEnabled(false);
    engine.setRn2TxEnabled(true);
    QCOMPARE(AudioEngineRatesTestAccess::rn2Tx(engine), filter);

    // The setter left the filter's history alone...
    filter->process48kStereo(stereoTone48k(480, 700.0), out);
    twin->process48kStereo(stereoTone48k(480, 700.0), twinOut);
    QVERIFY(!out.isEmpty());
    QCOMPARE(out, twinOut);

    // ...and the next block clears it before using it.
    auto fresh = twinFilter();
    QByteArray freshOut;
    QVERIFY(runBlock(voice, stereoTone48k(480, 1100.0)));
    fresh->process48kStereo(stereoTone48k(480, 1100.0), freshOut);
    QCOMPARE(voice.postChannelStripFloat48Stereo(), freshOut);
    engine.setRn2TxEnabled(false);
}

void TxChainSettingsTest::persistsExactlyWhatRuns()
{
    AudioEngine engine;
    // The retired gate and de-esser are dropped like repeats.
    engine.setTxChainStages({Stage::Comp, Stage::Gate, Stage::DeEss, Stage::Comp, Stage::Eq});
    const QVector<Stage> expected{Stage::Comp, Stage::Eq, Stage::Multiband, Stage::Cfc, Stage::Tube,
                                  Stage::Enh, Stage::Reverb};
    QCOMPARE(engine.txChainStages(), expected);
    QCOMPARE(stored(), QStringLiteral("Comp,Eq,Multiband,Cfc,Tube,Enh,Reverb"));
}

void TxChainSettingsTest::loadKeepsTheSavedOrderAndAppendsTheRest()
{
    // An order saved before the gate and de-esser were retired: they go, the
    // rest keep their order.
    AppSettings::instance().setValue(kKey, "Tube,Gate,Comp,DeEss");
    AudioEngine engine;
    engine.loadClientCompSettings();
    const QVector<Stage> expected{Stage::Tube, Stage::Comp, Stage::Eq, Stage::Multiband,
                                  Stage::Cfc, Stage::Enh, Stage::Reverb};
    QCOMPARE(engine.txChainStages(), expected);
}

void TxChainSettingsTest::loadDropsRepeatedNames()
{
    // Seventeen names: more than the packed order holds, all of them repeats
    // of stages that exist. They load as the seven stages, in first-seen order.
    QStringList names;
    for (int i = 0; i < 17; ++i) {
        names << (i % 2 ? QStringLiteral("Eq") : QStringLiteral("Reverb"));
    }
    AppSettings::instance().setValue(kKey, names.join(','));
    AudioEngine engine;
    engine.loadClientCompSettings();
    const QVector<Stage> expected{Stage::Reverb, Stage::Eq, Stage::Multiband, Stage::Cfc, Stage::Tube,
                                  Stage::Comp, Stage::Enh};
    QCOMPARE(engine.txChainStages(), expected);
}

void TxChainSettingsTest::aPresetWithRepeatsCannotOverflowTheChain()
{
    QJsonArray chain;
    for (int i = 0; i < 20; ++i) {
        chain.append(i % 2 ? QStringLiteral("Gate") : QStringLiteral("Tube"));
    }
    AudioEngine engine;
    ChannelStripPresets::applyTxJson(&engine, QJsonObject{{"chain", chain}});
    // A preset saved before a stage existed must not remove it: the repeats
    // go, and the canonical stages the preset lacks follow its order.
    const QVector<Stage> expected{Stage::Tube, Stage::Eq, Stage::Multiband, Stage::Cfc,
                                  Stage::Comp, Stage::Enh, Stage::Reverb};
    QCOMPARE(engine.txChainStages(), expected);
    QCOMPARE(stored(), QStringLiteral("Tube,Eq,Multiband,Cfc,Comp,Enh,Reverb"));
}

void TxChainSettingsTest::freshInstallGetsTheCanonicalOrder()
{
    AppSettings::instance().remove(kKey);
    AppSettings::instance().remove("ClientCompTxChainOrder");
    AudioEngine engine;
    engine.loadClientCompSettings();
    // Tube leads: it is the mic preamp, and RN2 runs ahead of it.
    const QVector<Stage> expected{Stage::Tube, Stage::Eq, Stage::Multiband, Stage::Cfc, Stage::Comp,
                                  Stage::Enh, Stage::Reverb};
    QCOMPARE(engine.txChainStages(), expected);
}

// An upgrader whose saved order is the old default never chose it (it is
// saved on any profile load): it becomes today's, Tube first. The same five
// stages saved without retired names were chosen, and stay.
void TxChainSettingsTest::theOldDefaultBecomesTheNewDefault()
{
    const QVector<Stage> canonical{Stage::Tube, Stage::Eq, Stage::Multiband, Stage::Cfc, Stage::Comp,
                                   Stage::Enh, Stage::Reverb};
    AppSettings::instance().setValue(kKey, "Gate,Eq,DeEss,Comp,Tube,Enh,Reverb");
    {
        AudioEngine engine;
        engine.loadClientCompSettings();
        QCOMPARE(engine.txChainStages(), canonical);
    }
    AppSettings::instance().setValue(kKey, "Eq,Comp,Tube,Enh,Reverb");
    {
        AudioEngine engine;
        engine.loadClientCompSettings();
        const QVector<Stage> chosen{Stage::Eq, Stage::Multiband, Stage::Cfc, Stage::Comp, Stage::Tube,
                                    Stage::Enh, Stage::Reverb};
        QCOMPARE(engine.txChainStages(), chosen);
    }
    // The two-option setting from before the chain was reorderable: Tube
    // leads either way.
    AppSettings::instance().remove(kKey);
    AppSettings::instance().setValue("ClientCompTxChainOrder", "1");
    {
        AudioEngine engine;
        engine.loadClientCompSettings();
        QCOMPARE(engine.txChainStages().first(), Stage::Tube);
    }
    AppSettings::instance().remove("ClientCompTxChainOrder");
}

// Across the store boundary: the seeded keys are committed first, and every
// check after the migration reloads the database, so a migration that only
// changed the in-memory cache would fail here.
void TxChainSettingsTest::aGateThatWasOnBecomesRn2Once()
{
    auto& s = AppSettings::instance();
    s.setValue("AetherialTubePreampTx", "{}");
    s.setValue("ClientGateTxEnabled", "True");
    s.setValue("ClientGateTxThresholdDb", "-38");
    s.setValue("ClientDeEssTxEnabled", "True");
    s.setValue("ClientDeEssTxAmountDb", "-9");
    s.save();
    {
        AudioEngine engine;
        QVERIFY(engine.rn2TxEnabled());
    }
    s.load();  // what is on disk, not the cache
    QVERIFY(!s.contains("ClientGateTxEnabled"));
    QVERIFY(!s.contains("ClientGateTxThresholdDb"));
    // The de-esser has no replacement; its keys just go.
    QVERIFY(!s.contains("ClientDeEssTxEnabled"));
    QVERIFY(!s.contains("ClientDeEssTxAmountDb"));
    QVERIFY(s.value("AetherialTubePreampTx").toString().contains(QStringLiteral("\"rn2\":true")));
    // RN2 was persisted, and with the keys gone the migration cannot run
    // again, so switching RN2 off sticks across a reload too.
    {
        AudioEngine engine;
        QVERIFY(engine.rn2TxEnabled());
        engine.setRn2TxEnabled(false);
    }
    s.save();
    s.load();
    AudioEngine engine;
    QVERIFY(!engine.rn2TxEnabled());
}

void TxChainSettingsTest::aGateThatWasOffLeavesRn2Alone()
{
    auto& s = AppSettings::instance();
    s.setValue("AetherialTubePreampTx", "{}");
    s.setValue("ClientGateTxEnabled", "False");
    s.setValue("ClientGateTxRatio", "3");
    s.save();
    {
        AudioEngine engine;
        QVERIFY(!engine.rn2TxEnabled());
    }
    s.load();
    QVERIFY(!s.contains("ClientGateTxEnabled"));
    QVERIFY(!s.contains("ClientGateTxRatio"));
    QVERIFY(!s.value("AetherialTubePreampTx").toString().contains(QStringLiteral("\"rn2\":true")));
}

namespace {
void saveComp(bool enabled, float drive, int phase, bool limiter, float ceiling)
{
    auto& s = AppSettings::instance();
    s.remove("ClientCompTx");  // as an older version left it
    s.remove("ClientCompTxVersion");
    s.setValue("ClientCompTxEnabled", enabled ? "True" : "False");
    s.setValue("ClientCompTxRatio", "4.5");
    s.setValue("ClientCompTxMakeupDb", "7");
    s.setValue("ClientCompTxThresholdDb", "-21");
    s.setValue("ClientCompTxDriveDb", QString::number(drive));
    s.setValue("ClientCompTxPhaseRotatorStages", QString::number(phase));
    s.setValue("ClientCompTxLimEnabled", limiter ? "True" : "False");
    s.setValue("ClientCompTxLimCeilingDb", QString::number(ceiling));
    s.save();
}
void clearComp()
{
    auto& s = AppSettings::instance();
    for (const char* key : {"Version", "Enabled", "Ratio", "MakeupDb", "ThresholdDb", "DriveDb",
                            "PhaseRotatorStages", "LimEnabled", "LimCeilingDb"}) {
        s.remove(QStringLiteral("ClientCompTx") + QLatin1String(key));
    }
    s.save();
}
}  // namespace

// Off used to leave Drive, Phase and the limiter running. Whoever used them
// that way gets the stage on at 1:1, once; what they do next is theirs.
void TxChainSettingsTest::aCompressorUsedWhileOffKeepsItsSoundOnce_data()
{
    QTest::addColumn<float>("drive");
    QTest::addColumn<int>("phase");
    QTest::addColumn<bool>("limiter");
    QTest::addColumn<float>("ceiling");
    QTest::newRow("Drive") << 7.5f << 0 << false << -1.0f;
    QTest::newRow("Phase") << 0.0f << 4 << true << -1.0f;
    QTest::newRow("the limiter's ceiling") << 0.0f << 0 << true << -6.0f;
}

void TxChainSettingsTest::aCompressorUsedWhileOffKeepsItsSoundOnce()
{
    QFETCH(float, drive);
    QFETCH(int, phase);
    QFETCH(bool, limiter);
    QFETCH(float, ceiling);
    saveComp(false, drive, phase, limiter, ceiling);
    QTest::ignoreMessage(QtInfoMsg, QRegularExpression("Compressor: off now includes.*ratio 4.5"));
    auto& s = AppSettings::instance();
    {
        AudioEngine engine;
        const ClientComp& c = *engine.clientCompTx();
        QVERIFY(c.isEnabled());
        QCOMPARE(c.ratio(), 1.0f);
        QCOMPARE(c.makeupDb(), drive);
        QCOMPARE(c.driveDb(), 0.0f);
        QCOMPARE(c.phaseRotatorStages(), phase);
        QCOMPARE(c.limiterEnabled(), limiter);
        QCOMPARE(c.limiterCeilingDb(), ceiling);
        QCOMPARE(c.thresholdDb(), -21.0f);
    }
    s.load();  // what is on disk, not the cache
    QCOMPARE(s.value("ClientCompTxEnabled").toString(), QStringLiteral("True"));
    // Switched off now, with Drive up: that is what the operator wants.
    {
        AudioEngine engine;
        engine.clientCompTx()->setEnabled(false);
        engine.clientCompTx()->setDriveDb(6.0f);
        engine.saveClientCompSettings();
    }
    s.save();
    s.load();
    AudioEngine engine;
    QVERIFY(!engine.clientCompTx()->isEnabled());
    QCOMPARE(engine.clientCompTx()->driveDb(), 6.0f);
    clearComp();
}

void TxChainSettingsTest::anUntouchedCompressorStaysOff()
{
    auto& s = AppSettings::instance();
    const auto staysAsItIs = [&s](bool enabled) {
        {
            AudioEngine engine;
            const ClientComp fresh;
            QCOMPARE(engine.clientCompTx()->isEnabled(), enabled);
            QCOMPARE(engine.clientCompTx()->limiterEnabled(), fresh.limiterEnabled());
        }
        s.load();
        QVERIFY(s.contains("ClientCompTx"));
    };
    // Marked by a test build, then switched off with Drive still up: stays off.
    saveComp(false, 6.0f, 2, true, -1.0f);
    s.setValue("ClientCompTxVersion", "2");
    s.save();
    {
        AudioEngine engine;
        QVERIFY(!engine.clientCompTx()->isEnabled());
        QCOMPARE(engine.clientCompTx()->ratio(), 4.5f);
    }
    s.remove("ClientCompTxVersion");
    // Never saved, and saved as shipped (another control writes the lot).
    clearComp();
    staysAsItIs(false);
    saveComp(false, 0.0f, 0, true, ClientComp{}.limiterCeilingDb());
    staysAsItIs(false);
    // On is on: its ratio, Drive and makeup are what is heard.
    saveComp(true, 6.0f, 4, true, -6.0f);
    staysAsItIs(true);
    AudioEngine engine;
    QCOMPARE(engine.clientCompTx()->ratio(), 4.5f);
    QCOMPARE(engine.clientCompTx()->driveDb(), 6.0f);
    QCOMPARE(engine.clientCompTx()->makeupDb(), 7.0f);
    clearComp();
}

namespace {
constexpr auto kFinalLimiterKey = "ClientFinalLimiterTx";
constexpr const char* kLegacyFinalLimiterKeys[] = {
    "ClientFinalLimiterTxEnabled", "ClientFinalLimiterTxCeilingDb",
    "ClientFinalLimiterTxOutputTrimDb", "ClientFinalLimiterTxDcBlock",
};

void clearFinalLimiterSettings()
{
    auto& s = AppSettings::instance();
    s.remove(kFinalLimiterKey);
    for (const char* key : kLegacyFinalLimiterKeys) {
        s.remove(key);
    }
    s.save();
}

QJsonObject storedFinalLimiter()
{
    return QJsonDocument::fromJson(
        AppSettings::instance().value(kFinalLimiterKey, "{}").toString().toUtf8()).object();
}
}  // namespace

void TxChainSettingsTest::aFreshInstallGetsTheLookaheadLimiterOn()
{
    clearFinalLimiterSettings();
    {
        AudioEngine engine;
        auto* lim = engine.clientFinalLimiterTx();
        QVERIFY(lim);
        QVERIFY(lim->isEnabled());
        QCOMPARE(lim->ceilingDb(), -0.5f);
        QCOMPARE(lim->lookaheadMs(), 1.5f);
        lim->setLookaheadMs(4.5f);
        engine.saveClientFinalLimiterSettings();
    }
    auto& s = AppSettings::instance();
    s.save();
    s.load();  // what is on disk, not the cache
    // One object, and no flat key written beside it.
    const QJsonObject o = storedFinalLimiter();
    QCOMPARE(o.value("lookaheadMs").toDouble(), 4.5);
    QCOMPARE(o.value("enabled").toBool(false), true);
    QCOMPARE(o.value("ceilingDb").toDouble(), -0.5);
    for (const char* key : kLegacyFinalLimiterKeys) {
        QVERIFY2(!s.contains(key), key);
    }
    AudioEngine reread;
    QCOMPARE(reread.clientFinalLimiterTx()->lookaheadMs(), 4.5f);
    clearFinalLimiterSettings();
}

// An installation that saved its limiter in the legacy flat keys (off, as
// #3004 shipped it) keeps every value; the keys fold into the object once and
// go, and the look-ahead, which had no flat key, takes its default.
void TxChainSettingsTest::aSavedFinalLimiterIsKept()
{
    clearFinalLimiterSettings();
    auto& s = AppSettings::instance();
    s.setValue("ClientFinalLimiterTxEnabled", "False");
    s.setValue("ClientFinalLimiterTxCeilingDb", "-1");
    s.setValue("ClientFinalLimiterTxOutputTrimDb", "2.5");
    s.setValue("ClientFinalLimiterTxDcBlock", "False");
    s.save();
    {
        AudioEngine engine;
        auto* lim = engine.clientFinalLimiterTx();
        QVERIFY(lim);
        QVERIFY(!lim->isEnabled());
        QCOMPARE(lim->ceilingDb(), -1.0f);
        QCOMPARE(lim->outputTrimDb(), 2.5f);
        QVERIFY(!lim->dcBlockEnabled());
        QCOMPARE(lim->lookaheadMs(), 1.5f);
    }
    s.load();
    for (const char* key : kLegacyFinalLimiterKeys) {
        QVERIFY2(!s.contains(key), key);
    }
    const QJsonObject o = storedFinalLimiter();
    QCOMPARE(o.value("enabled").toBool(true), false);
    QCOMPARE(o.value("ceilingDb").toDouble(), -1.0);
    // The migration ran once: the object alone reproduces the saved state,
    // and a legacy key that comes back (an older settings import) neither
    // overrides it nor stays.
    s.setValue("ClientFinalLimiterTxEnabled", "True");
    s.save();
    {
        AudioEngine reread;
        QVERIFY(!reread.clientFinalLimiterTx()->isEnabled());
        QCOMPARE(reread.clientFinalLimiterTx()->outputTrimDb(), 2.5f);
    }
    s.load();
    QVERIFY(!s.contains("ClientFinalLimiterTxEnabled"));
    clearFinalLimiterSettings();
}

void TxChainSettingsTest::aTxProfileCarriesTheLookahead()
{
    AudioEngine engine;
    auto* lim = engine.clientFinalLimiterTx();
    QVERIFY(lim);
    lim->setLookaheadMs(4.0f);
    const QJsonObject captured = ChannelStripPresets::captureTxJson(&engine);
    QCOMPARE(captured.value("finalLimiter").toObject().value("lookaheadMs").toDouble(), 4.0);

    lim->setLookaheadMs(0.5f);
    ChannelStripPresets::applyTxJson(&engine, captured);
    QCOMPARE(lim->lookaheadMs(), 4.0f);

    // An older profile without the key leaves the look-ahead alone.
    QJsonObject old = captured;
    QJsonObject fl = old.value("finalLimiter").toObject();
    fl.remove("lookaheadMs");
    old["finalLimiter"] = fl;
    lim->setLookaheadMs(2.0f);
    ChannelStripPresets::applyTxJson(&engine, old);
    QCOMPARE(lim->lookaheadMs(), 2.0f);
    clearFinalLimiterSettings();
}

namespace {
constexpr auto kClarityKey = "ClientClarityTx";
const QString kClarityFixture = QStringLiteral(CLARITY_FIXTURE_DIR "/small.bin");
}  // namespace

void TxChainSettingsTest::aetherVoiceIsOffOnAFreshInstall()
{
    AppSettings::instance().remove(kClarityKey);
    AudioEngine engine;
    QVERIFY(!engine.clientClarityTxEnabled());
    QCOMPARE(engine.clientClarityTxPercent(), 75);
    engine.setClientClarityTxEnabled(true);
    QCOMPARE(engine.clientClarityTxPercent(), 75);
    AppSettings::instance().remove(kClarityKey);
}

void TxChainSettingsTest::aetherVoiceSettingsRoundTrip()
{
    auto& s = AppSettings::instance();
    {
        AudioEngine engine;
        QSignalSpy changed(&engine, &AudioEngine::clientClarityStateChanged);
        engine.setClientClarityTxPercent(40);
        engine.setClientClarityTxEnabled(true);
        QCOMPARE(changed.count(), 2);
        engine.setClientClarityTxMode(AudioEngine::VoiceMode::Dx);
        QCOMPARE(changed.count(), 3);
        QCOMPARE(engine.clientClarityTxPercent(), 33);
        engine.setClientClarityTxMode(AudioEngine::VoiceMode::RagChew);
        QCOMPARE(engine.clientClarityTxPercent(), 20);
        engine.setClientClarityTxPercent(140);
        QCOMPARE(engine.clientClarityTxPercent(), 100);
        engine.setClientClarityTxPercent(15);
    }
    // One object under one key.
    const QJsonObject stored = QJsonDocument::fromJson(
        s.value(kClarityKey, "").toString().toUtf8()).object();
    QCOMPARE(stored, (QJsonObject{{"enabled", true}, {"mode", "ragchew"},
                                  {"amounts", QJsonObject{{"contest", 0.4}, {"dx", 0.33},
                                                          {"ragchew", 0.15}}}}));
    s.save();
    s.load();
    {
        AudioEngine reread;
        QVERIFY(reread.clientClarityTxEnabled());
        QCOMPARE(reread.clientClarityTxPercent(), 15);
        QCOMPARE(reread.clientClarityTxMode(), AudioEngine::VoiceMode::RagChew);
        reread.setClientClarityTxMode(AudioEngine::VoiceMode::Contest);
        QCOMPARE(reread.clientClarityTxPercent(), 40);
    }
    // From before there were modes.
    s.setValue(kClarityKey, "{\"enabled\":true,\"amount\":0.4}");
    {
        AudioEngine older;
        QVERIFY(older.clientClarityTxEnabled());
        QCOMPARE(older.clientClarityTxMode(), AudioEngine::VoiceMode::Contest);
        QCOMPARE(older.clientClarityTxPercent(), 40);
    }
    // A damaged entry means the defaults, not a stage that is on.
    s.setValue(kClarityKey, "{\"enabled\":\"yes\",\"amount\":\"loud\",\"mode\":7}");
    {
        AudioEngine damaged;
        QVERIFY(!damaged.clientClarityTxEnabled());
        QCOMPARE(damaged.clientClarityTxPercent(), 75);
        QCOMPARE(damaged.clientClarityTxMode(), AudioEngine::VoiceMode::Contest);
    }
    s.remove(kClarityKey);
}

void TxChainSettingsTest::bypassSwitchesAetherVoiceOffAndBack()
{
    AudioEngine engine;
    engine.setClientClarityTxEnabled(true);
    engine.setTxBypassed(true);
    QVERIFY(!engine.clientClarityTxEnabled());
    engine.setTxBypassed(false);
    QVERIFY(engine.clientClarityTxEnabled());

    engine.setClientClarityTxEnabled(false);
    engine.setTxBypassed(true);
    engine.setTxBypassed(false);
    QVERIFY(!engine.clientClarityTxEnabled());
    AppSettings::instance().remove(kClarityKey);
}

void TxChainSettingsTest::aetherVoiceWithoutItsDataStaysOutAndSaysWhy()
{
    using Data = AudioEngine::ClarityData;
    AudioEngine engine;
    TxVoiceProcessor& processor = AudioEngineRatesTestAccess::voiceProcessor(engine);
    QVERIFY(processor.prepare(48000, 480));
    const int plain = processor.latencyFrames();
    engine.setClientClarityTxEnabled(true);

    // This binary carries no app resources, as a broken package would not.
    QCOMPARE(engine.clientClarityTxData(), Data::Missing);
    QVERIFY(!engine.clientClarityTxRuns());
    QCOMPARE(processor.latencyFrames(), plain);
    // The operator's choice survives a build that cannot honor it.
    QVERIFY(engine.clientClarityTxEnabled());

    QFile good(kClarityFixture);
    QVERIFY(good.open(QIODevice::ReadOnly));
    QTemporaryDir dir;
    const QString cut = dir.filePath(QStringLiteral("cut.bin"));
    QFile bad(cut);
    QVERIFY(bad.open(QIODevice::WriteOnly));
    bad.write(good.readAll().chopped(100));
    bad.close();
    QCOMPARE(engine.loadClientClarityData(cut), Data::Unusable);
    QVERIFY(!engine.clientClarityTxRuns());
    QCOMPARE(processor.latencyFrames(), plain);

    // With its data it runs, and only in a voice mode.
    QCOMPARE(engine.loadClientClarityData(kClarityFixture), Data::Ready);
    QVERIFY(engine.clientClarityTxRuns());
    QVERIFY(processor.latencyFrames() > plain);
    QSignalSpy changed(&engine, &AudioEngine::clientClarityStateChanged);
    engine.setTxVoiceMode(false);
    QCOMPARE(changed.count(), 1);
    QVERIFY(!engine.clientClarityTxRuns());
    QCOMPARE(processor.latencyFrames(), plain);
    AppSettings::instance().remove(kClarityKey);
}

void TxChainSettingsTest::aTxProfileCarriesAetherVoice()
{
    AudioEngine engine;
    engine.setClientClarityTxEnabled(true);
    engine.setClientClarityTxPercent(30);
    const QJsonObject captured = ChannelStripPresets::captureTxJson(&engine);

    engine.setClientClarityTxEnabled(false);
    engine.setClientClarityTxPercent(90);
    ChannelStripPresets::applyTxJson(&engine, captured);
    QVERIFY(engine.clientClarityTxEnabled());
    QCOMPARE(engine.clientClarityTxPercent(), 30);
    // Loading it is also what the next start gets.
    QCOMPARE(QJsonDocument::fromJson(AppSettings::instance().value(kClarityKey, "")
                 .toString().toUtf8()).object().value("amounts").toObject()
                 .value("contest").toDouble(), 0.3);

    // A profile from before the stage leaves it alone.
    QJsonObject old = captured;
    old.remove("clarity");
    engine.setClientClarityTxMode(AudioEngine::VoiceMode::Dx);
    engine.setClientClarityTxPercent(60);
    ChannelStripPresets::applyTxJson(&engine, old);
    QVERIFY(engine.clientClarityTxEnabled());
    QCOMPARE(engine.clientClarityTxMode(), AudioEngine::VoiceMode::Dx);
    QCOMPARE(engine.clientClarityTxPercent(), 60);

    // On stays on, and off stays off.
    engine.setClientClarityTxEnabled(false);
    ChannelStripPresets::applyTxJson(&engine, old);
    QVERIFY(!engine.clientClarityTxEnabled());
    engine.setClientClarityTxEnabled(true);

    // So do values of the wrong type in an imported one.
    old["clarity"] = QJsonObject{{"enabled", "no"}, {"mode", 7}, {"amount", "loud"}};
    ChannelStripPresets::applyTxJson(&engine, old);
    QVERIFY(engine.clientClarityTxEnabled());
    QCOMPARE(engine.clientClarityTxMode(), AudioEngine::VoiceMode::Dx);
    QCOMPARE(engine.clientClarityTxPercent(), 60);
    // The mode comes with a profile that has one.
    ChannelStripPresets::applyTxJson(&engine, captured);
    QCOMPARE(engine.clientClarityTxMode(), AudioEngine::VoiceMode::Contest);
    AppSettings::instance().remove(kClarityKey);
}

#ifndef Q_OS_MACOS
void TxChainSettingsTest::theTailIsOnlyWhatTheStageHoldsNow()
{
    AudioEngine engine;
    QCOMPARE(engine.loadClientClarityData(QStringLiteral(CLARITY_FIXTURE_DIR "/small.bin")),
             AudioEngine::ClarityData::Ready);
    engine.setTxVoiceMode(true);
    engine.setTxAudioPassband(100, 2900);
    const auto capture = [&engine] {
        AudioEngineRatesTestAccess::capture(engine, stereoTone48k(480, 1000.0));
    };
    capture();
    QCOMPARE(engine.txVoiceTailMs(), 0);  // off
    engine.setClientClarityTxEnabled(true);
    capture();
    QCOMPARE(engine.txVoiceTailMs(), 60);  // 55.9 ms
    // Standing by: the mode, the filter, or the radio has the function.
    engine.setTxVoiceMode(false);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    engine.setTxVoiceMode(true);
    engine.setTxAudioPassband(100, 8000);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    engine.setTxAudioPassband(100, 2900);
    TxVoiceProcessor& processor = AudioEngineRatesTestAccess::voiceProcessor(engine);
    processor.setRadioHeldFunctions(0xFF);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    processor.setRadioHeldFunctions(0);
    QCOMPARE(engine.txVoiceTailMs(), 60);
    // The microphone is not what transmits.
    engine.setDaxTxMode(true);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    engine.setDaxTxMode(false);
    engine.setRadeMode(true);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    engine.setRadeMode(false);
    capture();
    QCOMPARE(engine.txVoiceTailMs(), 60);
    QTest::qWait(260);  // no capture any more
    QCOMPARE(engine.txVoiceTailMs(), 0);
}

void TxChainSettingsTest::theTailCoversTheCfcWhileItRuns()
{
    AudioEngine engine;
    QCOMPARE(engine.loadClientClarityData(QStringLiteral(CLARITY_FIXTURE_DIR "/small.bin")),
             AudioEngine::ClarityData::Ready);
    engine.setTxVoiceMode(true);
    engine.setTxAudioPassband(100, 2900);
    const auto capture = [&engine](int blocks = 1) {
        for (int i = 0; i < blocks; ++i) {
            AudioEngineRatesTestAccess::capture(engine, stereoTone48k(480, 1000.0));
        }
    };
    ClientCfc* cfc = engine.clientCfcTx();
    cfc->setEnabled(false);
    engine.setClientClarityTxEnabled(false);
    capture();
    QCOMPARE(engine.txVoiceTailMs(), 0);
    cfc->setEnabled(true);
    capture();
    QCOMPARE(engine.txVoiceTailMs(), 50);  // 2048: 42.7 ms
    engine.setClientClarityTxEnabled(true);
    capture();
    QCOMPARE(engine.txVoiceTailMs(), 100);  // with AetherVoice: 98.6 ms, rounded once
    // AetherVoice standing by leaves the CFC's part, and the other way round.
    engine.setTxAudioPassband(100, 8000);
    QCOMPARE(engine.txVoiceTailMs(), 50);
    engine.setTxAudioPassband(100, 2900);
    TxVoiceProcessor& processor = AudioEngineRatesTestAccess::voiceProcessor(engine);
    processor.setRadioHeldFunctions(1u << txIndex(TxVoiceFunction::Cfc));
    QCOMPARE(engine.txVoiceTailMs(), 60);
    processor.setRadioHeldFunctions(0);
    // The FFT size that really runs, up to the slowest.
    for (const auto& [size, tail] : {std::pair{4096, 150}, {8192, 230}, {16384, 400}}) {
        cfc->setFftSize(size);
        cfc->reset();
        capture();
        QCOMPARE(engine.txVoiceTailMs(), tail);
        QVERIFY(tail <= TxOffDelaySettings::kMaxVoiceTailMs);
    }
    engine.setClientClarityTxEnabled(false);
    QCOMPARE(engine.txVoiceTailMs(), 350);
    // While the next size fills, the longer delay counts, whichever it is.
    for (const int size : {2048, 16384}) {
        cfc->setFftSize(size);
        QCOMPARE(engine.txVoiceTailMs(), 350);
        capture(5);
        QCOMPARE(engine.txVoiceTailMs(), 350);
        capture(100);
        QCOMPARE(engine.txVoiceTailMs(), size == 2048 ? 50 : 350);
    }
    // The same scope as AetherVoice's.
    engine.setTxVoiceMode(false);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    engine.setTxVoiceMode(true);
    engine.setDaxTxMode(true);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    engine.setDaxTxMode(false);
    engine.setRadeMode(true);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    engine.setRadeMode(false);
    capture();
    QCOMPARE(engine.txVoiceTailMs(), 350);
    engine.setTxBypassed(true);
    QCOMPARE(engine.txVoiceTailMs(), 0);
    engine.setTxBypassed(false);
    QTest::qWait(260);  // no capture any more
    QCOMPARE(engine.txVoiceTailMs(), 0);
}

void TxChainSettingsTest::theLastWordAirsInsideTheHoldAndNothingAfterIt_data()
{
    QTest::addColumn<bool>("aetherVoice");
    QTest::addColumn<int>("fftSize");
    QTest::newRow("AetherVoice") << true << 0;
    QTest::newRow("CFC") << false << 2048;
    QTest::newRow("CFC, 4096") << false << 4096;
    QTest::newRow("both") << true << 2048;
}

void TxChainSettingsTest::theLastWordAirsInsideTheHoldAndNothingAfterIt()
{
    QFETCH(bool, aetherVoice);
    QFETCH(int, fftSize);
    AudioEngine engine;
    QCOMPARE(engine.loadClientClarityData(QStringLiteral(CLARITY_FIXTURE_DIR "/small.bin")),
             AudioEngine::ClarityData::Ready);
    engine.setTxVoiceMode(true);
    engine.clientCfcTx()->setEnabled(fftSize > 0);
    engine.clientCfcTx()->setFftSize(std::max(fftSize, 2048));
    // The whole delay, without gains: the defaults hold back a steady tone.
    engine.clientCfcTx()->setBands({{200.0f, 0.0f, 0.0f}, {4000.0f, 0.0f, 0.0f}});
    engine.clientCfcTx()->setPrecompDb(0.0f);
    engine.clientCfcTx()->setPostEqEnabled(false);
    engine.clientCfcTx()->setPostGainDb(0.0f);
    engine.clientCfcTx()->reset();
    engine.setClientClarityTxEnabled(aetherVoice);
    engine.setClientClarityTxPercent(0);  // the whole delay, without the test network's gains
    engine.setTransmitting(true);
    std::vector<float> sent;  // 24 kHz, what goes to the radio
    connect(&engine, &AudioEngine::txFinalMonitorPcmReady, &engine,
            [&sent](const QByteArray& pcm, TxAudioSource) {
        const auto* s = reinterpret_cast<const int16_t*>(pcm.constData());
        for (qsizetype i = 0; i < pcm.size() / 4; ++i) {
            sent.push_back(s[2 * i] / 32768.0f);
        }
    });
    const auto say = [&engine](double hz, int ms) {
        for (int i = 0; i < ms / 10; ++i) {
            AudioEngineRatesTestAccess::capture(engine, stereoTone48k(480, hz));
        }
    };
    // How much of a tone is in the last `ms` that were sent.
    const auto level = [&sent](double hz, int ms) {
        const std::size_t n = std::min(sent.size(), static_cast<std::size_t>(24 * ms));
        double re = 0.0;
        double im = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double w = 2.0 * 3.14159265358979 * hz * static_cast<double>(i) / 24000.0;
            re += sent[sent.size() - n + i] * std::cos(w);
            im += sent[sent.size() - n + i] * std::sin(w);
        }
        return 2.0 * std::hypot(re, im) / static_cast<double>(n);
    };
    say(1000.0, 1000);
    const double voice = level(1000.0, 40);
    QVERIFY(voice > 0.1);
    // Released: the operator goes on talking, on another note.
    const int tail = engine.txVoiceTailMs();
    engine.setTxMicHeld(true);
    say(1900.0, tail - 20);
    QVERIFY(level(1000.0, 30) > 0.8 * voice);  // the last word is still coming out
    say(1900.0, 20);
    QVERIFY(level(1900.0, tail) < 0.001 * voice);
    // Pressed again: live at once, after the pause that was in the audio.
    engine.setTxMicHeld(false);
    say(1900.0, 200);
    QVERIFY(level(1900.0, 40) > 0.1);
    // And a hold that runs on is silence.
    engine.setTxMicHeld(true);
    say(1000.0, 200);
    QVERIFY(level(1900.0, 40) < 0.001 * voice);
    QVERIFY(level(1000.0, 40) < 0.001 * voice);
}
#endif

#ifndef Q_OS_MACOS
// The strip runs on receive too, so a stage that holds audio back holds what was
// said before the key. The radio gets none of it; the operator's own taps do.
class KeyDownRig {
public:
    KeyDownRig()
    {
        AudioEngineRatesTestAccess::openTransport(
            engine, m_coordinator.mediaContext(m_coordinator.registerProducer(true)));
        QObject::connect(&engine, &AudioEngine::txTransportPcmReady, &engine,
                         [this](const QByteArray& pcm) { append(sent, pcm); });
        QObject::connect(&engine, &AudioEngine::txFinalMonitorPcmReady, &engine,
                         [this](const QByteArray& pcm) { append(monitor, pcm); });
    }
    void say(double hz, int ms, float level = 1.0f)
    {
        QByteArray block = stereoTone48k(480, hz);
        auto* s = reinterpret_cast<float*>(block.data());
        std::for_each(s, s + 960, [level](float& v) { v *= level; });
        for (int i = 0; i < ms / 10; ++i) {
            AudioEngineRatesTestAccess::capture(engine, block);
        }
    }
    void stages(bool aetherVoice, int cfcFftSize)
    {
        QCOMPARE(engine.loadClientClarityData(QStringLiteral(CLARITY_FIXTURE_DIR "/small.bin")),
                 AudioEngine::ClarityData::Ready);
        engine.setTxVoiceMode(true);
        engine.setTxAudioPassband(100, 2900);
        engine.setClientClarityTxEnabled(aetherVoice);
        engine.clientCfcTx()->setFftSize(std::max(cfcFftSize, 2048));
        engine.clientCfcTx()->setEnabled(cfcFftSize > 0);
    }
    void clear()
    {
        sent.clear();
        monitor.clear();
    }
    // How much of a tone is in `x`, from `fromMs` for `ms`, Hann-windowed.
    static double level(const std::vector<int16_t>& x, double hz, int fromMs, int ms)
    {
        const std::size_t from = static_cast<std::size_t>(24 * fromMs);
        const std::size_t n = static_cast<std::size_t>(24 * ms);
        double re = 0.0;
        double im = 0.0;
        for (std::size_t i = 0; i < n && from + i < x.size(); ++i) {
            const double w = 2.0 * 3.14159265358979 * static_cast<double>(i);
            const double v = x[from + i] / 32768.0 * (1.0 - std::cos(w / static_cast<double>(n)));
            re += v * std::cos(w * hz / 24000.0);
            im += v * std::sin(w * hz / 24000.0);
        }
        return 2.0 * std::hypot(re, im) / static_cast<double>(n);
    }

    AudioEngine engine;
    std::vector<int16_t> sent;     // 24 kHz, what goes to the radio
    std::vector<int16_t> monitor;  // the same moments on the operator's own taps

private:
    static void append(std::vector<int16_t>& to, const QByteArray& pcm)
    {
        const auto* s = reinterpret_cast<const int16_t*>(pcm.constData());
        for (qsizetype i = 0; i < pcm.size() / 4; ++i) {
            to.push_back(s[2 * i]);
        }
    }
    TxCoordinator m_coordinator{[](const auto&, auto) {}};
};

void TxChainSettingsTest::nothingFromBeforeTheKeyGoesOut_data()
{
    QTest::addColumn<bool>("aetherVoice");
    QTest::addColumn<int>("fftSize");
    QTest::newRow("AetherVoice") << true << 0;
    QTest::newRow("CFC") << false << 2048;
    QTest::newRow("CFC, 16384") << false << 16384;
    QTest::newRow("both") << true << 2048;
}

void TxChainSettingsTest::nothingFromBeforeTheKeyGoesOut()
{
    QFETCH(bool, aetherVoice);
    QFETCH(int, fftSize);
    // The same over after a silence, for comparison.
    KeyDownRig quiet;
    quiet.stages(aetherVoice, fftSize);
    quiet.say(1000.0, 1000, 0.0f);
    quiet.clear();
    quiet.engine.setTransmitting(true);
    KeyDownRig rig;
    rig.stages(aetherVoice, fftSize);
    rig.say(1000.0, 1000);
    const double before = KeyDownRig::level(rig.sent, 1000.0, 950, 40);
    QVERIFY(before > 0.01);
    rig.clear();
    rig.engine.setTransmitting(true);
    const int delay = AudioEngineRatesTestAccess::voiceProcessor(rig.engine).latencyFrames() / 2;
    const int delayMs = delay / 24;
    rig.say(1900.0, delayMs + 400);
    quiet.say(1900.0, delayMs + 400);
    // Silent for exactly the real delay, then the words after the key, at once and
    // from the first one on, and nothing of the ones before it.
    QVERIFY(std::all_of(rig.sent.begin(), rig.sent.begin() + delay, [](int16_t v) { return v == 0; }));
    QVERIFY(KeyDownRig::level(rig.sent, 1900.0, delayMs + 6, 10)
            > 0.8 * KeyDownRig::level(quiet.monitor, 1900.0, delayMs + 6, 10));
    QVERIFY(KeyDownRig::level(rig.sent, 1000.0, delayMs, 40) < 0.01 * before);
    // After the fade the radio gets what the operator's own taps get.
    QVERIFY(std::equal(rig.sent.begin() + delay + 122, rig.sent.end(), rig.monitor.begin() + delay + 122));

    // An over that ended a moment ago is before the key too.
    rig.engine.setTransmitting(false);
    rig.say(1000.0, 30);
    rig.clear();
    rig.engine.setTransmitting(true);
    rig.say(1900.0, delayMs + 100);
    QVERIFY(KeyDownRig::level(rig.sent, 1000.0, 0, delayMs + 40) < 0.01 * before);
}

// A new FFT size takes over only later, and AetherVoice fades in once it is full:
// both could then bring back audio from before the key.
void TxChainSettingsTest::aStageSwitchedAroundTheKeyBringsNothingBack()
{
    for (const int beforeKeyMs : {600, 400, 100, 20}) {
        for (const bool voice : {false, true}) {
            KeyDownRig rig;
            rig.stages(false, voice ? 0 : 2048);
            rig.say(1000.0, 1000);
            const double before = KeyDownRig::level(rig.sent, 1000.0, 950, 40);
            if (voice) {
                rig.engine.setClientClarityTxEnabled(true);
            } else {
                rig.engine.clientCfcTx()->setFftSize(16384);
            }
            rig.say(1000.0, voice ? beforeKeyMs / 10 : beforeKeyMs);
            rig.clear();
            rig.engine.setTransmitting(true);
            rig.say(0.0, 1500);
            // Without a delay yet, the filters after it ring as they always did.
            for (int at = 10; at < 1400; at += 20) {
                QVERIFY2(KeyDownRig::level(rig.sent, 1000.0, at, 40) < 0.01 * before,
                         qPrintable(QStringLiteral("%1 ms after the key, switched %2 ms before it")
                                        .arg(at).arg(beforeKeyMs)));
            }
        }
    }
    // Switched while on the air: the CFC off, on, longer and shorter.
    KeyDownRig rig;
    rig.stages(true, 16384);
    rig.say(1000.0, 1000);
    rig.clear();
    rig.engine.setTransmitting(true);
    rig.say(0.0, 30);
    rig.engine.clientCfcTx()->setFftSize(2048);
    rig.say(0.0, 30);
    rig.engine.clientCfcTx()->setEnabled(false);
    rig.say(0.0, 30);
    rig.engine.clientCfcTx()->setEnabled(true);
    rig.say(0.0, 800);
    for (int at = 0; at < 850; at += 20) {
        QVERIFY(KeyDownRig::level(rig.sent, 1000.0, at, 40) < 1e-4);
    }
}

// Pressed again while the hold still runs: the end of the last over goes out,
// and what was said between does not.
void TxChainSettingsTest::aPressInsideTheHoldKeepsTheLastWord()
{
    KeyDownRig rig;
    rig.stages(true, 0);
    rig.engine.setTransmitting(true);
    rig.say(1000.0, 1000);
    const double voice = KeyDownRig::level(rig.sent, 1000.0, 950, 40);
    rig.clear();
    rig.engine.setTxMicHeld(true);
    rig.say(1500.0, 20);
    rig.engine.setTxMicHeld(false);
    rig.say(1900.0, 300);
    QVERIFY(KeyDownRig::level(rig.sent, 1000.0, 5, 40) > 0.8 * voice);
    QVERIFY(KeyDownRig::level(rig.sent, 1500.0, 0, 120) < 0.01 * voice);
    QVERIFY(KeyDownRig::level(rig.sent, 1900.0, 100, 40) > 0.5 * voice);
}

// Without a stage that holds audio back, and when the voice itself keyed the
// radio, the radio gets the audio as it is, from the first sample on.
void TxChainSettingsTest::theKeyChangesNothingWithoutADelayOrWithVox()
{
    for (const bool vox : {false, true}) {
        KeyDownRig rig;
        rig.stages(vox, 0);
        rig.say(1000.0, 300);
        rig.clear();
        rig.engine.setTransmitting(true, vox);
        rig.say(1900.0, 200);
        QVERIFY(!rig.sent.empty());
        QVERIFY(rig.sent == rig.monitor);
        QVERIFY(KeyDownRig::level(rig.sent, 1000.0, 0, vox ? 40 : 4) > 0.05);
    }
}

// The Quindar tone opens the over, so it is heard although the voice is not yet.
void TxChainSettingsTest::theQuindarToneIsNotMuted()
{
    KeyDownRig rig;
    rig.stages(true, 0);
    ClientQuindarTone* quindar = rig.engine.clientQuindarTone();
    quindar->setEnabled(true);
    rig.say(1000.0, 500);
    const double before = KeyDownRig::level(rig.sent, 1000.0, 450, 40);
    rig.clear();
    quindar->startIntro();
    rig.engine.setTransmitting(true);
    rig.say(1900.0, 100);
    const double tone = KeyDownRig::level(rig.monitor, quindar->introFreqHz(), 10, 30);
    QVERIFY(tone > 0.01);
    QVERIFY(std::fabs(KeyDownRig::level(rig.sent, quindar->introFreqHz(), 10, 30) - tone) < 0.01 * tone);
    QVERIFY(KeyDownRig::level(rig.sent, 1000.0, 0, 40) < 0.01 * before);
    quindar->setEnabled(false);
}
#endif

// AM and FM modulate with the real waveform, not with SSB's envelope. The real
// audio is one part of the bounded envelope, so it cannot pass the ceiling
// either; the final limiter is off, so nothing else holds it.
void TxChainSettingsTest::theCeilingHoldsInTheRealAudio_data()
{
    QTest::addColumn<int>("filterHigh");
    QTest::newRow("FM, 2.9 kHz") << 2900;
    QTest::newRow("AM, 5 kHz") << 5000;
}

void TxChainSettingsTest::theCeilingHoldsInTheRealAudio()
{
    QFETCH(int, filterHigh);
    AudioEngine engine;
    QCOMPARE(engine.loadClientClarityData(kClarityFixture), AudioEngine::ClarityData::Ready);
    engine.clientFinalLimiterTx()->setEnabled(false);
    engine.setTxVoiceMode(true);
    engine.setTxAudioPassband(50, filterHigh);
    engine.setClientClarityTxEnabled(true);
    engine.setClientClarityTxPercent(100);
    TxVoiceProcessor& processor = AudioEngineRatesTestAccess::voiceProcessor(engine);
    QVERIFY(processor.prepare(48000, 480));
    // Speech-like: a 120 Hz buzz with a syllable rhythm, all harmonics in phase.
    float peak = 0.0f;
    float low = 0.0f;
    double energy = 0.0;
    std::size_t count = 0;
    for (int block = 0; block < 300; ++block) {
        QByteArray pcm(480 * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
        auto* s = reinterpret_cast<float*>(pcm.data());
        for (int i = 0; i < 480; ++i) {
            const double t = (block * 480 + i) / 48000.0;
            double v = 0.0;
            for (int h = 1; h <= 40; ++h) {
                v += std::cos(2.0 * 3.14159265358979 * 120.0 * h * t) / h;
            }
            const double syllable = 0.55 - 0.45 * std::cos(2.0 * 3.14159265358979 * 4.0 * t);
            s[2 * i] = s[2 * i + 1] = static_cast<float>(0.22 * v * syllable);
        }
        QVERIFY(processor.processCapturedFloat32(pcm));
        const auto* out = reinterpret_cast<const int16_t*>(pcm.constData());
        for (qsizetype i = 0; i < pcm.size() / 4; ++i) {
            const float x = out[2 * i] / 32768.0f;
            peak = std::max(peak, x);
            low = std::min(low, x);
            energy += static_cast<double>(x) * x;
            ++count;
        }
    }
    QVERIFY(processor.lastStripFacts().ran(TxVoiceFunction::Cessb));
    const double ceiling = std::pow(10.0, ClientClarity::kDefaultOutputDb / 20.0);
    qInfo("ceiling %.4f, peaks %.4f %.4f, rms %.1f dB", ceiling, peak, low,
          10.0 * std::log10(energy / static_cast<double>(count)));
    QVERIFY(peak > 0.7 * ceiling);
    QVERIFY(peak < 1.012 * ceiling && -low < 1.012 * ceiling);  // 0.1 dB, the rate converter's
}

// An order saved before Multiband and the CFC keeps itself, and gets both
// right behind its EQ.
void TxChainSettingsTest::newStagesGoBehindTheEqualizer_data()
{
    QTest::addColumn<QString>("saved");
    QTest::addColumn<QString>("live");
    QTest::newRow("the default") << "Tube,Eq,Comp,Enh,Reverb"
                                 << "Tube,Eq,Multiband,Cfc,Comp,Enh,Reverb";
    QTest::newRow("the operator's own") << "Reverb,Comp,Tube,Eq,Enh"
                                        << "Reverb,Comp,Tube,Eq,Multiband,Cfc,Enh";
    QTest::newRow("with the CFC already placed") << "Cfc,Tube,Eq,Comp,Enh,Reverb"
                                                 << "Cfc,Tube,Eq,Multiband,Comp,Enh,Reverb";
    QTest::newRow("with Multiband already placed") << "Tube,Eq,Comp,Multiband,Enh,Reverb"
                                                   << "Tube,Eq,Comp,Multiband,Cfc,Enh,Reverb";
    QTest::newRow("complete") << "Cfc,Enh,Reverb,Multiband,Comp,Eq,Tube"
                              << "Cfc,Enh,Reverb,Multiband,Comp,Eq,Tube";
}

void TxChainSettingsTest::newStagesGoBehindTheEqualizer()
{
    QFETCH(QString, saved);
    QFETCH(QString, live);
    AppSettings::instance().setValue(kKey, saved);
    AudioEngine engine;
    engine.loadClientCompSettings();
    const QVector<Stage> loaded = engine.txChainStages();
    engine.setTxChainStages(loaded);
    QCOMPARE(stored(), live);
    // A preset with that order gets the same.
    QJsonArray chain;
    for (const QString& name : saved.split(',')) {
        chain.append(name);
    }
    engine.setTxChainStages({});
    ChannelStripPresets::applyTxJson(&engine, QJsonObject{{"chain", chain}});
    QCOMPARE(stored(), live);
}

void TxChainSettingsTest::multibandSettingsRoundTripWithoutSolo()
{
    AppSettings::instance().remove("ClientMultibandTx");
    const ClientMultiband::Band band{-22.0f, 3.5f, 12.0f, 180.0f, 2.0f, true};
    QJsonObject profile;
    {
        AudioEngine engine;
        ClientMultiband* mb = engine.clientMultibandTx();
        QVERIFY(mb);
        QVERIFY(!mb->isEnabled());
        mb->setEnabled(true);
        mb->setAmountPercent(70.0f);
        mb->setOutputDb(-3.0f);
        mb->setCrossoverHz(2, 3200.0f);
        mb->setBand(1, band);
        mb->setSolo(1, true);
        engine.saveClientMultibandSettings();
        profile = ChannelStripPresets::captureTxJson(&engine);
    }
    const auto check = [&band](ClientMultiband* mb) {
        QVERIFY(mb->isEnabled());
        QCOMPARE(mb->amountPercent(), 70.0f);
        QCOMPARE(mb->outputDb(), -3.0f);
        QCOMPARE(mb->crossoverHz(2), 3200.0f);
        QVERIFY(mb->band(1) == band);
        QVERIFY(!mb->solo(1));
    };
    {
        AudioEngine restarted;
        check(restarted.clientMultibandTx());
    }
    QVERIFY(!QJsonDocument(profile).toJson().contains("solo"));
    AppSettings::instance().setValue("ClientMultibandTx", "{not json");
    AudioEngine engine;
    ClientMultiband* mb = engine.clientMultibandTx();
    QVERIFY(!mb->isEnabled());
    QVERIFY(mb->band(1) == ClientMultiband::defaultBand(1));
    mb->setSolo(3, true);
    ChannelStripPresets::applyTxJson(&engine, profile);
    check(mb);
    QVERIFY(!mb->solo(3));
    // A profile from before the stage leaves its settings alone, but ends a solo.
    profile.remove("multiband");
    mb->setAmountPercent(20.0f);
    mb->setSolo(0, true);
    ChannelStripPresets::applyTxJson(&engine, profile);
    QCOMPARE(mb->amountPercent(), 20.0f);
    QVERIFY(mb->isEnabled());
    QVERIFY(!mb->solo(0));
    AppSettings::instance().remove("ClientMultibandTx");
}

void TxChainSettingsTest::soloNeverGoesOnTheAir()
{
    AudioEngine engine;
    engine.setClientClarityTxEnabled(false);
    ClientMultiband* mb = engine.clientMultibandTx();
    mb->setEnabled(true);
    mb->setSolo(3, true);  // the tone is in another band
    const auto heard = [&] {
        for (int i = 0; i < 20; ++i) {
            AudioEngineRatesTestAccess::capture(engine, stereoTone48k(480, 1000.0));
        }
        MultibandLive live;
        if (!mb->readLive(live)) {
            return -1;
        }
        return live.soloHeard != 0 ? 1 : 0;
    };
    QCOMPARE(heard(), 1);
    engine.setTransmitting(true);
    QCOMPARE(heard(), 0);
    engine.setTransmitting(false);
    QCOMPARE(heard(), 1);
    // Keyed at the radio: ours, then another station's.
    engine.setRadioTransmitting(true, true);
    QCOMPARE(heard(), 0);
    engine.setRadioTransmitting(false, true);
    engine.setRadioTransmitting(true, false);
    QCOMPARE(heard(), 1);
    engine.setRadioTransmitting(false, false);
}

void TxChainSettingsTest::cfcSettingsRoundTrip()
{
    const std::vector<ClientCfc::Band> bands{{150.0f, 2.0f, -3.0f}, {900.0f, 8.0f, 1.5f},
                                             {2500.0f, 12.0f, 4.0f}};
    {
        AudioEngine engine;
        ClientCfc* cfc = engine.clientCfcTx();
        QVERIFY(cfc);
        cfc->setEnabled(true);
        cfc->setFftSize(4096);
        cfc->setPrecompDb(3.5f);
        cfc->setPostEqEnabled(true);
        cfc->setPostGainDb(-2.0f);
        cfc->setBands(bands);
        engine.saveClientCfcSettings();
    }
    AudioEngine reloaded;
    ClientCfc* cfc = reloaded.clientCfcTx();
    QVERIFY(cfc->isEnabled());
    QCOMPARE(cfc->fftSize(), 4096);
    QCOMPARE(cfc->precompDb(), 3.5f);
    QVERIFY(cfc->postEqEnabled());
    QCOMPARE(cfc->postGainDb(), -2.0f);
    QVERIFY(cfc->bands() == bands);
}

void TxChainSettingsTest::cfcSettingsRejectMalformedAndClampRanges()
{
    AppSettings::instance().setValue("ClientCfcTx", "{not json");
    {
        AudioEngine engine;
        QVERIFY(!engine.clientCfcTx()->isEnabled());
        QVERIFY(engine.clientCfcTx()->bands() == ClientCfc::defaultBands());
    }
    AppSettings::instance().setValue(
        "ClientCfcTx",
        QStringLiteral(R"({"fftSize":999999,"precompDb":80,"postGainDb":-80,"enabled":"yes",)"
                       R"("bands":[{"hz":1,"compDb":99,"eqDb":-99},{"hz":50000,"compDb":-5,"eqDb":99}]})"));
    AudioEngine engine;
    ClientCfc* cfc = engine.clientCfcTx();
    QCOMPARE(cfc->fftSize(), ClientCfc::kMaxFftSize);
    QCOMPARE(cfc->precompDb(), ClientCfc::kMaxPrecompDb);
    QCOMPARE(cfc->postGainDb(), ClientCfc::kMinPostGainDb);
    QVERIFY(!cfc->isEnabled());  // "yes" is not a bool
    const std::vector<ClientCfc::Band> expected{{ClientCfc::kMinHz, ClientCfc::kMaxCompDb, -ClientCfc::kMaxEqDb},
                                                {ClientCfc::kMaxHz, 0.0f, ClientCfc::kMaxEqDb}};
    QVERIFY(cfc->bands() == expected);

    // Saved when 1024 was the minimum and the default: loads as 2048.
    AppSettings::instance().setValue("ClientCfcTx", QStringLiteral(R"({"fftSize":1024})"));
    AudioEngine older;
    QCOMPARE(older.clientCfcTx()->fftSize(), 2048);

    // The ends of the narrower ranges before Pre-comp 36 and Post -40 dB.
    AppSettings::instance().setValue(
        "ClientCfcTx", QStringLiteral(R"({"precompDb":20,"postGainDb":-20,"postEq":false})"));
    AudioEngine narrower;
    QCOMPARE(narrower.clientCfcTx()->precompDb(), 20.0f);
    QCOMPARE(narrower.clientCfcTx()->postGainDb(), -20.0f);
    QVERIFY(!narrower.clientCfcTx()->postEqEnabled());
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("tx-chain-settings-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    // Open the isolated store, so save() commits and load() re-reads it.
    AppSettings::instance().load();
    TxChainSettingsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tx_chain_settings_test.moc"
