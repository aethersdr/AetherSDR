// PROC and the shared TX compressor on a host-modulating backend (#7711).
//
// The compressor's enable persists (ClientCompTxEnabled); PROC does not, so a
// fresh TransmitModel holds PROC off while the strip's compressor comes up on.
// A mic-state movement before the 20 Hz mirror has run must not switch the
// compressor off. The HL2 produces one on every connect whose remembered mic
// level is not 50 (Hl2Backend::pushInitialState, the staged restore).
//
// Chain below is MainWindow's wiring (applySpeechProcessorToClientComp and the
// connect edge in wireHostModulatedVoiceChain): every decision, the caches
// included, comes from procCompressorStep() and procOnConnect(), the functions
// MainWindow calls; the GUI link is not a test target. Real TransmitModel and
// ClientComp, no socket.

#include "core/ClientComp.h"
#include "core/HostVoiceChainPolicy.h"
#include "core/backends/TransmitDelta.h"
#include "models/TransmitModel.h"

#include <QCoreApplication>
#include <QObject>
#include <QSignalSpy>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        ++g_failures;
    }
}

// Exercise the same compressor policy and signal ordering as MainWindow.
struct Chain {
    TransmitModel tx;
    ClientComp comp;
    bool hostModulates{true};    // a host-modulating backend is attached
    bool owned{false};           // m_hostCompressorOwned
    int appliedLevel{-1};        // m_procAppliedLevel
    bool movedWhileAway{false};  // m_procMovedWhileAway
    bool otherRadio{false};      // a radio that is not host-modulating is connected

    explicit Chain(bool compressorSaved)
    {
        // AudioEngine::loadClientCompSettings() at startup.
        comp.setEnabled(compressorSaved);
        QObject::connect(&tx, &TransmitModel::speechProcessorCommandIssued, &tx,
                         [this] { apply(true); });
        QObject::connect(&tx, &TransmitModel::micStateChanged, &tx,
                         [this] { apply(false); });
    }

    void apply(bool operatorIntent)
    {
        if (!hostModulates) {
            if (operatorIntent && !otherRadio) {
                movedWhileAway = true;
            }
            return;
        }
        const int level = tx.speechProcessorLevel();
        const ProcCompressorStep step = procCompressorStep(
            operatorIntent, tx.speechProcessorEnable(), level, comp.isEnabled(),
            appliedLevel);
        if (step.writePreset) {
            const ProcCompressorPreset p = procCompressorPreset(level);
            comp.setThresholdDb(p.thresholdDb);
            comp.setRatio(p.ratio);
            comp.setMakeupDb(p.makeupDb);
            comp.setAttackMs(p.attackMs);
            comp.setReleaseMs(p.releaseMs);
            comp.setKneeDb(p.kneeDb);
        }
        if (comp.isEnabled() != step.enable) {
            comp.setEnabled(step.enable);
        }
        appliedLevel = step.appliedLevel;
        if (operatorIntent) {
            owned = true;
        }
    }

    // The host-modulating connect edge.
    void connectEdge()
    {
        hostModulates = true;
        otherRadio = false;
        const ProcConnectStep step = procOnConnect(true, true, owned, movedWhileAway,
                                                   tx.speechProcessorLevel(),
                                                   appliedLevel);
        movedWhileAway = false;
        appliedLevel = step.appliedLevel;
        if (step.repush) {
            apply(true);
        }
    }

    void otherConnectEdge(bool radioOwnsProcessor)
    {
        hostModulates = false;
        otherRadio = true;
        appliedLevel = procAppliedLevelOnOtherConnect(true, false, appliedLevel);
        movedWhileAway = false;   // that radio takes the move
        if (hostVoiceChainUnwindRequired(true, false, radioOwnsProcessor, owned)) {
            comp.setEnabled(false);
            owned = false;
        }
    }

    // The 50 ms m_hostVoiceChainTimer tick: compressor -> PROC.
    void mirrorTick()
    {
        tx.applySpeechProcessorState(comp.isEnabled(), tx.speechProcessorLevel());
    }

