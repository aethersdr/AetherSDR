// What a strong carrier just outside the receive passband does to the audio
// right after a filter-length change, and what that change's slower turn-on
// costs, heard through the real Hl2RxDsp, offline and sample-counted.
//
// A filter-length change restarts the channel (WdspChannel::setFilterTaps(),
// the only production receive stop/start), and the restart flushes the
// bandpass. A carrier 100 Hz below the passband edge then enters an empty
// filter as an abrupt onset, and the filter's start-up transient lands in band
// for about one filter length. WDSP's turn-on ramp runs on the input, ahead of
// the bandpass, so the ramp's length is what softens that onset. At the
// configured 25 ms the leak reaches about -58 dBc; setFilterTaps() ramps over
// WdspChannel::kFilterChangeSlewUpSec (100 ms) instead.
//
//   (a) leak: CW (linear phase, 4096 taps) to USB (minimum phase, 8192 taps)
//       through Hl2RxDsp::setMode() with a -30 dBFS carrier 100 Hz below the
//       150 Hz edge. Every block after the change stays at or below -80 dBc,
//       input-referred (relative to the same carrier in band).
//   (b) restore: a plain setRunning(false)/(true) restart after the filter
//       change uses the configured ramp again: its first half-level block is
//       the same as a channel that never changed length, and earlier than the
//       filter change's own.
//   (c) onset: the same CW to USB change with the carrier in band rises
//       cleanly (no block above 1.05x the steady level) and reaches half level
//       within five blocks of the change.
//   (d) S-meter: a filter-length change in either direction (CW to USB and
//       USB to CW) with the carrier in band publishes no reading more than
//       6 dB below the steady level, and readings resume within one second.
//       The restart flushes WDSP's meter average to -400 dB; Hl2RxDsp
//       withholds readings while it recovers.
//   (e) unmute: the muted path feeds zeros, so an unmute meets the same
//       empty filter without a channel restart. With the carrier 100 Hz below
//       the edge, every block after an unmute stays at or below -80 dBc in USB
//       and in CW (WdspUnmuteFade::kFadeSec fades the IQ in).
//
// AGC off, so output level is input level times a fixed gain and dBc needs no
// AGC model. No noise, so the floor is the stopband (about -135 dBc here).
// A block is 1024 input samples (21.3 ms at 48 kHz).

#include "core/backends/hl2/Hl2RxDsp.h"
#include "core/dsp/WdspChannel.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace AetherSDR::hl2;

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
constexpr double kOutsideHz = kEdgeHz - 100.0;        // 100 Hz below the edge
constexpr double kInBandHz = 1000.0;
constexpr int kSettleBlocks = 300;
constexpr int kAfterBlocks = 60;
constexpr double kMaxLeakDbc = -80.0;
constexpr double kMaxOvershoot = 1.05;
constexpr int kMaxHalfLevelBlock = 5;
constexpr double kMaxMeterDropDb = 6.0;

Hl2RxDsp::Config hl2Config(WdspChannel::Mode mode)
{
    Hl2RxDsp::Config cfg;   // HL2 defaults: 48 kHz in, 24 kHz audio, 1024 block
    cfg.mode = mode;
    cfg.filterLowHz = kEdgeHz;
    cfg.filterHighHz = 3000.0;
    cfg.agcMode = 0;
    cfg.blockForOutput = true;
    return cfg;
}

// Peak of each block's audio, through Hl2RxDsp.
struct Hl2Rig {
    Hl2RxDsp dsp;
    double toneHz;
    long clock = 0;
    double blockPeak = 0.0;
    std::vector<float> meters;

    Hl2Rig(WdspChannel::Mode mode, double hz) : toneHz(hz)
    {
        std::string err;
        const bool ok = dsp.configure(hl2Config(mode), &err);
        check(ok, ok ? "Hl2RxDsp configures" : err.c_str());
        QObject::connect(&dsp, &Hl2RxDsp::audioReady, &dsp,
                         [this](const std::vector<float>& pcm) {
            for (const float v : pcm) {
                blockPeak = std::max(blockPeak, static_cast<double>(std::abs(v)));
            }
        });
        QObject::connect(&dsp, &Hl2RxDsp::meterUpdate, &dsp,
                         [this](float dbfs) { meters.push_back(dbfs); });
    }

    double block()
    {
        // Wire order, as hl2_rxdsp_channel_nr_anf_test feeds its in-band tone.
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
};

// Peak of each block's audio, straight through a WdspChannel built like
// Hl2RxDsp's USB channel. Hl2RxDsp has no receive restart of its own; this is
// for the plain setRunning() restart in (b).
struct ChannelRig {
    std::unique_ptr<WdspChannel> channel;
    long clock = 0;
    std::vector<float> i = std::vector<float>(kBlock);
    std::vector<float> q = std::vector<float>(kBlock);
    std::vector<float> left;
    std::vector<float> right;

