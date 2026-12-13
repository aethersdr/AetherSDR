// The HL2 transmit level calculations: mic gain, and the forward-power peak hold.
//
// Both fixed controls that were DEAD rather than wrong, which is why the cases
// below lean on the boundaries rather than the middle of the range:
//
//   - Hl2TxDsp::setMicGain had no production caller at all. The Phone applet's
//     MIC slider emitted `transmit set miclevel=`, which a backend with no
//     command plane drops, and nothing bridged it to the modulator. Moving the
//     slider end to end changed nothing on the air.
//   - Forward power was published as the raw instantaneous sample from a 10 Hz
//     I2C instrumentation ADC. On constant-envelope FT8 that reads PEP; on
//     speech it reads ~10 dB low, so the same transmitter measured 6 W on FT8
//     and 1 W on voice and the operator had no way to tell those apart.
//
// Hl2Backend evaluates these same functions rather than its own copy, so what
// passes here is what the radio runs (core/backends/hl2/Hl2TxLevelPolicy.h).

#include "core/backends/hl2/Hl2TxLevelPolicy.h"

#include <cmath>
#include <initializer_list>
#include <cstdio>

using AetherSDR::hl2::fwdPeakHoldStep;
using AetherSDR::hl2::kMicLevelCurve;
using AetherSDR::hl2::kMicLevelDefaultPercent;
using AetherSDR::hl2::micPercentFromCurve2;
using AetherSDR::hl2::micPercentToGainDb;
using AetherSDR::hl2::micSliderToGainDb;
using AetherSDR::hl2::micSliderToLinear;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) ++g_failures;
}

bool near(double a, double b, double tol = 1e-9)
{
    return std::fabs(a - b) <= tol;
}

// The release constant Hl2Backend ships. Duplicated deliberately: if the
// backend's value changes, the convergence case below should be re-reasoned
// rather than silently tracking it.
constexpr double kRelease = 0.05;

}  // namespace