    // The operator's own strip settings, distinct from every preset.
    void stripSettings()
    {
        comp.setThresholdDb(-10.0f);
        comp.setRatio(3.0f);
        comp.setMakeupDb(2.0f);
    }

    bool holdsStrip() const
    {
        return comp.thresholdDb() == -10.0f && comp.ratio() == 3.0f
            && comp.makeupDb() == 2.0f;
    }

    bool holdsPreset(float thresholdDb, float ratio, float makeupDb) const
    {
        return comp.thresholdDb() == thresholdDb && comp.ratio() == ratio
            && comp.makeupDb() == makeupDb;
    }
};

TransmitDelta micLevelDelta(int level)
{
    TransmitDelta d;
    d.micLevel = level;
    return d;
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // ── The reported sequence ──────────────────────────────────────────────
    {
        Chain c(/*compressorSaved=*/true);
        c.connectEdge();
        check(!c.tx.speechProcessorEnable(),
              "precondition: PROC starts off (not persisted)");
        check(c.tx.micLevel() == 50, "precondition: model mic level starts at 50");
        // Fresh launch: nothing owned, so the connect edge does not re-push.
        check(!hostVoiceChainRepushAllowed(true, true, false),
              "precondition: a fresh connect does not re-push PROC");

        QSignalSpy micState(&c.tx, &TransmitModel::micStateChanged);
        // The HL2's staged mic-level restore, before the first mirror tick.
        c.tx.applyChanges(micLevelDelta(100));
        check(micState.count() == 1, "a restored mic level of 100 emits micStateChanged");
        check(c.comp.isEnabled(),
              "a mic-state change before the first mirror tick leaves the "
              "saved compressor ON (#7711)");

        c.mirrorTick();
        check(c.comp.isEnabled() && c.tx.speechProcessorEnable(),
              "after the mirror tick PROC shows the compressor's ON");
    }

    // ── Control: a restored level equal to the default emits nothing ───────
    {
        Chain c(/*compressorSaved=*/true);
        QSignalSpy micState(&c.tx, &TransmitModel::micStateChanged);
        c.tx.applyChanges(micLevelDelta(50));
        check(micState.count() == 0, "control: mic level 50 emits no micStateChanged");
        check(c.comp.isEnabled(), "control: mic level 50 leaves the compressor ON");
    }

    // ── A saved-off compressor is not switched on by a stale PROC ──────────
    {
        Chain c(/*compressorSaved=*/false);
        // A model holding PROC on from an earlier session (e.g. a Flex's status).
        TransmitDelta procOn;
        procOn.speechProcEnable = true;
        c.tx.applyChanges(procOn);
        check(!c.comp.isEnabled(),
              "an observed PROC change does not switch a saved-off compressor on");
    }

    // ── The operator still drives the compressor through PROC ──────────────
    {
        Chain c(/*compressorSaved=*/true);
        c.connectEdge();
        c.mirrorTick();
        c.tx.setSpeechProcessorEnable(false);
        check(!c.comp.isEnabled(), "operator PROC off switches the compressor off");
        c.tx.setSpeechProcessorEnable(true);
        check(c.comp.isEnabled(), "operator PROC on switches the compressor on");
        // A later mic movement observes, and leaves the operator's choice.
        c.tx.applyChanges(micLevelDelta(80));
        check(c.comp.isEnabled(), "a mic move after an operator PROC on keeps it on");
    }

    // ── A level the operator picks with PROC on reaches the compressor ─────
    {
        Chain c(/*compressorSaved=*/true);
        c.stripSettings();
        c.connectEdge();
        c.mirrorTick();
        check(c.tx.speechProcessorEnable() && c.holdsStrip(),
              "precondition: PROC mirrors the strip's ON, strip settings intact");
        c.tx.setSpeechProcessorLevel(1);
        check(c.holdsPreset(-24.0f, 4.0f, 8.0f) && c.comp.isEnabled(),
              "NOR -> DX with PROC on writes the DX preset");
        c.tx.setSpeechProcessorLevel(2);
        check(c.holdsPreset(-30.0f, 6.0f, 12.0f) && c.comp.isEnabled(),
              "DX -> DX+ with PROC on writes the DX+ preset");
        c.tx.setSpeechProcessorLevel(0);
        check(c.holdsPreset(-18.0f, 2.5f, 4.0f),
              "DX+ -> NOR with PROC on writes the NOR preset");
    }

    // ── PROC off -> on alone keeps the strip's own settings ────────────────
    {
        Chain c(/*compressorSaved=*/false);
        c.stripSettings();
        c.connectEdge();
        c.tx.setSpeechProcessorEnable(true);
        check(c.comp.isEnabled() && c.holdsStrip(),
              "first operator PROC on switches on and writes no preset");
        c.tx.setSpeechProcessorEnable(false);
        c.tx.setSpeechProcessorEnable(true);
        check(c.comp.isEnabled() && c.holdsStrip(),
              "operator PROC off then on writes no preset");
    }

    // ── A strip-originated enable writes no preset ─────────────────────────
    {
        Chain c(/*compressorSaved=*/false);
        c.stripSettings();
        c.connectEdge();
        c.tx.setSpeechProcessorLevel(2);  // DX+ chosen while PROC is off
        check(!c.comp.isEnabled() && c.holdsStrip(),
              "a level chosen with PROC off writes nothing yet");
        c.comp.setEnabled(true);          // the strip's compressor button
        c.mirrorTick();
        check(c.tx.speechProcessorEnable() && c.holdsStrip(),
              "the mirror reports the strip's ON without writing a preset");
    }

    // ── A level chosen with PROC off takes effect when PROC goes on ────────
    {
        Chain c(/*compressorSaved=*/false);
        c.stripSettings();
        c.connectEdge();
        c.tx.setSpeechProcessorLevel(1);
        c.tx.setSpeechProcessorEnable(true);
        check(c.comp.isEnabled() && c.holdsPreset(-24.0f, 4.0f, 8.0f),
              "DX chosen with PROC off is written when the operator turns PROC on");
    }

    // ── A Flex's leftover level is not a choice made here ──────────────────
    {
        Chain c(/*compressorSaved=*/false);
        c.stripSettings();
        TransmitDelta flex;
        flex.speechProcLevel = 2;
        c.tx.applyChanges(flex);
        c.connectEdge();
        c.tx.setSpeechProcessorEnable(true);
        check(c.comp.isEnabled() && c.holdsStrip(),
              "a level the model held before this connect is not written on PROC on");
    }

    // ── A level chosen with PROC off survives a reconnect (#7751 review) ───
    {
        Chain c(/*compressorSaved=*/false);
        c.stripSettings();
        c.connectEdge();
        c.tx.setSpeechProcessorLevel(1);      // DX, PROC off: owed
        // Disconnect and reconnect: the backend stays, so nothing is re-pushed.
        c.connectEdge();
        c.tx.setSpeechProcessorEnable(true);
        check(c.comp.isEnabled() && c.holdsPreset(-24.0f, 4.0f, 8.0f),
              "DX chosen with PROC off, then a reconnect: PROC on writes DX");
    }

    for (const bool radioOwnsProcessor : {true, false}) {
        Chain c(/*compressorSaved=*/false);
        c.stripSettings();
        c.connectEdge();
        c.tx.setSpeechProcessorEnable(true);
        c.tx.setSpeechProcessorLevel(1);      // DX written on the HL2
        check(c.owned && c.comp.isEnabled(), "HL2 PROC owns the enabled compressor");
        c.otherConnectEdge(radioOwnsProcessor);
        check(c.owned == !radioOwnsProcessor && c.comp.isEnabled() == !radioOwnsProcessor,
              radioOwnsProcessor ? "a radio processor takes the host compressor out of circuit"
                                 : "a radio without a processor leaves the host compressor alone");
        TransmitDelta other;                  // that radio reports DX+
        other.speechProcLevel = 2;
        c.tx.applyChanges(other);
        c.connectEdge();
        c.tx.setSpeechProcessorEnable(true);
        check(c.comp.isEnabled() && c.holdsPreset(-24.0f, 4.0f, 8.0f),
              "a level reported by another radio does not replace the HL2 preset");
    }

    {
        Chain c(/*compressorSaved=*/true);
        c.stripSettings();
        c.connectEdge();
        c.mirrorTick();
        c.otherConnectEdge(/*radioOwnsProcessor=*/true);
        check(!c.owned && c.comp.isEnabled() && c.holdsStrip(),
              "a radio processor leaves an independent strip compressor enabled");
    }

    // A transmit-capable Icom handles PROC itself. Its edits do not belong
    // to the shared compressor when the HL2 reconnects.
    {
        Chain c(/*compressorSaved=*/false);
        c.stripSettings();
        c.connectEdge();
        c.tx.setSpeechProcessorEnable(true);
        c.tx.setSpeechProcessorLevel(1);      // DX written on the HL2, owned
        c.otherConnectEdge(/*radioOwnsProcessor=*/true);
        check(!c.owned && !c.comp.isEnabled(), "Icom takes over PROC from the HL2");
        c.tx.setSpeechProcessorEnable(false);
        c.tx.setSpeechProcessorLevel(2);
        c.tx.setSpeechProcessorEnable(true);
        c.connectEdge();
        check(!c.comp.isEnabled() && c.holdsPreset(-24.0f, 4.0f, 8.0f),
              "Icom PROC edits leave the host compressor bypassed with its preset intact");
    }

    // ── Reconnect: the strip's choice made while away survives (K5PTB) ─────
    {
        Chain c(/*compressorSaved=*/true);
        c.connectEdge();
        c.tx.setSpeechProcessorEnable(true);  // owned
        c.stripSettings();
        // Disconnect: the mirror stops, the backend (and its capabilities) stay.
        c.comp.setEnabled(false);             // the strip's compressor, offline
        c.connectEdge();
        check(!c.comp.isEnabled() && c.holdsStrip(),
              "a reconnect does not re-push a stale PROC over the strip's OFF");
        c.mirrorTick();
        check(!c.tx.speechProcessorEnable(), "the mirror then shows PROC off");
    }

    // ── Reconnect: a PROC move that found no backend is applied ────────────
    {
        Chain c(/*compressorSaved=*/false);
        c.stripSettings();
        c.connectEdge();
        c.tx.setSpeechProcessorEnable(true);  // owned
        c.tx.setSpeechProcessorEnable(false);
        c.hostModulates = false;              // the backend is gone
        c.tx.setSpeechProcessorLevel(2);
        c.tx.setSpeechProcessorEnable(true);
        check(!c.comp.isEnabled(), "precondition: nothing applied without a backend");
        c.connectEdge();
        check(c.comp.isEnabled() && c.holdsPreset(-30.0f, 6.0f, 12.0f),
              "the next host-modulating connect applies PROC on at DX+");
    }

    // ── The presets themselves ─────────────────────────────────────────────
    {
        constexpr ProcCompressorPreset nor = procCompressorPreset(0);
        constexpr ProcCompressorPreset dxPlus = procCompressorPreset(7);
        static_assert(nor.thresholdDb == -18.0f && nor.ratio == 2.5f
                      && nor.makeupDb == 4.0f);
        static_assert(dxPlus.thresholdDb == -30.0f && dxPlus.ratio == 6.0f
                      && dxPlus.makeupDb == 12.0f);
        static_assert(procCompressorPreset(-1).thresholdDb == -18.0f);
        check(procCompressorPreset(1).attackMs == 5.0f
                  && procCompressorPreset(1).releaseMs == 120.0f
                  && procCompressorPreset(1).kneeDb == 6.0f,
              "DX keeps the 5 ms / 120 ms / 6 dB envelope");
    }

    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED",
                g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
