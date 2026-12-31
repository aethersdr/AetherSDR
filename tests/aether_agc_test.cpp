// AetherAGC without a device or a radio: where the stage works around each
// noise reduction, and the hand-off with the radio's AGC.

#include "core/AetherAgcHandoff.h"
#include "core/dsp/AetherAgcStage.h"
#include "models/SliceModel.h"

#include <QSignalSpy>
#include <QtTest>

#include <cmath>
#include <memory>
#include <random>
#include <vector>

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
};

QTEST_GUILESS_MAIN(AetherAgcTest)
#include "aether_agc_test.moc"
