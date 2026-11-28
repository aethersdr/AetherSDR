// RFC #7524 option 2 (HL2 mini): the HL2 has no voice processing of its own, so
// with nothing stored its voice goes through AetherTX's compressor. Pinned here:
// the policy table, the HL2's declaration (and that ANAN, also host-modulated,
// declares none), that the default is applied in memory and never stored, that
// any stored choice wins on every radio, that PROC switched off on the HL2
// survives a restart and PROC on clears it, and the compressor values the
// default runs with. Isolated settings, no audio device, no radio, no socket.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientComp.h"
#include "core/ClientEq.h"
#include "core/HostVoiceChainPolicy.h"
#include "core/SettingsPaths.h"
#include "core/backends/anan/AnanBackend.h"
#include "core/backends/hl2/Hl2Backend.h"

#include <QStandardPaths>
#include <QtTest>

using namespace AetherSDR;
using Choice = StoredTxCompressorChoice;

namespace {
constexpr auto kKey = "ClientCompTxEnabled";

void clearStored()
{
    AppSettings::instance().remove(kKey);
    AppSettings::instance().save();
}

void store(const char* value)
{
    AppSettings::instance().setValue(kKey, value);
    AppSettings::instance().save();
}

bool hl2WantsCompressor()
{
    const auto record = hl2::Hl2Backend().capabilities().hostTxVoiceDefault;
    return record.has_value() && record->compressor;
}
}  // namespace

class Hl2AetherTxDefaultTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void policyTable();
    void procLeavesThisStored();
    void theHl2DeclaresItAndAnanDoesNot();
    void aFreshInstallOnAnHl2GetsTheCompressorOnUnstored();
    void anotherRadioAfterwardsGetsAetherTxsOwnDefault();
    void aStoredOffStaysOffOnTheHl2();
    void aStoredOnStaysOnOnAnotherRadio();
    void procOffOnTheHl2SurvivesARestartAndProcOnClearsIt();
    void theDefaultRunsProcNorAndAnotherRadioGetsItsValuesBack();
};

void Hl2AetherTxDefaultTest::initTestCase()
{
    const QString isolatedDir = qEnvironmentVariable("AETHER_SETTINGS_DIR");
    QVERIFY(!isolatedDir.isEmpty());
    QCOMPARE(SettingsPaths::configDir(), isolatedDir);
    QVERIFY(QStandardPaths::isTestModeEnabled());
}

void Hl2AetherTxDefaultTest::policyTable()
{
    QCOMPARE(hostTxCompressorOn(Choice::None, true), true);
    QCOMPARE(hostTxCompressorOn(Choice::None, false), false);
    QCOMPARE(hostTxCompressorOn(Choice::Off, true), false);
    QCOMPARE(hostTxCompressorOn(Choice::Off, false), false);
    QCOMPARE(hostTxCompressorOn(Choice::On, true), true);
    QCOMPARE(hostTxCompressorOn(Choice::On, false), true);
}

void Hl2AetherTxDefaultTest::procLeavesThisStored()
{
    for (const Choice before : {Choice::None, Choice::Off, Choice::On}) {
        QCOMPARE(storedChoiceAfterProc(false, before), Choice::Off);
    }
    QCOMPARE(storedChoiceAfterProc(true, Choice::None), Choice::None);
    QCOMPARE(storedChoiceAfterProc(true, Choice::Off), Choice::None);
    QCOMPARE(storedChoiceAfterProc(true, Choice::On), Choice::On);
}

void Hl2AetherTxDefaultTest::theHl2DeclaresItAndAnanDoesNot()
{
    QVERIFY(hl2WantsCompressor());
    // ANAN is host-modulated too, and keeps AetherTX's own default.
    QVERIFY(anan::AnanBackend().capabilities().hostModulates);
    QVERIFY(!anan::AnanBackend().capabilities().hostTxVoiceDefault.has_value());
}

void Hl2AetherTxDefaultTest::aFreshInstallOnAnHl2GetsTheCompressorOnUnstored()
{
    clearStored();
    AudioEngine engine;
    QVERIFY(!engine.clientCompTx()->isEnabled());   // AetherTX's default, before a radio
    QVERIFY(engine.applyHostTxVoiceDefault(hl2WantsCompressor()));
    QVERIFY(engine.clientCompTx()->isEnabled());
    QVERIFY(!AppSettings::instance().contains(kKey));
    QVERIFY(!engine.applyHostTxVoiceDefault(hl2WantsCompressor()));   // a second edge: nothing
}

