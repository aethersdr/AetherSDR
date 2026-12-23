// ControlActionRegistry: one declaration publishes to keyboard and MIDI.
// Socket-free; no radio, no MIDI device, no settings file is touched.

#include "gui/ControlActionRegistry.h"
#include "core/ShortcutManager.h"
#include "models/ReceiveDspActionPolicy.h"

#include <QtTest>

using namespace AetherSDR;

namespace {

// The overload MainWindow uses, so the test registers exactly what the app does.
void publish(const ControlActionRegistry& reg, ShortcutManager& sm)
{
    reg.publishShortcuts(sm);
}

const ShortcutManager::Action* find(const ShortcutManager& m, const QString& id)
{
    for (const auto& a : m.actions())
        if (a.id == id) return &a;
    return nullptr;
}

} // namespace

class ControlActionRegistryTest : public QObject {
    Q_OBJECT

private slots:
    void triggerPublishesToBothSurfaces()
    {
        ControlActionRegistry reg;
        int fired = 0;
        QVERIFY(reg.add(ControlAction::trigger("band_up", "global.bandUp", "Band Up", "Band",
                                               [&](float) { ++fired; })
                            .inMidiCategory("Global")));
        ShortcutManager sm;
        publish(reg, sm);
        const auto* a = find(sm, "band_up");
        QVERIFY(a);
        QCOMPARE(a->displayName, QStringLiteral("Band Up"));
        QCOMPARE(a->category, QStringLiteral("Band"));
        QVERIFY(!a->keysTx);
        a->handler();
        QCOMPARE(fired, 1);

        QVector<ControlActionMidiSpec> specs;
        reg.publishMidi([&](const ControlActionMidiSpec& s) { specs << s; });
        QCOMPARE(specs.size(), 1);
        QCOMPARE(specs[0].id, QStringLiteral("global.bandUp"));
        QCOMPARE(specs[0].category, QStringLiteral("Global"));
        QCOMPARE(specs[0].kind, ControlAction::Kind::Trigger);
        specs[0].set(1.0f);
        QCOMPARE(fired, 2);
    }

    void toggleFlipsFromItsGetter()
    {
        ControlActionRegistry reg;
        float state = 0.0f;
        QVERIFY(reg.add(ControlAction::toggle("nr_toggle", "rx.nrEnable", "Noise Reduction", "DSP",
                                              [&](float v) { state = v; },
                                              [&] { return state; })));
        ShortcutManager sm;
        publish(reg, sm);
        const auto* a = find(sm, "nr_toggle");
        QVERIFY(a);
        a->handler();
        QCOMPARE(state, 1.0f);
        a->handler();
        QCOMPARE(state, 0.0f);
    }

    void levelGetsAClampedUpDownPair()
    {
        ControlActionRegistry reg;
        float level = 95.0f;
        QVERIFY(reg.add(ControlAction::level("rf_power", "tx.rfPower", "RF Power", "TX",
                                             0, 100, 5,
                                             [&](float v) { level = v; },
                                             [&] { return level; })));
        ShortcutManager sm;
        publish(reg, sm);
        QVERIFY(!find(sm, "rf_power"));
        const auto* up = find(sm, "rf_power_up");
        const auto* down = find(sm, "rf_power_down");
        QVERIFY(up && down);
        QCOMPARE(up->displayName, QStringLiteral("RF Power Up"));
        QVERIFY(up->autoRepeat);
        up->handler();
        QCOMPARE(level, 100.0f);
        up->handler();
        QCOMPARE(level, 100.0f);   // clamped at rangeMax
        level = 3.0f;
        down->handler();
        QCOMPARE(level, 0.0f);     // clamped at rangeMin

        QVector<ControlActionMidiSpec> specs;
        reg.publishMidi([&](const ControlActionMidiSpec& s) { specs << s; });
        QCOMPARE(specs.size(), 1);
        QCOMPARE(specs[0].kind, ControlAction::Kind::Level);
        QCOMPARE(specs[0].rangeMax, 100.0f);
        specs[0].set(42.0f);
        QCOMPARE(level, 42.0f);
        QCOMPARE(specs[0].get(), 42.0f);
    }

