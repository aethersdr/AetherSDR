// WdspChannel::txMeter(): WDSP's TXA meters through the facade, offline. The
// channel blocks for output so the feed needs no pacing; a meter read can still
// be one block behind, so every reading is taken on a settled signal.

#include "core/dsp/WdspChannel.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool ok, const char* what, double value)
{
    std::fprintf(stderr, "%s: %s (%.3f)\n", ok ? "PASS" : "FAIL", what, value);
    if (!ok) {
        ++g_failures;
    }
}

constexpr double kPi = 3.14159265358979323846;
constexpr int kInputRate = 24000;
constexpr std::size_t kBlock = 256;
using Tx = WdspChannel::TxMeter;

// create_txa's ALC: out_targ 1.0 * (1 - exp(-n_tau 6)) * 0.9999 (wcpAGC.c).
const double kAlcThreshold = (1.0 - std::exp(-6.0)) * 0.9999;

WdspChannel::Config transmitConfig()
{
    WdspChannel::Config c;
    c.direction = WdspChannel::Direction::Transmit;
    c.inputSampleRate = kInputRate;
    c.dspSampleRate = 48000;
    c.outputSampleRate = 48000;
    c.inputBlockSize = kBlock;
    c.dspBlockSize = 2 * kBlock;
    c.mode = WdspChannel::Mode::Usb;
    c.filterLowHz = 300.0;
    c.filterHighHz = 2700.0;
    c.blockForOutput = true;
    return c;
}

struct Reading {
    double minGain = 1e9;
    double maxGain = -1e9;
    double last = 0.0;
    double iqPeak = 0.0;
};

class Feed {
public:
    explicit Feed(WdspChannel& channel)
        : m_channel(channel), m_in(kBlock), m_zero(kBlock, 0.0f),
          m_outI(channel.outputBlockSize()), m_outQ(channel.outputBlockSize()) {}

    // `seconds` of two equal tones (or one, with f2 = 0) whose envelope peak is
    // `peak`. The reading covers the second half only.
    Reading tones(double seconds, double peak, double f1, double f2)
    {
        const auto blocks = static_cast<std::size_t>(seconds * kInputRate / kBlock);
        Reading r;
        for (std::size_t b = 0; b < blocks; ++b) {
            for (float& x : m_in) {
                const double t = static_cast<double>(m_n++) / kInputRate;
                const double v = f2 > 0.0
                    ? 0.5 * (std::sin(2.0 * kPi * f1 * t) + std::sin(2.0 * kPi * f2 * t))
                    : std::sin(2.0 * kPi * f1 * t);
                x = static_cast<float>(peak * v);
            }
            if (m_channel.processIq(m_in, m_zero, m_outI, m_outQ)
                != WdspChannel::ProcessResult::Ok) {
                check(false, "block processed", static_cast<double>(b));
                return r;
            }
            if (b < blocks / 2) {
                continue;
            }
            r.last = m_channel.txMeter(Tx::AlcGain);
            r.minGain = std::min(r.minGain, r.last);
            r.maxGain = std::max(r.maxGain, r.last);
            for (std::size_t k = 0; k < m_outI.size(); ++k) {
                r.iqPeak = std::max(r.iqPeak,
                                    static_cast<double>(std::hypot(m_outI[k], m_outQ[k])));
            }
        }
        return r;
    }

private:
    WdspChannel& m_channel;
    std::vector<float> m_in, m_zero, m_outI, m_outQ;
    std::size_t m_n = 0;
};

} // namespace

int main()
{
    std::string error;
    {
        WdspChannel::Config rx;
        const auto channel = WdspChannel::create(rx, &error);
        if (!channel) {
            std::fprintf(stderr, "receive channel refused: %s\n", error.c_str());
            return 1;
        }
        for (const Tx m : {Tx::MicPeak, Tx::AlcPeak, Tx::AlcAverage, Tx::AlcGain,
                           Tx::OutputPeak}) {
            const double v = channel->txMeter(m);
            check(std::isinf(v) && v < 0.0, "receive channel reads -infinity", v);
        }
    }

    const auto channel = WdspChannel::create(transmitConfig(), &error);
    if (!channel) {
        std::fprintf(stderr, "transmit channel refused: %s\n", error.c_str());
        return 1;
    }
    for (const Tx m : {Tx::MicPeak, Tx::AlcPeak, Tx::AlcAverage, Tx::AlcGain, Tx::OutputPeak}) {
        check(channel->txMeter(m) == WdspChannel::kTxMeterFlushedDb,
              "before the first block: the flush sentinel", channel->txMeter(m));
    }

    Feed feed(*channel);
    const Reading quiet = feed.tones(1.0, 0.25, 1000.0, 0.0);
    check(quiet.minGain >= 0.0 && quiet.maxGain < 0.01, "quiet tone: no reduction", quiet.maxGain);
    const double quietMic = channel->txMeter(Tx::MicPeak);
    check(std::fabs(quietMic - 20.0 * std::log10(0.25)) < 0.2, "quiet tone: mic peak", quietMic);
    const double quietOut = channel->txMeter(Tx::OutputPeak);
    check(std::fabs(quietOut - 20.0 * std::log10(0.25)) < 0.2, "quiet tone: output peak", quietOut);

    // 6.02 dB over full scale: reduction, positive, by the distance to the threshold.
    const Reading loud = feed.tones(1.0, 2.0, 1000.0, 0.0);
    const double expected = 20.0 * std::log10(2.0 / kAlcThreshold);
    check(std::fabs(loud.minGain - expected) < 0.2 && std::fabs(loud.maxGain - expected) < 0.2,
          "loud tone: positive reduction", loud.last);
    check(loud.iqPeak <= 1.0, "loud tone: IQ envelope held at or below 1.0", loud.iqPeak);
    const double loudMic = channel->txMeter(Tx::MicPeak);
    check(std::fabs(loudMic - 20.0 * std::log10(2.0)) < 0.2, "loud tone: mic peak", loudMic);
    const double alcPeak = channel->txMeter(Tx::AlcPeak);
    const double alcAverage = channel->txMeter(Tx::AlcAverage);
    check(alcPeak <= 0.01 && alcPeak > -0.2, "loud tone: ALC peak is post-ALC", alcPeak);
    check(alcAverage <= alcPeak + 0.01 && alcAverage > -0.3, "loud tone: ALC average", alcAverage);

    // Decay is 10 ms, so half a second is a full return.
    const Reading after = feed.tones(1.0, 0.25, 1000.0, 0.0);
    check(after.minGain >= 0.0 && after.maxGain < 0.01, "quiet again: gain returned", after.last);

    // Envelope peak 6 dB over the threshold.
    const Reading two = feed.tones(1.0, kAlcThreshold * std::pow(10.0, 6.0 / 20.0), 700.0, 1900.0);
    check(two.minGain > 5.5, "two-tone: reduction held across the beat", two.minGain);
    check(two.maxGain < 6.3, "two-tone: reduction bounded", two.maxGain);
    check(two.iqPeak <= 1.0, "two-tone: IQ envelope held at or below 1.0", two.iqPeak);

    check(channel->discardTransmitData(), "discard accepted", 1.0);
    check(channel->txMeter(Tx::AlcGain) == WdspChannel::kTxMeterFlushedDb,
          "after a discard: the flush sentinel", channel->txMeter(Tx::AlcGain));

    std::fprintf(stderr, "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