void Hl2AetherTxDefaultTest::anotherRadioAfterwardsGetsAetherTxsOwnDefault()
{
    clearStored();
    AudioEngine engine;
    engine.applyHostTxVoiceDefault(true);
    QVERIFY(engine.applyHostTxVoiceDefault(false));
    QVERIFY(!engine.clientCompTx()->isEnabled());
    QVERIFY(!AppSettings::instance().contains(kKey));
}

void Hl2AetherTxDefaultTest::aStoredOffStaysOffOnTheHl2()
{
    store("False");
    AudioEngine engine;
    QVERIFY(!engine.applyHostTxVoiceDefault(true));
    QVERIFY(!engine.clientCompTx()->isEnabled());
    QCOMPARE(AppSettings::instance().value(kKey).toString(), QStringLiteral("False"));
    clearStored();
}

void Hl2AetherTxDefaultTest::aStoredOnStaysOnOnAnotherRadio()
{
    store("True");
    AudioEngine engine;
    QVERIFY(engine.clientCompTx()->isEnabled());
    QVERIFY(!engine.applyHostTxVoiceDefault(false));
    QVERIFY(engine.clientCompTx()->isEnabled());
    clearStored();
}

void Hl2AetherTxDefaultTest::procOffOnTheHl2SurvivesARestartAndProcOnClearsIt()
{
    clearStored();
    {
        AudioEngine engine;
        engine.applyHostTxVoiceDefault(true);
        engine.clientCompTx()->setEnabled(false);   // what PROC off does
        engine.storeHostTxCompressorProcChoice(false);
    }
    {
        AudioEngine restarted;
        restarted.applyHostTxVoiceDefault(true);
        QVERIFY(!restarted.clientCompTx()->isEnabled());
        restarted.clientCompTx()->setEnabled(true);   // PROC on again
        restarted.storeHostTxCompressorProcChoice(true);
        QVERIFY(!AppSettings::instance().contains(kKey));
    }
    AudioEngine again;
    again.applyHostTxVoiceDefault(true);
    QVERIFY(again.clientCompTx()->isEnabled());
    clearStored();
}

// variant10c-criterion.md `aethertx-nor` (ON8ST 2026-11-28): the default runs
// PROC's NOR; another radio afterwards gets the values back that it replaced.
void Hl2AetherTxDefaultTest::theDefaultRunsProcNorAndAnotherRadioGetsItsValuesBack()
{
    clearStored();
    AudioEngine engine;
    engine.applyHostTxVoiceDefault(true);
    const ClientComp* comp = engine.clientCompTx();
    QVERIFY(comp->isEnabled());
    QCOMPARE(comp->thresholdDb(), -18.0f);
    QCOMPARE(comp->ratio(), 2.5f);
    QCOMPARE(comp->attackMs(), 5.0f);
    QCOMPARE(comp->releaseMs(), 120.0f);
    QCOMPARE(comp->kneeDb(), 6.0f);
    QCOMPARE(comp->makeupDb(), 4.0f);
    QCOMPARE(comp->driveDb(), 0.0f);
    QVERIFY(comp->limiterEnabled());
    QCOMPARE(comp->limiterCeilingDb(), -1.0f);
    QCOMPARE(comp->phaseRotatorStages(), 0);
    QVERIFY(!engine.clientEqTx()->isEnabled());   // Thetis's default: TX EQ off
    QVERIFY(!engine.rn2TxEnabled());               // no TX noise reduction

    // Another radio: off, and AetherTX's own values back (AudioEngine.cpp's
    // loadClientCompSettings defaults).
    QVERIFY(engine.applyHostTxVoiceDefault(false));
    QVERIFY(!comp->isEnabled());
    QCOMPARE(comp->ratio(), 3.0f);
    QCOMPARE(comp->attackMs(), 20.0f);
    QCOMPARE(comp->releaseMs(), 200.0f);
    QCOMPARE(comp->makeupDb(), 0.0f);
    QVERIFY(!AppSettings::instance().contains(kKey));
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-aethertx-default-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    Hl2AetherTxDefaultTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "hl2_aethertx_default_test.moc"
