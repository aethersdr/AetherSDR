// IcomCIV Phase 2 — scope decoder test. Pins the WLAN single-packet path (the
// one the IC-705 backend actually runs), the centre-mode half-width span, the
// out-of-range short packet, the BCD division counters, and the USB
// multi-division assembly.
//
// Pure protocol: no sockets, no Qt, no hardware.

#include "core/backends/icom/IcomScope.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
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

static constexpr std::uint8_t kIc705 = 0xA4;

// Build a 0x27 0x00 first-division frame.
static CivFrame makeFirst(int division, int divisionMax, ScopeMode mode, std::uint64_t freqA,
                          std::uint64_t freqB, bool outOfRange,
                          const std::vector<std::uint8_t>& waveform)
{
    std::vector<std::uint8_t> body;
    body.push_back(0x00);                                   // the fixed byte
    body.push_back(encodeBcdByte(division));
    body.push_back(encodeBcdByte(divisionMax));
    body.push_back(static_cast<std::uint8_t>(mode));
    const auto a = encodeFreq(freqA);
    const auto b = encodeFreq(freqB);
    body.insert(body.end(), a.begin(), a.end());
    body.insert(body.end(), b.begin(), b.end());
    body.push_back(outOfRange ? 0x01 : 0x00);
    body.insert(body.end(), waveform.begin(), waveform.end());

    auto wire = buildFrameSub(kIc705, cmd::kScope, scope::kWaveData, body);
    return *parseFrame(wire);
}

// Build a continuation division.
static CivFrame makeContinuation(int division, int divisionMax,
                                 const std::vector<std::uint8_t>& waveform)
{
    std::vector<std::uint8_t> body;
    body.push_back(0x00);
    body.push_back(encodeBcdByte(division));
    body.push_back(encodeBcdByte(divisionMax));
    body.insert(body.end(), waveform.begin(), waveform.end());
    auto wire = buildFrameSub(kIc705, cmd::kScope, scope::kWaveData, body);
    return *parseFrame(wire);
}

static void testWlanSinglePacket()
{
    // Over WLAN the division maximum is 1 and the WHOLE sweep arrives in one
    // packet. This is the path the IC-705 backend runs; the multi-division
    // machinery below never executes over WiFi.
    std::vector<std::uint8_t> wave(kScopePointsIc705);
    std::iota(wave.begin(), wave.end(), static_cast<std::uint8_t>(0));

    ScopeDecoder d;
    auto f = d.feed(makeFirst(1, 1, ScopeMode::Fixed, 14'000'000, 14'350'000, false, wave));
    check(f.has_value(), "a WLAN sweep completes in one frame");
    check(f->mode == ScopeMode::Fixed, "fixed mode");
    check(f->startHz == 14'000'000 && f->endHz == 14'350'000,
          "fixed mode reports the edges directly");
    check(f->raw.size() == static_cast<std::size_t>(kScopePointsIc705), "475 points");
    check(f->raw[0] == 0 && f->raw[10] == 10, "waveform data is positional and intact");
    check(!f->outOfRange, "in range");
}

