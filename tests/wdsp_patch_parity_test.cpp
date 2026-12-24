// AetherSDR WDSP patches 28-30 (third_party/wdsp/AETHERSDR-PATCHES.md): the
// standalone RFC #4836 blocks are driven through object-scoped setters that
// copy the bodies of WDSP's SetTXA* properties. tools/check_wdsp_patch_twins.py
// checks the text; this checks the behaviour. The same settings go to a real
// TXA channel (through WdspChannel, as the HL2 modulator runs it) and to the
// client stage (through its standalone block), the same audio goes through
// both, and their steady-state gain reduction must agree. Tolerances, not
// sample equality: the TXA path resamples 24 -> 48 kHz, and its CFC runs on a
// complex buffer behind other (disabled) stages.
//
// It also checks that applying settings on the audio thread does not allocate
// inside WDSP (WdspChannel::threadAllocationSequenceForTest, wdsp_port's
// per-thread counter).
//
// Offline, socket-free, no radio.

#include "core/ClientCessb.h"
#include "core/ClientCfc.h"
#include "core/ClientLeveler.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/dsp/WdspChannel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

using AetherSDR::ClientCessb;
using AetherSDR::ClientCfc;
using AetherSDR::ClientLeveler;
using AetherSDR::hl2::Hl2TxDsp;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what, double value = 0.0)
{
    std::fprintf(stderr, "%s: %s (%.3f)\n", ok ? "PASS" : "FAIL", what.c_str(), value);
    if (!ok) {
        ++g_failures;
    }
}

constexpr double kPi = 3.14159265358979323846;
constexpr double kTxaIn = 24000.0;   // the HL2 modulator's input rate
constexpr double kDsp = 48000.0;     // its DSP rate, and the client stage's

// The HL2 modulator's channel, blocking for output, with `stages`.
std::unique_ptr<WdspChannel> openTxa(const WdspChannel::TxVoiceStages& stages)
{
    Hl2TxDsp::Config tx;
    tx.mode = WdspChannel::Mode::Usb;
    WdspChannel::Config c = Hl2TxDsp::modulatorChannelConfig(tx);
    c.blockForOutput = true;
    c.txStages = stages;
    std::string error;
    auto ch = WdspChannel::create(c, &error);
    check(ch != nullptr, "TXA channel opens " + error);
    return ch;
}

std::vector<float> tones(double seconds, double rate, const std::vector<double>& hz, double amp)
{
    std::vector<float> x(static_cast<std::size_t>(seconds * rate) / 512 * 512);
    for (std::size_t n = 0; n < x.size(); ++n) {
        double v = 0.0;
        for (double f : hz) {
            v += std::sin(2.0 * kPi * f * static_cast<double>(n) / rate);
        }
        x[n] = static_cast<float>(amp * v);
    }
    return x;
}

// Whole input blocks through the TXA channel; `afterBlock` runs after each.
template <typename F>
void feedTxa(WdspChannel& ch, const std::vector<float>& audio, F afterBlock)
{
    const std::size_t block = ch.config().inputBlockSize;
    std::vector<float> zero(block, 0.0f), outI(ch.outputBlockSize()), outQ(ch.outputBlockSize());
    for (std::size_t b = 0; b + block <= audio.size(); b += block) {
        const std::span<const float> in(audio.data() + b, block);
        if (ch.processIq(in, zero, outI, outQ) != WdspChannel::ProcessResult::Ok) {
            check(false, "TXA block processed", static_cast<double>(b));
            return;
        }
        afterBlock();
    }
}

// Mono audio through a client stage in 480-frame callbacks; `afterChunk` runs
// after each.
template <typename Stage, typename F>
void feedClient(Stage& stage, std::vector<float> audio, F afterChunk)
{
    constexpr std::size_t kChunk = 480;
    for (std::size_t at = 0; at + kChunk <= audio.size(); at += kChunk) {
        stage.process(audio.data() + at, static_cast<int>(kChunk), 1);
        afterChunk();
    }
}

// ---------------------------------------------------------------- CFC (patch 28)

// Not create_txa's profile, so a setter that fails to apply it shows.
const std::vector<double> kCfcHz{200.0, 1000.0, 2000.0, 3000.0, 4000.0};
const std::vector<double> kCfcComp{15.0, 12.0, 6.0, 12.0, 15.0};
constexpr double kCfcPrecompDb = 4.0;
constexpr int kCfcFft = 4096;   // create_txa's, so both have the same bins