    // RF power sets transmit drive: the bridge refuses both of its keys while
    // the power ceiling is armed, whatever TX permission is (#5851), the
    // operator's keyboard (the handler) is never refused, and a level that is
    // not drive stays unmarked.
    void transmitDriveGatesTheBridgeNotTheKeyboard()
    {
        ControlActionRegistry reg;
        float power = 50.0f;
        float mic = 50.0f;
        QVERIFY(reg.add(ControlAction::level("rf_power", "tx.rfPower", "RF Power", "TX",
                                             0, 100, 5,
                                             [&](float v) { power = v; },
                                             [&] { return power; })
                            .transmitDrive()));
        QVERIFY(reg.add(ControlAction::level("mic_level", "phone.micLevel", "Mic Level", "TX",
                                             0, 100, 5,
                                             [&](float v) { mic = v; },
                                             [&] { return mic; })));
        ShortcutManager sm;
        publish(reg, sm);
        for (const char* id : {"rf_power_up", "rf_power_down"}) {
            const auto* a = find(sm, QString::fromLatin1(id));
            QVERIFY(a);
            QVERIFY2(a->setsTxDrive, id);
            QVERIFY2(!a->keysTx, id);
            // Drive, not keying (#5851): runs with the ceiling off, whatever TX
            // permission is; a step cannot be bounded, so refused while armed.
            QVERIFY2(!ShortcutManager::bridgeRefusesTxDrive(*a, /*txCeilingArmed=*/false), id);
            QVERIFY2(ShortcutManager::bridgeRefusesTxDrive(*a, /*txCeilingArmed=*/true), id);
        }
        for (const char* id : {"mic_level_up", "mic_level_down"}) {
            const auto* a = find(sm, QString::fromLatin1(id));
            QVERIFY(a);
            QVERIFY2(!a->setsTxDrive, id);
            QVERIFY2(!ShortcutManager::bridgeRefusesTxDrive(*a, /*txCeilingArmed=*/true), id);
        }
        find(sm, "rf_power_up")->handler();
        QCOMPARE(power, 55.0f);
        find(sm, "rf_power_down")->handler();
        QCOMPARE(power, 50.0f);
    }

    void unavailableActionRefusesOnEverySurface()
    {
        ControlActionRegistry reg;
        QStringList refused;
        reg.setRefusalHandler([&](const ControlAction& a) { refused << a.name; });
        bool available = false;
        int fired = 0;
        QVERIFY(reg.add(ControlAction::trigger("slice_set_tx", "global.sliceSetTx",
                                               "Make Active Slice TX", "Slice",
                                               [&](float) { ++fired; })
                            .when([&] { return available; })));
        ShortcutManager sm;
        publish(reg, sm);
        QVector<ControlActionMidiSpec> specs;
        reg.publishMidi([&](const ControlActionMidiSpec& s) { specs << s; });

        find(sm, "slice_set_tx")->handler();
        specs[0].set(1.0f);
        QCOMPARE(fired, 0);
        QCOMPARE(refused, (QStringList{"Make Active Slice TX", "Make Active Slice TX"}));

        available = true;
        find(sm, "slice_set_tx")->handler();
        specs[0].set(1.0f);
        QCOMPARE(fired, 2);
        QCOMPARE(refused.size(), 2);
    }

    void apfActionAvailability_data()
    {
        QTest::addColumn<RadioCapabilities>("caps");
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("available");

        RadioCapabilities noApf;
        RadioCapabilities legacy;
        legacy.hasAudioPeakingFilter = true;
        RadioCapabilities restricted = legacy;
        using Feature = ReceiveDspControl::Feature;
        restricted.receiveDspControl = ReceiveDspControl{
            {QStringLiteral("CW"), QStringLiteral("CWR"), QStringLiteral("USB")},
            {Feature::Apf, Feature::Nr},
            {{Feature::Apf, {QStringLiteral("CWR"), QStringLiteral("USB")}}}};

        QTest::newRow("no APF in CW") << noApf << QStringLiteral("CW") << false;
        QTest::newRow("legacy APF in CW") << legacy << QStringLiteral("CW") << true;
        QTest::newRow("legacy APF in USB") << legacy << QStringLiteral("USB") << false;
        QTest::newRow("record allows reverse CW") << restricted << QStringLiteral("CWR") << true;
        QTest::newRow("record excludes CW") << restricted << QStringLiteral("CW") << false;
        QTest::newRow("record cannot enable APF in USB") << restricted << QStringLiteral("USB") << false;
        restricted.receiveDspControl->features.removeOne(Feature::Apf);
        QTest::newRow("record excludes APF") << restricted << QStringLiteral("CWR") << false;
    }

