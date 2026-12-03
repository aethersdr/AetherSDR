// Regression tests for SliceRecreatePolicy (#3212).
//
// The #3212 bug: on reconnect the radio's GUIClientID session restore brought
// back our panadapter without a slice, "slice list" returned empty, and
// RadioModel unconditionally issued "display panafall create" — leaving a
// second, slice-less panadapter. These tests pin the decision so the duplicate
// PAN cannot silently come back, and lock in that the recreated slice is placed
// at the restored pan's center (not at a possibly-wrong-band LastFrequency).

#include "models/SliceRecreatePolicy.h"

#include <cstdio>
#include <cmath>

using namespace AetherSDR;
using namespace AetherSDR::SliceRecreatePolicy;

namespace {

int failures = 0;

void check(bool condition, const char* name)
{
    if (condition) {
        std::printf("[PASS] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++failures;
    }
}

bool freqEq(double a, double b)
{
    return std::fabs(a - b) < 1e-9;
}

// The exact scenario captured in the issue's support bundle:
//   - radio restored pan 0x40000000 centered on 20m (14.282408 MHz)
//   - "slice list" returned empty (slice was NOT restored)
//   - AppSettings LastFrequency was 28.305 MHz (10m) — a DIFFERENT band
// The fix must reuse the restored pan (no second pan) AND place the slice at the
// pan's center, never at the stale 10m LastFrequency.
void testIssue3212BundleScenario()
{
    Inputs in;
    in.hasRestoredPan = true;
    in.restoredPanCenterMhz = 14.282408;
    in.lastFreqMhz = 28.305000;   // stale, on a different band
    in.lastMode = QStringLiteral("USB");

    const Decision d = decide(in);

    check(d.action == Action::ReuseRestoredPan,
          "3212: restored pan is reused, NOT a second panafall created");
    check(freqEq(d.freqMhz, 14.282408),
          "3212: slice is placed at the restored pan center (14.282408)");
    check(!freqEq(d.freqMhz, 28.305000),
          "3212: slice is NOT placed at the stale 10m LastFrequency");
    check(d.mode == QStringLiteral("USB"), "3212: mode preserved from LastMode");
    check(d.antenna == QStringLiteral("ANT1"), "3212: antenna defaults to ANT1");
}

// First-ever connect / true standalone: no pan exists. We must create a new pan
// and seed it from LastFrequency (or the 14.225 default).
void testNoRestoredPanCreatesNew()
{
    Inputs in;
    in.hasRestoredPan = false;
    in.lastFreqMhz = 7.150000;
    in.lastMode = QStringLiteral("LSB");

    const Decision d = decide(in);

    check(d.action == Action::CreateNewPan,
          "no pan: a fresh panadapter is created");
    check(freqEq(d.freqMhz, 7.150000),
          "no pan: new slice seeded from LastFrequency");
    check(d.mode == QStringLiteral("LSB"), "no pan: mode from LastMode");
}

void testNoRestoredPanNoSettingsUsesDefaults()
{
    Inputs in;
    in.hasRestoredPan = false;
    in.lastFreqMhz = 0.0;     // unset
    in.lastMode = QString();  // unset

    const Decision d = decide(in);

    check(d.action == Action::CreateNewPan, "cold start: creates a pan");
    check(freqEq(d.freqMhz, 14.225000), "cold start: defaults to 14.225 MHz");
    check(d.mode == QStringLiteral("USB"), "cold start: defaults to USB");
    check(d.antenna == QStringLiteral("ANT1"), "cold start: defaults to ANT1");
}

// Edge: a restored pan whose center parsed to 0 from a zero/malformed
// "display pan ... center=" status. PanadapterModel::applyPanStatus does an
// unchecked toDouble(), so a bad center leaves m_centerMhz == 0, which reaches
// decide() via RadioModel's restoredPanCenterMhz. We still reuse the pan (never
// a duplicate) and fall back to LastFrequency, then to the 14.225 default —
// covering decide()'s restoredPanCenterMhz <= 0 branches, which are retained
// precisely for this case. (#3416)
void testRestoredPanCenterZeroFallsBack()
{
    Inputs in;
    in.hasRestoredPan = true;
    in.restoredPanCenterMhz = 0.0;   // radio reported center=0 / unparseable
    in.lastFreqMhz = 21.300000;
    in.lastMode = QStringLiteral("USB");

    Decision d = decide(in);
    check(d.action == Action::ReuseRestoredPan,
          "center zero: still reuse the pan (no duplicate)");
    check(freqEq(d.freqMhz, 21.300000),
          "center zero: fall back to LastFrequency");

    in.lastFreqMhz = 0.0;
    in.lastMode = QString();
    d = decide(in);
    check(d.action == Action::ReuseRestoredPan,
          "center+settings zero: still reuse the pan");
    check(freqEq(d.freqMhz, 14.225000),
          "center+settings zero: fall back to 14.225 default");
    check(d.mode == QStringLiteral("USB"), "center zero: default mode USB");
}

// The restored-pan center always wins over LastFrequency, even when both are on
// the same band — the pan center is radio-authoritative for what's on screen.
void testRestoredPanCenterWinsOverLastFrequency()
{
    Inputs in;
    in.hasRestoredPan = true;
    in.restoredPanCenterMhz = 14.250000;
    in.lastFreqMhz = 14.074000;   // same band, different freq
    in.lastMode = QStringLiteral("USB");

    const Decision d = decide(in);

    check(freqEq(d.freqMhz, 14.250000),
          "pan center wins over LastFrequency even on the same band");
}

}  // namespace

// #7685: an FT8 receiver on the radio holds slice A on 14.074 and the radio
// puts it on our restored pan, so the pan is centered on the receiver. The
// operator's last frequency was 7.074. The slice must open there, on the same
// pan (never a second one).
void testReceiverCenteredPanUsesLastFrequency()
{
    Inputs in;
    in.hasRestoredPan = true;
    in.restoredPanCenterMhz = 14.074000;   // the receiver's dial
    in.lastFreqMhz = 7.074000;
    in.lastMode = QStringLiteral("DIGU");
    in.radioProgramHoldsSlice = true;

    Decision d = decide(in);
    check(d.action == Action::ReuseRestoredPan,
          "7685: receiver on the radio: the restored pan is still reused");
    check(freqEq(d.freqMhz, 7.074000),
          "7685: receiver on the radio: the slice opens on LastFrequency");
    check(!freqEq(d.freqMhz, 14.074000),
          "7685: receiver on the radio: the slice does not open on the receiver's frequency");
    check(d.mode == QStringLiteral("DIGU"), "7685: mode from LastMode");

    // No LastFrequency saved: the pan center is all there is.
    in.lastFreqMhz = 0.0;
    d = decide(in);
    check(freqEq(d.freqMhz, 14.074000),
          "7685: receiver on the radio, no LastFrequency: fall back to the pan center");

    // No receiver: #3212 stands, the pan center wins.
    in.lastFreqMhz = 7.074000;
    in.radioProgramHoldsSlice = false;
    d = decide(in);
    check(freqEq(d.freqMhz, 14.074000),
          "7685: no receiver: the pan center still wins over LastFrequency (#3212)");

    // No restored pan: the flag changes nothing.
    in.hasRestoredPan = false;
    in.radioProgramHoldsSlice = true;
    d = decide(in);
    check(d.action == Action::CreateNewPan && freqEq(d.freqMhz, 7.074000),
          "7685: no restored pan: a new pan on LastFrequency, as before");
}

int main()
{
    testReceiverCenteredPanUsesLastFrequency();
    testIssue3212BundleScenario();
    testNoRestoredPanCreatesNew();
    testNoRestoredPanNoSettingsUsesDefaults();
    testRestoredPanCenterZeroFallsBack();
    testRestoredPanCenterWinsOverLastFrequency();

    if (failures == 0) {
        std::printf("\nAll slice_recreate_policy tests passed.\n");
        return 0;
    }
    std::printf("\n%d slice_recreate_policy test(s) FAILED.\n", failures);
    return 1;
}
