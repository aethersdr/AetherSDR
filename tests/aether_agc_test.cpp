// AetherAGC without a device or a radio: where the stage works around each
// noise reduction, and the hand-off with the radio's AGC.

#include "TestSettingsProfile.h"
#include "core/AetherAgcController.h"
#include "core/AetherAgcHandoff.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/SliceDelta.h"
#include "core/dsp/AetherAgcStage.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QBuffer>
#include <QSignalSpy>
#include <QTimer>
#include <QtTest>

#include <cmath>
#include <memory>
#include <random>
#include <vector>

namespace AetherSDR {
class AudioEngineRatesTestAccess {
public:
    static void open(AudioEngine& engine, QBuffer& output)
    {
        engine.m_rxTimer->stop();
        output.open(QIODevice::ReadWrite);
        engine.m_audioDevice = &output;
        engine.setRxDeviceRate(24000);
    }
    static void close(AudioEngine& engine) { engine.m_audioDevice = nullptr; }
    static void setTransmitting(AudioEngine& engine, bool on) { engine.m_radioTransmitting = on; }
    // One block through the receive path; what goes to the output.
    static QByteArray receive(AudioEngine& engine, const QByteArray& pcm, bool main = true)
    {
        QByteArray& out = main ? engine.m_rxOutputBuffer : engine.m_kiwiSdrOutputBuffer;
        out.clear();
        engine.processMixedRxAudioData(pcm, main ? AudioEngine::RxDspSource::Main
                                                 : AudioEngine::RxDspSource::KiwiSdr);
        return out;
    }
};
class RadioModelSliceLifecycleTestAccess {
public:
    static void identify(RadioModel& radio, const QString& serial) { radio.m_lastInfo.serial = serial; }
};
}  // namespace AetherSDR

using namespace AetherSDR;
using Place = AetherAgcStage::Place;

namespace {

constexpr int kRate = 24000;

std::vector<float> noise(double sec, double rmsDb, unsigned seed = 3)
{
    std::mt19937 random{seed};
    std::normal_distribution<float> normal(0.0f, std::pow(10.0f, float(rmsDb) / 20.0f));
    std::vector<float> x(static_cast<std::size_t>(sec * kRate) * 2);
    for (std::size_t i = 0; i < x.size(); i += 2) x[i] = x[i + 1] = normal(random);
    return x;
}

bool play(AetherAgcStage& stage, std::vector<float>& x, Place here = Place::AfterNr,
          NrMethod method = NrMethod::None, bool transmitting = false)
{
    bool worked = false;
    for (std::size_t i = 0; i + 256 <= x.size(); i += 256) {
        worked = stage.process(here, method, x.data() + i, 128, kRate, transmitting);
    }
    return worked;
}

AetherAgcHandoff::Conditions good()
{
    return {.connected = true, .pcAudio = true, .float32Audio = true, .radioAgcCanBeOff = true,
            .audibleSlices = 1, .otherReceiver = false, .sliceIsAudible = true};
}

// A radio without a socket, whose slices the test reports.
class QuietRadio final : public IRadioBackend {
public:
    RadioCapabilities caps;
    bool connected{true};
    RadioCapabilities capabilities() const override { return caps; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    bool isConnected() const override { return connected; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
    void report(int id, double mhz, const QString& agc, bool mute = false)
    {
        SliceDelta delta;
        delta.panId = QStringLiteral("receiver");
        delta.frequency = mhz;
        delta.mode = QStringLiteral("USB");
        delta.agcMode = agc;
        delta.audioGain = 50.0;
        delta.audioMute = mute;
        delta.inUse = true;
        emit sliceChanged(id, delta);
    }
};

struct Station {
    AudioEngine audio;
    RadioModel radio;
    QuietRadio* backend{nullptr};
    int activeId{0};
    static inline int s_radios{0};  // each its own settings
    std::unique_ptr<AetherAgcController> agc;
    Station()
    {
        auto owned = std::make_unique<QuietRadio>();
        backend = owned.get();
        backend->caps.clientAgc = RadioCapabilities::ClientAgc{};
        radio.setBackendForTest(std::move(owned), QStringLiteral("quiet"));
        RadioModelSliceLifecycleTestAccess::identify(radio, QStringLiteral("AGC-%1").arg(++s_radios));
        backend->report(0, 7.2, QStringLiteral("slow"));
        open();
    }
    void open()
    {
        agc = std::make_unique<AetherAgcController>(&audio, &radio);
        agc->setSliceSource([this] { return radio.slice(activeId); });
    }
    QString mode(int id = 0) { return radio.slice(id)->agcMode(); }
};

QByteArray bytes(const std::vector<float>& x)
{
    return {reinterpret_cast<const char*>(x.data()), qsizetype(x.size() * sizeof(float))};
}

double rmsDb(const QByteArray& pcm)
{
    const auto* x = reinterpret_cast<const float*>(pcm.constData());
    const auto n = pcm.size() / qsizetype(sizeof(float));
    double sum = 0.0;
    for (qsizetype i = 0; i < n; ++i) sum += double(x[i]) * x[i];
    return 10.0 * std::log10(sum / std::max<qsizetype>(n, 1) + 1e-30);
}

// The order things happened in: "+"/"-" for the engine, else the radio's mode.
struct Log {
    QStringList did;
    Log(AetherAgcHandoff& handoff, SliceModel& slice)
    {
        QObject::connect(&handoff, &AetherAgcHandoff::engineWanted, &handoff,
                         [this](bool on) { did << (on ? "+" : "-"); });
        QObject::connect(&slice, &SliceModel::agcModeChanged, &slice,
                         [this](const QString& mode) { did << mode; });
    }
};

}  // namespace

class AetherAgcTest : public QObject {
    Q_OBJECT

private slots:
    void itsPlaceFollowsTheMethod()
    {
        const AetherAgcStage stage;
        QCOMPARE(stage.place(NrMethod::None), Place::AfterNr);
        QCOMPARE(stage.place(NrMethod::Nr2), Place::AfterNr);
        for (const NrMethod m : {NrMethod::Nr4, NrMethod::Mnr, NrMethod::Dfnr, NrMethod::Rn2,
                                 NrMethod::Bnr, NrMethod::Nnr}) {
            QCOMPARE(stage.place(m), Place::BeforeNr);
        }
    }

