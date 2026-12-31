// RAD2's identity as a mode, and the GUI classification that decides whether it
// is heard at all (RFC docs/architecture/rade-v2-waveform-design.md §10.4
// G1–G4, §13 "mode-family classification guard").
//
// ─── Why this file exists ──────────────────────────────────────────────────
// G1–G4 were found OTA against a STOCK client, before any RAD2 code existed:
// put a slice into a Python-registered waveform mode and the client renders the
// mode and filter correctly (which is the split-brain fix, demonstrated) — and
// then squelch auto-arms, the adaptive notch stays visible, and a width preset
// clips half the modem away. Every one of those presents as "the codec doesn't
// work". None of them logs anything.
//
// They are also the kind of defect code review cannot catch: the reviewer sees
// `mode == "DIGU" || mode == "DIGL" || mode == "NT"` and has no way to know
// which modes are missing from it.
//
// ─── What this guards, and what it does not ────────────────────────────────
// It guards the CLASSIFICATION FUNCTIONS the widgets now call — the ten sites
// in RxApplet and VfoWidget were changed to route through them, which is the
// only reason a test here means anything. It does NOT instantiate either
// widget, so it cannot prove a *future* site was wired up. That limit is real;
// stated here rather than implied by a passing test.

#include <QStringList>
#include <QtTest>

#include "core/DigitalVoiceFeature.h"
#include "core/DigitalVoiceModeRegistry.h"
#include "gui/ModeFamily.h"

using AetherSDR::DigitalVoiceModeId;
using AetherSDR::DigitalVoiceModeRegistry;
using AetherSDR::filterUnavailableDigitalVoiceModes;
namespace ModeFamily = AetherSDR::ModeFamily;

class RadeV2ModeIdentityTest : public QObject {
    Q_OBJECT

private slots:
    void rad2JoinsTheDigitalFamily();          // §10.4 G1 + G2
    void rad2SurvivesTheHelperAvailabilityFilter();
    void aSliceCannotClaimRad2UntilTheModeIsRunning();
};

void RadeV2ModeIdentityTest::aSliceCannotClaimRad2UntilTheModeIsRunning() {
    // ─────────────────────────────────────────────────────────────────────
    // The gate that cost a live on-air session to find.
    //
    // Registering the waveform with the RADIO is only half of activation.
    // `DigitalVoiceModeRegistry` separately gates slice claims on the mode
    // being *running*, and SliceModel::setMode() RETURNS EARLY when the claim
    // is refused — so `m_mode` is never assigned, no `slice set mode=` reaches
    // the radio, and modeChanged() never fires.
    //
    // What that looks like on air is the confusing part, and the reason this
    // is worth a test rather than a comment: the mode combo displays RAD2
    // (it holds its own selection independently), while the slice is still in
    // USB. The buttons beside the combo say USB, the audio is USB, and keying
    // produces no waveform. The only evidence is one warning line.
    // ─────────────────────────────────────────────────────────────────────
    DigitalVoiceModeRegistry& registry = DigitalVoiceModeRegistry::instance();
    registry.deactivateMode(DigitalVoiceModeId::RadeV2);

    QString error;
    QVERIFY2(!registry.claimSlice(DigitalVoiceModeId::RadeV2, 0, &error),
             "a slice claimed RAD2 while the mode was not running — this test "
             "no longer describes the gate it exists to guard");
    QVERIFY(!error.isEmpty());

    // Registration is what makes it claimable, which is why activateMode() is
    // called from the transport's ready() handler and not from the mode-change
    // path that depends on it.
    registry.activateMode(DigitalVoiceModeId::RadeV2);
    QVERIFY2(registry.claimSlice(DigitalVoiceModeId::RadeV2, 0, &error),
             qPrintable(QStringLiteral("slice could not claim RAD2 even with the "
                                       "mode running: %1").arg(error)));

    // RAD2 runs from connect to disconnect, so its running must not keep D-STAR
    // from starting. Only the slice is exclusive, and the operator can move it.
    registry.activateMode(DigitalVoiceModeId::DStar);
    QVERIFY(registry.isModeActive(DigitalVoiceModeId::DStar));
    QVERIFY(registry.isModeActive(DigitalVoiceModeId::RadeV2));
    QVERIFY(!registry.claimSlice(DigitalVoiceModeId::DStar, 1, &error));
    std::optional<AetherSDR::DigitalVoiceSliceClaim> displaced;
    QVERIFY(registry.transferSlice(DigitalVoiceModeId::DStar, 1, QStringLiteral("FM"),
                                   &displaced, &error));
    QVERIFY(displaced.has_value());
    QCOMPARE(displaced->mode, DigitalVoiceModeId::RadeV2);
    QCOMPARE(displaced->sliceId, 0);
    QCOMPARE(registry.activeSliceId(DigitalVoiceModeId::DStar), 1);
    QCOMPARE(registry.activeSliceId(DigitalVoiceModeId::RadeV2), -1);

    // The same slice changes mode: the radio's report is enough, and the mode to
    // go back to is still the one from before the first.
    QVERIFY(registry.claimSlice(DigitalVoiceModeId::RadeV2, 1, &error));
    QCOMPARE(registry.activeClaim()->mode, DigitalVoiceModeId::RadeV2);
    QCOMPARE(registry.activeClaim()->previousMode, QStringLiteral("FM"));
    // D-STAR stopping has nothing to restore and leaves RAD2 its slice.
    QVERIFY(!registry.deactivateMode(DigitalVoiceModeId::DStar).has_value());
    QCOMPARE(registry.activeSliceId(DigitalVoiceModeId::RadeV2), 1);

    registry.deactivateMode(DigitalVoiceModeId::RadeV2);
    QVERIFY2(!registry.claimSlice(DigitalVoiceModeId::RadeV2, 0, &error),
             "RAD2 was still claimable after deactivation — the registry claim "
             "leaks across sessions and blocks every other digital-voice mode");
}