    void apfActionAvailability()
    {
        QFETCH(RadioCapabilities, caps);
        QFETCH(QString, mode);
        QFETCH(bool, available);
        using Feature = ReceiveDspControl::Feature;
        const auto allowed = [&] { return receiveDspActionAvailable(caps, Feature::Apf, mode); };
        int writes = 0;
        const auto write = [&](float) { ++writes; };
        const auto read = [] { return 50.0f; };
        ControlActionRegistry registry;
        QVERIFY(registry.add(ControlAction::toggle("apf_toggle", "rx.apfEnable",
                                                   "APF", "DSP", write, read).when(allowed)));
        QVERIFY(registry.add(ControlAction::level("apf_level", "rx.apfLevel",
                                                  "APF Level", "DSP", 0, 100, 5, write, read)
                                 .when(allowed)));
        ShortcutManager shortcuts;
        publish(registry, shortcuts);
        for (const QString& id : {QStringLiteral("apf_toggle"), QStringLiteral("apf_level_up")}) {
            const auto* action = find(shortcuts, id);
            QVERIFY(action);
            action->handler();
        }
        QCOMPARE(writes, available ? 2 : 0);
        registry.publishMidi([](const ControlActionMidiSpec& spec) { spec.set(spec.rangeMax); });
        QCOMPARE(writes, available ? 4 : 0);
    }

    void malformedDeclarationsAreRejected()
    {
        ControlActionRegistry reg;
        const auto noop = [](float) {};
        const auto zero = [] { return 0.0f; };
        // A dotted id would bind but never persist (Shortcut_<id> key).
        QVERIFY(!reg.add(ControlAction::trigger("filter.preset", {}, "x", "Filter", noop)));
        QVERIFY(!reg.add(ControlAction::trigger({}, {}, "no ids", "Filter", noop)));
        QVERIFY(!reg.add(ControlAction::trigger("no_setter", {}, "x", "Filter", {})));
        ControlAction t = ControlAction::trigger("needs_get", {}, "x", "Filter", noop);
        t.kind = ControlAction::Kind::Toggle;
        QVERIFY(!reg.add(t));

        QVERIFY(reg.add(ControlAction::trigger("a", "m.a", "A", "Filter", noop)));
        QVERIFY(!reg.add(ControlAction::trigger("a", "m.b", "dup key", "Filter", noop)));
        QVERIFY(!reg.add(ControlAction::trigger("b", "m.a", "dup midi", "Filter", noop)));
        // A level's generated _up id collides with an existing trigger.
        QVERIFY(reg.add(ControlAction::trigger("vol_up", {}, "Vol Up", "Audio", noop)));
        QVERIFY(!reg.add(ControlAction::level("vol", {}, "Vol", "Audio", 0, 1, 0.1f, noop, zero)));
        // ...and a trigger may not take a level's generated id.
        QVERIFY(reg.add(ControlAction::level("gain", {}, "Gain", "Audio", 0, 1, 0.1f, noop, zero)));
        QVERIFY(!reg.add(ControlAction::trigger("gain_down", {}, "x", "Audio", noop)));
        // Pairs reserve their ids too.
        reg.addPair("legacy_key", "legacy.midi");
        QVERIFY(!reg.add(ControlAction::trigger("legacy_key", {}, "x", "Audio", noop)));
        QVERIFY(!reg.add(ControlAction::trigger({}, "legacy.midi", "x", "Audio", noop)));

        QCOMPARE(reg.actions().size(), 3);
        QCOMPARE(reg.errors().size(), 10);
    }

    void pairsResolveBothWays()
    {
        ControlActionRegistry reg;
        const auto noop = [](float) {};
        reg.addPair("split_toggle", "global.splitToggle");
        QVERIFY(reg.add(ControlAction::trigger("band_up", "global.bandUp", "Band Up", "Band", noop)));
        QVERIFY(reg.add(ControlAction::level("rf_power", "tx.rfPower", "RF Power", "TX", 0, 100, 5,
                                             noop, [] { return 0.0f; })));
        QCOMPARE(reg.midiIdForShortcut("split_toggle"), QStringLiteral("global.splitToggle"));
        QCOMPARE(reg.shortcutIdForMidi("global.splitToggle"), QStringLiteral("split_toggle"));
        QCOMPARE(reg.shortcutIdForMidi("global.bandUp"), QStringLiteral("band_up"));
        // A level is a slider on MIDI and two keys on the keyboard, not one twin.
        QVERIFY(reg.shortcutIdForMidi("tx.rfPower").isEmpty());
        QVERIFY(reg.midiIdForShortcut("unknown").isEmpty());
    }

