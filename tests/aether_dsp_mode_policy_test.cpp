#include "core/AetherDspModePolicy.h"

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
    // there exactly as it does for "CW".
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

    // NNR has CW-trained models, so a mix restricted only by CW leaves it
    // running; every other method still comes off there.
    for (const QString& cwMode :
         {QStringLiteral("CW"), QStringLiteral("CWU"), QStringLiteral("CWL")}) {
        const QList<AetherDspSliceAudioState> cwMix{
            {QStringLiteral("USB"), false, 50.0f},
            {cwMode, false, 50.0f},
        };
        expect(qPrintable(cwMode + QStringLiteral(" alone restricts only by CW")),
               aetherDspMixRequiresDisable(cwMix) && aetherDspMixRestrictedOnlyByCw(cwMix));
        for (const QString& method :
             {QStringLiteral("NR2"), QStringLiteral("NR4"), QStringLiteral("MNR"),
              QStringLiteral("DFNR"), QStringLiteral("RN2"), QStringLiteral("BNR"),
              QStringLiteral("NNR")}) {
            AetherDspModePolicy cwPolicy;
            cwPolicy.update(false, method, false);
            const AetherDspModePolicy::Action a = cwPolicy.update(
                aetherDspMixRequiresDisable(cwMix), method,
                aetherDspMixRestrictedOnlyByCw(cwMix));
            if (method == QStringLiteral("NNR")) {
                expect(qPrintable(cwMode + QStringLiteral(" leaves NNR running")),
                       a.kind == AetherDspModePolicy::ActionKind::None);
                expect(qPrintable(cwMode + QStringLiteral(" NNR returns to voice untouched")),
                       cwPolicy.update(false, method, false).kind
                           == AetherDspModePolicy::ActionKind::None);
            } else {
                expect(qPrintable(cwMode + u' ' + method + QStringLiteral(" still auto-disables")),
                       a.kind == AetherDspModePolicy::ActionKind::Disable
                           && a.method == method);
            }
        }
    }
    expect("CW beside an audible digital slice is not CW-only",
           !aetherDspMixRestrictedOnlyByCw({
               {QStringLiteral("CW"), false, 50.0f},
               {QStringLiteral("DIGU"), false, 50.0f},
           }));
    expect("CW beside a muted digital slice is CW-only",
           aetherDspMixRestrictedOnlyByCw({
               {QStringLiteral("CW"), false, 50.0f},
               {QStringLiteral("DIGU"), true, 50.0f},
           }));
    expect("an unrestricted voice mix is not CW-only",
           !aetherDspMixRestrictedOnlyByCw({{QStringLiteral("USB"), false, 50.0f}}));

    // A digital slice disables NNR; once only CW restricts the mix, NNR comes
    // back, and is forgotten after it is seen running there.
    {
        AetherDspModePolicy p;
        p.update(false, QStringLiteral("NNR"), false);
        AetherDspModePolicy::Action a = p.update(true, QStringLiteral("NNR"), false);
        expect("CW + digital disables NNR",
               a.kind == AetherDspModePolicy::ActionKind::Disable);
        a = p.update(true, {}, true);
        expect("digital muted, CW remaining restores NNR",
               a.kind == AetherDspModePolicy::ActionKind::Enable
                   && a.method == QStringLiteral("NNR"));
        p.update(true, QStringLiteral("NNR"), true);
        expect("NNR seen running in CW clears the restore memory",
               p.methodForPersistence(QStringLiteral("NNR")) == QStringLiteral("NNR")
                   && p.update(false, QStringLiteral("NNR"), false).kind
                          == AetherDspModePolicy::ActionKind::None);
    }
    // Switched off by hand in CW, NNR stays off.
    {
        AetherDspModePolicy p;
        p.update(true, QStringLiteral("NNR"), true);
        p.noteUserOverride();
        expect("manual NNR off in CW is not undone",
               p.update(true, {}, true).kind == AetherDspModePolicy::ActionKind::None);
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