    void itWorksOnceAtItsPlace()
    {
        AetherAgcStage stage;
        stage.setEnabled(true);
        auto x = noise(0.5, -60.0);
        const auto original = x;
        QVERIFY(!play(stage, x, Place::BeforeNr, NrMethod::Nr2));
        QVERIFY(x == original);
        QVERIFY(play(stage, x, Place::AfterNr, NrMethod::Nr2));
        QVERIFY(x != original);

        stage.setPlace(NrMethod::Nr2, Place::BeforeNr);  // the operator's choice
        auto y = original;
        QVERIFY(!play(stage, y, Place::AfterNr, NrMethod::Nr2));
        QVERIFY(y == original);
        QVERIFY(play(stage, y, Place::BeforeNr, NrMethod::Nr2));
        stage.setPlace(NrMethod::Nr2, std::nullopt);
        QCOMPARE(stage.place(NrMethod::Nr2), Place::AfterNr);
    }

    void offAndOnTransmitItLeavesTheAudioAlone()
    {
        AetherAgcStage stage;
        auto x = noise(0.5, -60.0);
        const auto original = x;
        QVERIFY(!play(stage, x));
        stage.setEnabled(true);
        QVERIFY(!play(stage, x, Place::AfterNr, NrMethod::None, true));
        QVERIFY(x == original);
    }

    void autoAgcSetsTheThresholdAndAHandLetsItGo()
    {
        AetherAgcStage stage;
        stage.setEnabled(true);
        stage.setAuto(true);
        auto x = noise(10.0, -70.0);
        play(stage, x);
        const double found = stage.thresholdDb();
        QVERIFY2(found > -56.0 && found < -46.0, qPrintable(QString::number(found)));

        auto loud = noise(20.0, -20.0);  // while transmitting
        play(stage, loud, Place::AfterNr, NrMethod::None, true);
        QCOMPARE(stage.thresholdDb(), found);

        stage.setThresholdDb(-80.0);
        QVERIFY(!stage.isAuto());
        auto more = noise(5.0, -70.0);
        play(stage, more);
        QCOMPARE(stage.thresholdDb(), -80.0);
    }

