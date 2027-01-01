// IcomCIV Phases 4 and 5 — metering calibration, the poll scheduler, and the
// per-model capability table.
//
// Pure logic: no sockets, no Qt, no hardware. The scheduler is driven by a
// synthetic clock, which is the only practical way to prove the in-flight and
// user-guard rules.

#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomMeters.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/icom/IcomControls.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace AetherSDR::icom;

static int g_failures = 0;
static void check(bool cond, const char* what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}
static bool near(double a, double b, double tol = 0.05)
{
    return std::fabs(a - b) < tol;
}
static bool contains(const std::vector<MeterId>& v, MeterId id)
{
    return std::find(v.begin(), v.end(), id) != v.end();
}

// ---------------------------------------------------------------------------
// Calibration
// ---------------------------------------------------------------------------

static void testInterpolation()
{
    const std::array<CurvePoint, 3> c{{{0, 0.0}, {100, 10.0}, {200, 12.0}}};
    check(near(interpolateCurve(c, 0), 0.0), "first point");
    check(near(interpolateCurve(c, 50), 5.0), "linear inside the first segment");
    check(near(interpolateCurve(c, 150), 11.0), "linear inside the second segment");
    check(near(interpolateCurve(c, 200), 12.0), "last point");
    // Clamp rather than extrapolate: a raw byte outside the published range is
    // the radio saying "off the scale", not an invitation to invent numbers.
    check(near(interpolateCurve(c, -5), 0.0), "below the table clamps");
    check(near(interpolateCurve(c, 255), 12.0), "above the table clamps");
    check(near(interpolateCurve({}, 42), 0.0), "an empty curve is zero, not a crash");
}

static void testSMeter()
{
    // Icom's published breakpoints, mapped through the IARU convention.
    check(near(sMeterDbm(0, kS9DbmHf), -127.0), "raw 0 is S0 = S9 - 54 dB");
    check(near(sMeterDbm(120, kS9DbmHf), -73.0), "raw 120 is S9 = -73 dBm on HF");
    check(near(sMeterDbm(241, kS9DbmHf), -13.0), "raw 241 is S9 + 60 dB");

    // The reference is BAND-dependent. Using -73 everywhere reports VHF signals
    // 20 dB hot, which on 2 m weak-signal work is the entire usable range.
    check(near(sMeterDbm(120, kS9DbmVhf), -93.0), "S9 is -93 dBm above 30 MHz");
    check(near(sMeterDbm(120, s9ReferenceFor(14'074'000)), -73.0), "20 m uses the HF reference");
    check(near(sMeterDbm(120, s9ReferenceFor(144'174'000)), -93.0), "2 m uses the VHF reference");

    check(near(sMeterDbm(60, kS9DbmHf), -100.0), "S4.5 sits halfway up the lower segment");

    // The two segments have genuinely different slopes — 54 dB over 120 counts
    // below S9, 60 dB over 121 above it. Divergence from a single straight line
    // through the endpoints PEAKS AT S9 ITSELF, at 2.76 dB: not huge, but about
    // half an S-unit, and it lands exactly on the reading operators quote.
    const auto naiveLine = [](int raw) {
        return -127.0 + (raw / 241.0) * (-13.0 - -127.0);
    };
    check(near(std::fabs(sMeterDbm(120, kS9DbmHf) - naiveLine(120)), 2.76, 0.05),
          "a two-point fit is 2.76 dB out at S9 — the worst point on the scale");
    check(std::fabs(sMeterDbm(241, kS9DbmHf) - naiveLine(241)) < 0.01,
          "and exact at the endpoints, which is why an endpoint check would miss it");
}

static void testPowerAndOthers()
{
    // Published breakpoints from Hamlib/flrig.
    check(near(meterValue(MeterId::Power, 143, kS9DbmHf), 5.0), "raw 143 is 5 W");
    check(near(meterValue(MeterId::Power, 213, kS9DbmHf), 10.0), "raw 213 is 10 W (rated)");
    // The curve tops out ABOVE the rated 10 W — the meter has headroom past
    // 100%, and clamping at 10 would misreport a hot final.
    check(near(meterValue(MeterId::Power, 255, kS9DbmHf), 12.0), "raw 255 is 12 W, above rated");
    check(meterValue(MeterId::Power, 240, kS9DbmHf) > 10.0, "and the region between is reachable");

    // Same CI-V addresses, different radio-specific faces.
    check(near(meterValue(MeterId::Power, 143, kS9DbmHf,
                          MeterCalibration::Ic7300Mk2), 50.0),
          "IC-7300MK2 raw 143 is 50 W");
    check(near(meterValue(MeterId::Power, 213, kS9DbmHf,
                          MeterCalibration::Ic7300Mk2), 100.0),
          "IC-7300MK2 raw 213 is its rated 100 W");
    check(near(meterValue(MeterId::Power, 255, kS9DbmHf,
                          MeterCalibration::Uncalibrated), 100.0),
          "an uncalibrated model reports Po as percent, never borrowed watts");
    check(near(meterValue(MeterId::Vd, 100, 0,
                          MeterCalibration::Uncalibrated), 0.0)
              && near(meterValue(MeterId::Id, 100, 0,
                                 MeterCalibration::Uncalibrated), 0.0),
          "an uncalibrated model fabricates neither voltage nor PA current");

    check(near(meterValue(MeterId::Swr, 0, 0), 1.0), "SWR 1.0 at zero");
    check(near(meterValue(MeterId::Swr, 48, 0), 1.5), "SWR 1.5");
    check(near(meterValue(MeterId::Swr, 120, 0), 3.0), "SWR 3.0");
    // Icom's table stops at 3.0 and the field is a full byte. A bad match must
    // read as "very high", not pin at exactly 3.0 — which looks like a working
    // antenna to anyone glancing at the meter.
    check(meterValue(MeterId::Swr, 200, 0) > 3.5, "a severe mismatch reads above 3.0");

    check(near(meterValue(MeterId::Comp, 130, 0), 15.0), "COMP 15 dB");
    check(near(meterValue(MeterId::Comp, 210, 0, MeterCalibration::Ic7300Mk2), 30.0),
          "IC-7300MK2 COMP raw210 is30dB");
    check(near(meterValue(MeterId::Comp, 170, 0, MeterCalibration::Ic7300Mk2), 22.5),
          "IC-7300MK2 COMP interpolates its own upper segment");
    check(near(meterValue(MeterId::Comp, 210, 0, MeterCalibration::Ic705), 25.5),
          "IC-705 COMP calibration remains unchanged");
    check(near(meterValue(MeterId::Vd, 75, 0), 5.0), "Vd 5 V");
    check(near(meterValue(MeterId::Id, 121, 0), 2.0), "Id 2 A");
    check(near(meterValue(MeterId::Vd, 13, 0, MeterCalibration::Ic7300Mk2), 10.0),
          "IC-7300MK2 Vd uses its desktop calibration");
    check(near(meterValue(MeterId::Id, 97, 0, MeterCalibration::Ic7300Mk2), 10.0),
          "IC-7300MK2 Id uses its 25 A face");
    check(near(meterValue(MeterId::Vd, 185, 0,
                          MeterCalibration::Ic9700), 13.8),
          "IC-9700 Vd uses its model-specific calibration");
    check(near(meterValue(MeterId::Id, 121, 0,
                          MeterCalibration::Ic9700), 10.0),
          "IC-9700 Id midpoint is 10 A");
    check(near(meterValue(MeterId::Id, 241, 0,
                          MeterCalibration::Ic9700), 20.0),
          "IC-9700 Id full scale is 20 A");
    check(near(meterValue(MeterId::Power, 213, 0,
                          MeterCalibration::Ic9700),
               213.0 * 100.0 / 255.0),
          "IC-9700 meter calibration does not borrow another model's watt curve");

    // ALC full scale is 120, NOT 255 — the guide says so. Scaling by 255 makes
    // a fully-driven ALC read 47%.
    check(near(meterValue(MeterId::Alc, 120, 0), 100.0), "ALC full scale is raw 120");
    check(near(meterValue(MeterId::Alc, 60, 0), 50.0), "and half scale is raw 60");

    // OVF is a flag, not a scaled reading.
    check(near(meterValue(MeterId::Overflow, 1, 0), 1.0), "OVF set");
    check(near(meterValue(MeterId::Overflow, 0, 0), 0.0), "OVF clear");

    // IC-7851 official manual curves (200 W PA, 48 V rail, 15 A Id, 30 dB COMP, 100% ALC).
    check(hasVoltageCalibration(MeterCalibration::Ic7851)
              && hasCurrentCalibration(MeterCalibration::Ic7851),
          "IC-7851 has both Vd and Id calibration");
    check(near(meterValue(MeterId::Power, 0, kS9DbmHf, MeterCalibration::Ic7851), 0.0)
              && near(meterValue(MeterId::Power, 143, kS9DbmHf, MeterCalibration::Ic7851), 100.0)
              && near(meterValue(MeterId::Power, 213, kS9DbmHf, MeterCalibration::Ic7851), 200.0),
          "IC-7851 Po follows the official 200 W manual curve (0/100/200 W)");
    check(near(meterValue(MeterId::Swr, 0, 0, MeterCalibration::Ic7851), 1.0)
              && near(meterValue(MeterId::Swr, 48, 0, MeterCalibration::Ic7851), 1.5)
              && near(meterValue(MeterId::Swr, 80, 0, MeterCalibration::Ic7851), 2.0)
              && near(meterValue(MeterId::Swr, 120, 0, MeterCalibration::Ic7851), 3.0),
          "IC-7851 SWR follows the official manual curve");
    check(near(meterValue(MeterId::Alc, 0, 0, MeterCalibration::Ic7851), 0.0)
              && near(meterValue(MeterId::Alc, 120, 0, MeterCalibration::Ic7851), 100.0)
              && near(meterValue(MeterId::Alc, 255, 0, MeterCalibration::Ic7851), 100.0),
          "IC-7851 ALC saturates at the documented maximum of 120");
    check(near(meterValue(MeterId::Vd, 0, 0, MeterCalibration::Ic7851), 0.0)
              && near(meterValue(MeterId::Vd, 150, 0, MeterCalibration::Ic7851), 0.0),
          "out-of-range voltage samples never report a fabricated 44 V");
    check(near(meterValue(MeterId::Comp, 0, 0, MeterCalibration::Ic7851), 0.0)
              && near(meterValue(MeterId::Comp, 130, 0, MeterCalibration::Ic7851), 15.0)
              && near(meterValue(MeterId::Comp, 241, 0, MeterCalibration::Ic7851), 30.0),
          "IC-7851 COMP maps raw 0/130/241 to 0/15/30 dB");
    check(near(meterValue(MeterId::Vd, 151, 0, MeterCalibration::Ic7851), 44.0)
              && near(meterValue(MeterId::Vd, 180, 0, MeterCalibration::Ic7851), 48.0)
              && near(meterValue(MeterId::Vd, 211, 0, MeterCalibration::Ic7851), 52.0),
          "IC-7851 Vd follows the official 48 V PA rail curve (44/48/52 V)");
    check(near(meterValue(MeterId::Id, 0, 0, MeterCalibration::Ic7851), 0.0)
              && near(meterValue(MeterId::Id, 165, 0, MeterCalibration::Ic7851), 10.0)
              && near(meterValue(MeterId::Id, 241, 0, MeterCalibration::Ic7851), 15.0),
          "IC-7851 Id follows the official 15 A manual curve");

    // Composite squelch (15 05 open/closed).
    check(near(meterValue(MeterId::CompositeSquelch, 1, 0), 1.0)
              && near(meterValue(MeterId::CompositeSquelch, 0, 0), 0.0),
          "composite squelch decodes open/closed state");
}

