// What a WdspChannel plays right after a restart. AetherSDR patch 7 ends a
// turn-off whose ramp the host has not clocked out by flushing the channel on
// the start, as WDSP's own timeout would, so nothing from before the stop
// plays after it. These cases feed a tone, make the transition, then feed
// silence, so any tone that comes out afterwards is audio from before the
// transition. A reference run with no transition shows the probe does see
// held audio: the channel's own tail is audible for 11 blocks.
//
//   * transmit unkey then key (Hl2TxDsp::resetModulatorState(), then
//     modulate()): discardTransmitData() then setRunning(true) (patch 11).
//   * a receive filter-length change on a running channel (Hl2RxDsp
//     applyFilterTaps(), on a mode, filter or notch edit): setFilterTaps()
//     stops, re-plans and restarts inside one control operation, the only
//     production stop/start.
//   * setRunning(false) then setRunning(true) with nothing clocked between,
//     on both directions: no backend does it today, but a future one that
//     restarts after a real gap must not hear the previous audio.
//
// Each must be silent from the first block after the start.
//
// Blocking output, so every processIq() advances the channel by exactly one
// block and the block counts below are deterministic.

#include "core/dsp/WdspChannel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>


namespace {

int g_failures = 0;
void check(bool cond, const char* what)
{
    std::fprintf(cond ? stdout : stderr, "%s: %s\n", cond ? "ok" : "FAIL", what);
    if (!cond) {
        ++g_failures;
    }
}

constexpr std::size_t kBlock = 256;
constexpr std::size_t kToneBlocks = 64;
constexpr std::size_t kSilentBlocks = 64;
// Below this fraction of the steady peak a block counts as silent. The output
// after a flush or a fully drained pipeline is exactly zero, so the threshold
// only has to sit above rounding.
constexpr double kSilentFraction = 1e-6;

enum class Transition {
    None,            // reference: the channel's own tail, no transition
    FilterTaps,      // receive: setFilterTaps() on the running channel
    DiscardThenKey,  // transmit: discardTransmitData(), setRunning(true)
    StopStart,       // setRunning(false), setRunning(true)
};

struct Tail {
    bool ok = false;
    double steadyPeak = 0.0;
    double firstBlockPeak = 0.0;   // first block after the transition
    std::size_t audibleBlocks = 0; // blocks after the transition above the threshold
    std::size_t lastAudible = 0;   // index of the last such block, plus one
};

Tail measure(WdspChannel::Direction direction, Transition transition)
{
    WdspChannel::Config config;
    config.direction = direction;
    config.inputBlockSize = kBlock;
    config.dspBlockSize = kBlock;
    config.mode = WdspChannel::Mode::Usb;
    config.blockForOutput = true;
    if (direction == WdspChannel::Direction::Transmit) {
        config.filterLowHz = 100.0;
        config.filterHighHz = 2900.0;
    } else {
        // AGC off, so the receive chain is linear: silence in cannot be
        // lifted into a tail by a recovering gain.
        config.agcMode = 0;
    }

    Tail tail;
    std::string error;
    std::unique_ptr<WdspChannel> channel = WdspChannel::create(config, &error);
    if (!channel) {
        std::fprintf(stderr, "FAIL: channel refused: %s\n", error.c_str());
        return tail;
    }

    std::vector<float> inI(kBlock);
    std::vector<float> inQ(kBlock);
    std::vector<float> outL(channel->outputBlockSize());
    std::vector<float> outR(channel->outputBlockSize());
    std::size_t clock = 0;
    const auto peak = [&] {
        double p = 0.0;
        for (std::size_t n = 0; n < outL.size(); ++n) {
            p = std::max({p, std::abs(static_cast<double>(outL[n])),
                          std::abs(static_cast<double>(outR[n]))});
        }
        return p;
    };
    const auto exchange = [&](bool tone) {
        for (std::size_t n = 0; n < kBlock; ++n, ++clock) {
            const double ph = 2.0 * std::numbers::pi * 1000.0 * static_cast<double>(clock)
                              / config.inputSampleRate;
            // Receive: a complex tone 1 kHz up. Transmit: microphone audio
            // on I with Q zero, as Hl2TxDsp feeds it.
            inI[n] = tone ? static_cast<float>(0.1 * std::cos(ph)) : 0.0f;
            inQ[n] = tone && direction == WdspChannel::Direction::Receive
                ? static_cast<float>(0.1 * std::sin(ph)) : 0.0f;
        }
        return channel->processIq(inI, inQ, outL, outR) == WdspChannel::ProcessResult::Ok;
    };

    // The steady level is the last tone block's, past the start-up ramp.
    for (std::size_t b = 0; b < kToneBlocks; ++b) {
        tail.steadyPeak = exchange(true) ? peak() : 0.0;
    }
    if (tail.steadyPeak <= 0.0) {
        std::fprintf(stderr, "FAIL: the running channel produced no audio\n");
        return tail;
    }

    bool transitioned = true;
    switch (transition) {
    case Transition::None:
        break;
    case Transition::FilterTaps:
        transitioned = channel->setFilterTaps(4096);
        break;
    case Transition::DiscardThenKey:
        transitioned = channel->discardTransmitData() && channel->setRunning(true);
        break;
    case Transition::StopStart:
        transitioned = channel->setRunning(false) && channel->setRunning(true);
        break;
    }
    if (!transitioned) {
        std::fprintf(stderr, "FAIL: the transition was refused\n");
        return tail;
    }

    const double silent = kSilentFraction * tail.steadyPeak;
    for (std::size_t b = 0; b < kSilentBlocks; ++b) {
        const double p = exchange(false) ? peak() : 0.0;
        if (b == 0) {
            tail.firstBlockPeak = p;
        }
        if (p > silent) {
            ++tail.audibleBlocks;
            tail.lastAudible = b + 1;
        }
    }
    tail.ok = true;
    return tail;
}

void print(const char* name, const Tail& t)
{
    std::printf("%s: first block %.3g of steady peak, %zu audible block(s), last at %zu\n",
                name, t.steadyPeak > 0.0 ? t.firstBlockPeak / t.steadyPeak : 0.0,
                t.audibleBlocks, t.lastAudible);
}

}  // namespace