int main()
{
    // ---- Mic gain: the client attenuator (curve 3) -------------------------

    check(kMicLevelCurve == 3, "stored levels are written on curve 3");
    check(kMicLevelDefaultPercent == 100,
          "a radio with nothing stored starts at unity, the Flex PcMicGain default");
    check(near(micPercentToGainDb(100), 0.0), "100 % is unity (0 dB)");
    check(near(micPercentToGainDb(50), 20.0 * std::log10(0.5)), "50 % is -6.02 dB");
    check(near(micPercentToGainDb(250), 0.0), "over-range clamps to unity, never gain");
    check(near(micPercentToGainDb(0), -100.0) && near(micPercentToGainDb(-5), -100.0),
          "the mute reports a finite -100 dB, so a health row stays numeric");

    // ---- Curve 2 (the migration source) ------------------------------------

    // Curve 2's unity point; the migration relies on it landing on 100 %.
    check(near(micSliderToGainDb(50), 0.0), "slider 50 is unity gain (0 dB)");
    check(near(micSliderToLinear(50), 1.0), "slider 50 is unity linear (1.0)");

    check(near(micSliderToGainDb(100), 40.0), "slider 100 is +40 dB");
    check(near(micSliderToGainDb(1), -19.6), "slider 1 is -19.6 dB");

    // THE JOIN, which is what stops someone tidying this back to symmetric.
    //
    // The mapping is asymmetric on purpose: 0.4 dB per step below 50, 0.8 dB
    // per step above it, so the travel is -20/+40 dB with unity still exactly
    // at 50. A symmetric widening would be the obvious simplification and would
    // move unity off 50, changing the transmit level of every existing install
    // — the case above says why that may not happen, and these two say where
    // the mapping would have to break to allow it. Continuous in value, with a
    // deliberate step in slope.
    check(near(micSliderToGainDb(49), -0.4), "one step below unity is -0.4 dB");
    check(near(micSliderToGainDb(51), 0.8), "one step above unity is +0.8 dB");

    // A slider at the bottom means OFF. Without the special case it would be
    // -20 dB — which, now that the ALC only reduces and has no makeup gain to
    // haul it back up with, is a real -20 dB on the air rather than something
    // indistinguishable from "50". The behaviour does not move; the reason for
    // it is now simply that the bottom of a level control means off.
    check(near(micSliderToLinear(0), 0.0), "slider 0 mutes rather than attenuating");
    check(micSliderToLinear(1) > 0.0, "slider 1 is quiet but not muted");

    // Monotonic across the travel, so no slider position is louder than one
    // above it.
    {
        bool monotonic = true;
        for (int lvl = 1; lvl < 100; ++lvl) {
            if (micSliderToLinear(lvl + 1) <= micSliderToLinear(lvl))
                monotonic = false;
        }
        check(monotonic, "gain rises monotonically from slider 1 to 100");
    }

    // Out-of-range input is clamped, not extrapolated: a CAT client or a bridge
    // verb can pass anything, and 200 must not become +120 dB on the air.
    check(near(micSliderToGainDb(200), 40.0), "over-range level clamps to +40 dB");
    check(near(micSliderToGainDb(-50), -20.0), "under-range level clamps to -20 dB");
    check(near(micSliderToLinear(-50), 0.0), "negative level mutes");

    // ---- Curve-2 migration to the client attenuator ------------------------
    //
    // Asserted as attenuation preserved, not as the formula retyped: a curve-2
    // position at or below unity restores to the percent whose dB is nearest
    // its own. Gain above unity has no attenuator equivalent and becomes 100 %.
    {
        bool preserved = true;
        for (int stored = 1; stored <= 50; ++stored) {
            const double moved = micPercentToGainDb(micPercentFromCurve2(stored))
                               - micSliderToGainDb(stored);
            if (std::fabs(moved) > 0.45) {
                std::printf("  curve 2 -> 3: %d moved %.3f dB\n", stored, moved);
                preserved = false;
            }
        }
        check(preserved, "every curve-2 position 1..50 keeps its attenuation (|dB| <= 0.45)");
        for (const int stored : {51, 60, 75, 99, 100, 150})
            check(micPercentFromCurve2(stored) == 100,
                  "a curve-2 gain above unity becomes 100 %");
        check(micPercentFromCurve2(0) == 0 && micPercentFromCurve2(-3) == 0,
              "a curve-2 mute stays a mute");
        check(micPercentFromCurve2(1) > 0, "the quietest curve-2 position is not muted");
        bool monotone = true;
        int previous = -1;
        for (int stored = 0; stored <= 100; ++stored) {
            const int migrated = micPercentFromCurve2(stored);
            monotone = monotone && migrated >= previous && migrated <= 100;
            previous = migrated;
        }
        check(monotone, "the curve-2 migration is monotone and inside 0..100");
        // The table the PR states.
        const int table[][2] = {{0, 0},   {1, 10},  {10, 16},  {25, 32},  {40, 63},
                                {49, 95}, {50, 100}, {51, 100}, {75, 100}, {100, 100}};
        for (const auto& row : table)
            check(micPercentFromCurve2(row[0]) == row[1], "the stated migration table");
    }

    // ---- Forward-power peak hold -------------------------------------------

    // Attack is instant, so a peak that IS sampled is never averaged away —
    // which is the whole failure being fixed.
    check(near(fwdPeakHoldStep(1.0, 6.0, /*keyed=*/true, kRelease), 6.0),
          "a higher sample is taken immediately");

    // Release is gradual, so the reading does not fall back to the average
    // between syllables.
    {
        const double held = fwdPeakHoldStep(6.0, 1.0, /*keyed=*/true, kRelease);
        check(held > 5.7 && held < 6.0, "a lower sample releases slowly, not instantly");
    }

    // THE BEHAVIOUR THE FIX EXISTS FOR: speech sampled at 10 Hz lands mostly on
    // the troughs. Feed a run of low samples with occasional peaks — the shape
    // of a real over — and the reading must converge UP toward the peak rather
    // than settling near the average of the samples.
    {
        double peak = 0.0;
        const double kPeakW = 6.0;
        const double kTroughW = 0.7;
        // 3 seconds at 10 Hz. Every fifth sample catches a syllable.
        for (int i = 0; i < 30; ++i) {
            const double sample = (i % 5 == 0) ? kPeakW : kTroughW;
            peak = fwdPeakHoldStep(peak, sample, /*keyed=*/true, kRelease);
        }
        check(peak > 5.0,
              "over a 3 s speech-shaped run the hold converges toward PEP, not the average");
        // And it is bounded by the real peak — a hold must never invent power
        // that was not measured.
        check(peak <= kPeakW, "the hold never exceeds the largest sample seen");
    }

    // Unkeyed, the reading follows the sample straight down. A hold that
    // outlived the transmission would keep re-arming MeterModel's filter and
    // leave the gauge claiming power out of a radio that has stopped.
    check(near(fwdPeakHoldStep(6.0, 0.0, /*keyed=*/false, kRelease), 0.0),
          "unkeyed, the reading drops to the instantaneous sample at once");

    if (g_failures == 0) {
        std::printf("\nALL PASS\n");
        return 0;
    }
    std::printf("\nFAILURES PRESENT\n");
    return 1;
}
