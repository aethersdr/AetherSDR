// What a strong carrier just outside the receive passband does to the audio
// right after an ANAN unmute, heard through the real AnanRxDsp, offline and
// sample-counted.
//
// AnanRxDsp mutes by clocking its channel with zeros, so the bandpass empties.
// On unmute the carrier enters an empty filter as an abrupt onset and the
// filter's start-up transient lands in band. WdspUnmuteFade fades the IQ in
// over WdspUnmuteFade::kFadeSec instead: about -78.5 dBc here, against about
// -7 dBc without it.
//
//   (a) leak: USB, a -30 dBFS carrier 100 Hz below the 150 Hz edge, muted for
//       about half a second. Every block after the unmute stays at or below
//       -75 dBc, input-referred (relative to the same carrier in band).
//   (b) return: the same unmute with the carrier in band reaches half level
//       within eight blocks and does not overshoot.
//
// AGC off, so output level is input level times a fixed gain and dBc needs no
// AGC model. No noise. A block is 1024 input samples (21.3 ms at 48 kHz).

#include "core/backends/anan/AnanRxDsp.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <string>
#include <vector>

using namespace AetherSDR::anan;

namespace {

int g_failures = 0;
void check(bool cond, const char* what)
{
    std::fprintf(cond ? stdout : stderr, "%s: %s\n", cond ? "ok" : "FAIL", what);
    if (!cond) {
        ++g_failures;
    }
}

constexpr double kPi = 3.14159265358979323846;
constexpr int kFs = 48000;
constexpr std::size_t kBlock = 1024;
constexpr double kCarrierAmplitude = 0.0316227766;   // -30 dBFS
constexpr double kEdgeHz = 150.0;
constexpr double kOutsideHz = kEdgeHz - 100.0;
constexpr double kInBandHz = 1000.0;
constexpr int kSettleBlocks = 300;
constexpr int kMutedBlocks = 24;                     // about half a second
constexpr int kAfterBlocks = 60;
constexpr double kMaxLeakDbc = -75.0;
constexpr double kMaxOvershoot = 1.05;
constexpr int kMaxHalfLevelBlock = 8;

double dbc(double peak, double reference)
{
    return 20.0 * std::log10(std::max(peak, 1e-12) / reference);
}

// Peak of each block's audio, through AnanRxDsp.
struct AnanRig {
    AnanRxDsp dsp;
    double toneHz;
    long clock = 0;
    double blockPeak = 0.0;

    explicit AnanRig(double hz) : toneHz(hz)
    {
        AnanRxDsp::Config cfg;   // 48 kHz in, 24 kHz audio, 1024 block, USB
        cfg.filterLowHz = kEdgeHz;
        cfg.filterHighHz = 3000.0;
        cfg.agcMode = 0;
        cfg.blockForOutput = true;
        std::string err;
        const bool ok = dsp.configure(cfg, &err);
        check(ok, ok ? "AnanRxDsp configures" : err.c_str());
        QObject::connect(&dsp, &AnanRxDsp::audioReady, &dsp,
                         [this](const std::vector<float>& pcm) {
            for (const float v : pcm) {
                blockPeak = std::max(blockPeak, static_cast<double>(std::abs(v)));
            }
        });
    }

    double block()
    {
        std::vector<std::complex<float>> iq(kBlock);
        for (auto& s : iq) {
            const double ph = 2.0 * kPi * toneHz * static_cast<double>(clock++) / kFs;
            s = std::complex<float>(static_cast<float>(kCarrierAmplitude * std::cos(ph)),
                                    static_cast<float>(-kCarrierAmplitude * std::sin(ph)));
        }
        blockPeak = 0.0;
        dsp.processIqBlock(iq);
        return blockPeak;
    }

    // Settles, mutes for kMutedBlocks, unmutes; returns the peaks after it.
    std::vector<double> acrossMute()
    {
        for (int b = 0; b < kSettleBlocks; ++b) {
            block();
        }
        dsp.setAudioMuted(true);
        for (int b = 0; b < kMutedBlocks; ++b) {
            block();
        }
        dsp.setAudioMuted(false);
        std::vector<double> peaks;
        for (int b = 0; b < kAfterBlocks; ++b) {
            peaks.push_back(block());
        }
        return peaks;
    }
};

double inBandReference()
{
    AnanRig rig(kInBandHz);
    double peak = 0.0;
    for (int b = 0; b < kSettleBlocks; ++b) {
        peak = rig.block();
    }
    std::printf("in-band reference (USB, %g Hz, -30 dBFS): peak %.6g\n", kInBandHz, peak);
    return peak;
}

void leakTest(double reference)
{
    AnanRig rig(kOutsideHz);
    const std::vector<double> peaks = rig.acrossMute();
    double worst = 0.0;
    int worstAt = -1;
    for (std::size_t b = 0; b < peaks.size(); ++b) {
        if (peaks[b] > worst) {
            worst = peaks[b];
            worstAt = static_cast<int>(b);
        }
    }
    std::printf("(a) carrier %g Hz after an unmute: worst %.1f dBc at block %d\n",
                kOutsideHz, dbc(worst, reference), worstAt);
    check(dbc(worst, reference) <= kMaxLeakDbc,
          "(a) a -30 dBFS carrier 100 Hz below the edge leaks at or below -75 dBc "
          "after an unmute");
}

void returnTest()
{
    AnanRig rig(kInBandHz);
    const std::vector<double> peaks = rig.acrossMute();
    const double steady = peaks.back();
    double worst = 0.0;
    int half = -1;
    for (std::size_t b = 0; b < peaks.size(); ++b) {
        worst = std::max(worst, peaks[b]);
        if (half < 0 && peaks[b] >= 0.5 * steady) {
            half = static_cast<int>(b);
        }
    }
    std::printf("(b) in-band %g Hz after an unmute: first half-level block %d, worst "
                "%.3fx steady\n", kInBandHz, half, steady > 0.0 ? worst / steady : 0.0);
    check(steady > 0.0 && half >= 0 && half <= kMaxHalfLevelBlock,
          "(b) in-band audio reaches half level within eight blocks of the unmute");
    check(steady > 0.0 && worst <= kMaxOvershoot * steady,
          "(b) the in-band return does not overshoot");
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const double reference = inBandReference();
    leakTest(reference);
    returnTest();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all checks passed\n");
    return 0;
}
