// When the Flex-shaped voice controls may write into the SHARED client DSP.
//
// PROC and the 8-band graphic EQ drive the same ClientComp/ClientEq the Aetherial
// strip edits (#4609), and the strip's state persists under its own keys. So a
// connection edge that pushes the models unconditionally writes defaults over the
// operator's saved audio chain, and a family-swap unwind that fires
// unconditionally switches off a chain this code never touched.
//
// Each failure is one term of the predicates in core/HostVoiceChainPolicy.h,
// which this suite exercises directly: MainWindow evaluates the same functions,
// and the GUI link is not a test target (the limitation
// tests/radio_capability_gating_test.cpp documents). The graphic EQ's own
// persistence is in tests/graphic_eq_persistence_test.cpp.

#include "core/HostVoiceChainPolicy.h"

#include <cstdio>

using AetherSDR::graphicEqMirrorAllowed;
using AetherSDR::graphicEqPersistAllowed;
using AetherSDR::graphicEqReloadRequired;
using AetherSDR::restoredGraphicEqHoldsLayout;
using AetherSDR::hostVoiceChainRepushAllowed;
using AetherSDR::hostVoiceChainUnwindRequired;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) ++g_failures;
}

// Named for readability at the call sites below.
constexpr bool kConnected = true;
constexpr bool kDisconnected = false;
constexpr bool kHostModulates = true;
constexpr bool kRadioModulates = false;
constexpr bool kRadioControl = true;
constexpr bool kLocalControl = false;
constexpr bool kOwned = true;
constexpr bool kNotOwned = false;
constexpr bool kRadioModel = true;
constexpr bool kClientModel = false;

}  // namespace

