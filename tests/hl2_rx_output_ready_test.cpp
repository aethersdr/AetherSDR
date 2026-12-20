// #8057: a non-blocking Hl2RxDsp must not exchange a block into a WDSP output
// underrun. A real Hl2RxDsp at 384 kHz is fed a steady tone in EP6-sized
// packets; the WDSP worker is held at its handoff (deterministically late)
// while a two-block burst arrives. Checks: no Underrun, no dropped input,
// audio conserved against the input, and the audio carries no block that
// repeats the one two blocks (128 samples) earlier and no phase step at a
// 64-sample block boundary. Socket-free.

#include "core/backends/hl2/Hl2RxDsp.h"
#include "core/backends/hl2/MetisProtocol.h"   // kEp6BlockSamples
#include "core/dsp/WdspChannel.h"

#include <QCoreApplication>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::hl2;

namespace {

int g_failures = 0;
void check(bool cond, const char* what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

constexpr double kPi = 3.14159265358979323846;
constexpr int kInputRateHz = 384000;
constexpr int kAudioRateHz = 24000;
constexpr int kBlock = 1024;
constexpr double kToneHz = 1000.0;

struct Feeder {
    Hl2RxDsp& dsp;
    std::size_t fed = 0;

    // One EP6 packet of a +1 kHz tone, in wire order (negative sine).
    void packet()
    {
        std::vector<std::complex<float>> blk;
        blk.reserve(kEp6BlockSamples);
        for (int k = 0; k < kEp6BlockSamples; ++k, ++fed) {
            const double ph = 2.0 * kPi * kToneHz * static_cast<double>(fed) / kInputRateHz;
            blk.emplace_back(0.3f * static_cast<float>(std::cos(ph)),
                             0.3f * static_cast<float>(-std::sin(ph)));
        }
        dsp.processIqBlock(blk);
    }
    // Packets back to back: a burst, as a bunched UDP read delivers them.
    void burst(int samples)
    {
        const std::size_t until = fed + static_cast<std::size_t>(samples);
        while (fed < until) {
            packet();
        }
    }
    // Packets with a pause whenever a whole block waits: the worker keeps up.
    void paced(int samples)
    {
        const std::size_t until = fed + static_cast<std::size_t>(samples);
        while (fed < until) {
            packet();
            if (dsp.pendingInputSamples() >= static_cast<std::size_t>(kBlock)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    }
    // Keep packets arriving until less than a block waits.
    bool drain()
    {
        for (int i = 0; i < 2000; ++i) {
            if (dsp.pendingInputSamples() < static_cast<std::size_t>(kBlock)) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            packet();
        }
        return false;
    }
};

bool waitHeld()
{
    for (int i = 0; i < 2000; ++i) {
        if (WdspChannel::workerHandoffHeldForTest()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

double rms(const float* x, std::size_t n)
{
    double acc = 0.0;
    for (std::size_t k = 0; k < n; ++k) {
        acc += static_cast<double>(x[k]) * x[k];
    }
    return std::sqrt(acc / static_cast<double>(n));
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    Hl2RxDsp dsp;
    Hl2RxDsp::Config cfg;
    cfg.inputSampleRateHz = kInputRateHz;
    cfg.audioSampleRateHz = kAudioRateHz;
    cfg.dspBlockSize = kBlock;
    cfg.fftSize = 1024;
    cfg.mode = WdspChannel::Mode::Usb;
    cfg.filterLowHz = 150.0;
    cfg.filterHighHz = 3000.0;
    cfg.blockForOutput = false;
    std::string err;
    const bool configured = dsp.configure(cfg, &err);
    check(configured, err.empty() ? "Hl2RxDsp configures" : err.c_str());
    if (!configured) {
        return 1;
    }
    const std::size_t outBlock = dsp.channelOutputBlockSize();
    check(outBlock == 64, "384 kHz in, 24 kHz out: 64 audio samples per 1024-sample block");

    std::vector<float> left;
    QObject::connect(&dsp, &Hl2RxDsp::audioReady, &dsp, [&](const std::vector<float>& pcm) {
        for (std::size_t k = 0; k < pcm.size(); k += 2) {
            left.push_back(pcm[k]);
        }
    });

    Feeder feed{dsp};
    feed.paced(kInputRateHz / 4);   // AGC and filters settle
    check(feed.drain(), "warm-up drains");
    const std::size_t settledAt = left.size();

    constexpr int kCycles = 24;
    int heldCycles = 0;
    for (int cycle = 0; cycle < kCycles; ++cycle) {
        WdspChannel::setWorkerHandoffHoldForTest(true);
        feed.burst(kBlock);
        const bool held = waitHeld();
        heldCycles += held ? 1 : 0;
        feed.burst(2 * kBlock);   // arrives while the worker is late
        WdspChannel::setWorkerHandoffHoldForTest(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (!feed.drain()) {
            check(false, "input drains once the worker is released");
            break;
        }
    }
    WdspChannel::setWorkerHandoffHoldForTest(false);
    check(heldCycles == kCycles, "the worker was held in every cycle");

    const WdspProcessTally::Counts c = dsp.processTally();
    const std::size_t exchanged = (feed.fed - dsp.pendingInputSamples()) / kBlock;
    std::fprintf(stderr,
                 "fed=%zu pending=%zu exchanged=%zu ok=%llu underrun=%llu faults=%llu "
                 "drops=%llu audio=%zu\n",
                 feed.fed, dsp.pendingInputSamples(), exchanged,
                 static_cast<unsigned long long>(c.ok),
                 static_cast<unsigned long long>(c.underrun),
                 static_cast<unsigned long long>(c.faults()),
                 static_cast<unsigned long long>(dsp.heldInputDrops()), left.size());

    check(c.underrun == 0, "no block is exchanged into a WDSP output underrun");
    check(c.faults() == 0, "no processing fault");
    check(dsp.heldInputDrops() == 0, "no input dropped while the worker was late");
    check(c.ok == exchanged, "every whole input block was exchanged, once");
    check(left.size() == exchanged * outBlock,
          "audio sample count is conserved: 64 out per 1024 in");

    // Stale splice: a block equal to the one two blocks (128 samples) earlier.
    // A 1 kHz tone at 24 kHz is 5.33 cycles per 128 samples, so a live block
    // differs from that one by about 1.7x its RMS.
    const std::size_t blocks = left.size() / outBlock;
    const std::size_t first = settledAt / outBlock + 2;
    int repeats = 0;
    int steps = 0;
    double worstRepeat = 1e9;
    double worstStep = 0.0;
    double worstInterior = 0.0;
    const double twoCos = 2.0 * std::cos(2.0 * kPi * kToneHz / kAudioRateHz);
    for (std::size_t b = first; b < blocks; ++b) {
        const float* cur = left.data() + b * outBlock;
        const float* old = cur - 2 * outBlock;
        const double level = rms(cur, outBlock);
        if (level <= 0.0) {
            ++repeats;   // a silent block in a steady tone is a defect too
            continue;
        }
        std::vector<float> diff(outBlock);
        for (std::size_t k = 0; k < outBlock; ++k) {
            diff[k] = cur[k] - old[k];
        }
        const double ratio = rms(diff.data(), outBlock) / level;
        worstRepeat = std::min(worstRepeat, ratio);
        if (ratio < 0.2) {
            ++repeats;
        }
        // Sinusoid recurrence residual: y[n] - 2cos(w)y[n-1] + y[n-2] is ~0 on
        // a steady tone and jumps where the waveform is spliced.
        for (std::size_t k = 0; k < outBlock; ++k) {
            const std::size_t n = b * outBlock + k;
            const double r = std::abs(left[n] - twoCos * left[n - 1] + left[n - 2]) / level;
            if (k < 2) {
                worstStep = std::max(worstStep, r);
                if (r > 0.25) {
                    ++steps;
                }
            } else {
                worstInterior = std::max(worstInterior, r);
            }
        }
    }
    std::fprintf(stderr,
                 "blocks checked=%zu repeats=%d (closest lag-2 ratio %.3f) "
                 "boundary steps=%d (worst %.3f, interior worst %.3f)\n",
                 blocks - std::min(blocks, first), repeats, worstRepeat, steps, worstStep,
                 worstInterior);
    check(blocks > first + 60, "enough audio blocks after warm-up to judge");
    check(repeats == 0, "no audio block repeats the one 128 samples earlier");
    check(steps == 0, "no phase step at a 64-sample block boundary");

    if (g_failures == 0) {
        std::fprintf(stderr, "hl2_rx_output_ready_test: PASS\n");
    }
    return g_failures == 0 ? 0 : 1;
}
