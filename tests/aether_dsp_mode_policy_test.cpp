#include "core/AetherDspModePolicy.h"
#include "core/NnrControls.h"

#include <QString>

#include <cstdio>

using namespace AetherSDR;

namespace {

int failures = 0;

void expect(const char* name, bool condition)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", name);
    if (!condition) {
        ++failures;
    }
}

} // namespace

int main()
{
    for (const QString& mode :
         {QStringLiteral("DIGU"), QStringLiteral("DIGL"),
          QStringLiteral("RTTY"), QStringLiteral("CW"),
          QStringLiteral("CWU"), QStringLiteral("CWL"), QStringLiteral("CWR"),
          QStringLiteral("NT"), QStringLiteral("DSTR"),
          QStringLiteral("FDV"), QStringLiteral("FDVU"),
          QStringLiteral("FDVL"), QStringLiteral("DRM"),
          QStringLiteral("DFM"), QStringLiteral("FUTURE-WAVEFORM")}) {
        expect(qPrintable(mode + QStringLiteral(" disables AetherDSP")),
               aetherDspModeRequiresDisable(mode));
    }

    for (const QString& mode :
         {QStringLiteral("LSB"), QStringLiteral("USB"),
          QStringLiteral("AM"), QStringLiteral("AME"), QStringLiteral("SAM"),
          QStringLiteral("FM"), QStringLiteral("NFM"), QStringLiteral("FMN"),
          QStringLiteral("DSB"),
          QStringLiteral("WFM"), QStringLiteral("WBFM"), QString()}) {
        expect(qPrintable(mode + QStringLiteral(" allows AetherDSP")),
               !aetherDspModeRequiresDisable(mode));
    }

    for (const QString& method :
         {QStringLiteral("NR2"), QStringLiteral("NR4"), QStringLiteral("MNR"),
          QStringLiteral("DFNR"), QStringLiteral("RN2"), QStringLiteral("BNR"),
          QStringLiteral("NNR")}) {
        AetherDspModePolicy fmnPolicy;
        const bool fmnRestricted = aetherDspMixRequiresDisable({
            {QStringLiteral("FMN"), false, 50.0f},
        });
        expect(qPrintable(method + QStringLiteral(" remains enabled in audible FMN")),
               fmnPolicy.update(fmnRestricted, method).kind
                   == AetherDspModePolicy::ActionKind::None && !fmnRestricted);
        fmnPolicy.update(true, method);
        const AetherDspModePolicy::Action restored = fmnPolicy.update(fmnRestricted, {});
        expect(qPrintable(method + QStringLiteral(" restores when returning to FMN")),
               restored.kind == AetherDspModePolicy::ActionKind::Enable
                   && restored.method == method);

        fmnPolicy.noteUserOverride();
        fmnPolicy.update(false, {});
        expect(qPrintable(method + QStringLiteral(" manual off clears pending recall")),
               fmnPolicy.methodForPersistence({}).isEmpty());
        fmnPolicy.update(true, {});
        expect(qPrintable(method + QStringLiteral(" manual off survives a mode round trip")),
               fmnPolicy.update(false, {}).kind == AetherDspModePolicy::ActionKind::None);
    }

    expect("unpopulated audible slice does not interrupt voice NR",
           !aetherDspMixRequiresDisable({
               {QStringLiteral("USB"), false, 50.0f},
               {QString(), false, 50.0f},
           }));

    for (const QString& mode :
         {QStringLiteral("DSTR"), QStringLiteral("FDV"),
          QStringLiteral("FDVU"), QStringLiteral("FDVL"),
          QStringLiteral("DRM"), QStringLiteral("FUTURE-WAVEFORM")}) {
        const auto mix = [&mode](bool muted, float gain, bool receiving) {
            return aetherDspMixRequiresDisable({
                {QStringLiteral("USB"), false, 50.0f},
                {mode, muted, gain, receiving},
            });
        };
        expect(qPrintable(mode + QStringLiteral(" audible restricts mix")),
               mix(false, 50.0f, true));
        expect(qPrintable(mode + QStringLiteral(" muted permits mix")),
               !mix(true, 50.0f, true));
        expect(qPrintable(mode + QStringLiteral(" zero gain permits mix")),
               !mix(false, 0.0f, true));
        expect(qPrintable(mode + QStringLiteral(" parked permits mix")),
               !mix(false, 50.0f, false));

        for (const QString& method :
             {QStringLiteral("NR2"), QStringLiteral("NR4"),
              QStringLiteral("MNR"), QStringLiteral("DFNR"),
              QStringLiteral("RN2"), QStringLiteral("BNR"),
              QStringLiteral("NNR")}) {
            AetherDspModePolicy modePolicy;
            modePolicy.update(false, method);
            AetherDspModePolicy::Action a = modePolicy.update(mix(false, 50.0f, true), method);
            expect(qPrintable(mode + u' ' + method + QStringLiteral(" auto-disables")),
                   a.kind == AetherDspModePolicy::ActionKind::Disable && a.method == method);
            a = modePolicy.update(mix(true, 50.0f, true), {});
            expect(qPrintable(mode + u' ' + method + QStringLiteral(" restores when inaudible")),
                   a.kind == AetherDspModePolicy::ActionKind::Enable && a.method == method);
            modePolicy.update(false, method);
            modePolicy.update(true, method);
            modePolicy.noteUserOverride();
            a = modePolicy.update(true, method);
            expect(qPrintable(mode + u' ' + method + QStringLiteral(" honors explicit override")),
                   a.kind == AetherDspModePolicy::ActionKind::None);
        }
    }

    expect("audible CW slice restricts mixed stream",
           aetherDspMixRequiresDisable({
               {QStringLiteral("LSB"), false, 50.0f},
               {QStringLiteral("CW"), false, 50.0f},
           }));
    expect("parked CW slice does not restrict mixed stream",
           !aetherDspMixRequiresDisable({
               {QStringLiteral("USB"), false, 50.0f, true},
               {QStringLiteral("CW"), false, 50.0f, false},
           }));
    expect("resumed CW-R slice restricts mixed stream",
           aetherDspMixRequiresDisable({
               {QStringLiteral("USB"), false, 50.0f, true},
               {QStringLiteral("CWR"), false, 50.0f, true},
           }));
    expect("muted CW slice does not restrict mixed stream",
           !aetherDspMixRequiresDisable({
               {QStringLiteral("LSB"), false, 50.0f},
               {QStringLiteral("CW"), true, 50.0f},
           }));
    expect("zero-gain digital slice does not restrict mixed stream",
           !aetherDspMixRequiresDisable({
               {QStringLiteral("USB"), false, 50.0f},
               {QStringLiteral("DIGU"), false, 0.0f},
           }));

    // An Icom and an HL2 spell upper-side CW "CWU". The suite must come off
    // there exactly as it does for "CW" whenever the mixed stream also carries
    // voice — NNR included, since one model cannot serve both and a voice
    // model attenuates a steady carrier by ~28 dB.
    expect("audible CWU slice restricts mixed stream",
           aetherDspMixRequiresDisable({
               {QStringLiteral("USB"), false, 50.0f},
               {QStringLiteral("CWU"), false, 50.0f},
           }));

    // A digital slice restricts NNR like the six older methods: auto-disabled,
    // and restored when every slice is back on voice.
    {
        AetherDspModePolicy nnrPolicy;
        AetherDspModePolicy::Action a =
            nnrPolicy.update(true, QStringLiteral("NNR"));
        expect("a digital slice disables NNR",
               a.kind == AetherDspModePolicy::ActionKind::Disable
                   && a.method == QStringLiteral("NNR"));
        a = nnrPolicy.update(false, QString());
        expect("returning to voice restores NNR",
               a.kind == AetherDspModePolicy::ActionKind::Enable
                   && a.method == QStringLiteral("NNR"));
    }

    // The radio sends one mixed stream and NNR runs one model on it, so the
    // action and the main RX slot both come from the audible mix. Slice order
    // stands for which one is active: neither may change the outcome.
    struct MixCase {
        const char* name;
        QList<AetherDspSliceAudioState> slices;
        bool nnrRuns;
        bool cwSlot;
    };
    const AetherDspSliceAudioState usb{QStringLiteral("USB"), false, 50.0f};
    const AetherDspSliceAudioState mutedUsb{QStringLiteral("USB"), true, 50.0f};
    const AetherDspSliceAudioState silentUsb{QStringLiteral("USB"), false, 0.0f};
    const AetherDspSliceAudioState digu{QStringLiteral("DIGU"), false, 50.0f};
    const QList<MixCase> mixCases{
        {"USB active + audible CW: NNR off", {usb, {QStringLiteral("CW"), false, 50.0f}}, false, false},
        {"audible CW active + USB: NNR off", {{QStringLiteral("CW"), false, 50.0f}, usb}, false, false},
        {"CW alone: NNR on, CW slot", {{QStringLiteral("CW"), false, 50.0f}}, true, true},
        {"CWU alone: NNR on, CW slot", {{QStringLiteral("CWU"), false, 50.0f}}, true, true},
        {"CWL alone: NNR on, CW slot", {{QStringLiteral("CWL"), false, 50.0f}}, true, true},
        {"CWR alone: NNR on, CW slot", {{QStringLiteral("CWR"), false, 50.0f}}, true, true},
        {"muted active USB + audible CW: NNR on, CW slot",
         {mutedUsb, {QStringLiteral("CW"), false, 50.0f}}, true, true},
        {"audible CW + muted USB: NNR on, CW slot",
         {{QStringLiteral("CW"), false, 50.0f}, mutedUsb}, true, true},
        {"zero-gain USB + audible CWL: NNR on, CW slot",
         {silentUsb, {QStringLiteral("CWL"), false, 50.0f}}, true, true},
        {"CW + CWU: NNR on, CW slot",
         {{QStringLiteral("CW"), false, 50.0f}, {QStringLiteral("CWU"), false, 50.0f}}, true, true},
        {"CW + audible DIGU: NNR off", {{QStringLiteral("CW"), false, 50.0f}, digu}, false, false},
        {"USB alone: NNR on, voice slot", {usb}, true, false},
        // A managed KiwiSDR source runs its own model, so its slice is not in
        // the radio's mix.
        {"USB + CW on its own Kiwi source: NNR on, voice slot",
         {usb, {QStringLiteral("CW"), false, 50.0f, true, true}}, true, false},
        {"CW + USB on its own Kiwi source: NNR on, CW slot",
         {{QStringLiteral("CW"), false, 50.0f}, {QStringLiteral("USB"), false, 50.0f, true, true}},
         true, true},
        // Off for the Kiwi's digital audio; the main mix alone is CW, so the
        // slot the next enable would seed with is the CW one.
        {"CW + DIGU on its own Kiwi source: NNR off",
         {{QStringLiteral("CW"), false, 50.0f}, {QStringLiteral("DIGU"), false, 50.0f, true, true}},
         false, true},
    };
    for (const MixCase& c : mixCases) {
        const AetherDspMixState mix = aetherDspMixState(c.slices);
        AetherDspModePolicy p;
        p.update(false, QStringLiteral("NNR"), false);
        const AetherDspModePolicy::Action a =
            p.update(mix.restricted, QStringLiteral("NNR"), mix.cwOnly);
        const bool runs = a.kind == AetherDspModePolicy::ActionKind::None;
        expect(c.name, runs == c.nnrRuns);
        expect(c.name, mix.mainRxCw == c.cwSlot);
        // The invariant the two used to break: NNR never runs a voice slot
        // while CW is audible in the radio's mix.
        bool mainCwAudible = false;
        for (const AetherDspSliceAudioState& slice : c.slices) {
            mainCwAudible = mainCwAudible
                || (!slice.ownSource && !slice.muted && slice.gain > 0.0f
                    && slice.mode.startsWith(QLatin1String("CW")));
        }
        expect(c.name, !(runs && mainCwAudible && !mix.mainRxCw));
        for (int choice : {0, 1}) {
            const int slot = Nnr::modelSlotFor(choice, mix.mainRxCw);
            expect(c.name, slot == choice + (c.cwSlot ? 2 : 0));
        }
    }

    // Every other method still comes off in a CW-only mix.
    for (const QString& method :
         {QStringLiteral("NR2"), QStringLiteral("NR4"), QStringLiteral("MNR"),
          QStringLiteral("DFNR"), QStringLiteral("RN2"), QStringLiteral("BNR")}) {
        const AetherDspMixState mix = aetherDspMixState({{QStringLiteral("CW"), false, 50.0f}});
        AetherDspModePolicy p;
        p.update(false, method, false);
        const AetherDspModePolicy::Action a = p.update(mix.restricted, method, mix.cwOnly);
        expect(qPrintable(method + QStringLiteral(" still auto-disables in CW alone")),
               a.kind == AetherDspModePolicy::ActionKind::Disable && a.method == method);
    }

    // CW alone keeps NNR and returns to voice untouched; adding audible voice
    // to the CW turns it off, and taking the voice away again restores it.
    {
        AetherDspModePolicy p;
        p.update(false, QStringLiteral("NNR"), false);
        expect("USB -> CW keeps NNR",
               p.update(true, QStringLiteral("NNR"), true).kind
                   == AetherDspModePolicy::ActionKind::None);
        AetherDspModePolicy::Action a = p.update(true, QStringLiteral("NNR"), false);
        expect("an audible USB slice beside the CW disables NNR",
               a.kind == AetherDspModePolicy::ActionKind::Disable);
        a = p.update(true, {}, true);
        expect("muting the USB slice restores NNR on CW",
               a.kind == AetherDspModePolicy::ActionKind::Enable
                   && a.method == QStringLiteral("NNR"));
        p.update(true, QStringLiteral("NNR"), true);
        expect("CW -> USB leaves NNR untouched",
               p.update(false, QStringLiteral("NNR"), false).kind
                   == AetherDspModePolicy::ActionKind::None);
    }

    // The queued-disable race: DIGU disables NNR, but CW arrives before the
    // disable lands. The restore must not be lost, and Off must not persist.
    {
        AetherDspModePolicy p;
        AetherDspModePolicy::Action a = p.update(false, QStringLiteral("NNR"), false);
        expect("race: USB keeps NNR", a.kind == AetherDspModePolicy::ActionKind::None);
        a = p.update(true, QStringLiteral("NNR"), false);
        expect("race: DIGU disables NNR",
               a.kind == AetherDspModePolicy::ActionKind::Disable);
        a = p.update(true, QStringLiteral("NNR"), true);
        expect("race: CW before the disable lands queues a restore",
               a.kind == AetherDspModePolicy::ActionKind::Enable
                   && a.method == QStringLiteral("NNR"));
        expect("race: NNR stays the persisted choice while the disable is in flight",
               p.methodForPersistence(QStringLiteral("NNR")) == QStringLiteral("NNR"));
        a = p.update(true, {}, true);
        expect("race: after the disable lands NNR is restored",
               a.kind == AetherDspModePolicy::ActionKind::Enable
                   && a.method == QStringLiteral("NNR"));
        expect("race: Off is not persisted",
               p.methodForPersistence({}) == QStringLiteral("NNR"));
        p.update(true, QStringLiteral("NNR"), true);
        expect("race: USB afterwards keeps NNR",
               p.update(false, QStringLiteral("NNR"), false).kind
                   == AetherDspModePolicy::ActionKind::None
                   && p.methodForPersistence(QStringLiteral("NNR")) == QStringLiteral("NNR"));
    }

    // A real manual Off in a CW-only mix stays off, even across DIGU and back.
    {
        AetherDspModePolicy p;
        p.update(true, QStringLiteral("NNR"), true);
        p.noteUserOverride();
        expect("manual NNR off in CW is not undone",
               p.update(true, {}, true).kind == AetherDspModePolicy::ActionKind::None);
        p.update(true, {}, false);
        expect("manual NNR off in CW survives DIGU and back",
               p.update(true, {}, true).kind == AetherDspModePolicy::ActionKind::None
                   && p.methodForPersistence({}).isEmpty());
    }

    // NNR switched on in a CW-only mix was chosen for CW: CW -> DIGU still
    // disables it, and the return to CW restores it.
    {
        AetherDspModePolicy p;
        p.update(true, {}, true);
        p.noteUserOverride();
        AetherDspModePolicy::Action a = p.update(true, QStringLiteral("NNR"), true);
        expect("NNR enabled in CW runs", a.kind == AetherDspModePolicy::ActionKind::None);
        a = p.update(true, QStringLiteral("NNR"), false);
        expect("NNR enabled in CW is disabled by CW -> DIGU",
               a.kind == AetherDspModePolicy::ActionKind::Disable
                   && a.method == QStringLiteral("NNR"));
        a = p.update(true, {}, true);
        expect("and DIGU -> CW restores it",
               a.kind == AetherDspModePolicy::ActionKind::Enable
                   && a.method == QStringLiteral("NNR"));
    }
    // A manual NNR enable in DIGU still overrides, as before.
    {
        AetherDspModePolicy p;
        p.update(true, {}, false);
        p.noteUserOverride();
        expect("manual NNR in DIGU overrides",
               p.update(true, QStringLiteral("NNR"), false).kind
                   == AetherDspModePolicy::ActionKind::None);
        p.update(true, QStringLiteral("NNR"), true);
        expect("and the override survives a CW-only visit back to DIGU",
               p.update(true, QStringLiteral("NNR"), false).kind
                   == AetherDspModePolicy::ActionKind::None);
    }
    // A manual NR2 in a CW-only mix overrides there, as on main.
    {
        AetherDspModePolicy p;
        p.update(true, QStringLiteral("NNR"), true);
        p.noteUserOverride();
        expect("manual NR2 in CW overrides",
               p.update(true, QStringLiteral("NR2"), true).kind
                   == AetherDspModePolicy::ActionKind::None);
    }

    AetherDspModePolicy policy;
    AetherDspModePolicy::Action action =
        policy.update(false, QStringLiteral("NR2"));
    expect("compatible mode does not change NR2",
           action.kind == AetherDspModePolicy::ActionKind::None);

    action = policy.update(true, QStringLiteral("NR2"));
    expect("restriction visibly disables selected method",
           action.kind == AetherDspModePolicy::ActionKind::Disable
               && action.method == QStringLiteral("NR2"));
    expect("automatic disable persists original selection",
           policy.methodForPersistence({}) == QStringLiteral("NR2"));

    action = policy.update(true, {});
    expect("continued restriction does not repeat disable",
           action.kind == AetherDspModePolicy::ActionKind::None);

    action = policy.update(false, {});
    expect("clearing restriction restores selected method",
           action.kind == AetherDspModePolicy::ActionKind::Enable
               && action.method == QStringLiteral("NR2"));
    expect("pending restore remains persistent until engine confirms it",
           policy.methodForPersistence({}) == QStringLiteral("NR2"));
    action = policy.update(false, QStringLiteral("NR2"));
    expect("engine confirmation completes automatic restore",
           action.kind == AetherDspModePolicy::ActionKind::None
               && policy.methodForPersistence(QStringLiteral("NR2"))
                      == QStringLiteral("NR2"));

    action = policy.update(true, QStringLiteral("RN2"));
    expect("new restriction remembers current method",
           action.kind == AetherDspModePolicy::ActionKind::Disable
               && action.method == QStringLiteral("RN2"));
    policy.noteUserOverride();
    action = policy.update(true, QStringLiteral("NR4"));
    expect("user override wins while restriction remains",
           action.kind == AetherDspModePolicy::ActionKind::None);
    expect("user override replaces automatic persistence memory",
           policy.methodForPersistence(QStringLiteral("NR4"))
               == QStringLiteral("NR4"));
    action = policy.update(false, QStringLiteral("NR4"));
    expect("user override is not replaced when restriction clears",
           action.kind == AetherDspModePolicy::ActionKind::None);

    // A restored method can be replaced before another policy update observes
    // its enable. The new selection must own the next restriction and recall.
    AetherDspModePolicy selectionPolicy;
    selectionPolicy.update(true, QStringLiteral("NNR"));
    selectionPolicy.update(false, {});
    selectionPolicy.noteUserOverride();
    selectionPolicy.update(false, QStringLiteral("DFNR"));
    expect("voice-mode user selection replaces pending restore memory",
           selectionPolicy.methodForPersistence(QStringLiteral("DFNR"))
               == QStringLiteral("DFNR"));
    action = selectionPolicy.update(true, QStringLiteral("DFNR"));
    expect("next restriction disables the newly selected method",
           action.kind == AetherDspModePolicy::ActionKind::Disable
               && action.method == QStringLiteral("DFNR"));
    action = selectionPolicy.update(false, {});
    expect("return to voice restores the new selection",
           action.kind == AetherDspModePolicy::ActionKind::Enable
               && action.method == QStringLiteral("DFNR"));

    // Restore, then a restriction that recurs BEFORE the engine confirms the
    // enable (rapid mode churn). The restored method is still remembered, but a
    // fresh restriction must re-disable it rather than silently skip and leave
    // it processing a CW/digital stream.
    AetherDspModePolicy racePolicy;
    racePolicy.update(true, QStringLiteral("NR2"));   // disable, remembers NR2
    action = racePolicy.update(false, {});            // restore -> Enable, keeps NR2
    expect("race: clearing restriction emits restore",
           action.kind == AetherDspModePolicy::ActionKind::Enable
               && action.method == QStringLiteral("NR2"));
    action = racePolicy.update(true, QStringLiteral("NR2")); // re-restrict before clear
    expect("race: re-restriction before engine confirm re-disables",
           action.kind == AetherDspModePolicy::ActionKind::Disable
               && action.method == QStringLiteral("NR2"));

    // A pending restore replaced by a method switched on without a user
    // gesture (an AetherRX profile or preset load): the method now running in
    // a compatible mode owns the memory, so the next restriction disables it
    // instead of skipping it while the stale NNR is still remembered.
    AetherDspModePolicy profilePolicy;
    profilePolicy.update(true, QStringLiteral("NNR"));   // disable, remembers NNR
    profilePolicy.update(false, {});                      // restore -> Enable NNR
    action = profilePolicy.update(false, QStringLiteral("RN2"));  // profile load
    expect("profile: another compatible method replaces the pending restore",
           action.kind == AetherDspModePolicy::ActionKind::None
               && profilePolicy.methodForPersistence(QStringLiteral("RN2"))
                      == QStringLiteral("RN2"));
    action = profilePolicy.update(true, QStringLiteral("RN2"));
    expect("profile: next restriction disables the loaded method",
           action.kind == AetherDspModePolicy::ActionKind::Disable
               && action.method == QStringLiteral("RN2"));

    // The same load while still restricted: NNR is remembered from the CW
    // disable, then a profile switches RN2 on in CW. RN2 must come off too.
    AetherDspModePolicy restrictedLoad;
    restrictedLoad.update(true, QStringLiteral("NNR"));   // disable, remembers NNR
    action = restrictedLoad.update(true, QStringLiteral("RN2"));
    expect("profile in CW: a loaded method is disabled under restriction",
           action.kind == AetherDspModePolicy::ActionKind::Disable
               && action.method == QStringLiteral("RN2"));
    action = restrictedLoad.update(false, {});
    expect("profile in CW: the loaded method is the one restored",
           action.kind == AetherDspModePolicy::ActionKind::Enable
               && action.method == QStringLiteral("RN2"));

    return failures == 0 ? 0 : 1;
}