    void relativeEncoderStepsALevel()
    {
        ControlActionRegistry reg;
        float hz = 0.0f;
        bool available = true;
        QStringList refused;
        reg.setRefusalHandler([&](const ControlAction& a) { refused << a.name; });
        QVERIFY(reg.add(ControlAction::level("rit_offset", "rx.ritOffset", "RIT Offset", "RIT/XIT",
                                             -5000, 5000, 10,
                                             [&](float v) { hz = v; }, [&] { return hz; })
                            .when([&] { return available; })));
        QVERIFY(reg.add(ControlAction::trigger("t", "rx.trigger", "T", "DSP", [](float) {})));
        QVERIFY(reg.stepLevel("rx.ritOffset", 3));
        QCOMPARE(hz, 30.0f);
        QVERIFY(reg.stepLevel("rx.ritOffset", -1000));
        QCOMPARE(hz, -5000.0f);                       // clamped
        QVERIFY(!reg.stepLevel("rx.trigger", 1));     // not a level
        QVERIFY(!reg.stepLevel("rx.unknown", 1));
        available = false;
        QVERIFY(reg.stepLevel("rx.ritOffset", 1));    // handled, but refused
        QCOMPARE(hz, -5000.0f);
        QCOMPARE(refused, QStringList{"RIT Offset"});
    }

    void steppingHookTakesRelativeSteps()
    {
        ControlActionRegistry reg;
        float value = 0.0f;
        int stepped = 0;
        QVERIFY(reg.add(ControlAction::level({}, "rx.filterWidth", "Filter Width", "Filter",
                                             0, 100, 2,
                                             [&](float v) { value = v; }, [&] { return value; })
                            .stepping([&](int steps) { stepped += steps; })));
        QVERIFY(reg.stepLevel("rx.filterWidth", 3));
        QVERIFY(reg.stepLevel("rx.filterWidth", -1));
        QCOMPARE(stepped, 2);
        QCOMPARE(value, 0.0f);   // the hook replaces get() + steps * keyStep
    }

    void refusalCarriesTheAction()
    {
        ControlActionRegistry reg;
        bool txSetup = false;
        reg.setRefusalHandler([&](const ControlAction& a) { txSetup = a.txSetup; });
        QVERIFY(reg.add(ControlAction::trigger("tx_antenna_1", {}, "TX Antenna 1", "TX", [](float) {})
                            .when([] { return false; }).transmitSetup()));
        ShortcutManager sm;
        publish(reg, sm);
        find(sm, "tx_antenna_1")->handler();
        QVERIFY(txSetup);
    }

    void everyPublishedShortcutIdIsPersistable()
    {
        ControlActionRegistry reg;
        const auto noop = [](float) {};
        QVERIFY(reg.add(ControlAction::level("mic_level", "phone.micLevel", "Mic", "TX", 0, 100, 5,
                                             noop, [] { return 0.0f; })));
        QVERIFY(reg.add(ControlAction::trigger("cw_keyer_iambic_a", "cw.keyerIambicA", "A", "CW", noop)));
        ShortcutManager sm;
        publish(reg, sm);
        for (const auto& a : sm.actions())
            QVERIFY2(ControlActionRegistry::isValidShortcutId(a.id), qPrintable(a.id));
    }