    // The noise reduction takes 20 dB off the noise: the threshold goes with it.
    void autoAgcStartsOverWhenTheNoiseReductionChanges()
    {
        AetherAgcStage stage;
        stage.setEnabled(true);
        stage.setAuto(true);
        auto x = noise(10.0, -60.0);
        play(stage, x);
        const double before = stage.thresholdDb();
        auto quiet = noise(4.0, -80.0);
        play(stage, quiet, Place::AfterNr, NrMethod::Nr2);
        QVERIFY2(std::abs(before - stage.thresholdDb() - 20.0) < 1.5,
                 qPrintable(QString::number(stage.thresholdDb() - before)));
    }

    void anotherRateIsTakenOver()
    {
        AetherAgcStage stage;
        stage.setEnabled(true);
        stage.setThresholdDb(-50.0);
        auto x = noise(0.2, -60.0);
        QVERIFY(stage.process(Place::AfterNr, NrMethod::None, x.data(), 128, 24000, false));
        QVERIFY(stage.process(Place::AfterNr, NrMethod::None, x.data(), 128, 48000, false));
        QCOMPARE(stage.thresholdDb(), -50.0);
        QVERIFY(!stage.process(Place::AfterNr, NrMethod::None, x.data(), 128, 100, false));
    }

    void everyConditionHasItsReason()
    {
        QVERIFY(AetherAgcHandoff::reasonAgainst(good()).isEmpty());
        QStringList reasons;
        const auto without = [&](auto change) {
            auto c = good();
            change(c);
            reasons << AetherAgcHandoff::reasonAgainst(c);
        };
        without([](auto& c) { c.connected = false; });
        without([](auto& c) { c.otherReceiver = true; });
        without([](auto& c) { c.radioAgcCanBeOff = false; });
        without([](auto& c) { c.pcAudio = false; });
        without([](auto& c) { c.float32Audio = false; });
        without([](auto& c) { c.sliceIsAudible = false; });
        without([](auto& c) { c.audibleSlices = 2; });
        QVERIFY(!reasons.contains(QString()));
        QCOMPARE(reasons.removeDuplicates(), 0);
    }

    void thereIsAlwaysAnAgc()
    {
        SliceModel slice(0);
        slice.setAgcMode("slow");
        AetherAgcHandoff handoff;
        Log log(handoff, slice);
        QVERIFY(!handoff.takeOver(&slice));  // nothing reported yet
        handoff.setConditions(good());
        QVERIFY(handoff.takeOver(&slice));
        QCOMPARE(log.did, QStringList({"+", "off"}));
        QVERIFY(handoff.takeOver(&slice));   // again: nothing is sent twice
        handoff.giveBack();
        QCOMPARE(log.did, QStringList({"+", "off", "slow"}));
        QTRY_COMPARE_WITH_TIMEOUT(log.did, QStringList({"+", "off", "slow", "-"}), 2000);
    }

