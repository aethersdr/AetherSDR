// WdspChannel noise blanker after TX: the impulse blanker must blank impulses,
// and pass the signal, from the first receive block after a TX edge.
//
// The blanker fires on |x| > threshold * running average. While transmitting,
// the HL2 and ANAN mute paths clock zeros through the channel, which drag that
// average toward zero; on resume every sample then exceeds the threshold and
// the signal is gated until the average climbs back. rearmNoiseBlanker()
// flushes the stage on the edge, and WDSP 2.2.0 seeds the average from the
// first block after a flush (nob.c seedAvg). Each arm is differential against
// a blanker-off channel fed the same stimulus, and the un-armed arm pins that
// the re-arm is what does the work.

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

enum class Resume { Rearm, Plain };

struct EdgeResult {
    double impulsePeak = -1.0;  // audio peak, first 200 ms, impulses from sample 0
    double toneRms = -1.0;      // audio RMS 5..40 ms after the edge, tone only
};

// Arm on a clean tone, then "transmit": the mute path clocks zeros through the
// channel for 0.5 s. Then receive resumes. Resume::Rearm calls
// rearmNoiseBlanker() on the edge, as the HL2 and ANAN backends do.
EdgeResult afterTx(bool blankerOn, Resume resume, bool impulses)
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
                if (at >= kFs / 200 && at < kFs / 25) {
                    energy += s * s;
                    ++count;
                }
            }
        }
    };

    run(kFs, true, false, false);                // arm the running average
    run(kFs / 2, false, false, false);           // "transmit": silence
    if (resume == Resume::Rearm)
        ch->rearmNoiseBlanker();
    edge = n;
    run(kFs / 5, true, impulses, true);          // receive
    result.impulsePeak = peak;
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
    const double offPeak = afterTx(false, Resume::Rearm, true).impulsePeak;
    const double rearmPeak = afterTx(true, Resume::Rearm, true).impulsePeak;
    const double offTone = afterTx(false, Resume::Rearm, false).toneRms;
    const double rearmTone = afterTx(true, Resume::Rearm, false).toneRms;
    const double plainTone = afterTx(true, Resume::Plain, false).toneRms;
    std::printf("  post-edge impulse peak: off=%.4f rearmed=%.4f\n", offPeak, rearmPeak);
    std::printf("  tone RMS 5..40 ms after the edge: off=%.5f rearmed=%.5f not rearmed=%.5f\n",
                offTone, rearmTone, plainTone);

    check(offPeak > 0.0 && rearmPeak > 0.0 && offTone > 0.0, "every arm produced audio");
    check(rearmPeak < offPeak * 0.75,
          "a re-armed blanker seeds its average: impulses are blanked at once");
    check(std::abs(rearmTone - offTone) < offTone * 0.05,
          "a re-armed blanker passes the tone from the first receive block");
    check(plainTone < offTone * 0.9,
          "without the re-arm, the average dragged down by TX silence gates the tone");
    if (g_failures == 0)
        std::printf("wdsp_nb_hold_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