static void testSpecs()
{
    const MeterSpec* s = meterSpecForSub(meter::kSMeter);
    check(s && s->id == MeterId::SMeter, "S-meter resolves from its subcommand");
    check(s && s->unit == "dBm", "and reports dBm");
    const MeterSpec* swr = meterSpecFor(MeterId::Swr);
    check(swr && swr->when == MeterWhen::TxOnly, "SWR is transmit-only");
    const MeterSpec* vd = meterSpecFor(MeterId::Vd);
    check(vd && vd->when == MeterWhen::Always && vd->intervalMs == 2000,
          "Vd polls every 2 s across RX and TX");
    const MeterSpec* po = meterSpecFor(MeterId::Power);
    const MeterSpec* alc = meterSpecFor(MeterId::Alc);
    check(po && swr && alc && po->intervalMs == 200 && swr->intervalMs == 200 && alc->intervalMs == 200,
          "Po, SWR, and ALC default to 200 ms until link metrics are available");
    const MeterSpec* id = meterSpecFor(MeterId::Id);
    check(id && id->when == MeterWhen::TxOnly && id->intervalMs == 250,
          "Id polls at 250 ms TX cadence");
    const MeterSpec* compSql = meterSpecFor(MeterId::CompositeSquelch);
    check(compSql && compSql->cmd == cmd::kMeter && compSql->sub == kCompositeSquelchSub
              && compSql->when == MeterWhen::RxOnly
              && meterSpecForSub(kCompositeSquelchSub) == compSql,
          "CompositeSquelch resolves via 15 05 as an RX-only meter");
    check(meterSpecForSub(0x99) == nullptr, "an unknown subcommand resolves to nothing");
}

// ---------------------------------------------------------------------------
// The poll scheduler
// ---------------------------------------------------------------------------

static void testPollerVisibilityAndTxSplit()
{
    MeterPoller p;
    check(p.due(1000).empty(), "nothing is polled when nothing is visible");

    p.setVisible(MeterId::SMeter, true);
    auto d = p.due(1000);
    check(contains(d, MeterId::SMeter), "a visible meter becomes due immediately");
    check(d.size() == 1, "and only that one");

    // Rule 2: polling SWR while receiving returns zero, which renders as a
    // meter pinned at the bottom rather than as "not applicable".
    p.setVisible(MeterId::Swr, true);
    p.markAnswered(MeterId::SMeter, 1000);
    auto rx = p.due(2000);
    check(!contains(rx, MeterId::Swr), "a TX-only meter is not polled while receiving");

    p.setTransmitting(true);
    auto tx = p.due(3000);
    check(contains(tx, MeterId::Swr), "and IS polled while transmitting");
    check(!contains(tx, MeterId::SMeter), "while the RX-only S-meter stops");

    // Verify TX safety prioritization (Po, SWR, ALC, Id ahead of Comp/Vd)
    // and RX-only suppression (SMeter, Overflow, CompositeSquelch).
    MeterPoller txPrio;
    for (const MeterSpec& spec : allMeterSpecs()) {
        txPrio.setVisible(spec.id, true);
    }
    const auto rxDue = txPrio.due(1000);
    check(contains(rxDue, MeterId::SMeter) && contains(rxDue, MeterId::Overflow)
              && contains(rxDue, MeterId::CompositeSquelch)
              && contains(rxDue, MeterId::Vd)
              && !contains(rxDue, MeterId::Power) && !contains(rxDue, MeterId::Swr)
              && !contains(rxDue, MeterId::Alc) && !contains(rxDue, MeterId::Id),
          "RX polling includes S-meter, OVF, composite squelch, Vd and excludes TX meters");
    for (const MeterId id : rxDue) {
        txPrio.markAnswered(id, 1000);
    }
    txPrio.setTransmitting(true);
    const auto txDue = txPrio.due(1200);
    check(txDue.size() == 5 && txDue[0] == MeterId::Power && txDue[1] == MeterId::Swr
              && txDue[2] == MeterId::Alc && txDue[3] == MeterId::Id && txDue[4] == MeterId::Comp,
          "TX polling dispatches Po, SWR, ALC, Id safety meters first while Vd waits out 2 s");
    check(!contains(txDue, MeterId::SMeter) && !contains(txDue, MeterId::Overflow)
              && !contains(txDue, MeterId::CompositeSquelch),
          "TX polling suppresses all RX-only meters");
    for (const MeterId id : txDue) {
        txPrio.markAnswered(id, 1200);
    }
    const auto txTwoSec = txPrio.due(3000);
    check(txTwoSec.size() == 6 && txTwoSec[0] == MeterId::Power && txTwoSec[1] == MeterId::Swr
              && txTwoSec[2] == MeterId::Alc && txTwoSec[3] == MeterId::Id
              && contains(txTwoSec, MeterId::Vd),
          "Vd rejoins TX polling every 2 s behind the TX safety meters");
}

static void testPollerInFlight()
{
    MeterPoller p;
    p.setVisible(MeterId::SMeter, true);

    auto first = p.due(1000);
    check(contains(first, MeterId::SMeter), "asked once");

    // Rule 3. Without this a slow link accumulates duplicate requests and the
    // backlog never drains.
    check(p.due(1100).empty(), "not re-asked while a request is in flight");
    check(p.due(1500).empty(), "still not, well past the interval");

    p.markAnswered(MeterId::SMeter, 1500);
    check(p.due(1500).empty(), "the interval runs from the ANSWER, not the request");
    check(contains(p.due(1600), MeterId::SMeter), "and it comes due once the interval elapses");
}

static void testPollerInFlightTimeout()
{
    MeterPoller p;
    p.setVisible(MeterId::SMeter, true);
    (void)p.due(1000);
    check(p.due(1000 + MeterPoller::kInFlightTimeoutMs - 1).empty(),
          "a pending request is respected right up to the timeout");
    // A lost reply must eventually be re-asked, or the meter dies silently for
    // the rest of the session.
    check(contains(p.due(1000 + MeterPoller::kInFlightTimeoutMs + 1), MeterId::SMeter),
          "a lost reply is re-asked after the in-flight timeout");
}

static void testPollerUserGuard()
{
    MeterPoller p;
    p.setVisible(MeterId::SMeter, true);
    p.setVisible(MeterId::Vd, true);

    // Rule 4: a frequency change that queues behind three meter polls is a VFO
    // knob that feels broken.
    p.noteUserCommand(1000);
    check(p.due(1000).empty(), "metering yields immediately after a user command");
    check(p.due(1000 + MeterPoller::kUserGuardMs - 1).empty(), "for the whole guard window");
    check(!p.due(1000 + MeterPoller::kUserGuardMs + 1).empty(), "and resumes after it");
}

static void testPollerVisibilityIsImmediate()
{
    MeterPoller p;
    p.setVisible(MeterId::SMeter, true);
    (void)p.due(1000);
    p.markAnswered(MeterId::SMeter, 1000);
    p.setVisible(MeterId::SMeter, false);
    check(p.due(5000).empty(), "hidden meters stop costing round trips");

    // Re-showing must not wait out a stale interval — the operator opened the
    // panel and expects a reading, not a second of blank.
    p.setVisible(MeterId::SMeter, true);
    check(contains(p.due(5000), MeterId::SMeter), "re-showing polls immediately");
}

