#include "core/dsp/WcpAgc.h"

#include "aether_wdsp.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr double kAttackSec = 0.001;
constexpr int kAttackTaus = 4;
constexpr double kSlope = 1.5;  // var_gain: RXA.c's, 3.5 dB
// loadWcpAGC()'s out_target for an out_targ of 1.
const double kTarget = (1.0 - std::exp(-static_cast<double>(kAttackTaus))) * 0.9999;

double linear(double db) { return std::pow(10.0, db / 20.0); }

}  // namespace

// One frame at a time: wcpAGC's block length is fixed when it is made, and one
// of 1 takes any length without a second queue and its delay.
struct WcpAgc::Block {
    std::array<double, 2> in{};
    std::array<double, 2> out{};
    WCPAGC agc{nullptr};

    ~Block()
    {
        if (agc) {
            destroy_wcpagc(agc);
        }
    }
};

WcpAgc::WcpAgc(int sampleRate, const Speed& speed)
    : m_sampleRate(sampleRate)
    , m_speed(speed)
{
    setOutputDb(m_outputDb);
    if (sampleRate >= 8000 && sampleRate <= 192000) {
        rebuild();
    }
}

WcpAgc::~WcpAgc() = default;

bool WcpAgc::isValid() const
{
    return m_block != nullptr;
}

double WcpAgc::maxGain() const
{
    // SetRXAAGCThresh()'s relation: the gain at which an input at the threshold
    // reaches the target less the slope.
    return kTarget / (kSlope * linear(m_thresholdDb));
}

void WcpAgc::rebuild()
{
    auto block = std::make_unique<Block>();
    block->agc = create_wcpagc(
        1,                      // run
        3,                      // mode: any but 0, which is a fixed gain
        0,                      // peak of the two channels, not their envelope
        block->in.data(), block->out.data(), 1, m_sampleRate,
        kAttackSec, m_speed.decayMs / 1000.0, kAttackTaus,
        maxGain(), kSlope, 1.0,
        1.0, 1.0,               // full scale in, full scale out
        0.250, 0.005, 5.0,      // the way past a static crash, as RXA.c's
        1, 0.500, m_speed.hangMs / 1000.0, m_speed.hangThreshold, 0.100);
    m_block = block->agc ? std::move(block) : nullptr;
}

void WcpAgc::setThresholdDb(double dbfs)
{
    if (!std::isfinite(dbfs)) {
        return;
    }
    // Low enough for a signal the radio's volume has turned far down.
    m_thresholdDb = std::clamp(dbfs, -240.0, -1.0);
    if (m_block) {
        setMaxGain_wcpagc(m_block->agc, maxGain());
    }
}

void WcpAgc::setOutputDb(double dbfs)
{
    if (!std::isfinite(dbfs)) {
        return;
    }
    m_outputDb = std::clamp(dbfs, -140.0, 0.0);
    m_outputGain = static_cast<float>(linear(m_outputDb));
}

void WcpAgc::setSpeed(const Speed& speed)
{
    m_speed = speed;
    if (m_block) {
        rebuild();
    }
}

void WcpAgc::process(float* stereo, int frames)
{
    if (!m_block || !stereo) {
        return;
    }
    Block& b = *m_block;
    for (int i = 0; i < frames; ++i, stereo += 2) {
        // A NaN would stay in the AGC's averages for good.
        b.in[0] = std::isfinite(stereo[0]) ? stereo[0] : 0.0;
        b.in[1] = std::isfinite(stereo[1]) ? stereo[1] : 0.0;
        xwcpagc(b.agc);
        stereo[0] = static_cast<float>(b.out[0]) * m_outputGain;
        stereo[1] = static_cast<float>(b.out[1]) * m_outputGain;
    }
}

void WcpAgc::reset()
{
    if (m_block) {
        flush_wcpagc(m_block->agc);
    }
}

int WcpAgc::delaySamples() const
{
    return static_cast<int>(std::ceil(m_sampleRate * kAttackTaus * kAttackSec));
}

double WcpAgc::gainDb() const
{
    if (!m_block) {
        return 0.0;
    }
    // xwcpagc()'s own curve, from the level it holds.
    const double least = linear(m_thresholdDb);
    const double volts = std::max(*getGainPtr_wcpagc(m_block->agc) * kTarget, least);
    const double slope = kTarget * (1.0 - 1.0 / kSlope) / std::log10(least);
    const double gain = (kTarget - slope * std::min(0.0, std::log10(volts))) / volts;
    return 20.0 * std::log10(gain) + m_outputDb;
}

}  // namespace AetherSDR