void cfcParity()
{
    WdspChannel::TxVoiceStages stages;
    stages.cfc.enabled = true;
    stages.cfc.precompDb = kCfcPrecompDb;
    for (std::size_t i = 0; i < kCfcHz.size(); ++i) {
        stages.cfc.points.push_back({kCfcHz[i], kCfcComp[i], 0.0});
    }
    auto txa = openTxa(stages);
    if (!txa) {
        return;
    }

    ClientCfc cfc;
    cfc.prepare(kDsp);
    cfc.setFftSize(kCfcFft);
    std::vector<ClientCfc::Band> bands;
    for (std::size_t i = 0; i < kCfcHz.size(); ++i) {
        bands.push_back({static_cast<float>(kCfcHz[i]), static_cast<float>(kCfcComp[i]), 0.0f});
    }
    cfc.setBands(bands);
    cfc.setPrecompDb(static_cast<float>(kCfcPrecompDb));
    cfc.setCompressionDisplayEnabled(true);
    cfc.setEnabled(true);

    const std::vector<double> probe{600.0, 1500.0, 2500.0};
    constexpr double kAmp = 0.3;
    constexpr double kSeconds = 4.0;
    constexpr double kSettleSeconds = 1.5;

    // Both readouts show, per point, the most compression across the bins
    // nearest it: the client's 256 points over msize - 1 = fft / 2 bins, the
    // TXA's 1025 points two bins apart (GetTXACFCOMPDisplayCompression). For
    // a client point, take the TXA points whose bins it covers. One frame's
    // readout moves with the tones' relative phase, and which frame each
    // side last computed depends on thread timing, so each side averages
    // every frame after kSettleSeconds.
    const int lastBin = kCfcFft / 2;
    const int points = ClientCfc::kDisplayPoints;
    std::vector<int> clientPoint, txaFrom, txaTo;
    for (double f : probe) {
        const int k = static_cast<int>(std::lround(f / (kDsp / 2.0) * (points - 1)));
        const int from = std::max(0, ((2 * k - 1) * lastBin) / (2 * (points - 1)));
        const int to = std::min(lastBin, ((2 * k + 1) * lastBin) / (2 * (points - 1)));
        clientPoint.push_back(k);
        txaFrom.push_back((from + 1) / 2);
        txaTo.push_back(std::min(1024, (to + 1) / 2));
    }
    std::vector<double> txaSum(probe.size(), 0.0), clientSum(probe.size(), 0.0);
    int txaFrames = 0, clientFrames = 0;

    std::size_t txaIn = 0;
    const std::size_t txaSettle = static_cast<std::size_t>(kSettleSeconds * kTxaIn);
    const std::size_t txaBlock = txa->config().inputBlockSize;
    feedTxa(*txa, tones(kSeconds, kTxaIn, probe, kAmp), [&] {
        txaIn += txaBlock;
        std::vector<double> c;
        if (txa->txCfcDisplayCompressionForTest(c) && txaIn >= txaSettle) {
            for (std::size_t p = 0; p < probe.size(); ++p) {
                double db = 0.0;
                for (int i = txaFrom[p]; i <= txaTo[p]; ++i) {
                    db = std::max(db, c[static_cast<std::size_t>(i)]);
                }
                txaSum[p] += db;
            }
            ++txaFrames;
        }
    });
    std::size_t clientIn = 0;
    const std::size_t clientSettle = static_cast<std::size_t>(kSettleSeconds * kDsp);
    feedClient(cfc, tones(kSeconds, kDsp, probe, kAmp), [&] {
        clientIn += 480;
        std::array<float, ClientCfc::kDisplayPoints> c{};
        if (cfc.compressionDisplay(c) && clientIn >= clientSettle) {
            for (std::size_t p = 0; p < probe.size(); ++p) {
                clientSum[p] += c[static_cast<std::size_t>(clientPoint[p])];
            }
            ++clientFrames;
        }
    });
    check(txaFrames >= 10, "TXA CFC display frames averaged", txaFrames);
    check(clientFrames >= 10, "client CFC display frames averaged", clientFrames);
    if (txaFrames < 10 || clientFrames < 10) {
        return;
    }
    for (std::size_t p = 0; p < probe.size(); ++p) {
        const double txaDb = txaSum[p] / txaFrames;
        const double clientDb = clientSum[p] / clientFrames;
        const std::string at = " at " + std::to_string(static_cast<int>(probe[p])) + " Hz";
        check(txaDb > 2.0, "CFC: the TXA channel compresses" + at, txaDb);
        check(std::fabs(clientDb - txaDb) <= 0.75,
              "CFC: client gain reduction within 0.75 dB of the TXA channel's" + at
                  + " (client " + std::to_string(clientDb) + ")",
              clientDb - txaDb);
    }

    // Settings applied on the audio thread allocate nothing inside WDSP.
    const auto before = WdspChannel::threadAllocationSequenceForTest();
    std::vector<ClientCfc::Band> other{{300.0f, 3.0f, 2.0f}, {1200.0f, 8.0f, -2.0f},
                                       {2600.0f, 10.0f, 4.0f}};
    cfc.setBands(other);
    cfc.setPrecompDb(7.0f);
    cfc.setPostEqEnabled(true);
    cfc.setPostGainDb(3.0f);
    feedClient(cfc, tones(0.2, kDsp, probe, kAmp), [] {});
    const auto after = WdspChannel::threadAllocationSequenceForTest();
    check(after == before, "CFC: applying profile, precomp and post-EQ allocates nothing in WDSP",
          static_cast<double>(after - before));
}