void RadeV2ModeIdentityTest::rad2JoinsTheDigitalFamily() {
    // §10.4 G1 — squelch. It auto-arms on a mode outside this family and then
    // GATES DECODE: the modem is not a signal the squelch detector understands,
    // so it closes on perfectly good OFDM. Two independent sites in RxApplet
    // (enable + the client-side override) and two in VfoWidget, all of which
    // now ask this function.
    //
    // §10.4 G2 — ANF/ANFL/ANFT visibility is `!isDig && ...`, so joining the
    // family is also what hides the adaptive notch. A notch that hunts tones is
    // destructive on a carrier-per-62.5-Hz OFDM signal — it eats the modem and
    // reports nothing.
    QVERIFY2(ModeFamily::isDigital(QStringLiteral("RAD2")),
             "RAD2 is not in the DIG family — squelch will auto-arm and gate "
             "decode (G1), and the adaptive notch will stay visible and chew "
             "the OFDM carriers (G2)");

    // The pre-existing members must not have been dropped on the way through.
    QVERIFY(ModeFamily::isDigital(QStringLiteral("DIGU")));
    QVERIFY(ModeFamily::isDigital(QStringLiteral("DIGL")));
    QVERIFY(ModeFamily::isDigital(QStringLiteral("NT")));
    QVERIFY(!ModeFamily::isDigital(QStringLiteral("USB")));
    QVERIFY(!ModeFamily::isDigital(QStringLiteral("LSB")));
    QVERIFY(!ModeFamily::isDigital(QStringLiteral("CW")));
    QVERIFY(!ModeFamily::isDigital(QStringLiteral("RTTY")));
    QVERIFY(!ModeFamily::isDigital(QStringLiteral("FM")));
}

void RadeV2ModeIdentityTest::rad2SurvivesTheHelperAvailabilityFilter() {
    // The trap that had nothing to do with RADE and would have removed it
    // anyway: filterUnavailableDigitalVoiceModes() used to strip EVERY
    // registered digital-voice mode on a build without the out-of-process
    // helper. That test was "is it digital voice", which was indistinguishable
    // from "does it need the helper" while D-STAR was the only entry.
    //
    // RAD2's codec is in-process. On a build without the helper it would have
    // vanished from every mode combo with no error — the operator simply could
    // not select it.
    const QStringList offered = filterUnavailableDigitalVoiceModes(
        {QStringLiteral("USB"), QStringLiteral("DIGU"),
         QStringLiteral("DSTR"), QStringLiteral("RAD2")});

    QVERIFY2(offered.contains(QStringLiteral("RAD2")),
             "RAD2 was filtered out as unavailable — it does not need the "
             "digital-voice helper, and on a build without one it would be "
             "silently unselectable");
    QVERIFY(offered.contains(QStringLiteral("USB")));
    QVERIFY(offered.contains(QStringLiteral("DIGU")));

    // D-STAR's own gating is unchanged, in both directions.
    QCOMPARE(offered.contains(QStringLiteral("DSTR")),
             AetherSDR::kLocalDigitalVoiceWaveformAvailable);
}

QTEST_APPLESS_MAIN(RadeV2ModeIdentityTest)
#include "rade_v2_mode_identity_test.moc"
