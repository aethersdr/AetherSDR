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
#include "core/ClientCessb.h"
#include "core/ClientMbLimiter.h"
#include "core/ClientLeveler.h"
#include "core/ChannelStripPresets.h"
#include "core/ClientFinalLimiter.h"
#include "core/RNNoiseFilter.h"
#include "core/SettingsPaths.h"
#include "core/TxChainLayout.h"
#include "core/TxVoiceProcessor.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QStringList>
#include <QtTest>

#include <cmath>
#include <memory>

using namespace AetherSDR;
using Stage = AudioEngine::TxChainStage;

namespace AetherSDR {

class AudioEngineRatesTestAccess {
public:
    static TxVoiceProcessor& voiceProcessor(AudioEngine& engine)
    {
        return *engine.m_txVoiceProcessor;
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
    void aFreshInstallGetsTheLookaheadLimiterOn();
    void aSavedFinalLimiterIsKept();
    void aTxProfileCarriesTheLookahead();
    void cfcSettingsRoundTrip();
    void cfcSettingsRejectMalformedAndClampRanges();
    void levelerSettingsRoundTripAndClamp();
    void peakSettingsRoundTripAndClamp();
    void bypassRestoresThePeakControl();
    void mbLimiterSettingsRoundTripAndBypass();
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
                               Stage::Eq, Stage::Cfc, Stage::Leveler};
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
    const QVector<Stage> expected{Stage::Comp, Stage::Eq, Stage::Tube, Stage::Leveler,
                                  Stage::Cfc, Stage::Enh, Stage::Reverb};
    QCOMPARE(engine.txChainStages(), expected);
    QCOMPARE(stored(), QStringLiteral("Comp,Eq,Tube,Leveler,Cfc,Enh,Reverb"));
}

void TxChainSettingsTest::loadKeepsTheSavedOrderAndAppendsTheRest()
{
    // An order saved before the gate and de-esser were retired: they go, the
    // rest keep their order.
    AppSettings::instance().setValue(kKey, "Tube,Gate,Comp,DeEss");
    AudioEngine engine;
    engine.loadClientCompSettings();
    const QVector<Stage> expected{Stage::Tube, Stage::Comp, Stage::Eq,
                                  Stage::Leveler, Stage::Cfc, Stage::Enh, Stage::Reverb};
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
    const QVector<Stage> expected{Stage::Reverb, Stage::Eq, Stage::Tube,
                                  Stage::Leveler, Stage::Cfc, Stage::Comp, Stage::Enh};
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
    const QVector<Stage> expected{Stage::Tube, Stage::Eq, Stage::Leveler, Stage::Cfc,
                                  Stage::Comp, Stage::Enh, Stage::Reverb};
    QCOMPARE(engine.txChainStages(), expected);
    QCOMPARE(stored(), QStringLiteral("Tube,Eq,Leveler,Cfc,Comp,Enh,Reverb"));
}

void TxChainSettingsTest::freshInstallGetsTheCanonicalOrder()
{
    AppSettings::instance().remove(kKey);
    AppSettings::instance().remove("ClientCompTxChainOrder");
    AudioEngine engine;
    engine.loadClientCompSettings();
    // Tube leads: it is the mic preamp, and RN2 runs ahead of it.
    const QVector<Stage> expected{Stage::Tube, Stage::Eq, Stage::Leveler, Stage::Cfc,
                                  Stage::Comp, Stage::Enh, Stage::Reverb};
    QCOMPARE(engine.txChainStages(), expected);
}

// An upgrader whose saved order is the old default never chose it (it is
// saved on any profile load): it becomes today's, Tube first. The same five
// stages saved without retired names were chosen, and stay.
void TxChainSettingsTest::theOldDefaultBecomesTheNewDefault()
{
    const QVector<Stage> canonical{Stage::Tube, Stage::Eq, Stage::Leveler, Stage::Cfc,
                                   Stage::Comp, Stage::Enh, Stage::Reverb};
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
        const QVector<Stage> chosen{Stage::Eq, Stage::Comp, Stage::Tube,
                                    Stage::Enh, Stage::Reverb, Stage::Leveler, Stage::Cfc};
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
    QCOMPARE(cfc->postGainDb(), -ClientCfc::kMaxPostGainDb);
    QVERIFY(!cfc->isEnabled());  // "yes" is not a bool
    const std::vector<ClientCfc::Band> expected{{ClientCfc::kMinHz, ClientCfc::kMaxCompDb, -ClientCfc::kMaxEqDb},
                                                {ClientCfc::kMaxHz, 0.0f, ClientCfc::kMaxEqDb}};
    QVERIFY(cfc->bands() == expected);

    // Saved when 1024 was the minimum and the default: loads as 2048.
    AppSettings::instance().setValue("ClientCfcTx", QStringLiteral(R"({"fftSize":1024})"));
    AudioEngine older;
    QCOMPARE(older.clientCfcTx()->fftSize(), 2048);
}

void TxChainSettingsTest::levelerSettingsRoundTripAndClamp()
{
    {
        AudioEngine engine;
        ClientLeveler* lev = engine.clientLevelerTx();
        QVERIFY(lev);
        lev->setEnabled(true);
        lev->setMaxGainDb(12.0f);
        lev->setAttackMs(4.0f);
        lev->setDecayMs(250.0f);
        lev->setHangMs(800.0f);
        engine.saveClientLevelerSettings();
    }
    {
        AudioEngine reloaded;
        ClientLeveler* lev = reloaded.clientLevelerTx();
        QVERIFY(lev->isEnabled());
        QCOMPARE(lev->maxGainDb(), 12.0f);
        QCOMPARE(lev->attackMs(), 4.0f);
        QCOMPARE(lev->decayMs(), 250.0f);
        QCOMPARE(lev->hangMs(), 800.0f);
    }
    AppSettings::instance().setValue(
        "ClientLevelerTx",
        QStringLiteral(R"({"maxGainDb":99,"attackMs":0,"decayMs":"slow","hangMs":5,"enabled":false})"));
    AudioEngine clamped;
    ClientLeveler* lev = clamped.clientLevelerTx();
    QVERIFY(!lev->isEnabled());
    QCOMPARE(lev->maxGainDb(), ClientLeveler::kMaxGainDb);
    QCOMPARE(lev->attackMs(), ClientLeveler::kMinAttackMs);
    QCOMPARE(lev->decayMs(), ClientLeveler::kDefaultDecayMs);  // "slow" is not a number
    QCOMPARE(lev->hangMs(), 0.0f);
}

void TxChainSettingsTest::peakSettingsRoundTripAndClamp()
{
    {
        AudioEngine engine;
        ClientCessb* peak = engine.clientCessbTx();
        QVERIFY(peak);
        QVERIFY(!peak->isEnabled());  // ships off
        peak->setEnabled(true);
        peak->setClipDb(10.0f);
        peak->setOvershootControl(false);
        peak->setOutputDb(-4.0f);
        engine.saveClientCessbSettings();
    }
    {
        AudioEngine reloaded;
        ClientCessb* peak = reloaded.clientCessbTx();
        QVERIFY(peak->isEnabled());
        QCOMPARE(peak->clipDb(), 10.0f);
        QVERIFY(!peak->overshootControl());
        QCOMPARE(peak->outputDb(), -4.0f);
    }
    AppSettings::instance().setValue(
        "ClientCessbTx",
        QStringLiteral(R"({"enabled":false,"clipDb":-3,"cessb":"no","outputDb":-60})"));
    AudioEngine clamped;
    ClientCessb* peak = clamped.clientCessbTx();
    QVERIFY(!peak->isEnabled());
    QCOMPARE(peak->clipDb(), 0.0f);
    QVERIFY(peak->overshootControl());  // "no" is not a bool
    QCOMPARE(peak->outputDb(), ClientCessb::kMinOutputDb);
}

void TxChainSettingsTest::bypassRestoresThePeakControl()
{
    AudioEngine engine;
    ClientCessb* peak = engine.clientCessbTx();
    peak->setEnabled(true);
    engine.setTxBypassed(true);
    QVERIFY(!peak->isEnabled());
    engine.setTxBypassed(false);
    QVERIFY(peak->isEnabled());

    // Off before BYPASS stays off after it.
    peak->setEnabled(false);
    engine.setTxBypassed(true);
    engine.setTxBypassed(false);
    QVERIFY(!peak->isEnabled());
}

void TxChainSettingsTest::mbLimiterSettingsRoundTripAndBypass()
{
    {
        AudioEngine engine;
        ClientMbLimiter* mbl = engine.clientMbLimiterTx();
        QVERIFY(mbl);
        QVERIFY(!mbl->isEnabled());  // ships off
        mbl->setEnabled(true);
        mbl->setCrossoversHz(200.0f, 900.0f, 2800.0f);
        mbl->setThresholdDb(1, -10.0f);
        mbl->setReleaseMs(2, 400.0f);
        engine.saveClientMbLimiterSettings();
    }
    {
        AudioEngine reloaded;
        ClientMbLimiter* mbl = reloaded.clientMbLimiterTx();
        QVERIFY(mbl->isEnabled());
        QCOMPARE(mbl->crossoverHz(1), 900.0f);
        QCOMPARE(mbl->thresholdDb(1), -10.0f);
        QCOMPARE(mbl->releaseMs(2), 400.0f);

        reloaded.setTxBypassed(true);
        QVERIFY(!mbl->isEnabled());
        reloaded.setTxBypassed(false);
        QVERIFY(mbl->isEnabled());
    }
    AppSettings::instance().setValue(
        "ClientMbLimiterTx",
        QStringLiteral(R"({"enabled":false,"x1":5,"x2":"mid","bands":[{"thresholdDb":-90,"releaseMs":99999}]})"));
    AudioEngine clamped;
    ClientMbLimiter* mbl = clamped.clientMbLimiterTx();
    QVERIFY(!mbl->isEnabled());
    QCOMPARE(mbl->crossoverHz(0), ClientMbLimiter::kMinCrossoverHz[0]);
    QCOMPARE(mbl->thresholdDb(0), ClientMbLimiter::kMinThresholdDb);
    QCOMPARE(mbl->releaseMs(0), ClientMbLimiter::kMaxReleaseMs);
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