// ------------------------------------------------------------ leveler (patch 29)

// A loud tone, then a quiet one: the leveler holds the loud one down, then
// recovers at its decay. Patch 29's setters set the timing, so the gain is
// compared along the recovery, not only at rest. Not create_txa's values.
constexpr double kLvlrMaxGainDb = 12.0;
constexpr int kLvlrAttackMs = 5;
constexpr int kLvlrDecayMs = 150;

// 0.5 for `split` seconds, then 0.03.
std::vector<float> step(double seconds, double split, double rate)
{
    std::vector<float> x(static_cast<std::size_t>(seconds * rate) / 512 * 512);
    for (std::size_t n = 0; n < x.size(); ++n) {
        const double t = static_cast<double>(n) / rate;
        x[n] = static_cast<float>((t < split ? 0.5 : 0.03) * std::sin(2.0 * kPi * 1000.0 * t));
    }
    return x;
}

// The value of a (time, dB) trace at `t`, interpolated.
double at(const std::vector<std::pair<double, double>>& trace, double t)
{
    for (std::size_t i = 1; i < trace.size(); ++i) {
        if (trace[i].first >= t) {
            const auto& [t0, v0] = trace[i - 1];
            const auto& [t1, v1] = trace[i];
            return v0 + (v1 - v0) * (t - t0) / (t1 - t0);
        }
    }
    return trace.empty() ? 0.0 : trace.back().second;
}