    void radioNoiseReductionAvailability_data()
    {
        QTest::addColumn<RadioCapabilities>("caps");
        QTest::addColumn<int>("filter");
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("available");

        RadioCapabilities noRadioDsp;
        RadioCapabilities radioDspOnly;
        radioDspOnly.hasRadioSideDsp = true;

        RadioCapabilities flex6000 = radioDspOnly;
        flex6000.hasLmsNoiseFilters = true;

        RadioCapabilities flex8000 = flex6000;
        flex8000.hasExtendedDsp = true;

        using F = RadioNoiseReduction;
        QTest::newRow("no radio DSP blocks NRL") << noRadioDsp << int(F::Nrl) << QStringLiteral("USB") << false;
        QTest::newRow("radio DSP without LMS blocks NRL") << radioDspOnly << int(F::Nrl) << QStringLiteral("USB") << false;
        QTest::newRow("Flex 6000 allows NRL in USB") << flex6000 << int(F::Nrl) << QStringLiteral("USB") << true;
        QTest::newRow("Flex 6000 allows NRL in CW") << flex6000 << int(F::Nrl) << QStringLiteral("CW") << true;
        QTest::newRow("Flex 6000 blocks NRL in FM") << flex6000 << int(F::Nrl) << QStringLiteral("FM") << false;
        QTest::newRow("Flex 6000 blocks NRL in DFM") << flex6000 << int(F::Nrl) << QStringLiteral("DFM") << false;
        QTest::newRow("Flex 6000 blocks NRL in DSTR") << flex6000 << int(F::Nrl) << QStringLiteral("DSTR") << false;
        QTest::newRow("Flex 6000 blocks NRL in empty mode") << flex6000 << int(F::Nrl) << QString() << false;
        QTest::newRow("Flex 6000 blocks NRS") << flex6000 << int(F::Nrs) << QStringLiteral("USB") << false;
        QTest::newRow("Flex 6000 blocks RNN") << flex6000 << int(F::Rnn) << QStringLiteral("USB") << false;
        QTest::newRow("Flex 6000 blocks NRF") << flex6000 << int(F::Nrf) << QStringLiteral("USB") << false;
        QTest::newRow("Flex 8000 allows NRS in USB") << flex8000 << int(F::Nrs) << QStringLiteral("USB") << true;
        QTest::newRow("Flex 8000 allows NRS in CW") << flex8000 << int(F::Nrs) << QStringLiteral("CW") << true;
        QTest::newRow("Flex 8000 blocks NRS in NFM") << flex8000 << int(F::Nrs) << QStringLiteral("NFM") << false;
        QTest::newRow("Flex 8000 allows NRF in RTTY") << flex8000 << int(F::Nrf) << QStringLiteral("RTTY") << true;
        QTest::newRow("Flex 8000 blocks NRF in WFM") << flex8000 << int(F::Nrf) << QStringLiteral("WFM") << false;
        QTest::newRow("Flex 8000 allows RNN in USB") << flex8000 << int(F::Rnn) << QStringLiteral("USB") << true;
        QTest::newRow("Flex 8000 allows RNN in DIGU") << flex8000 << int(F::Rnn) << QStringLiteral("DIGU") << true;
        QTest::newRow("Flex 8000 blocks RNN in CW") << flex8000 << int(F::Rnn) << QStringLiteral("CW") << false;
        QTest::newRow("Flex 8000 blocks RNN in CWL") << flex8000 << int(F::Rnn) << QStringLiteral("CWL") << false;
        QTest::newRow("Flex 8000 blocks RNN in FM") << flex8000 << int(F::Rnn) << QStringLiteral("FM") << false;
    }

    void radioNoiseReductionAvailability()
    {
        QFETCH(RadioCapabilities, caps);
        QFETCH(int, filter);
        QFETCH(QString, mode);
        QFETCH(bool, available);

        const auto nrFilter = static_cast<RadioNoiseReduction>(filter);
        QCOMPARE(radioNoiseReductionActionAvailable(caps, nrFilter, mode), available);

        ControlActionRegistry reg;
        float state = 0.0f;
        QStringList refused;
        reg.setRefusalHandler([&](const ControlAction& a) { refused << a.name; });
        QVERIFY(reg.add(ControlAction::toggle(
            "rnn_toggle", "rx.rnnEnable", "RNN (Radio Neural)", "DSP",
            [&](float v) { state = v; }, [&] { return state; })
            .inMidiCategory("RX")
            .when([&] { return radioNoiseReductionActionAvailable(caps, nrFilter, mode); })));
        ShortcutManager sm;
        publish(reg, sm);
        const auto* action = find(sm, "rnn_toggle");
        QVERIFY(action);
        QVERIFY(action->defaultKey.isEmpty());
        QVERIFY(action->currentKey.isEmpty());
        QCOMPARE(reg.midiIdForShortcut("rnn_toggle"), QStringLiteral("rx.rnnEnable"));
        QCOMPARE(reg.shortcutIdForMidi("rx.rnnEnable"), QStringLiteral("rnn_toggle"));

        action->handler();
        QCOMPARE(state, available ? 1.0f : 0.0f);
        QCOMPARE(refused.size(), available ? 0 : 1);
    }
};

QTEST_MAIN(ControlActionRegistryTest)
#include "control_action_registry_test.moc"