    void aSpeedPickedMeanwhileStands()
    {
        SliceModel slice(0);
        slice.setAgcMode("slow");
        AetherAgcHandoff handoff;
        QSignalSpy letGo(&handoff, &AetherAgcHandoff::letGo);
        Log log(handoff, slice);
        handoff.setConditions(good());
        handoff.takeOver(&slice);
        slice.setAgcMode("fast");
        QCOMPARE(slice.agcMode(), QString("fast"));
        QVERIFY(!handoff.isActive());
        QCOMPARE(letGo.count(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(log.did, QStringList({"+", "off", "fast", "-"}), 2000);
    }

    void offStaysOffIfItWasOff()
    {
        SliceModel slice(0);
        slice.setAgcMode("off");
        AetherAgcHandoff handoff;
        Log log(handoff, slice);
        handoff.setConditions(good());
        handoff.takeOver(&slice);
        handoff.giveBackNow();
        QCOMPARE(slice.agcMode(), QString("off"));
        QCOMPARE(log.did, QStringList({"+", "-"}));
    }

    void aSecondAudibleSliceEndsIt()
    {
        SliceModel slice(0);
        slice.setAgcMode("med");
        AetherAgcHandoff handoff;
        QSignalSpy letGo(&handoff, &AetherAgcHandoff::letGo);
        handoff.setConditions(good());
        handoff.takeOver(&slice);
        auto c = good();
        c.audibleSlices = 2;
        handoff.setConditions(c);
        QCOMPARE(slice.agcMode(), QString("med"));
        QCOMPARE(letGo.count(), 1);
        QCOMPARE(letGo.first().first().toString(), handoff.reasonAgainst());
    }

    void aLostRadioGetsNoCommand()
    {
        SliceModel slice(0);
        slice.setAgcMode("med");
        AetherAgcHandoff handoff;
        handoff.setConditions(good());
        handoff.takeOver(&slice);
        handoff.setConditions({});
        QVERIFY(!handoff.isActive());
        QCOMPARE(slice.agcMode(), QString("off"));
    }

    void aSliceReplacedByABandChangeEndsIt()
    {
        auto slice = std::make_unique<SliceModel>(0);
        slice->setAgcMode("med");
        AetherAgcHandoff handoff;
        QSignalSpy letGo(&handoff, &AetherAgcHandoff::letGo);
        QSignalSpy engine(&handoff, &AetherAgcHandoff::engineWanted);
        handoff.setConditions(good());
        handoff.takeOver(slice.get());
        slice.reset();
        QVERIFY(!handoff.isActive());
        QCOMPARE(letGo.count(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(engine.count(), 2, 2000);
        QCOMPARE(engine.last().first().toBool(), false);

        SliceModel next(0);  // of the same number
        next.setAgcMode("med");
        QVERIFY(handoff.takeOver(&next));
        QCOMPARE(next.agcMode(), QString("off"));
    }

    void turnedOnAgainWithinTheOverlapItStays()
    {
        SliceModel slice(0);
        slice.setAgcMode("med");
        AetherAgcHandoff handoff;
        Log log(handoff, slice);
        handoff.setConditions(good());
        handoff.takeOver(&slice);
        handoff.giveBack();
        handoff.takeOver(&slice);
        QTest::qWait(AetherAgcHandoff::kOverlapMs + 200);
        QCOMPARE(log.did.last(), QString("off"));
        QVERIFY(handoff.isActive());
    }

    // ── In the engine ───────────────────────────────────────────────────

    void theEngineLevelsTheMainAudioOnly()
    {
        AudioEngine audio;
        QBuffer output;
        AudioEngineRatesTestAccess::open(audio, output);
        const QByteArray quiet = bytes(noise(0.5, -90.0));
        QCOMPARE(AudioEngineRatesTestAccess::receive(audio, quiet), quiet);
        audio.setAetherAgcThresholdDb(-120.0);
        audio.setAetherAgcEnabled(true);
        QByteArray out;
        for (int i = 0; i < 4; ++i) out = AudioEngineRatesTestAccess::receive(audio, quiet);
        QVERIFY2(std::abs(rmsDb(out) + 31.5) < 1.5, qPrintable(QString::number(rmsDb(out))));
        AetherAgcLive live;
        QVERIFY(audio.readAetherAgc(live));
        QCOMPARE(live.columns, 40u);
        QVERIFY(live.ring[(live.columns - 1) % AetherAgcLive::kKept].gainDb > 50.0f);

        AudioEngineRatesTestAccess::setTransmitting(audio, true);
        QCOMPARE(AudioEngineRatesTestAccess::receive(audio, quiet), quiet);
        AudioEngineRatesTestAccess::setTransmitting(audio, false);
        audio.setAetherAgcEnabled(false);
        QCOMPARE(AudioEngineRatesTestAccess::receive(audio, quiet), quiet);
        AudioEngineRatesTestAccess::close(audio);
    }

    // The noise reduction's own gain must not be mistaken for the AGC's.
    void theNrGainStaysTheNoiseReductions_data()
    {
        QTest::addColumn<bool>("nnr");
        QTest::newRow("RN2, behind the AGC") << false;
        QTest::newRow("NR2, ahead of it") << true;
    }
    void theNrGainStaysTheNoiseReductions()
    {
        QFETCH(bool, nnr);
        AudioEngine audio;
        QBuffer output;
        AudioEngineRatesTestAccess::open(audio, output);
        if (nnr) audio.setNr2Enabled(true); else audio.setRn2Enabled(true);
        if (!(nnr ? audio.nr2Enabled() : audio.rn2Enabled())) QSKIP("this build cannot run it");
        audio.setAetherAgcThresholdDb(-60.0);
        audio.setAetherAgcEnabled(true);
        double out = -200.0;
        for (int i = 0; i < 60; ++i) {
            const QByteArray block = AudioEngineRatesTestAccess::receive(audio, bytes(noise(0.05, -50.0, 5 + i)));
            if (!block.isEmpty()) out = rmsDb(block);
        }
        AudioEngineRatesTestAccess::close(audio);
        QVERIFY(audio.nrGainActive());
        QVERIFY2(audio.nrGain() < 0.8f, qPrintable(QString::number(audio.nrGain())));
        QVERIFY2(out < 0.0, qPrintable(QString::number(out)));
    }

    // ── The controller ──────────────────────────────────────────────────

    void theControllerTakesOverAndGivesBack()
    {
        Station s;
        QVERIFY(!s.audio.aetherAgcEnabled());
        QCOMPARE(s.agc->reasonAgainst(), QString());
        s.agc->setOn(true);
        QVERIFY(s.agc->isOn());
        QCOMPARE(s.mode(), QString("off"));
        QVERIFY(s.audio.aetherAgcEnabled());
        s.agc->setOn(false);
        QCOMPARE(s.mode(), QString("slow"));
        QTRY_VERIFY_WITH_TIMEOUT(!s.audio.aetherAgcEnabled(), 2000);
    }

    void itSaysWhyNotAndWhyItEnded()
    {
        Station s;
        s.backend->report(1, 7.1, "med");
        QVERIFY(!s.agc->reasonAgainst().isEmpty());
        s.agc->setOn(true);
        QVERIFY(!s.agc->isOn());
        QCOMPARE(s.mode(), QString("slow"));
        s.backend->report(1, 7.1, "med", true);
        s.agc->setOn(true);
        QVERIFY(s.agc->isOn());
        s.backend->report(1, 7.1, "med", false);  // heard again
        s.agc->look();
        QVERIFY(!s.agc->isOn());
        QCOMPARE(s.mode(), QString("slow"));
        QVERIFY(!s.agc->lastNote().isEmpty());
    }

    void itStaysOnThroughABandChangeThatReplacesTheSlice()
    {
        Station s;
        s.agc->setOn(true);
        emit s.backend->sliceRemoved(0);
        QVERIFY(!s.radio.slice(0));
        s.agc->look();
        QVERIFY(!s.agc->isOn());
        s.backend->report(0, 14.2, "med");
        s.agc->look();
        QVERIFY(s.agc->isOn());
        QCOMPARE(s.mode(), QString("off"));
        s.agc->setOn(false);
        QCOMPARE(s.mode(), QString("med"));
        // 40 m comes back as the radio kept it: off, because of us.
        s.backend->report(0, 7.2, "off");
        s.agc->look();
        QCOMPARE(s.mode(), QString("slow"));
        // Once. An "off" of the operator's own stays.
        s.radio.slice(0)->setAgcMode("off");
        s.agc->look();
        QCOMPARE(s.mode(), QString("off"));
    }

    void afterACrashTheOldSpeedReturnsOnlyIfStillOff_data()
    {
        QTest::addColumn<QString>("found");
        QTest::addColumn<QString>("then");
        QTest::newRow("still off") << "off" << "slow";
        QTest::newRow("changed meanwhile") << "fast" << "fast";
    }
    void afterACrashTheOldSpeedReturnsOnlyIfStillOff()
    {
        QFETCH(QString, found);
        QFETCH(QString, then);
        Station s;
        s.agc->setOn(true);
        s.agc.reset();  // no shutDown(): the radio's AGC stays off
        QCOMPARE(s.mode(), QString("off"));
        s.backend->report(0, 7.2, found);
        s.open();
        s.agc->look();
        QCOMPARE(s.mode(), then);
        QVERIFY(!s.agc->isOn());  // and AetherAGC does not start by itself
    }

    void onQuittingTheRadiosAgcIsBackAtOnce()
    {
        Station s;
        s.agc->setOn(true);
        s.agc->shutDown();
        QCOMPARE(s.mode(), QString("slow"));
        QVERIFY(!s.audio.aetherAgcEnabled());
    }

    void movingTheThresholdLetsAutoAgcGo()
    {
        Station s;
        s.agc->setAuto(true);
        s.agc->setOn(true);
        s.agc->setThresholdDb(-70.0);
        QVERIFY(!s.agc->isAuto());
        QCOMPARE(s.agc->thresholdDb(), -70.0);
        s.open();  // kept for the next time
        QCOMPARE(s.agc->thresholdDb(), -70.0);
        QVERIFY(!s.agc->isAuto());
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether_agc_test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    AetherAgcTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "aether_agc_test.moc"