static void testCentreModeHalfWidth()
{
    // THE factor-of-two. Icom's span is a HALF-width: the front panel reads
    // "±100k" and the display covers 200 kHz. Getting this backwards renders
    // signals at half or double their true offset from centre, which looks like
    // a tuning bug rather than a geometry bug.
    std::vector<std::uint8_t> wave(kScopePointsIc705, 80);

    ScopeDecoder d;
    auto f = d.feed(makeFirst(1, 1, ScopeMode::Centre, 14'100'000, 100'000, false, wave));
    check(f.has_value(), "centre-mode sweep decodes");
    check(f->startHz == 14'000'000, "start is centre MINUS span, not span/2");
    check(f->endHz == 14'200'000, "end is centre PLUS span");
    check(f->centreHz() == 14'100'000, "centre survives the round trip");
    check(f->bandwidthHz() == 200'000, "total bandwidth is TWICE the span");

    check(spanForBandwidthHz(200'000) == 100'000, "a 200 kHz request becomes a 100 kHz span");
    check(bandwidthForSpanHz(100'000) == 200'000, "and back again");
    auto widths = availableBandwidthsHz();
    check(widths.size() == kScopeSpansHz.size(), "eight reachable bandwidths");
    check(widths.front() == 5'000 && widths.back() == 1'000'000,
          "5 kHz to 1 MHz total — this is why Icom zoom SNAPS");
}

// THE ZOOM STALL, pinned against the behaviour that shipped.
//
// The UI zooms by 1.5 and the radio's spans step by 2 and 2.5, so widening a
// span by 1.5 never reaches the midpoint of the gap to the next one. Nearest-
// snapping therefore returned the span we were already on — at EVERY span, in
// the widening direction. This test asserts the old arithmetic really was inert
// (so the fix is not aimed at a phantom) and that the directional step escapes
// it.
static void testZoomEscapesTheSnap()
{
    // The zoom factor the panadapter's +/- buttons actually use. A literal
    // rather than a reference to the widget: pinning the value is the point, so
    // that a change to it re-fails this test instead of silently un-fixing zoom.
    constexpr double kUiZoomFactor = 1.5;

    int inertWidening = 0;
    for (int span : kScopeSpansHz) {
        const int bw = bandwidthForSpanHz(span);

        // Old behaviour, reconstructed: nearest-snap the scaled request.
        const int naiveOut = spanForBandwidthHz(
            static_cast<int>(std::llround(bw * kUiZoomFactor)));
        if (naiveOut == span)
            ++inertWidening;

        // New behaviour: when the request resolves back to where we are, step
        // one detent in the direction asked for.
        const int steppedOut = (naiveOut == span) ? adjacentScopeSpanHz(span, +1) : naiveOut;
        const bool atCeiling = (span == kScopeSpansHz.back());
        check(atCeiling ? steppedOut == span : steppedOut > span,
              "zoom out widens the span (or holds at the ceiling)");

        const int naiveIn = spanForBandwidthHz(
            static_cast<int>(std::llround(bw / kUiZoomFactor)));
        const int steppedIn = (naiveIn == span) ? adjacentScopeSpanHz(span, -1) : naiveIn;
        const bool atFloor = (span == kScopeSpansHz.front());
        check(atFloor ? steppedIn == span : steppedIn < span,
              "zoom in narrows the span (or holds at the floor)");
    }

    check(inertWidening == static_cast<int>(kScopeSpansHz.size()),
          "the shipped nearest-snap really was inert at ALL eight spans widening");

    check(adjacentScopeSpanHz(kScopeSpansHz.front(), -1) == kScopeSpansHz.front(),
          "stepping below the narrowest span clamps rather than wrapping");
    check(adjacentScopeSpanHz(kScopeSpansHz.back(), +1) == kScopeSpansHz.back(),
          "stepping above the widest span clamps rather than wrapping");
    check(adjacentScopeSpanHz(99'700, +1) == 250'000,
          "an off-by-a-few-Hz current span still anchors to its table entry");
}

static void testScrollModesAndNegativeEdge()
{
    // 0x27 0x14 modes 00-03 (IC-7300MK2; IC-705 >= 1.20; IC-9700 >= 1.30). The
    // scroll modes report lower and upper edges directly, like Fixed.
    std::vector<std::uint8_t> wave(kScopePointsIc705, 60);
    ScopeDecoder d;

    auto scrollF = d.feed(makeFirst(1, 1, ScopeMode::ScrollF, 7'000'000, 7'200'000, false, wave));
    check(scrollF.has_value(), "a SCROLL-F sweep decodes");
    check(scrollF->mode == ScopeMode::ScrollF, "and keeps its own mode label");
    check(scrollF->startHz == 7'000'000 && scrollF->endHz == 7'200'000,
          "with edges taken directly, like Fixed — no centre+span conversion");

    auto scrollC = d.feed(makeFirst(1, 1, ScopeMode::ScrollC, 3'500'000, 3'800'000, false, wave));
    check(scrollC.has_value() && scrollC->mode == ScopeMode::ScrollC, "and SCROLL-C likewise");

    // A NEGATIVE lower edge. Near the bottom of the tuning range a wide span
    // puts the window below 0 Hz, and Icom flags it with 0xF in the 1 GHz
    // nibble. Before the signed decode this rejected the byte and dropped the
    // WHOLE sweep — so the panadapter went black at exactly the setting that
    // produces it.
    std::vector<std::uint8_t> body;
    body.push_back(0x00);
    body.push_back(encodeBcdByte(1));
    body.push_back(encodeBcdByte(1));
    body.push_back(static_cast<std::uint8_t>(ScopeMode::Fixed));
    auto lower = encodeFreq(200'000);
    lower.back() |= 0xF0;                       // -200 kHz
    const auto upper = encodeFreq(800'000);
    body.insert(body.end(), lower.begin(), lower.end());
    body.insert(body.end(), upper.begin(), upper.end());
    body.push_back(0x00);
    body.insert(body.end(), wave.begin(), wave.end());
    auto wire = buildFrameSub(kIc705, cmd::kScope, scope::kWaveData, body);

    ScopeDecoder neg;
    auto f = neg.feed(*parseFrame(wire));
    check(f.has_value(), "a sweep with a NEGATIVE lower edge is decoded, not dropped");
    check(f && f->startHz == -200'000, "the lower edge really is negative");
    check(f && f->endHz == 800'000, "the upper edge is unaffected");
    // Clamping the start to zero would keep the number plausible and silently
    // shrink the span, so every bin would map to the wrong frequency.
    check(f && f->bandwidthHz() == 1'000'000, "and the span stays correct at 1 MHz, not 800 kHz");
    check(f && f->centreHz() == 300'000, "so the centre lands where the radio means it");
}

static void testOutOfRange()
{
    // The radio OMITS the waveform when out of range, so the packet is short.
    // We must still produce a frame: a waterfall that stops scrolling reads as
    // a hung application, while a flat one reads as "nothing here" — which is
    // what the radio is actually saying.
    ScopeDecoder d;
    auto f = d.feed(makeFirst(1, 1, ScopeMode::Fixed, 14'000'000, 14'350'000, true, {}));
    check(f.has_value(), "an out-of-range packet still produces a frame");
    check(f->outOfRange, "and is flagged");
    check(f->raw.size() == static_cast<std::size_t>(kScopePointsIc705),
          "floor-filled to full width so the waterfall keeps scrolling");
    check(f->raw[0] == 0 && f->raw[474] == 0, "at the floor");
}

static void testUsbMultiDivision()
{
    // Over USB the sweep is split into 11. Division counters are BCD, so
    // division 11 arrives as 0x11 — reading them as plain bytes works for 1..9
    // and then quietly breaks, which over WLAN never happens and so would ship.
    ScopeDecoder d;
    std::vector<std::uint8_t> chunk(50, 0x20);

    auto first = d.feed(makeFirst(1, 11, ScopeMode::Fixed, 14'000'000, 14'350'000, false, {}));
    check(!first.has_value(), "division 1 of 11 does not complete a sweep");

    for (int div = 2; div <= 10; ++div)
        check(!d.feed(makeContinuation(div, 11, chunk)).has_value(),
              "middle divisions accumulate");

    auto last = d.feed(makeContinuation(11, 11, std::vector<std::uint8_t>(25, 0x20)));
    check(last.has_value(), "division 11 completes the sweep");
    check(last->raw.size() == static_cast<std::size_t>(kScopePointsIc705),
          "and contains exactly the native geometry");
    check(last->startHz == 14'000'000, "the header from division 1 survived");
}

static void testMalformedGeometry()
{
    for (int points : {475, 689}) {
        ScopeDecoder decoder(ScopeGeometry{points});
        for (int received : {points - 1, points + 1}) {
            const std::vector<std::uint8_t> wave(received, 40);
            check(!decoder.feed(makeFirst(1, 1, ScopeMode::Fixed, 7'000'000, 7'200'000, false, wave)),
                  "short and oversized LAN sweeps are rejected deliberately");
            const auto rejection = decoder.rejection();
            check(rejection && rejection->kind == ScopeDecoder::Rejection::Kind::Size
                      && rejection->expected == static_cast<std::size_t>(points)
                      && rejection->received == static_cast<std::size_t>(received),
                  "rejected LAN geometry reports expected and received byte counts");
            (void)decoder.feed(makeFirst(1, 2, ScopeMode::Fixed, 7'000'000, 7'200'000, false, {}));
            check(!decoder.feed(makeContinuation(2, 2, wave)),
                  "short and oversized multi-division sweeps are rejected deliberately");
            check(decoder.rejection() && decoder.rejection()->received == static_cast<std::size_t>(received),
                  "multi-division rejection preserves the received count");
        }
        check(!decoder.feed(makeFirst(1, 1, static_cast<ScopeMode>(4),
                                     7'000'000, 7'200'000, false, {}))
                  && decoder.rejection() && decoder.rejection()->kind == ScopeDecoder::Rejection::Kind::Mode,
              "invalid scope mode is rejected with a diagnostic");
        check(decoder.feed(makeFirst(1, 1, ScopeMode::Fixed, 7'000'000, 7'200'000, false,
                                    std::vector<std::uint8_t>(points, 40))).has_value()
                  && !decoder.rejection(), "valid sweep recovers and clears the stale diagnostic");
    }
}

static void testDivisionGapIsAbandoned()
{
    // The waveform is POSITIONAL and there is no per-division index inside the
    // payload to realign against, so a gap makes the sweep unrecoverable.
    // Concatenating anyway produces a shifted trace that looks plausible.
    ScopeDecoder d;
    (void)d.feed(makeFirst(1, 11, ScopeMode::Fixed, 14'000'000, 14'350'000, false, {}));
    (void)d.feed(makeContinuation(2, 11, std::vector<std::uint8_t>(50, 0x10)));
    auto skipped = d.feed(makeContinuation(4, 11, std::vector<std::uint8_t>(50, 0x10)));
    check(!skipped.has_value(), "a gap abandons the sweep");
    auto stillDead = d.feed(makeContinuation(11, 11, std::vector<std::uint8_t>(50, 0x10)));
    check(!stillDead.has_value(), "and it stays abandoned rather than emitting a shifted trace");

    // A fresh division 1 restarts cleanly.
    std::vector<std::uint8_t> wave(kScopePointsIc705, 40);
    auto recovered = d.feed(makeFirst(1, 1, ScopeMode::Fixed, 7'000'000, 7'200'000, false, wave));
    check(recovered.has_value(), "the next sweep recovers");
}

static void testNonScopeFramesIgnored()
{
    ScopeDecoder d;
    auto freq = parseFrame(cmdSetFrequency(kIc705, 14'195'000));
    check(!d.feed(*freq).has_value(), "a frequency frame is not scope data");
    auto other = parseFrame(cmdScopeOnOff(kIc705, true));
    check(!d.feed(*other).has_value(), "0x27 0x10 is not waveform data");
}

static void testDbmMapping()
{
    ScopeFrame f;
    f.raw = {0, 80, 160};
    ScopeGeometry g;
    ScopeCalibration cal;   // floor -140 dBm, span 80 dB, reference 0

    auto dbm = toDbm(f, g, cal);
    check(dbm.size() == 3, "one output per point");
    check(dbm[0] < -139.9f && dbm[0] > -140.1f, "display 0 maps to the floor");
    check(dbm[2] < -59.9f && dbm[2] > -60.1f, "display 160 maps to floor + span");
    check(dbm[1] < -99.9f && dbm[1] > -100.1f, "and it is linear in between");

    // The radio's own reference level shifts the whole trace. Read it back
    // rather than assuming zero — the operator can change it from the front
    // panel and we would otherwise track 20 dB out.
    cal.referenceDb = 10.0;
    auto shifted = toDbm(f, g, cal);
    check(shifted[0] < dbm[0], "a positive reference level shifts the trace down");

    // THE AXIS MUST MOVE WITH THE TRACE, AND IN THE SAME DIRECTION.
    //
    // IcomCivBackend::publishScopeDbmRange() publishes the dBm range the display
    // draws its scale from. It has to be derived the same way toDbm() derives
    // the samples, or the trace and the scale disagree by twice the reference —
    // invisible at the default 0, growing the further the operator moves it.
    // An earlier version ADDED referenceDb where toDbm subtracts it, which is
    // exactly that bug; this pins the relationship rather than the constant.
    const double publishedFloor = cal.floorDbm - cal.referenceDb;
    check(std::abs(publishedFloor - static_cast<double>(shifted[0])) < 0.05,
          "the published floor equals what toDbm maps display 0 to");
    const double publishedCeil = publishedFloor + cal.spanDb;
    check(std::abs(publishedCeil - static_cast<double>(shifted[2])) < 0.05,
          "and the published ceiling equals what it maps display max to");

    // A byte above the published 0..160 range must clamp, not project above the
    // top of the scale and drag the waterfall's auto-contrast with it.
    ScopeFrame over;
    over.raw = {255};
    auto clamped = toDbm(over, g, ScopeCalibration{});
    check(clamped[0] < -59.9f && clamped[0] > -60.1f, "values above 160 clamp to the ceiling");
}

// SCROLL-F: while an edge write is in flight the view already shows the new
// window; the old sweep has to land at the frequencies it was measured at.
static void testRemapToWindow()
{
    // 10 bins over 7.000-7.010 MHz, each bin's value its own index.
    std::vector<float> src(10);
    std::iota(src.begin(), src.end(), 0.0f);

    // Same window: identity.
    auto same = remapToWindow(src, 7'000'000, 7'010'000, 7'000'000, 7'010'000, -999.0f);
    check(same == src, "remap onto the same window is the identity");

    // Scrolled up by 3 kHz: the first 7 bins are the source's last 7, the
    // last 3 are uncovered and take the fill.
    auto up = remapToWindow(src, 7'000'000, 7'010'000, 7'003'000, 7'013'000, -999.0f);
    check(up[0] == 3.0f && up[6] == 9.0f, "a scroll up shifts the measured bins down");
    check(up[7] == -999.0f && up[9] == -999.0f, "and the uncovered bins take the fill");

    // Scrolled down by 2 kHz: the first 2 bins are uncovered.
    auto down = remapToWindow(src, 7'000'000, 7'010'000, 6'998'000, 7'008'000, -999.0f);
    check(down[0] == -999.0f && down[1] == -999.0f && down[2] == 0.0f,
          "a scroll down leaves the low bins empty");

    // Zoomed out 2x about the same centre: the source fills the middle half.
    auto wide = remapToWindow(src, 7'000'000, 7'010'000, 6'995'000, 7'015'000, -999.0f);
    check(wide[0] == -999.0f && wide[9] == -999.0f, "a zoom out leaves both flanks empty");
    // Bin centres 7.002 and 7.008 MHz are source bins 2 and 8.
    check(wide[3] == 2.0f && wide[6] == 8.0f, "and compresses the source into the middle");

    // Disjoint window: everything is fill, nothing is invented.
    auto away = remapToWindow(src, 7'000'000, 7'010'000, 7'100'000, 7'110'000, -999.0f);
    check(std::all_of(away.begin(), away.end(), [](float v) { return v == -999.0f; }),
          "a window the sweep does not cover is all fill");
}

// Fixed / SCROLL-F placement: follow a VFO the operator did not tune here,
// and never let a window drop the VFO (SCROLL-F pages away from it).
static void testScopeWindowPlacement()
{
    // 14.000-14.100, zone 10 %, inset 25 %.
    const auto inside = scopeFollowCentre(14'000'000, 14'100'000, 14'050'000, 14'060'000, 0.1, 0.25);
    check(!inside, "a VFO well inside the window leaves it alone");
    const auto right = scopeFollowCentre(14'000'000, 14'100'000, 14'089'000, 14'092'000, 0.1, 0.25);
    check(right && std::abs(*right - 14'067'000.0) < 1.0,
          "entering the right zone pans so the VFO sits 25 % inside the right edge");
    const auto away = scopeFollowCentre(14'000'000, 14'100'000, 14'095'000, 14'093'000, 0.1, 0.25);
    check(!away, "a VFO in the zone moving away from its edge stays put");
    const auto left = scopeFollowCentre(14'000'000, 14'100'000, 14'004'000, 13'990'000, 0.1, 0.25);
    check(left && std::abs(*left - 14'015'000.0) < 1.0,
          "leaving by less than a width pans so the VFO sits 25 % inside the left edge");
    const auto far = scopeFollowCentre(14'000'000, 14'100'000, 14'050'000, 14'300'000, 0.1, 0.25);
    check(far && *far == 14'300'000.0, "a jump of more than a width re-centres");

    check(scopeCentreHoldingVfo(14'050'000, 100'000, 14'060'000, 2'000) == 14'050'000,
          "a window that already holds the VFO is unchanged");
    check(scopeCentreHoldingVfo(14'000'000, 100'000, 14'060'000, 2'000) == 14'012'000,
          "a drag stops with the VFO the margin inside the upper edge");
    check(scopeCentreHoldingVfo(14'200'000, 100'000, 14'060'000, 2'000) == 14'108'000,
          "and inside the lower edge");
    check(scopeCentreHoldingVfo(14'200'000, 3'000, 14'060'000, 2'000) == 14'060'000,
          "a window narrower than twice the margin centres on the VFO");
}

static void testIc7851Scope689BinsAndScaling()
{
    std::vector<std::uint8_t> wave689(kScopePointsIc7851, 100);
    wave689[0] = 0;
    wave689[344] = 200;
    wave689[688] = 50;

    // Explicit IC-7851 geometry decodes 689 bins cleanly with zero rejection.
    ScopeDecoder explicit7851(ScopeGeometry::ic7851());
    const auto f = explicit7851.feed(
        makeFirst(1, 1, ScopeMode::Fixed, 14'000'000, 14'350'000, false, wave689));
    check(f.has_value() && !explicit7851.rejection(),
          "explicit IC-7851 decoder accepts 689-bin sweep without warning");
    check(f && f->raw.size() == static_cast<std::size_t>(kScopePointsIc7851)
              && f->raw[344] == 200 && f->raw[688] == 50,
          "all 689 IC-7851 bins survive intact");

    // Unlocked default decoder (pre-19 00 connect window) auto-adopts 689-bin
    // IC-7851 sweeps instead of logging 'expected 475, received 689'.
    ScopeDecoder unlocked;
    const auto adopted = unlocked.feed(
        makeFirst(1, 1, ScopeMode::Fixed, 14'000'000, 14'350'000, false, wave689));
    check(adopted.has_value() && !unlocked.rejection(),
          "unlocked decoder accepts 689-bin IC-7851 sweep with zero bin-count rejection");
    check(unlocked.geometry().points == kScopePointsIc7851
              && unlocked.geometry().maxAmplitude == kScopeMaxAmplitudeIc7851,
          "unlocked decoder adopts 689-bin / 0..200 IC-7851 geometry");

    // Malformed sizes (neither 475 nor 689) are still rejected on unlocked decoders.
    ScopeDecoder unlockedBad;
    const auto bad = unlockedBad.feed(makeFirst(
        1, 1, ScopeMode::Fixed, 14'000'000, 14'350'000, false, std::vector<std::uint8_t>(688, 10)));
    check(!bad.has_value() && unlockedBad.rejection()
              && unlockedBad.rejection()->kind == ScopeDecoder::Rejection::Kind::Size
              && unlockedBad.rejection()->received == 688,
          "unlocked decoder still rejects malformed 688-bin sweeps");

    // 0.72 dB/unit amplitude scaling (0..200 -> 144 dB span) on IC-7851 vs 0.50 dB/unit on IC-705.
    const ScopeGeometry g7851 = ScopeGeometry::ic7851();
    const ScopeCalibration c7851 = ScopeCalibration::forGeometry(g7851);
    check(std::abs(c7851.spanDb - 144.0) < 0.001,
          "IC-7851 calibration spans 144.0 dB (200 * 0.72 dB/unit)");
    ScopeFrame f7851;
    f7851.raw = {0, 100, 200, 255};
    const auto dbm7851 = toDbm(f7851, g7851, c7851);
    check(std::abs(dbm7851[0] - -140.0f) < 0.05f
              && std::abs(dbm7851[1] - -68.0f) < 0.05f
              && std::abs(dbm7851[2] - 4.0f) < 0.05f
              && std::abs(dbm7851[3] - 4.0f) < 0.05f,
          "IC-7851 toDbm applies 0.72 dB/unit and clamps above 200");

    const ScopeGeometry g705 = ScopeGeometry::ic705();
    const ScopeCalibration c705 = ScopeCalibration::forGeometry(g705);
    check(std::abs(c705.spanDb - 80.0) < 0.001,
          "IC-705/MK2 calibration retains 80.0 dB (160 * 0.50 dB/unit)");
}

int main()
{
    testWlanSinglePacket();
    testCentreModeHalfWidth();
    testZoomEscapesTheSnap();
    testScrollModesAndNegativeEdge();
    testOutOfRange();
    testUsbMultiDivision();
    testMalformedGeometry();
    testDivisionGapIsAbandoned();
    testNonScopeFramesIgnored();
    testDbmMapping();
    testRemapToWindow();
    testScopeWindowPlacement();
    testIc7851Scope689BinsAndScaling();

    if (g_failures == 0)
        std::printf("icom_scope_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
