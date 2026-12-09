// PROC and the shared TX compressor on a host-modulating backend (#7711).
//
// The compressor's enable persists (ClientCompTxEnabled); PROC does not, so a
// fresh TransmitModel holds PROC off while the strip's compressor comes up on.
// A mic-state movement before the 20 Hz mirror has run must not switch the
// compressor off. The HL2 produces one on every connect whose remembered mic
// level is not 50 (Hl2Backend::pushInitialState, the staged restore).
//
// The two slots below are MainWindow's wiring (wireHostModulatedVoiceChain):
// the decision is procCompressorEnable(), the same function it calls; the GUI
// link is not a test target. Real TransmitModel and ClientComp, no socket.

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

// MainWindow::applySpeechProcessorToClientComp's enable write.
void applyProc(const TransmitModel& tx, ClientComp& comp, bool operatorIntent)
{
    const bool enable = procCompressorEnable(operatorIntent,
                                             tx.speechProcessorEnable(),
                                             comp.isEnabled());
    if (comp.isEnabled() != enable) {
        comp.setEnabled(enable);
    }
}

// The 50 ms m_hostVoiceChainTimer tick: compressor -> PROC.
void mirrorTick(TransmitModel& tx, const ClientComp& comp)
{
    tx.applySpeechProcessorState(comp.isEnabled(), tx.speechProcessorLevel());
}

struct Chain {
    TransmitModel tx;
    ClientComp comp;

    explicit Chain(bool compressorSaved)
    {
        // AudioEngine::loadClientCompSettings() at startup.
        comp.setEnabled(compressorSaved);
        QObject::connect(&tx, &TransmitModel::speechProcessorCommandIssued, &tx,
                         [this] { applyProc(tx, comp, true); });
        QObject::connect(&tx, &TransmitModel::micStateChanged, &tx,
                         [this] { applyProc(tx, comp, false); });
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

        mirrorTick(c.tx, c.comp);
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
        mirrorTick(c.tx, c.comp);
        c.tx.setSpeechProcessorEnable(false);
        check(!c.comp.isEnabled(), "operator PROC off switches the compressor off");
        c.tx.setSpeechProcessorEnable(true);
        check(c.comp.isEnabled(), "operator PROC on switches the compressor on");
        // A later mic movement observes, and leaves the operator's choice.
        c.tx.applyChanges(micLevelDelta(80));
        check(c.comp.isEnabled(), "a mic move after an operator PROC on keeps it on");
    }

    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED",
                g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