static void testPolledTxMeterMinimumHold()
{
    MeterPoller p;
    p.setTransmitting(true);

    // With no real sample in this keyed interval, minimum is the only truth we
    // have and must be published rather than replaced with stale state.
    check(p.shouldPublish(MeterId::Swr, 0, 1000, true),
          "the first keyed SWR minimum is published when there is nothing to hold");
    check(p.shouldPublish(MeterId::Alc, 0, 1000, true),
          "the first keyed ALC minimum is published when there is nothing to hold");

    // When forward power is unobserved (e.g. only SWR visible), an isolated SWR
    // zero is still held; once forward power is explicitly observed at 0 (SSB
    // silence), SWR zero drops immediately.
    check(p.shouldPublish(MeterId::Swr, 80, 1100, true),
          "a real SWR sample is published immediately");
    check(!p.shouldPublish(MeterId::Swr, 0, 1120, true),
          "isolated SWR minimum is held when forward power has not been sampled");
    check(p.shouldPublish(MeterId::Power, 0, 1140, true),
          "zero forward power publishes immediately");
    check(p.shouldPublish(MeterId::Swr, 0, 1150, true),
          "SWR minimum publishes immediately once forward power is observed at zero");

    // With active RF carrier (Po > 0), an isolated SWR zero glitch is held for
    // kMinimumConfirmationMs so steady-carrier SWR does not flicker.
    check(p.shouldPublish(MeterId::Power, 143, 1180, true),
          "active RF power reading publishes immediately");
    check(p.shouldPublish(MeterId::Swr, 80, 1200, true),
          "a real SWR sample during active carrier is published immediately");
    check(!p.shouldPublish(MeterId::Swr, 0, 1300, true),
          "an isolated SWR minimum during active carrier is held");
    check(!p.shouldPublish(MeterId::Swr, 0,
                           1300 + MeterPoller::kMinimumConfirmationMs - 1, true),
          "SWR minimum remains held for the full confirmation window while Po > 0");
    check(p.shouldPublish(MeterId::Swr, 82, 1350, true),
          "the next real SWR sample replaces the held placeholder immediately");
    check(!p.shouldPublish(MeterId::Swr, 0, 1400, true),
          "another isolated SWR minimum starts a fresh hold while Po > 0");
    check(p.shouldPublish(MeterId::Swr, 0,
                          1400 + MeterPoller::kMinimumConfirmationMs, true),
          "a sustained SWR minimum becomes authoritative after kMinimumConfirmationMs");

    // On an SSB pause (Po drops to 0), SWR drops immediately in lockstep with Po
    // instead of remaining frozen for 200 ms.
    check(p.shouldPublish(MeterId::Swr, 80, 1700, true),
          "SWR rises again during active speech");
    check(!p.shouldPublish(MeterId::Swr, 0, 1750, true),
          "SWR zero is held while Po is still nonzero");
    check(p.shouldPublish(MeterId::Power, 0, 1780, true),
          "Po zero on SSB pause publishes immediately");
    check(p.shouldPublish(MeterId::Swr, 0, 1800, true),
          "SWR zero drops immediately once Po is zero, breaking any prior hold");

    check(p.shouldPublish(MeterId::Power, 143, 1850, true)
              && p.shouldPublish(MeterId::Alc, 60, 1900, true)
              && !p.shouldPublish(MeterId::Alc, 0, 1950, true)
              && p.shouldPublish(MeterId::Alc, 55, 1960, true),
          "isolated ALC zero between real samples is held while power is positive");
    check(p.shouldPublish(MeterId::Power, 0, 1970, true)
              && p.shouldPublish(MeterId::Alc, 0, 1980, true),
          "confirmed zero power releases ALC immediately");
    MeterPoller unknown;
    unknown.setTransmitting(true);
    check(unknown.shouldPublish(MeterId::Alc, 70, 100, true)
              && !unknown.shouldPublish(MeterId::Alc, 0, 110, true)
              && !unknown.shouldPublish(MeterId::Alc, 0, 309, true)
              && unknown.shouldPublish(MeterId::Alc, 0, 310, true),
          "ALC waits one confirmation interval when power is unknown");

    // The policy is deliberately not a family-wide meter smoother. Other
    // readings, including forward power, keep their existing publication.
    check(p.shouldPublish(MeterId::Power, 0, 2000, true),
          "the minimum hold does not alter other Icom meters");

    check(p.shouldPublish(MeterId::Power, 143, 2020, false)
              && p.shouldPublish(MeterId::Swr, 80, 2050, false)
              && p.shouldPublish(MeterId::Swr, 0, 2100, false),
          "a model without the meter-profile facet keeps every SWR sample");

    (void)p.shouldPublish(MeterId::Power, 143, 2180, true);
    (void)p.shouldPublish(MeterId::Swr, 48, 2200, true);
    check(!p.shouldPublish(MeterId::Swr, 0, 2250, true),
          "a keyed SWR minimum can be held before an edge");
    p.setTransmitting(false);
    p.setTransmitting(true);
    check(p.shouldPublish(MeterId::Swr, 0, 2270, true)
              && p.shouldPublish(MeterId::Power, 0, 2275, true)
              && p.shouldPublish(MeterId::Swr, 80, 2280, true)
              && p.shouldPublish(MeterId::Swr, 0, 2300, true),
          "setTransmitting(false) resets lastPowerRaw and SWR hold across transmissions");

    (void)p.shouldPublish(MeterId::Power, 143, 2320, true);
    (void)p.shouldPublish(MeterId::Swr, 80, 2340, true);
    p.reset();
    p.setTransmitting(true);
    check(p.shouldPublish(MeterId::Swr, 0, 2350, true)
              && p.shouldPublish(MeterId::Power, 0, 2355, true)
              && p.shouldPublish(MeterId::Swr, 80, 2360, true)
              && p.shouldPublish(MeterId::Swr, 0, 2380, true),
          "reset() clears lastPowerRaw and SWR hold state");
}

static void testPollerTxImmediateAndAdaptiveCadence()
{
    // Entering TX clears the user-command guard so the first Po/SWR/ALC poll
    // dispatches immediately on PTT confirmation with 0 ms delay.
    MeterPoller p;
    p.setVisible(MeterId::SMeter, true);
    p.setVisible(MeterId::Power, true);
    p.setVisible(MeterId::Swr, true);
    p.setVisible(MeterId::Alc, true);
    p.setVisible(MeterId::Id, true);
    p.setVisible(MeterId::Vd, true);

    MeterPoller loss;
    for (const MeterId id : {MeterId::Power, MeterId::Swr, MeterId::Alc}) {
        loss.setVisible(id, true);
    }
    loss.setTransmitting(true);
    check(loss.due(1000).size() == 3, "all three default meters start on confirmation");
    loss.markAnswered(MeterId::Power, 1010);
    loss.markAnswered(MeterId::Swr, 1040);
    check(loss.due(1209).empty() && loss.due(1210) == std::vector{MeterId::Power}
              && loss.due(1240) == std::vector{MeterId::Swr} && loss.isInFlight(MeterId::Alc),
          "a missing ALC reply leaves power and SWR on independent 200 ms deadlines");

    p.setLinkRttMs(10);
    p.noteUserCommand(1000);
    check(p.due(1000).empty(), "RX metering yields during user guard before TX confirm");
    p.setTransmitting(true);
    const auto immediateTx = p.due(1000);
    check(immediateTx.size() == 5 && immediateTx[0] == MeterId::Power
              && immediateTx[1] == MeterId::Swr && immediateTx[2] == MeterId::Alc
              && immediateTx[3] == MeterId::Id && immediateTx[4] == MeterId::Vd,
          "setTransmitting(true) clears user guard and polls TX meters immediately at 0 ms");
    for (const MeterId id : immediateTx) {
        p.markAnswered(id, 1000);
    }

    check(p.pollIntervalMs(MeterId::Power) == 80 && p.pollIntervalMs(MeterId::Swr) == 80
              && p.pollIntervalMs(MeterId::Alc) == 80,
          "10 ms RTT opts into 80 ms synchronized meter polling");
    check(p.due(1079).empty(), "LAN TX fast meters wait full 80 ms interval");
    const auto lanDue = p.due(1080);
    check(lanDue.size() == 3 && lanDue[0] == MeterId::Power
              && lanDue[1] == MeterId::Swr && lanDue[2] == MeterId::Alc,
          "LAN Po/SWR/ALC become due at +80 ms while Id waits out 250 ms");
    for (const MeterId id : lanDue) {
        p.markAnswered(id, 1080);
    }
    const auto preIdDue = p.due(1249);
    check(!contains(preIdDue, MeterId::Id), "Id waits full 250 ms");
    for (const MeterId id : preIdDue) {
        p.markAnswered(id, 1249);
    }
    const auto idDue = p.due(1250);
    check(contains(idDue, MeterId::Id) && !contains(idDue, MeterId::Vd),
          "Id becomes due at +250 ms while Vd stays at 2000 ms");
    for (const MeterId id : idDue) {
        p.markAnswered(id, 1250);
    }

    // RTT-adaptive TX cadence: 11 ms LAN -> 82 ms, 30 ms Wi-Fi -> 120 ms, 95 ms WAN -> 200 ms.
    p.setLinkRttMs(11);
    check(p.pollIntervalMs(MeterId::Power) == 82 && p.pollIntervalMs(MeterId::Swr) == 82
              && p.pollIntervalMs(MeterId::Alc) == 82 && p.pollIntervalMs(MeterId::Id) == 250,
          "11 ms LAN scales Po/SWR/ALC to 82 ms and keeps Id at 250 ms");
    p.setLinkRttMs(30);
    check(p.pollIntervalMs(MeterId::Power) == 120, "30 ms Wi-Fi scales Po/SWR/ALC to 120 ms");
    p.setLinkRttMs(95);
    check(p.pollIntervalMs(MeterId::Power) == 200 && p.pollIntervalMs(MeterId::Swr) == 200
              && p.pollIntervalMs(MeterId::Alc) == 200 && p.pollIntervalMs(MeterId::Vd) == 2000,
          "95 ms WAN clamps Po/SWR/ALC to 200 ms while Vd remains 2000 ms");

    const auto wanStart = p.due(2000);
    for (const MeterId id : wanStart) {
        p.markAnswered(id, 2000);
    }
    check(p.due(2199).empty(), "WAN TX fast meters wait full 200 ms interval");
    const auto wanDue = p.due(2200);
    check(wanDue.size() == 3 && wanDue[0] == MeterId::Power
              && wanDue[1] == MeterId::Swr && wanDue[2] == MeterId::Alc,
          "WAN Po/SWR/ALC become due at +200 ms");

    p.reset();
    check(p.pollIntervalMs(MeterId::Power) == 200, "reset restores default unset-RTT interval");
}