int main()
{
    using Dir = WdspChannel::Direction;

    // Transmit: unkey (discard), key. The over that follows starts silent.
    {
        const Tail ref = measure(Dir::Transmit, Transition::None);
        const Tail key = measure(Dir::Transmit, Transition::DiscardThenKey);
        print("TX reference tail", ref);
        print("TX discard then key", key);
        check(ref.ok && ref.audibleBlocks > 0,
              "with no transition the transmit channel's tail is audible (the probe sees held audio)");
        check(key.ok && key.audibleBlocks == 0,
              "after discardTransmitData() and a restart, nothing of the previous over plays");
    }

    // Receive: a filter-length change while running.
    {
        const Tail ref = measure(Dir::Receive, Transition::None);
        const Tail taps = measure(Dir::Receive, Transition::FilterTaps);
        print("RX reference tail", ref);
        print("RX setFilterTaps", taps);
        check(ref.ok && ref.audibleBlocks > 0,
              "with no transition the receive channel's tail is audible (the probe sees held audio)");
        check(taps.ok && taps.audibleBlocks == 0,
              "after a filter-length change, nothing from before the edit plays (patch 7 flushes)");
    }

    // A stop and an immediate start, both directions.
    {
        const Tail rx = measure(Dir::Receive, Transition::StopStart);
        const Tail tx = measure(Dir::Transmit, Transition::StopStart);
        print("RX setRunning(false), setRunning(true)", rx);
        print("TX setRunning(false), setRunning(true)", tx);
        check(rx.ok && rx.audibleBlocks == 0,
              "after a receive stop and start, nothing from before the stop plays");
        check(tx.ok && tx.audibleBlocks == 0,
              "after a transmit stop and start, nothing from before the stop plays");
    }

    return g_failures == 0 ? 0 : 1;
}