    explicit ChannelRig(int taps)
    {
        WdspChannel::Config c;
        c.inputBlockSize = kBlock;
        c.dspBlockSize = kBlock;
        c.inputSampleRate = kFs;
        c.dspSampleRate = kFs;
        c.outputSampleRate = 24000;
        c.mode = WdspChannel::Mode::Usb;
        c.filterLowHz = kEdgeHz;
        c.filterHighHz = 3000.0;
        c.agcMode = 0;
        c.blockForOutput = true;
        c.filterTaps = taps;
        c.minimumPhase = true;
        c.rxPanelMono = true;
        std::string err;
        channel = WdspChannel::create(c, &err);
        check(channel != nullptr, channel ? "WdspChannel opens" : err.c_str());
        if (channel) {
            left.resize(channel->outputBlockSize());
            right.resize(channel->outputBlockSize());
        }
    }

    double block()
    {
        for (std::size_t n = 0; n < kBlock; ++n, ++clock) {
            const double ph = 2.0 * kPi * kInBandHz * static_cast<double>(clock) / kFs;
            i[n] = static_cast<float>(kCarrierAmplitude * std::cos(ph));
            q[n] = static_cast<float>(-kCarrierAmplitude * std::sin(ph));
        }
        if (!channel || channel->processIq(i, q, left, right) != WdspChannel::ProcessResult::Ok) {
            return -1.0;
        }
        double peak = 0.0;
        for (const float v : left) {
            peak = std::max(peak, static_cast<double>(std::abs(v)));
        }
        return peak;
    }
};

double dbc(double peak, double reference)
{
    return 20.0 * std::log10(std::max(peak, 1e-300) / reference);
}

// First block at or above half of `steady`, or -1.
int firstHalfLevelBlock(const std::vector<double>& peaks, double steady)
{
    for (std::size_t b = 0; b < peaks.size(); ++b) {
        if (peaks[b] >= 0.5 * steady) {
            return static_cast<int>(b);
        }
    }
    return -1;
}

// The in-band carrier's steady level in USB, minimum phase, 8192 taps: the
// reference that makes the leak input-referred.
double inBandReference()
{
    Hl2Rig rig(WdspChannel::Mode::Usb, kInBandHz);
    double peak = 0.0;
    for (int b = 0; b < kSettleBlocks; ++b) {
        peak = rig.block();
    }
    std::printf("in-band reference (USB, %g Hz, -30 dBFS): peak %.6g\n", kInBandHz, peak);
    return peak;
}

// (a) and (c): CW to USB on a running Hl2RxDsp, per-block peaks after it.
std::vector<double> cwToUsb(double toneHz, double* steadyBefore)
{
    Hl2Rig rig(WdspChannel::Mode::Cwu, toneHz);
    double peak = 0.0;
    for (int b = 0; b < kSettleBlocks; ++b) {
        peak = rig.block();
    }
    *steadyBefore = peak;
    const int tapsBefore = rig.dsp.rxFilterTapsInForce();
    rig.dsp.setMode(WdspChannel::Mode::Usb);   // linear 4096 -> minimum phase 8192
    // Without a length change there is no restart, and the checks below would
    // pass without exercising anything.
    check(tapsBefore == 4096 && rig.dsp.rxFilterTapsInForce() == 8192,
          "CW -> USB changes the filter length 4096 -> 8192 (a restart)");
    std::vector<double> peaks;
    for (int b = 0; b < kAfterBlocks; ++b) {
        peaks.push_back(rig.block());
    }
    return peaks;
}

void leakTest(double reference)
{
    double before = 0.0;
    const std::vector<double> peaks = cwToUsb(kOutsideHz, &before);
    std::printf("(a) carrier %g Hz, CW steady %.1f dBc; after CW -> USB:\n", kOutsideHz,
                dbc(before, reference));
    double worst = 0.0;
    int worstAt = -1;
    for (std::size_t b = 0; b < peaks.size(); ++b) {
        if (peaks[b] > worst) {
            worst = peaks[b];
            worstAt = static_cast<int>(b);
        }
        if (b < 16) {
            std::printf("  block %2zu  %8.1f dBc\n", b, dbc(peaks[b], reference));
        }
    }
    std::printf("  worst %.1f dBc at block %d; steady stopband %.1f dBc\n",
                dbc(worst, reference), worstAt, dbc(peaks.back(), reference));
    check(dbc(worst, reference) <= kMaxLeakDbc,
          "(a) a -30 dBFS carrier 100 Hz below the edge leaks at or below -80 dBc "
          "after CW -> USB");
}

void onsetTest()
{
    double before = 0.0;
    const std::vector<double> peaks = cwToUsb(kInBandHz, &before);
    const double steady = peaks.back();
    double worst = 0.0;
    for (const double p : peaks) {
        worst = std::max(worst, p);
    }
    const int half = firstHalfLevelBlock(peaks, steady);
    std::printf("(c) in-band %g Hz after CW -> USB: first half-level block %d, worst "
                "%.3fx steady\n", kInBandHz, half, worst / steady);
    for (std::size_t b = 0; b < 10; ++b) {
        std::printf("  block %2zu  %.3fx\n", b, peaks[b] / steady);
    }
    check(worst <= kMaxOvershoot * steady, "(c) the in-band onset does not overshoot");
    check(half >= 0 && half <= kMaxHalfLevelBlock,
          "(c) in-band audio reaches half level within five blocks of the change");
}

// (d): the S-meter across a filter-length change from `from` to `to`.
void meterTest(WdspChannel::Mode from, WdspChannel::Mode to, const char* name)
{
    Hl2Rig rig(from, kInBandHz);
    for (int b = 0; b < kSettleBlocks; ++b) {
        rig.block();
    }
    check(!rig.meters.empty(), "(d) the meter publishes before the change");
    if (rig.meters.empty()) {
        return;
    }
    const float steady = rig.meters.back();
    const int tapsBefore = rig.dsp.rxFilterTapsInForce();
    rig.meters.clear();
    rig.dsp.setMode(to);
    const bool restarted = rig.dsp.rxFilterTapsInForce() != tapsBefore;
    for (int b = 0; b < kAfterBlocks; ++b) {
        rig.block();
    }
    float lowest = rig.meters.empty() ? 0.0f : rig.meters.front();
    for (const float m : rig.meters) {
        lowest = std::min(lowest, m);
    }
    std::printf("(d) %s: steady %.1f dB, %zu readings after, lowest %.1f dB\n", name,
                steady, rig.meters.size(), rig.meters.empty() ? 0.0 : lowest);
    std::string what = std::string("(d) ") + name + " changes the filter length (a restart)";
    check(restarted, what.c_str());
    what = std::string("(d) ") + name + ": the meter publishes again after the change";
    check(!rig.meters.empty(), what.c_str());
    what = std::string("(d) ") + name + ": no reading falls more than 6 dB below steady";
    check(!rig.meters.empty() && lowest >= steady - kMaxMeterDropDb, what.c_str());
}

// (e): the out-of-band carrier across a mute of `mutedBlocks` blocks.
void unmuteTest(double reference, WdspChannel::Mode mode, const char* name)
{
    Hl2Rig rig(mode, kOutsideHz);
    for (int b = 0; b < kSettleBlocks; ++b) {
        rig.block();
    }
    rig.dsp.setAudioMuted(true);
    for (int b = 0; b < 24; ++b) {   // about half a second, an over
        rig.block();
    }
    rig.dsp.setAudioMuted(false);
    double worst = 0.0;
    int worstAt = -1;
    for (int b = 0; b < kAfterBlocks; ++b) {
        const double p = rig.block();
        if (p > worst) {
            worst = p;
            worstAt = b;
        }
    }
    std::printf("(e) %s unmute: worst %.1f dBc at block %d\n", name, dbc(worst, reference),
                worstAt);
    const std::string what = std::string("(e) ") + name
        + ": a -30 dBFS carrier 100 Hz below the edge leaks at or below -80 dBc after "
          "an unmute";
    check(dbc(worst, reference) <= kMaxLeakDbc, what.c_str());
}

// Per-block peaks after `restart`, measured against the channel's own level
// just before it.
template <typename Restart>
std::vector<double> afterRestart(ChannelRig& rig, Restart restart, double* steady)
{
    for (int b = 0; b < kSettleBlocks; ++b) {
        *steady = rig.block();
    }
    const bool ok = restart();
    check(ok, "restart accepted");
    std::vector<double> peaks;
    for (int b = 0; b < kAfterBlocks; ++b) {
        peaks.push_back(rig.block());
    }
    return peaks;
}

void restoreTest()
{
    // Never changed length: the configured ramp.
    ChannelRig plain(8192);
    double steady = 0.0;
    std::vector<double> peaks = afterRestart(
        plain, [&] { return plain.channel && plain.channel->setRunning(false)
                            && plain.channel->setRunning(true); }, &steady);
    const int plainHalf = firstHalfLevelBlock(peaks, steady);

    ChannelRig changed(4096);
    peaks = afterRestart(
        changed, [&] { return changed.channel && changed.channel->setFilterTaps(8192); },
        &steady);
    const int tapsHalf = firstHalfLevelBlock(peaks, steady);
    peaks = afterRestart(
        changed, [&] { return changed.channel->setRunning(false)
                              && changed.channel->setRunning(true); }, &steady);
    const int againHalf = firstHalfLevelBlock(peaks, steady);
    std::printf("(b) first half-level block: plain restart %d, filter change %d, plain "
                "restart after the filter change %d\n", plainHalf, tapsHalf, againHalf);
    check(plainHalf >= 0 && againHalf == plainHalf,
          "(b) a plain restart after a filter change uses the configured ramp again");
    check(tapsHalf > plainHalf, "(b) the filter change itself ramps up more slowly");
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const double reference = inBandReference();
    leakTest(reference);
    onsetTest();
    restoreTest();
    meterTest(WdspChannel::Mode::Cwu, WdspChannel::Mode::Usb, "CW -> USB");
    meterTest(WdspChannel::Mode::Usb, WdspChannel::Mode::Cwu, "USB -> CW");
    unmuteTest(reference, WdspChannel::Mode::Usb, "USB");
    unmuteTest(reference, WdspChannel::Mode::Cwu, "CW");
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all checks passed\n");
    return 0;
}
