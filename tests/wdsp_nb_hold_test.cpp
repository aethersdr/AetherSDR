// WdspChannel noise-blanker hold: the impulse blanker must blank impulses, and
// pass the signal, from the first receive block after a TX edge.
//
// The blanker fires on |x| > threshold * running average. While transmitting,
// the HL2 and ANAN mute paths clock zeros through the channel, which would
// drag that average toward zero; on resume every sample would then exceed the
// threshold and the signal would be gated until the average climbed back.
// setNoiseBlankerHold() skips the stage during TX, so the average keeps the
// pre-TX receive level, and releasing it does not flush. Each arm is
// differential against a blanker-off channel fed the same stimulus, and the
// unheld arm pins that the hold is what does the work.

#include "core/dsp/WdspChannel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* what)
{
    std::fprintf(cond ? stdout : stderr, "%s: %s\n", cond ? "ok" : "FAIL", what);
    if (!cond)
        ++g_failures;
}

constexpr int kFs = 48000;
constexpr std::size_t kBlock = 256;
constexpr double kToneAmp = 0.02;
constexpr double kImpulseAmp = 0.5;
// Trigger ~7.6x the average: well above the tone, well below the 25x impulse.
constexpr int kNbLevel = 80;
constexpr std::size_t kImpulsePeriod = 2000;

// Flushed: held, then the stage is flushed on the edge (blanker off and on),
// the alternative the hold is kept instead of. WDSP 2.2.0 then seeds the
// average from the first receive block.
enum class Tx { Held, Unheld, Flushed };
constexpr double kTransientAmp = 0.3;   // a broad T/R transient, one block

struct EdgeResult {
    double impulsePeak = -1.0;  // audio peak, first 200 ms, impulses from sample 0
    double toneRms = -1.0;      // audio RMS 5..40 ms after the edge, tone only
    double latePeak = -1.0;     // audio peak 55..100 ms after the edge
};

// Arm on a clean tone, then "transmit": the mute path clocks zeros through the
// channel for 0.5 s. Then receive resumes. Tx::Held sets the hold for the TX
// period and releases it on the edge, as the HL2 and ANAN backends do.
EdgeResult afterTx(bool blankerOn, Tx tx, bool impulses, bool transient = false)
{
    WdspChannel::Config cfg;
    cfg.inputBlockSize = kBlock;
    cfg.dspBlockSize = kBlock;
    cfg.mode = WdspChannel::Mode::Cwu;   // linear phase: impulse peaks are clean
    cfg.agcMode = 0;                     // an AGC would level the very peaks measured
    cfg.blockForOutput = true;
    EdgeResult result;
    std::string err;
    auto ch = WdspChannel::create(cfg, &err);
    if (!ch) {
        check(false, err.c_str());
        return result;
    }
    if (blankerOn
        && !ch->setNoiseBlanker(WdspChannel::NoiseBlanker::Impulse, kNbLevel,
                                WdspChannel::NoiseBlankerFill::Zero)) {
        check(false, "setNoiseBlanker(Impulse) accepted");
        return result;
    }

    std::vector<float> i(kBlock), q(kBlock);
    std::vector<float> l(ch->outputBlockSize()), r(ch->outputBlockSize());
    std::size_t n = 0;
    std::size_t edge = 0;
    double peak = 0.0;
    double latePeak = 0.0;
    double energy = 0.0;
    std::size_t count = 0;
    const auto run = [&](std::size_t samples, bool tone, bool withImpulses, bool measure) {
        for (std::size_t done = 0; done < samples; done += kBlock, n += kBlock) {
            for (std::size_t k = 0; k < kBlock; ++k) {
                const double ph = 2.0 * std::numbers::pi * 1000.0 *
                                  static_cast<double>(n + k) / kFs;
                double re = tone ? kToneAmp * std::cos(ph) : 0.0;
                const double im = tone ? -kToneAmp * std::sin(ph) : 0.0;
                if (withImpulses && ((done + k) % kImpulsePeriod) == 0)
                    re += kImpulseAmp;
                if (transient && measure && n == edge)
                    re += kTransientAmp;   // the first receive block only
                i[k] = static_cast<float>(re);
                q[k] = static_cast<float>(im);
            }
            if (ch->processIq(i, q, l, r) != WdspChannel::ProcessResult::Ok) {
                check(false, "processIq returned Ok");
                return;
            }
            if (!measure)
                continue;
            for (std::size_t k = 0; k < l.size(); ++k) {
                const double s = l[k];
                peak = std::max(peak, std::abs(s));
                const std::size_t at = n + k - edge;   // output rate == input rate here
                if (at >= kFs * 55 / 1000 && at < kFs / 10)
                    latePeak = std::max(latePeak, std::abs(s));
                if (at >= kFs / 200 && at < kFs / 25) {
                    energy += s * s;
                    ++count;
                }
            }
        }
    };

    run(kFs, true, false, false);                // arm the running average
    if (tx == Tx::Held)
        ch->setNoiseBlankerHold(true);
    run(kFs / 2, false, false, false);           // "transmit": silence
    ch->setNoiseBlankerHold(false);
    if (tx == Tx::Flushed && blankerOn)
        check(ch->setNoiseBlanker(WdspChannel::NoiseBlanker::Off, kNbLevel,
                                  WdspChannel::NoiseBlankerFill::Zero)
                  && ch->setNoiseBlanker(WdspChannel::NoiseBlanker::Impulse, kNbLevel,
                                         WdspChannel::NoiseBlankerFill::Zero),
              "flushed arm: blanker disabled and re-enabled");
    edge = n;
    run(kFs / 5, true, impulses, true);          // receive
    result.impulsePeak = peak;
    result.latePeak = latePeak;
    result.toneRms = count ? std::sqrt(energy / static_cast<double>(count)) : -1.0;
    return result;
}

}  // namespace