int main()
{
    // ── The re-push ────────────────────────────────────────────────────────
    //
    // THE REGRESSION THIS PINS: without the ownership term every HL2 connect
    // pushed EqualizerModel's construction default — eight bands at 0 dB with
    // both enables false — over the operator's persisted ClientEq slots 0..7,
    // and switched the strip's EQ and compressor off, for someone who had never
    // opened either applet. Drop `chainOwned` from the predicate and this fails.
    check(!hostVoiceChainRepushAllowed(kConnected, kHostModulates, kNotOwned),
          "a connect does NOT push voice-chain defaults the operator never set");
    check(hostVoiceChainRepushAllowed(kConnected, kHostModulates, kOwned),
          "a connect DOES re-push what the operator actually moved");

    // The other two terms still have to hold on their own.
    check(!hostVoiceChainRepushAllowed(kDisconnected, kHostModulates, kOwned),
          "a disconnect never re-pushes");
    check(!hostVoiceChainRepushAllowed(kConnected, kRadioModulates, kOwned),
          "a radio that modulates its own audio is never pushed to (no double EQ)");

    // ── The unwind ─────────────────────────────────────────────────────────
    //
    // THE REGRESSION THIS PINS: hostModulates is false for a Flex, so a plain
    // Flex connect falls through to the unwind branch — as does every Flex
    // disconnect. Unbounded, that disabled the operator's own Aetherial RX EQ,
    // TX EQ and TX compressor on a session that never went near an HL2. Those
    // tiles are family-agnostic by design: on a radio
    // with no hardware DSP they are the only audio DSP there is, and a Flex's
    // receive audio runs through ClientEq like every other family's.
    check(!hostVoiceChainUnwindRequired(kConnected, kRadioModulates, kRadioControl,
                                        kNotOwned),
          "a plain Flex connect leaves the operator's Aetherial chain alone");
    check(!hostVoiceChainUnwindRequired(kDisconnected, kRadioModulates, kRadioControl,
                                        kNotOwned),
          "a plain Flex disconnect leaves the operator's Aetherial chain alone");

    // The case the unwind exists for: graphic EQ moved on an HL2, then a Flex
    // attaches in the same process. Every apply now returns early on the family
    // check, but ClientEq still holds our eight peaking filters and is still
    // enabled — the radio's hardware EQ and ours would both apply.
    check(hostVoiceChainUnwindRequired(kConnected, kRadioModulates, kRadioControl,
                                       kOwned),
          "a Flex attaching after an HL2 session takes our layout out of circuit");

    // Not on a Flex: nothing double-applies, so nothing is disabled. This is the
    // ordinary HL2 disconnect, where the operator's bands must survive for the
    // reconnect to restore them.
    check(!hostVoiceChainUnwindRequired(kDisconnected, kRadioModulates,
                                        kLocalControl, kOwned),
          "an HL2 disconnect leaves the operator's bands in place for reconnect");

    check(!hostVoiceChainUnwindRequired(kDisconnected, kRadioModulates,
                                         kRadioControl, kOwned),
          "disconnect cannot assign an effect to a new owner");

    // Still on the host-modulating backend: the mapping is exactly where it
    // belongs, whatever else the edge says.
    check(!hostVoiceChainUnwindRequired(kConnected, kHostModulates, kRadioControl,
                                        kOwned),
          "a host-modulating backend is never unwound out from under itself");

    // The two are mutually exclusive on every input — one edge must never both
    // re-push the operator's layout and take it out of circuit.
    for (int bits = 0; bits < 16; ++bits) {
        const bool connected = bits & 1;
        const bool hostModulates = bits & 2;
        const bool radioOwnsControl = bits & 4;
        const bool owned = bits & 8;
        if (hostVoiceChainRepushAllowed(connected, hostModulates, owned)
            && hostVoiceChainUnwindRequired(connected, hostModulates, radioOwnsControl,
                                            owned)) {
            std::printf("[FAIL] push and unwind both true for bits %d\n", bits);
            ++g_failures;
        }
    }
    check(true, "no input both re-pushes and unwinds");

    // ── A layout from a restored graphic EQ ─ ───────────────────────────────
    //
    // An all-default restore is an operator who never used the applet:
    // re-pushing it writes eight flat bands over their strip.
    check(!restoredGraphicEqHoldsLayout(false, false),
          "restored EQ: all bands 0 dB and both enables off holds no layout");
    check(restoredGraphicEqHoldsLayout(true, false),
          "restored EQ: a band off 0 dB holds a layout");
    check(restoredGraphicEqHoldsLayout(false, true),
          "restored EQ: an enable alone holds a layout");

    // ── Writing the graphic EQ to settings ─────────────────────────────────
    check(graphicEqPersistAllowed(kConnected, kHostModulates, kClientModel),
          "persist: saved while connected to a host-modulating backend");
    check(!graphicEqPersistAllowed(kConnected, kRadioModulates, kClientModel),
          "persist: never saved from a radio that keeps its own EQ");
    check(!graphicEqPersistAllowed(kDisconnected, kHostModulates, kClientModel),
          "persist: never saved while disconnected");
    check(!graphicEqPersistAllowed(kConnected, kHostModulates, kRadioModel),
          "persist: never saved while the model holds a Flex's EQ");

    // ── Reloading the saved layout after a Flex ────────────────────────────
    check(graphicEqReloadRequired(kConnected, kHostModulates, kRadioModel),
          "reload: a host-modulating connect after a Flex reloads the saved layout");
    check(!graphicEqReloadRequired(kConnected, kHostModulates, kClientModel),
          "reload: not when the model already holds the client's layout");
    check(!graphicEqReloadRequired(kConnected, kRadioModulates, kRadioModel),
          "reload: never on a radio that keeps its own EQ");
    check(!graphicEqReloadRequired(kDisconnected, kHostModulates, kRadioModel),
          "reload: never on a disconnect");

    // On every input, an edge that may save never needs a reload first.
    for (int bits = 0; bits < 8; ++bits) {
        const bool connected = bits & 1;
        const bool hostModulates = bits & 2;
        const bool fromRadio = bits & 4;
        if (graphicEqPersistAllowed(connected, hostModulates, fromRadio)
            && graphicEqReloadRequired(connected, hostModulates, fromRadio)) {
            std::printf("[FAIL] persist and reload both true for bits %d\n", bits);
            ++g_failures;
        }
    }
    check(true, "no input both saves and still needs a reload");

    // ── Mirroring the strip's enables onto the graphic EQ ──────────────────
    //
    // A strip whose ClientEq the graphic EQ never wrote must not light the EQ
    // applet's ON button. Drop `chainOwned` from the predicate and this fails.
    check(!graphicEqMirrorAllowed(kHostModulates, kOwned, kRadioControl),
          "a radio-owned EQ path cannot be overwritten by the host mirror");
    check(!graphicEqMirrorAllowed(kHostModulates, kNotOwned),
          "mirror: not while the graphic EQ does not own the strip's bands");
    check(graphicEqMirrorAllowed(kHostModulates, kOwned),
          "mirror: the applet follows the strip once the graphic EQ owns its bands");
    check(!graphicEqMirrorAllowed(kRadioModulates, kOwned),
          "mirror: never from a radio that keeps its own EQ");

    if (g_failures == 0)
        std::printf("host_voice_chain_policy_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