void levelerParity()
{
    WdspChannel::TxVoiceStages stages;
    stages.leveler.enabled = true;
    stages.leveler.maxGainDb = kLvlrMaxGainDb;
    stages.leveler.attackMs = kLvlrAttackMs;
    stages.leveler.decayMs = kLvlrDecayMs;
    auto txa = openTxa(stages);
    if (!txa) {
        return;
    }
    ClientLeveler lev;
    lev.prepare(kDsp);
    lev.setMaxGainDb(static_cast<float>(kLvlrMaxGainDb));
    lev.setAttackMs(static_cast<float>(kLvlrAttackMs));
    lev.setDecayMs(static_cast<float>(kLvlrDecayMs));
    lev.setHangMs(0.0f);
    lev.setEnabled(true);

    constexpr double kSeconds = 3.0;
    constexpr double kSplit = 1.5;
    std::vector<std::pair<double, double>> txaTrace, clientTrace;
    std::size_t txaIn = 0;
    const std::size_t txaBlock = txa->config().inputBlockSize;
    feedTxa(*txa, step(kSeconds, kSplit, kTxaIn), [&] {
        txaIn += txaBlock;
        // TXA's leveler-gain meter reads the gain negated (-12 dB at a
        // 12 dB ceiling).
        txaTrace.emplace_back(static_cast<double>(txaIn) / kTxaIn,
                              -txa->txMeter(WdspChannel::TxMeter::LevelerGain));
    });
    std::size_t clientIn = 0;
    feedClient(lev, step(kSeconds, kSplit, kDsp), [&] {
        clientIn += 480;
        clientTrace.emplace_back(static_cast<double>(clientIn) / kDsp, lev.gainDb());
    });

    // The TXA trace lags by the channel's buffering, so each trace's recovery
    // is timed from where it starts: the first point 0.5 dB above its gain
    // at rest on the loud tone.
    auto onset = [&](const std::vector<std::pair<double, double>>& trace) {
        const double rest = at(trace, kSplit - 0.1);
        for (const auto& [t, v] : trace) {
            if (t > kSplit - 0.05 && v > rest + 0.5) {
                return t;
            }
        }
        return kSeconds;
    };
    const double txaOnset = onset(txaTrace);
    const double clientOnset = onset(clientTrace);
    check(txaOnset - clientOnset >= 0.0 && txaOnset - clientOnset < 0.1,
          "leveler: the TXA channel's recovery starts within 100 ms of the client's",
          txaOnset - clientOnset);
    const double txaRest = at(txaTrace, kSplit - 0.1);
    check(txaRest > 3.0 && txaRest < kLvlrMaxGainDb - 3.0, "leveler: the loud tone is held down",
          txaRest);
    check(std::fabs(at(clientTrace, kSplit - 0.1) - txaRest) <= 0.5,
          "leveler: client gain on the loud tone within 0.5 dB of the TXA channel's",
          at(clientTrace, kSplit - 0.1) - txaRest);
    for (double dt : {0.02, 0.05, 0.1, 0.2}) {
        const double txaDb = at(txaTrace, txaOnset + dt);
        const double clientDb = at(clientTrace, clientOnset + dt);
        check(std::fabs(clientDb - txaDb) <= 1.0,
              "leveler: client gain within 1 dB of the TXA channel's " + std::to_string(int(dt * 1000))
                  + " ms into the recovery (TXA " + std::to_string(txaDb) + ", client "
                  + std::to_string(clientDb) + ")",
              clientDb - txaDb);
    }
    check(std::fabs(at(clientTrace, kSeconds - 0.1) - at(txaTrace, kSeconds - 0.1)) <= 0.5,
          "leveler: both reach the same ceiling on the quiet tone", at(txaTrace, kSeconds - 0.1));

    // Settings applied on the audio thread allocate nothing inside WDSP.
    const auto before = WdspChannel::threadAllocationSequenceForTest();
    lev.setMaxGainDb(6.0f);
    lev.setAttackMs(8.0f);
    lev.setDecayMs(900.0f);
    lev.setHangMs(250.0f);
    feedClient(lev, step(0.2, 0.1, kDsp), [] {});
    const auto after = WdspChannel::threadAllocationSequenceForTest();
    check(after == before, "leveler: applying max gain, attack, decay and hang allocates nothing in WDSP",
          static_cast<double>(after - before));
}

// ------------------------------------------------- peak control (patch 30)

// Patch 30's setters (clip drive, overshoot control) are applied on the
// audio thread; they must not allocate in WDSP. The passband is not among
// them: setPassband() builds a new block on the owner thread.
void peakNoAllocation()
{
    ClientCessb peak;
    peak.prepare(kDsp);
    peak.setEnabled(true);
    feedClient(peak, tones(0.2, kDsp, {700.0, 1900.0}, 0.3), [] {});
    const auto before = WdspChannel::threadAllocationSequenceForTest();
    peak.setClipDb(14.0f);
    peak.setOvershootControl(false);
    peak.setOutputDb(-3.0f);
    feedClient(peak, tones(0.1, kDsp, {700.0, 1900.0}, 0.3), [] {});
    peak.setOvershootControl(true);
    peak.setClipDb(2.0f);
    feedClient(peak, tones(0.1, kDsp, {700.0, 1900.0}, 0.3), [] {});
    const auto after = WdspChannel::threadAllocationSequenceForTest();
    check(after == before,
          "peak control: applying clip drive, CESSB and ceiling allocates nothing in WDSP",
          static_cast<double>(after - before));
}

}  // namespace

int main()
{
    cfcParity();
    levelerParity();
    peakNoAllocation();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::fprintf(stderr, "all checks passed\n");
    return 0;
}