int main()
{
    if (WdspChannel::Config{}.outputSampleRate != kFs) {
        check(false, "the default channel outputs at the input rate");
        return 1;
    }
    const double offPeak = afterTx(false, Tx::Held, true).impulsePeak;
    const double heldPeak = afterTx(true, Tx::Held, true).impulsePeak;
    const double offTone = afterTx(false, Tx::Held, false).toneRms;
    const double heldTone = afterTx(true, Tx::Held, false).toneRms;
    const double unheldTone = afterTx(true, Tx::Unheld, false).toneRms;
    std::printf("  post-edge impulse peak: off=%.4f held=%.4f\n", offPeak, heldPeak);
    std::printf("  tone RMS 5..40 ms after the edge: off=%.5f held=%.5f unheld=%.5f\n",
                offTone, heldTone, unheldTone);

    // The review's case: a broad transient fills the first receive block.
    const double offLate = afterTx(false, Tx::Held, true, true).latePeak;
    const double heldLate = afterTx(true, Tx::Held, true, true).latePeak;
    const double flushedLate = afterTx(true, Tx::Flushed, true, true).latePeak;
    std::printf("  impulse peak 55..100 ms after a transient first block: off=%.4f held=%.4f "
                "flushed=%.4f\n", offLate, heldLate, flushedLate);

    check(offPeak > 0.0 && heldPeak > 0.0 && offTone > 0.0, "every arm produced audio");
    check(heldPeak < offPeak * 0.75,
          "a released hold keeps the running average: impulses are blanked at once");
    check(std::abs(heldTone - offTone) < offTone * 0.05,
          "a released hold passes the tone from the first receive block");
    check(unheldTone < offTone * 0.9,
          "without the hold, the average dragged down by TX silence gates the tone");
    // Why the hold is kept over a flush on 2.2.0 (#8149 review): a flush seeds
    // the average from the transient and the blanker passes impulses until it
    // decays; the held average only moves at backtau through the transient.
    check(flushedLate > offLate * 0.95,
          "control: a flush seeded by a transient first block leaves the blanker blind");
    check(heldLate < offLate * 0.85,
          "a released hold still blanks impulses after a transient first block");
    if (g_failures == 0)
        std::printf("wdsp_nb_hold_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
