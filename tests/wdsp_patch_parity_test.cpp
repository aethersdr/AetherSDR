// AetherSDR WDSP patch 28 (third_party/wdsp/AETHERSDR-PATCHES.md): the
// standalone RFC #4836 CFC is driven through object-scoped setters that
// copy the bodies of WDSP's SetTXA* properties. tools/check_wdsp_patch_twins.py
// checks the text; this checks the behavior. The same settings go to a real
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

#include "core/ClientCfc.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/dsp/WdspChannel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <vector>

using AetherSDR::ClientCfc;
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
    cfc.setPostEqEnabled(false);
    cfc.setPostGainDb(0.0f);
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

}  // namespace

int main()
{
    cfcParity();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::fprintf(stderr, "all checks passed\n");
    return 0;
}