// ---------------------------------------------------------------------------
// The model table
// ---------------------------------------------------------------------------

static void testModelTable()
{
    const IcomModel* ic705 = modelForId(0xA4);
    check(ic705 != nullptr, "the IC-705 is in the table");
    check(ic705 && ic705->name == "IC-705", "by name");
    check(ic705 && ic705->verified, "and its numbers are tier-1 verified");
    check(ic705 && ic705->scopePoints == 475 && ic705->scopeMaxAmplitude == 160,
          "475 points, 0..160 — straight from Icom's CI-V guide");
    check(ic705 && ic705->receivers == 1 && ic705->hasWifi, "one receiver, WiFi");
    check(ic705 && profileFor(*ic705).supports(IcomFeature::VfoMode),
          "and its official guide verifies selected-VFO 26 00 mode/DATA/filter");

    // Geometry genuinely varies, which is why it cannot be a compile-time
    // constant shared across models.
    const IcomModel* ic7610 = modelForId(0x98);
    check(ic7610 && ic7610->scopePoints == 689 && ic7610->scopeMaxAmplitude == 200,
          "the IC-7610 has a DIFFERENT scope geometry");
    check(ic7610 && ic7610->verified, "its geometry is attested by the IC-7610 guide");
    check(ic7610 && profileFor(*ic7610).dualReceiver
              && profileFor(*ic7610).supports(IcomFeature::VfoMode),
          "its guide explicitly attests absolute MAIN/SUB 26 rr addressing");

    // The IC-9700 is the case that shows the two claims are independent. Its
    // scope geometry is still ASSUMED from the IC-705, so `verified` stays
    // false — but its 26 00 shape was read off the radio, so the DATA-capable
    // flag is true. Without the flag, selecting FM-D falls to the legacy 06
    // branch, which sends no DATA byte and takes the radio back OUT of data
    // mode — the failure #4931 reported, on the radio that reported it.
    const IcomModel* ic9700 = modelForId(0xA2);
    check(ic9700 != nullptr, "the IC-9700 is in the table");
    check(ic9700 && !ic9700->verified,
          "its geometry is cross-referenced, not confirmed against its own guide");
    check(ic9700 && profileFor(*ic9700).supports(IcomFeature::VfoMode),
          "yet its measured 26 00 mode/DATA/filter shape is attested independently");

    const auto* ic7110 = modelForId(0xBA);
    check(ic7110 && supportsFrequency(*ic7110, 30'000) && supportsFrequency(*ic7110, 146'000'000)
              && supportsFrequency(*ic7110, 430'000'000) && supportsFrequency(*ic7110, 440'000'000)
              && !supportsFrequency(*ic7110, 146'000'001) && !supportsFrequency(*ic7110, 429'999'999)
              && !supportsFrequency(*ic7110, 440'000'001),
          "IC-7110 uses the Japanese model's documented receiver ranges, including their gap");
    check(ic7110 && !bandRatedPowerWatts(*ic7110, 14'200'000)
              && !bandRatedPowerWatts(*ic7110, 432'100'000),
          "IC-7110 RX ranges confer no power rating for an unknown variant");

    const auto* us = modelForId(0xBA, "US");
    const auto* eu = modelForId(0xBA, "EU");
    check(us && supportsFrequency(*us, 148'000'000) && supportsFrequency(*us, 420'000'000)
              && supportsFrequency(*us, 450'000'000) && !supportsFrequency(*us, 450'000'001)
              && !supportsFrequency(*us, 148'000'001) && !supportsFrequency(*us, 419'999'999)
              && nearestSupportedFrequency(*us, 419'999'999) == 420'000'000
              && us->tuningMaxHz == 450'000'000 && !us->hasTransmit,
          "US IC-7110 covers both extended decks and rejects the gap");
    check(eu && supportsFrequency(*eu, 70'500'000) && eu->bands.find(",4m,") != std::string_view::npos
              && !supportsFrequency(*eu, 147'000'000) && !supportsFrequency(*eu, 445'000'000)
              && eu->tuningMaxHz == 440'000'000 && !eu->hasTransmit,
          "European IC-7110 advertises four metres with European VHF/UHF limits");
    check(modelForId(0xBA, "unknown") == ic7110 && modelForId(0xA4, "US") == ic705,
          "unknown regions and other model identities keep their original profiles");
    const auto envelope = regionalTuningEnvelope(0xBA);
    check(envelope && us && eu && envelope->minHz == 30'000 && envelope->maxHz == 450'000'000
              && envelope->minHz <= std::min(us->tuningMinHz, eu->tuningMinHz)
              && envelope->maxHz >= std::max(us->tuningMaxHz, eu->tuningMaxHz),
          "IC-7110 readbacks are bounded by the hull of every regional profile");
    const auto publishedFrequency = [](const IcomModel& model) -> std::optional<NeutralRange> {
        const std::span<const ControlSpec> specs = controlSpecs(profileFor(model));
        const auto row = std::ranges::find(specs, "freq", &ControlSpec::id);
        if (row == specs.end() || row->neutralUnit != "Hz") {
            return std::nullopt;
        }
        return publishedNeutralRange(model, *row);
    };
    if (ic7110 && envelope) {
        const auto frequency = publishedFrequency(*ic7110);
        check(frequency && frequency->low == static_cast<std::int64_t>(envelope->minHz)
                  && frequency->high == static_cast<std::int64_t>(envelope->maxHz),
              "IC-7110 control map publishes the complete regional readback envelope");
    }

    // Literal spans of each model's receive ranges across every version, read
    // from the Specifications tab of icomjapan.com/lineup/products/<model>/
    // (icom.co.jp for the IC-7300, whose export page is withdrawn) and the
    // CX-10G option page for the IC-905's 10.5 GHz. The IC-7110 span is its
    // readback envelope: Icom Japan's 30 kHz floor, the ruled US 450 MHz top.
    struct PublishedFrequency {
        std::uint8_t civAddress;
        std::string_view market;
        std::int64_t lowHz;
        std::int64_t highHz;
    };
    constexpr std::array<PublishedFrequency, 11> kPublishedFrequency{{
        {0xA4, "",   30'000,          470'000'000},
        {0xBA, "",   30'000,          450'000'000},
        {0xBA, "US", 30'000,          450'000'000},
        {0xBA, "EU", 30'000,          450'000'000},
        {0xA2, "",   144'000'000,   1'300'000'000},
        {0x98, "",   30'000,           60'000'000},
        {0xB2, "",   30'000,           60'000'000},
        {0x8E, "",   30'000,           60'000'000},
        {0x94, "",   30'000,           74'800'000},
        {0xB6, "",   30'000,           74'800'000},
        {0xAC, "",   144'000'000,  10'500'000'000},
    }};
    std::size_t modelsCovered = 0;
    for (const IcomModel& known : knownModels()) {
        if (std::ranges::find(kPublishedFrequency, known.civAddress, &PublishedFrequency::civAddress)
            != kPublishedFrequency.end()) {
            ++modelsCovered;
        }
    }
    check(!knownModels().empty() && modelsCovered == knownModels().size(),
          "every known Icom model has a published frequency expectation");
    for (const PublishedFrequency& expected : kPublishedFrequency) {
        const IcomModel* model = modelForId(expected.civAddress, expected.market);
        const auto frequency = model ? publishedFrequency(*model) : std::nullopt;
        const bool matches = frequency && frequency->low == expected.lowHz
            && frequency->high == expected.highHz;
        if (!matches) {
            std::fprintf(stderr, "  freq row for CI-V 0x%02X %.*s\n", expected.civAddress,
                         static_cast<int>(expected.market.size()), expected.market.data());
        }
        check(matches, "the freq row spans the model's published receive ranges");
    }
    const auto unidentified = publishedFrequency(unknownModel());
    check(unidentified && unidentified->low == 0 && unidentified->high == 0,
          "an unidentified radio publishes no frequency range");
    if (ic9700) {
        const std::span<const ControlSpec> specs = controlSpecs(profileFor(*ic9700));
        const auto txFrequency = std::ranges::find(specs, "repeater.tx.frequency", &ControlSpec::id);
        const auto rit = std::ranges::find(specs, "rit.offset", &ControlSpec::id);
        const auto txRange = txFrequency != specs.end()
            ? std::optional(publishedNeutralRange(*ic9700, *txFrequency)) : std::nullopt;
        const auto ritRange = rit != specs.end()
            ? std::optional(publishedNeutralRange(*ic9700, *rit)) : std::nullopt;
        check(txRange && txRange->low == 0 && txRange->high == 0 && ritRange
                  && ritRange->low == -9999 && ritRange->high == 9999,
              "the receive span reaches only the freq row; the transmit frequency row keeps its own range");
    }
    const auto ic705Envelope = regionalTuningEnvelope(0xA4);
    check(ic705 && ic705Envelope && ic705Envelope->minHz == ic705->tuningMinHz
              && ic705Envelope->maxHz == ic705->tuningMaxHz && !regionalTuningEnvelope(0x01),
          "a model without regions keeps its own envelope; an unknown ID has none");

    // Six-byte frequencies. A codec against a hardcoded 5 misaligns by two
    // bytes and decodes a plausible-looking wrong frequency.
    const IcomModel* ic905 = modelForId(0xAC);
    check(ic905 && ic905->freqBytes == 6, "the IC-905 uses 6-byte frequencies");

    // No RS-BA1 transport — reachable over serial, or via Icom's own server.
    const IcomModel* ic7300 = modelForId(0x94);
    check(ic7300 && !ic7300->hasNetwork, "the IC-7300 has no network transport");

    // The MK2 is the same radio family with a LAN port bolted on, and that one
    // difference is what puts it in reach of this backend directly rather than
    // through Icom's RS-BA1 server. Verified from its own CI-V guide, whose
    // frame diagram reads FE FE E0 B6.
    const IcomModel* mk2 = modelForId(0xB6);
    check(mk2 != nullptr, "the IC-7300MK2 is in the table");
    check(mk2 && mk2->name == "IC-7300MK2", "by name");
    check(mk2 && mk2->hasNetwork, "and unlike the original IC-7300 it HAS a network transport");
    check(mk2 && !mk2->hasWifi, "Ethernet, not WiFi — the IC-705 is the WiFi one");
    check(mk2 && mk2->verified, "its numbers came from its own Icom CI-V guide");
    check(mk2 && profileFor(*mk2).supports(IcomFeature::VfoMode),
          "including its selected-VFO 26 00 mode/DATA/filter command");
    check(mk2 && mk2->scopePoints == 475 && mk2->scopeMaxAmplitude == 160,
          "475 points, 0..160");
    check(mk2 && mk2->tuningMaxHz == 74'800'000ULL, "0.03 to 74.8 MHz");
    check(ic705 && mk2
              && profileFor(*ic705).meters.holdIsolatedTxMinimums
              && profileFor(*mk2).meters.holdIsolatedTxMinimums,
          "IC-705 and IC-7300MK2 enable their live-proven TX meter minimum hold");
    check(ic9700 && !profileFor(*ic9700).meters.holdIsolatedTxMinimums
              && !profileFor(unknownModel()).meters.holdIsolatedTxMinimums,
          "IC-9700 and unknown Icoms do not borrow the TX meter minimum hold");
    check(ic7300 && mk2 && ic7300->civAddress != mk2->civAddress,
          "and it is a DIFFERENT CI-V address from the original — 0x94 vs 0xB6");

    // The MK2's guide states the LAN data length as 490 bytes. That is an
    // independent confirmation of the 15-byte first-division header this
    // decoder computes: 3 + 1 + 5*2 + 1 == 15, and 15 + 475 == 490. If the
    // header maths were ever changed, this arithmetic would stop agreeing with
    // a number Icom published.
    check(15 + mk2->scopePoints == 490, "15-byte header + 475 points == the published 490");

    check(modelForId(0x01) == nullptr,
          "an unrecognised address resolves to nothing — a normal outcome, not an error");
    check(!knownModels().empty(), "the table is populated");
    if (ic9700) {
        // ONE TABLE, TWO CONSUMERS. The tune guard and the published PA
        // ceilings describe the same three RF decks, so they are read from the
        // same rows — and this is the assertion that keeps them that way. A
        // future edit that widened a range for power but not for tuning (or
        // the reverse) used to be invisible; now it fails here.
        const std::span<const IcomBand> bands = bandsFor(*ic9700);
        check(bands.size() == 3, "the IC-9700 declares three RF decks");
        for (const IcomBand& band : bands) {
            check(supportsFrequency(*ic9700, band.lowHz)
                      && supportsFrequency(*ic9700, band.highHz),
                  "every declared IC-9700 power band is tunable end to end");
            check(band.maxWatts > 0.0,
                  "every declared IC-9700 band carries a PA rating");
        }
        check(bandRatedPowerWatts(*ic9700, 144'000'000ULL) == 100.0
                  && bandRatedPowerWatts(*ic9700, 148'000'000ULL) == 100.0
                  && bandRatedPowerWatts(*ic9700, 430'000'000ULL) == 75.0
                  && bandRatedPowerWatts(*ic9700, 450'000'000ULL) == 75.0
                  && bandRatedPowerWatts(*ic9700, 1'240'000'000ULL) == 10.0
                  && bandRatedPowerWatts(*ic9700, 1'300'000'000ULL) == 10.0,
              "IC-9700 band edges select the correct 100/75/10 W rating");
        check(!bandRatedPowerWatts(*ic9700, 200'000'000ULL)
                  && !bandRatedPowerWatts(*ic9700, 900'000'000ULL),
              "a frequency between IC-9700 RF decks borrows no rating");
        // The other half of the same claim: a continuous model has no table,
        // and that emptiness is what keeps its tune path untouched. #5116
        // names both of these as non-goals.
        for (const std::uint8_t addr : {std::uint8_t(0xA4), std::uint8_t(0xB6)}) {
            const IcomModel* m = modelForId(addr);
            check(m && bandsFor(*m).empty(),
                  "a continuous model (IC-705, IC-7300MK2) declares no band "
                  "table, so the IC-9700 gate cannot reach it");
        }
        check(nearestSupportedFrequency(*ic9700, 149'000'000ULL) == 148'000'000ULL,
              "an IC-9700 drag above 2 m clamps to the 148 MHz edge");
        check(nearestSupportedFrequency(*ic9700, 500'000'000ULL) == 450'000'000ULL,
              "an IC-9700 drag in the upper gap clamps to the nearest edge");
        check(nearestSupportedFrequency(*ic9700, 1'296'000'000ULL)
                  == 1'296'000'000ULL,
              "an in-band IC-9700 drag remains unchanged");
    }
    // NO MODEL INHERITS THE 26 00 SHAPE BY ASSUMPTION.
    //
    // This started life as `m.verified || !m.hasVfoModeCommand`, which read the
    // right intent off the wrong field. `verified` is a claim about the WHOLE
    // row — scope geometry, amplitude range, tuning limits, all confirmed
    // against that model's own CI-V Reference Guide. The 0x26 shape is a
    // narrower and independent question, and coupling them forced a choice
    // between two dishonest options for a radio whose 0x26 form has been
    // measured but whose scope geometry is still assumed: either overclaim the
    // whole row, or drop a flag that a live trace supports.
    //
    // So attest the flag directly. The hazard the original guarded against is
    // SILENT inheritance — a new row copied from the IC-705 and quietly picking
    // up a command shape nobody checked on that radio. Naming each address here
    // keeps that guard: the flag cannot go true without a deliberate edit to
    // this list, and the comment beside it has to say what the evidence was.
    static const std::array<std::uint8_t, 7> kAttestedVfoMode{
        0xA4,  // IC-705     — its own CI-V Reference Guide documents 26 00
        0xBA,  // IC-7110    — A7894-4J: selected MAIN VFO, DATA and filter
        0xB6,  // IC-7300MK2 — likewise, from its own guide
        0x98,  // IC-7610 — official absolute MAIN/SUB 26 rr
        0xB2,  // IC-7760 — official absolute MAIN/SUB 26 rr
        0x8E,  // IC-7851 — official absolute MAIN/SUB 26 rr
        0xA2,  // IC-9700    — measured on a live radio, 2026-08-14: 26 00 read
               //              answered 26 00 05 00 01, the same three-byte
               //              mode/DATA/filter body cmdSetVfoMode writes
    };
    check(std::all_of(knownModels().begin(), knownModels().end(), [](const IcomModel& m) {
              return !profileFor(m).supports(IcomFeature::VfoMode)
                  || std::find(kAttestedVfoMode.begin(), kAttestedVfoMode.end(),
                               m.civAddress)
                      != kAttestedVfoMode.end();
          }),
          "no model silently inherits a DATA command shape");
    // The converse, so the list cannot rot into a permission slip for rows that
    // no longer set the flag.
    check(std::all_of(kAttestedVfoMode.begin(), kAttestedVfoMode.end(),
                      [](std::uint8_t addr) {
                          const IcomModel* m = modelForId(addr);
                          return m && profileFor(*m).supports(IcomFeature::VfoMode);
                      }),
          "every attested address is a real model that actually sets the flag");
}

static void testUnknownModelIsConservative()
{
    const IcomModel& u = unknownModel();
    // An unknown radio advertised as scope-capable wires a panadapter to a
    // command it may not implement; advertised as transmit-capable it puts a TX
    // button on something we cannot characterise. Both are worse than a reduced
    // feature set — the operator can still tune and listen.
    check(!u.hasScope, "an unknown radio is NOT advertised as scope-capable");
    check(!u.hasTransmit, "nor as transmit-capable");
    check(u.txPowerMaxWatts == 0.0, "and claims no power");
    check(u.receivers == 1, "one receiver is the safe assumption");
    check(!u.isKnown(), "and it knows it is unknown");
}

static void testCapabilityProfiles()
{
    const IcomModel& ic705 = *modelForId(0xA4);
    const IcomModel& ic9700 = *modelForId(0xA2);
    const IcomModel& mk2 = *modelForId(0xB6);
    const IcomModelProfile& p705 = profileFor(ic705);
    const IcomModelProfile& p9700 = profileFor(ic9700);
    const IcomModelProfile& pMk2 = profileFor(mk2);

    check(p705.supportedBringup && p9700.supportedBringup && pMk2.supportedBringup,
          "IC-705, IC-7300MK2 and IC-9700 are the intentional bring-up profiles");
    check(std::ranges::count_if(knownModels(), [](const IcomModel& model) {
              return profileFor(model).supportedBringup;
          }) == 7,
          "seven intentional profiles include the receive-only IC-7110 bring-up");

    check(p705.setMenu.voxDelayItem == 359 && p705.setMenu.civTransceiveItem == 131,
          "IC-705 owns VOX delay 0359 and CI-V Transceive 0131");
    check(pMk2.setMenu.voxDelayItem == 267 && pMk2.setMenu.civTransceiveItem == 89,
          "IC-7300MK2 owns the distinct VOX delay 0267 and Transceive 0089");
    check(p9700.modulation && p9700.modulation->phoneLevelFollowsNetworkInput,
          "IC-9700 owns its verified LAN modulation-level profile");
    check(p9700.setMenu.voxDelayItem < 0 && p9700.setMenu.civTransceiveItem < 0
              && !p9700.txBandwidth,
          "IC-9700 borrows no unverified SET-menu or TX-bandwidth map");
    check(p705.gps && p705.gps->ntpEnabledItem == 167
              && p705.gps->ntpServerItem == 168
              && p705.gps->timeCorrectItem == 169 && p705.gps->hasNtpAccess,
          "IC-705 owns its GPS/NTP command shape in the model profile");
    check(p705.supports(IcomFeature::GpsPosition)
              && p705.supports(IcomFeature::GpsTimeConfiguration),
          "IC-705 GPS position and clock configuration carry independent evidence");
    check(!p9700.gps && !pMk2.gps
              && !p9700.supports(IcomFeature::GpsPosition)
              && !pMk2.supports(IcomFeature::GpsTimeConfiguration),
          "other supported profiles do not inherit IC-705 GPS commands");

    check(p705.fmRepeater && p705.fmRepeater->dialect == FmRepeaterDialect::Extended
              && p705.fmRepeater->hasDtcs,
          "IC-705 profile retains official-guide extended repeater support");
    check(pMk2.fmRepeater && pMk2.fmRepeater->dialect == FmRepeaterDialect::Basic
              && pMk2.fmRepeater->hasRxCtcss && !pMk2.fmRepeater->hasDtcs,
          "IC-7300MK2 maps tone squelch without inventing DTCS");
    check(p9700.fmRepeater && p9700.fmRepeater->dialect == FmRepeaterDialect::Extended
              && p9700.fmRepeater->hasDtcs && p9700.fmRepeater->hasTxFrequencyReadback,
          "IC-9700 maps the complete live-proved repeater surface");
    const FeatureEvidence* live705 = p705.evidenceFor(IcomFeature::FmRepeaterBasic);
    check(live705 && live705->evidence == EvidenceKind::OfficialGuideAndLiveHardware,
          "IC-705 tone, level, offset and XFC carry guide plus live evidence");
    const FeatureEvidence* extended705 =
        p705.evidenceFor(IcomFeature::FmRepeaterExtendedReadback);
    check(extended705 && extended705->evidence == EvidenceKind::OfficialGuide,
          "IC-705 DTCS and extended readback carry model-specific guide evidence");

    check(p705.scope.center && p705.scope.fixed && p705.scope.scrollFixed
              && p705.scope.dedicatedEdgeSlot == 4
              && p705.scope.edgeTable == ScopeEdgeTable::Ic705 && !p705.scope.mainSubSelector,
          "IC-705 profile records firmware 1.20 SCROLL-F with slot 4 and its 17 ranges");
    check(p9700.scope.scrollFixed && p9700.scope.dedicatedEdgeSlot == 4
              && p9700.scope.edgeTable == ScopeEdgeTable::Ic9700 && p9700.scope.mainSubSelector,
          "IC-9700 profile records SCROLL-F, slot 4, per-band ranges and the MAIN/SUB selector");
    check(pMk2.scope.center && pMk2.scope.fixed && pMk2.scope.scrollCenter
              && pMk2.scope.scrollFixed && pMk2.scope.hasSweepSpeed,
          "IC-7300MK2 profile records all four scope modes and sweep speed");
    check(pMk2.scope.dedicatedEdgeSlot == 4 && pMk2.scope.edgeTable == ScopeEdgeTable::Hf,
          "IC-7300MK2 owns slot 4 over the 13 HF ranges");
    check(pMk2.rxAntenna && pMk2.rxAntenna->selectable
              && pMk2.rxAntenna->readbackAvailable,
          "IC-7300MK2 RX-ANT readback is explicitly model gated");

    const auto spec = [](std::string_view id) -> const ControlSpec* {
        const auto it = std::ranges::find(controlSpecs(), id, &ControlSpec::id);
        return it == controlSpecs().end() ? nullptr : &*it;
    };
    const ControlSpec* rxAntenna = spec("rx.antenna");
    const ControlSpec* dataMode = spec("data.mode");
    const ControlSpec* txBandwidth = spec("tx.bandwidth.edges");
    const ControlSpec* dtcs = spec("repeater.dtcs");
    const ControlSpec* gpsPosition = spec("gps.position");
    const ControlSpec* gpsNtpServer = spec("gps.ntp.server");
    const IcomModel& model705 = *modelForId(0xA4);
    const IcomModel& model9700 = *modelForId(0xA2);
    const IcomModel& modelMk2 = *modelForId(0xB6);
    check(rxAntenna && !controlSupported(model705, p705, *rxAntenna)
              && controlSupported(modelMk2, pMk2, *rxAntenna),
          "effective registry gates RX-ANT to the IC-7300MK2 profile");
    check(dataMode && controlSupported(model705, p705, *dataMode)
              && controlSupported(model9700, p9700, *dataMode)
              && controlSupported(modelMk2, pMk2, *dataMode),
          "all three profiles attest selected-VFO mode/DATA/filter");
    check(txBandwidth && controlSupported(model705, p705, *txBandwidth)
              && !controlSupported(model9700, p9700, *txBandwidth)
              && controlSupported(modelMk2, pMk2, *txBandwidth),
          "effective registry refuses to borrow TX bandwidth on IC-9700");
    check(dtcs && dtcs->wiring == Wiring::Both && dtcs->encoding == Encoding::Dtcs
              && dtcs->seamVerb == "setSliceFmDtcs"
              && controlSupported(model9700, p9700, *dtcs)
              && controlSupported(model705, p705, *dtcs)
              && !controlSupported(modelMk2, pMk2, *dtcs),
          "DTCS write/read wiring is effective only for documented model profiles");
    // Keep the IC-905 scope geometry but exercise the fallback for an unlisted identity.
    IcomModel identityOnly = *modelForId(0xAC);
    identityOnly.civAddress = 0x01;
    const IcomModelProfile& identityOnlyProfile = profileFor(identityOnly);
    const ControlSpec* frequency = spec("freq");
    const ControlSpec* scopeMode = spec("scope.onoff");
    check(identityOnlyProfile.features.empty() && identityOnlyProfile.supports(IcomFeature::Core)
              && identityOnlyProfile.evidenceFor(IcomFeature::Core) == nullptr
              && frequency
              && controlSupported(identityOnly, identityOnlyProfile, *frequency),
          "identity-only models retain the generic CI-V floor without claiming evidence");
    check(scopeMode && controlSupported(identityOnly, identityOnlyProfile, *scopeMode)
              && !identityOnlyProfile.supports(IcomFeature::Scope),
          "scope reachability follows identity geometry while attestation remains absent");
    check(gpsPosition && gpsNtpServer
              && controlSupported(model705, p705, *gpsPosition)
              && controlSupported(model705, p705, *gpsNtpServer)
              && !controlSupported(model9700, p9700, *gpsPosition)
              && !controlSupported(modelMk2, pMk2, *gpsNtpServer),
          "effective registry maps GPS/NTP only onto the attested IC-705 profile");

    // IC-7851 complete profile, IC-7300MK2 & IC-705 additions, and new control metadata.
    const IcomModel* ic7851 = modelForId(0x8E);
    check(ic7851 != nullptr && !ic7851->verified,
          "IC-7851 resolves from the model table and retains its conservative verified flag");
    if (ic7851) {
        const IcomModelProfile& p7851 = profileFor(*ic7851);
        const auto preamps = preampLabelsFor(*ic7851);
        check(preamps.size() == 3 && preamps[0] == "OFF" && preamps[1] == "P.AMP1"
                  && preamps[2] == "P.AMP2",
              "IC-7851 declares OFF / P.AMP1 / P.AMP2 preamp labels");
        const auto attSteps = attenStepsFor(*ic7851);
        static constexpr std::array<int, 8> kExpectedDb{0, 3, 6, 9, 12, 15, 18, 21};
        static constexpr std::array<std::uint8_t, 8> kExpectedBcd{
            0x00, 0x03, 0x06, 0x09, 0x12, 0x15, 0x18, 0x21};
        bool attOk = attSteps.size() == 8;
        for (std::size_t i = 0; i < attSteps.size() && attOk; ++i) {
            const auto wire = cmdSetAttenuator(0x8E, attSteps[i].db);
            attOk = attSteps[i].db == kExpectedDb[i] && wire.size() == 7
                && wire[5] == kExpectedBcd[i];
        }
        check(attOk, "IC-7851 declares 8 attenuator steps 0..21 dB encoding to BCD 0x00..0x21");
        check(p7851.meters.calibration == MeterCalibration::Ic7851
                  && p7851.meters.hasPaCurrentTelemetry
                  && near(p7851.meters.currentFullScaleAmps, 15.0)
                  && near(p7851.meters.voltageFullScaleVolts, 52.0),
              "IC-7851 profile configures 48 V / 15 A / 200 W meter calibration");
        check(p7851.supports(IcomFeature::DialLock)
                  && p7851.supports(IcomFeature::FmRepeaterBasic)
                  && p7851.supports(IcomFeature::FmRepeaterCtcssRx)
                  && p7851.supports(IcomFeature::TxFrequencyCheck)
                  && p7851.supports(IcomFeature::MemoryChannels)
                  && p7851.supports(IcomFeature::TxBandwidth),
              "IC-7851 attests DialLock, Basic/TSQL FM repeater, XFC, MemoryChannels, and TBW");
        check(p7851.hasCompositeSquelch && p7851.memory
                  && p7851.memory->dialect == MemoryDialect::Ic7851
                  && p7851.memory->firstChannel == 1 && p7851.memory->lastChannel == 99
                  && p7851.setMenu.voxDelayItem == 309 && p7851.setMenu.civTransceiveItem == 155,
              "IC-7851 profile sets composite squelch, Ic7851 memory dialect, and SET 0309/0155");
        check(powerCurveFor(*ic7851).data() == powerCurveIc7851().data()
                  && near(interpolateCurve(powerCurveFor(*ic7851), 143), 100.0)
                  && near(interpolateCurve(powerCurveFor(*ic7851), 213), 200.0),
              "IC-7851 powerCurveFor resolves its official 200 W manual curve");

        const ControlSpec* tsql = spec("repeater.tsql");
        const ControlSpec* accessCtcss = spec("repeater.access.ctcss");
        const ControlSpec* compSql = spec("squelch.composite");
        check(tsql && tsql->cmd == 0x16 && tsql->sub == 0x43
                  && tsql->wiring == Wiring::Declared && !tsql->readAtConnect
                  && controlSupported(modelMk2, pMk2, *tsql)
                  && controlSupported(*ic7851, p7851, *tsql)
                  && !controlSupported(model705, p705, *tsql)
                  && !controlSupported(model9700, p9700, *tsql),
              "16 43 TSQL is supported on Basic-dialect MK2/IC-7851 and not Extended 705/9700");
        check(accessCtcss && controlSupported(model705, p705, *accessCtcss)
                  && controlSupported(model9700, p9700, *accessCtcss)
                  && !controlSupported(modelMk2, pMk2, *accessCtcss)
                  && !controlSupported(*ic7851, p7851, *accessCtcss),
              "16 5D extended tone access is gated to Extended-dialect models");
        check(compSql && compSql->cmd == 0x15 && compSql->sub == 0x05
                  && compSql->wiring == Wiring::Declared && !compSql->readAtConnect
                  && controlSupported(model705, p705, *compSql)
                  && controlSupported(modelMk2, pMk2, *compSql)
                  && controlSupported(*ic7851, p7851, *compSql),
              "15 05 composite squelch is enabled on IC-705, IC-7300MK2, and IC-7851");
    }

    check(pMk2.supports(IcomFeature::FmRepeaterCtcssRx)
              && !pMk2.meters.hasPaTemperatureTelemetry
              && pMk2.hasCompositeSquelch && pMk2.useMk2CwSpeedTable,
          "IC-7300MK2 enables TSQL, composite squelch, and MK2 CW speed table without PA temperature telemetry");
    check(p705.hasCompositeSquelch && p705.needsDelayedRepeaterReadback
              && p705.delayedRepeaterReadbackMs == 250 && !p705.useMk2CwSpeedTable,
          "IC-705 enables composite squelch and 250 ms delayed repeater readback");

    // Stepped NR (14 06, 0..15) midpoint encoding/decoding round-trip.
    bool nrStepsOk = true;
    for (int step = 0; step <= kNoiseReductionMaxStep; ++step) {
        const int raw = noiseReductionRawFromStep(step);
        const int decoded = noiseReductionStepFromRaw(raw);
        const int pct = noiseReductionPercentFromRaw(raw);
        const int pctRaw = noiseReductionRawFromPercent(pct);
        if (decoded != step || pctRaw != raw) {
            nrStepsOk = false;
        }
    }
    check(nrStepsOk && noiseReductionRawFromStep(0) == 8 && noiseReductionRawFromStep(15) == 248,
          "14 06 NR 16-step bucket midpoints (8..248) round-trip cleanly across step and percent");
}

static void testModelDiscovery()
{
    // 0x19 0x00 is how the radio names itself. Query it; never assume.
    auto reply = parseFrame(std::vector<std::uint8_t>{0xFE, 0xFE, kControllerAddress, 0xA4,
                                                      cmd::kReadId, 0x00, 0xA4, kCivEom});
    check(reply.has_value(), "the model-id reply parses");
    auto addr = parseModelIdReply(*reply);
    check(addr.has_value() && *addr == 0xA4, "and yields the radio's CI-V address");

    auto notIt = parseFrame(cmdReadFrequency(0xA4));
    check(notIt.has_value() && !parseModelIdReply(*notIt).has_value(),
          "a frequency frame is not a model-id reply");
}

static void testPowerCurveIsNotShared()
{
    const IcomModel* ic705 = modelForId(0xA4);
    const IcomModel* ic9700 = modelForId(0xA2);
    const IcomModel* ic7300mk2 = modelForId(0xB6);
    check(ic705 && !powerCurveFor(*ic705).empty(), "the IC-705 has a measured watts curve");
    // Handing back the IC-705's curve for another radio would produce a watts
    // figure an operator would act on, derived from a different PA. The 9700
    // instead owns a relative-percent curve from its own Po scale.
    check(ic9700 && !powerCurveFor(*ic9700).empty(),
          "the IC-9700 gets its own relative Po curve, not the IC-705 watts curve");
    if (ic9700) {
        check(profileFor(*ic9700).meters.calibration
                      == MeterCalibration::Ic9700
                  && profileFor(*ic9700).meters.powerConversion
                      == MeterCalibrationProfile::PowerConversion::RelativePercentOfBandRating,
              "the IC-9700 retains voltage calibration alongside relative Po conversion");
        const auto curve = powerCurveFor(*ic9700);
        const auto bands = bandsFor(*ic9700);
        check(bands.size() == 3, "the IC-9700 exposes three rated RF decks");
        for (const IcomBand& band : bands) {
            check(near(derivedPowerWatts(interpolateCurve(curve, 0),
                                         band.maxWatts), 0.0),
                  "zero Po maps to zero derived watts on every IC-9700 band");
            check(near(derivedPowerWatts(interpolateCurve(curve, 143),
                                         band.maxWatts), band.maxWatts * 0.5),
                  "50 percent Po maps to half the active IC-9700 deck rating");
            check(near(derivedPowerWatts(interpolateCurve(curve, 213),
                                         band.maxWatts), band.maxWatts),
                  "100 percent Po maps to the active IC-9700 deck rating");
        }
    }
    check(near(interpolateCurve(powerCurveFor(*ic705), 143), 5.0)
              && near(interpolateCurve(powerCurveFor(*ic705), 213), 10.0),
          "the IC-705 retains its native measured-watts curve");
    check(ic7300mk2
              && near(interpolateCurve(powerCurveFor(*ic7300mk2), 143), 50.0)
              && near(interpolateCurve(powerCurveFor(*ic7300mk2), 213), 100.0)
              && profileFor(*ic7300mk2).meters.powerConversion
                  == MeterCalibrationProfile::PowerConversion::NativeWatts,
          "the IC-7300MK2 retains its native watts profile");
    check(powerCurveFor(unknownModel()).empty(), "and nor does an unknown radio");
    check(powerCurveForCalibration(MeterCalibration::Ic7300Mk2).data()
              == powerCurveIc7300Mk2().data(),
          "power presentation and conversion share the IC-7300MK2 curve selector");
    check(powerCurveForCalibration(MeterCalibration::Ic9700).empty(),
          "the IC-9700 meter calibration fails closed to relative power");
}

// The mode vocabulary this backend publishes onto the slice (#5040).
//
// WFM was implemented end to end in CivCodec from the start and was unreachable
// only because nothing published a mode list, so the UI stayed on its
// compiled-in FlexRadio one — which has no WFM because a FLEX-6000 has no WFM.
static void testModeList()
{
    const IcomModel* ic705 = modelForId(0xA4);
    check(ic705 != nullptr, "the IC-705 is in the table");
    if (!ic705)
        return;

    const auto modes = modeListFor(*ic705);
    check(!modes.empty(), "the IC-705 publishes a mode list");
    check(std::find(modes.begin(), modes.end(), std::string_view{"WFM"}) != modes.end(),
          "and WFM is in it - the whole point of #5040");
    check(std::find(modes.begin(), modes.end(), std::string_view{"CW"}) != modes.end(),
          "normal Icom CW is published under the neutral CW name");
    check(std::find(modes.begin(), modes.end(), std::string_view{"CWU"}) == modes.end(),
          "the Flex-oriented CWU alias is not published for Icom");

    // EVERY ENTRY MUST ROUND-TRIP. A name the radio can be put into but never
    // reports back (RTTY, which comes home as DIGL) makes the combo jump on the
    // confirmation read; a name modeFromNeutral refuses (SAM) silently reverts.
    // Both read as a broken control.
    for (const std::string_view m : modes) {
        bool data = false;
        const auto civ = modeFromNeutral(std::string(m), data);
        check(civ.has_value(), "every published mode is one the radio accepts");
        if (!civ)
            continue;
        check(modeToNeutral(*civ, data) == std::string(m),
              "and one the radio reports back under the same name");
        check(std::count(modes.begin(), modes.end(), m) == 1, "listed exactly once");
    }

    // IC-7300MK2 and dual-receiver models publish their explicit round-trip
    // mode lists (with CWL, never the non-round-tripping CWR token).
    const IcomModel* mk2 = modelForId(0xB6);
    check(mk2 != nullptr, "the IC-7300MK2 is in the table");
    if (mk2) {
        const auto mk2Modes = modeListFor(*mk2);
        static constexpr std::string_view kExpectedMk2[] = {
            "LSB", "USB", "CW", "CWL", "AM", "DAM", "FM", "DIGL", "DIGU", "DFM", "RTTY", "RTTYR"};
        check(std::equal(mk2Modes.begin(), mk2Modes.end(),
                         std::begin(kExpectedMk2), std::end(kExpectedMk2)),
              "IC-7300MK2 publishes its twelve explicit HF+6m round-trip modes");
        for (const std::string_view m : mk2Modes) {
            bool data = false;
            const auto civ = modeFromNeutral(std::string(m), data);
            check(civ.has_value() && modeToNeutral(*civ, data) == std::string(m),
                  "every IC-7300MK2 mode round-trips through CivCodec");
        }
    }
    for (const std::uint8_t addr : {std::uint8_t(0x98), std::uint8_t(0xB2), std::uint8_t(0x8E)}) {
        const IcomModel* dual = modelForId(addr);
        check(dual != nullptr, "dual-receiver model is in the table");
        if (!dual) {
            continue;
        }
        const auto dualModes = modeListFor(*dual);
        check(std::find(dualModes.begin(), dualModes.end(), std::string_view{"CWL"}) != dualModes.end()
                  && std::find(dualModes.begin(), dualModes.end(), std::string_view{"CWR"}) == dualModes.end(),
              "dual-receiver mode list publishes CWL instead of non-round-tripping CWR");
        for (const std::string_view m : dualModes) {
            bool data = false;
            const auto civ = modeFromNeutral(std::string(m), data);
            check(civ.has_value() && modeToNeutral(*civ, data) == std::string(m),
                  "every dual-receiver mode round-trips through CivCodec");
        }
    }
    check(modeListFor(unknownModel()).empty(), "and nor does an unknown radio");

    // The IC-9700's list comes from its own guide, so it differs from the
    // IC-705's where the radios differ.
    const IcomModel* ic9700 = modelForId(0xA2);
    check(ic9700 != nullptr, "the IC-9700 is in the table");
    if (!ic9700)
        return;
    const auto n9700 = modeListFor(*ic9700);
    check(!n9700.empty(), "the IC-9700 publishes a mode list");

    // The exact list, in combo order. The checks below reject a wrong entry
    // but cannot see a missing one.
    static constexpr std::string_view kExpected9700[] = {
        "USB", "LSB", "CW", "CWL", "AM", "DAM", "FM", "DFM", "DIGU", "DIGL", "RTTY", "RTTYR"};
    check(std::equal(n9700.begin(), n9700.end(),
                     std::begin(kExpected9700), std::end(kExpected9700)),
          "the IC-9700 publishes exactly its twelve round-trip modes, in order");

    // THE load-bearing assertion. The IC-9700 starts at 144 MHz and its 0x06
    // table has no WFM entry; the IC-705's does. If this ever passes, somebody
    // has pointed the IC-9700 at kIc705Modes and the radio will answer NG.
    check(std::find(n9700.begin(), n9700.end(), std::string_view{"WFM"}) == n9700.end(),
          "and it has NO WFM - the IC-9700 is not a broadcast receiver");
    check(std::find(modes.begin(), modes.end(), std::string_view{"WFM"}) != modes.end(),
          "while the IC-705 still does - so these are two different lists");

    // D-STAR and DD are deliberately absent: modeToNeutral(Dv) returns "" and
    // 0x22 has no CivMode at all, so neither can round-trip.
    check(std::find(n9700.begin(), n9700.end(), std::string_view{"DV"}) == n9700.end(),
          "DV is not offered as a demodulator mode");
    check(std::find(n9700.begin(), n9700.end(), std::string_view{"DD"}) == n9700.end(),
          "nor is DD");

    // Same round-trip contract the IC-705 list is held to above. A name the
    // radio reports back differently makes the combo jump on confirmation.
    for (const std::string_view m : n9700) {
        bool data = false;
        const auto civ = modeFromNeutral(std::string(m), data);
        check(civ.has_value(), "every published IC-9700 mode is one the radio accepts");
        if (!civ)
            continue;
        check(modeToNeutral(*civ, data) == std::string(m),
              "and one it reports back under the same name");
        check(std::count(n9700.begin(), n9700.end(), m) == 1, "listed exactly once");
    }

    // Every IC-9700 band is an amateur allocation, so nothing is receive-only.
    for (const std::string_view m : n9700)
        check(!modeIsReceiveOnly(*ic9700, m),
              "no IC-9700 mode is receive-only, unlike the IC-705's WFM");
}

// WFM receives 76-108 MHz broadcast; the transmitter does not follow.
static void testWfmIsReceiveOnly()
{
    const IcomModel* ic705 = modelForId(0xA4);
    check(ic705 && modeIsReceiveOnly(*ic705, "WFM"), "the IC-705 does not transmit in WFM");
    check(ic705 && !modeIsReceiveOnly(*ic705, "FM"), "but FM keys normally");
    check(ic705 && !modeIsReceiveOnly(*ic705, "USB"), "and so does USB");
    // No claim in EITHER direction for a model whose modes we have not read.
    check(!modeIsReceiveOnly(unknownModel(), "WFM"),
          "an unknown radio is not second-guessed");
}

static void testPollerPhaseLockedTxTriplet()
{
    MeterPoller p;
    p.setVisible(MeterId::Power, true);
    p.setVisible(MeterId::Swr, true);
    p.setVisible(MeterId::Alc, true);
    p.setVisible(MeterId::Id, true);
    p.setVisible(MeterId::Comp, true);
    p.setVisible(MeterId::Vd, true);
    p.setLinkRttMs(10);  // 80 ms TX triplet cadence
    p.setTransmitting(true);

    // Cycle 1: all visible TX meters become due immediately at t=1000.
    const auto c1 = p.due(1000);
    check(c1.size() == 6 && c1[0] == MeterId::Power && c1[1] == MeterId::Swr
              && c1[2] == MeterId::Alc,
          "phase-locked triplet starts together on key-on");
    p.markAnswered(MeterId::Id, 1050);
    p.markAnswered(MeterId::Comp, 1060);
    p.markAnswered(MeterId::Vd, 1070);

    // Staggered replies across 5 cycles must never desynchronize Po/SWR/ALC.
    std::int64_t cycleStart = 1000;
    for (int cycle = 0; cycle < 5; ++cycle) {
        if (cycle > 0) {
            const auto d = p.due(cycleStart);
            check(contains(d, MeterId::Power) && contains(d, MeterId::Swr)
                      && contains(d, MeterId::Alc),
                  "phase-locked triplet dispatches Po, SWR, and ALC together every cycle");
        }
        // Staggered / out-of-order replies: Po at +12, ALC at +26, SWR at +38.
        p.markAnswered(MeterId::Power, cycleStart + 12);
        check(!contains(p.due(cycleStart + 20), MeterId::Power),
              "Po waits for sibling triplet members instead of drifting ahead");
        p.markAnswered(MeterId::Alc, cycleStart + 26);
        check(!contains(p.due(cycleStart + 30), MeterId::Power)
                  && !contains(p.due(cycleStart + 30), MeterId::Alc),
              "Po and ALC stay phase-locked until SWR completes");
        p.markAnswered(MeterId::Swr, cycleStart + 38);
        const std::int64_t nextDue = cycleStart + 38 + 80;
        check(!contains(p.due(nextDue - 1), MeterId::Power)
                  && !contains(p.due(nextDue - 1), MeterId::Swr)
                  && !contains(p.due(nextDue - 1), MeterId::Alc),
              "entire triplet holds until shared nextDueMs");
        cycleStart = nextDue;
    }

    // Dropped reply recovery via markExpired: Po and ALC answer, SWR drops.
    const auto dropCycle = p.due(cycleStart);
    check(contains(dropCycle, MeterId::Power) && contains(dropCycle, MeterId::Swr)
              && contains(dropCycle, MeterId::Alc),
          "pre-drop cycle dispatches full triplet");
    p.markAnswered(MeterId::Power, cycleStart + 12);
    p.markAnswered(MeterId::Alc, cycleStart + 24);
    check(!contains(p.due(cycleStart + 100), MeterId::Power),
          "triplet stays locked while missing SWR is still in flight");
    p.markExpired(MeterId::Swr, cycleStart + 350);
    const auto recovered = p.due(cycleStart + 350);
    check(contains(recovered, MeterId::Power) && contains(recovered, MeterId::Swr)
              && contains(recovered, MeterId::Alc),
          "markExpired on dropped SWR recovers and fires full triplet immediately");

    // Pure kInFlightTimeoutMs timeout recovery inside due() without markExpired.
    p.markAnswered(MeterId::Power, cycleStart + 362);
    p.markAnswered(MeterId::Swr, cycleStart + 374);
    const std::int64_t timeoutAt = cycleStart + 350 + MeterPoller::kInFlightTimeoutMs;
    const auto timeoutRecovered = p.due(timeoutAt);
    check(contains(timeoutRecovered, MeterId::Power)
              && contains(timeoutRecovered, MeterId::Swr)
              && contains(timeoutRecovered, MeterId::Alc),
          "kInFlightTimeoutMs expires lost ALC and resumes synchronized triplet");

    // resetInFlight also recovers cleanly without stalling the triplet.
    p.markAnswered(MeterId::Power, timeoutAt + 12);
    p.markAnswered(MeterId::Swr, timeoutAt + 24);
    p.resetInFlight(MeterId::Alc);
    const auto resetRecovered = p.due(timeoutAt + 30);
    check(contains(resetRecovered, MeterId::Power)
              && contains(resetRecovered, MeterId::Swr)
              && contains(resetRecovered, MeterId::Alc),
          "resetInFlight unblocks the synchronized triplet cleanly");
}

int main()
{
    testInterpolation();
    testSMeter();
    testPowerAndOthers();
    testSpecs();
    testPollerVisibilityAndTxSplit();
    testPollerInFlight();
    testPollerInFlightTimeout();
    testPollerUserGuard();
    testPollerVisibilityIsImmediate();
    testPolledTxMeterMinimumHold();
    testPollerTxImmediateAndAdaptiveCadence();
    testPollerPhaseLockedTxTriplet();
    testModelTable();
    testUnknownModelIsConservative();
    testCapabilityProfiles();
    testModelDiscovery();
    testPowerCurveIsNotShared();
    testModeList();
    testWfmIsReceiveOnly();

    if (g_failures == 0)
        std::printf("icom_meters_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
