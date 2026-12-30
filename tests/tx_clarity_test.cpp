// ClientClarity, the AetherTX clarity stage: it matches the offline prototype
// sample for sample, at 8 kHz and at the 48 kHz output; the same bits whatever
// the block size; its delay is the one it reports, for every shape of network;
// no input takes it above the ceiling or leaves it non-finite; the audio path
// does not allocate; reset gives a fresh stage's output; enabling, disabling
// and new weights do not click; a display's reading is whole and changes no
// sample; and a damaged weight file is refused.
// Socket-free.
//
//   tx_clarity_test --parity <weights.bin> <reference.ref>
//
// compares any weights with a reference tools/clarity_weights.py wrote from
// them, and prints the error.

#include "CallbackAllocationProbe.h"
#include "core/ClientClarity.h"
#include "core/dsp/ClarityEngine.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QString>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>
#include <string>
#include <vector>

using AetherSDR::ClarityEngine;
using AetherSDR::ClarityModel;
using AetherSDR::ClientClarity;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
int g_failed = 0;

void report(const std::string& name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-68s %s\n", ok ? "[ OK ]" : "[FAIL]", name.c_str(), detail.c_str());
    if (!ok) {
        ++g_failed;
    }
}

std::string fmt(const char* format, double a, double b = 0.0)
{
    char buf[160];
    std::snprintf(buf, sizeof buf, format, a, b);
    return buf;
}

double db(double ratio)
{
    return 20.0 * std::log10(std::max(ratio, 1e-12));
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QByteArray fixture(const char* name)
{
    return readFile(QStringLiteral(CLARITY_FIXTURE_DIR "/") + QString::fromLatin1(name));
}

void putU32(QByteArray& bytes, int field, quint32 v)
{
    qToLittleEndian(v, bytes.data() + 48 + 4 * field);
}

void seal(QByteArray& bytes)
{
    const QByteArray digest =
        QCryptographicHash::hash(QByteArrayView(bytes).sliced(48), QCryptographicHash::Sha256);
    std::copy(digest.begin(), digest.end(), bytes.begin() + 16);
}

struct Shape {
    int window{192};
    int hop{64};
    int bands{24};
    int hidden{32};
    int look{1};
    int passes{3};
    int rotatorStages{6};
    float driveDb{10.0f};
    float leakDbPerSecond{20.0f};
    double lowHz{200.0};
    double highHz{2850.0};
    bool wide{false};  // 16 kHz inside, any passband
};

constexpr Shape kWideShape{384, 128, 34, 32, 1, 3, 0, 10.0f, 20.0f, 0.0, 0.0, true};

// The constants the wide prototype was written with, in header order.
constexpr std::array<float, 13> kWideConstants{215.0f, 2820.0f, 200.0f, 3150.0f, 6000.0f, 7.13f, 60.0f,
                                               90.0f, 3.0f, 100.0f, 20.0f, 5.0f, 2.0f};
constexpr int kWideFieldsAt = 20;  // in 32-bit words from offset 48

// An untrained network of any shape, with the prototype's window, band and
// filter formulas (near enough: only the fixture has to match it).
QByteArray makeWeights(const Shape& s, float weightScale = 0.4f)
{
    const double rate = s.wide ? 16000.0 : 8000.0;
    std::vector<float> p;
    for (int i = 0; i < s.window; ++i) {
        p.push_back(static_cast<float>(
            std::sqrt(0.5 - 0.5 * std::cos(2.0 * kPi * i / s.window))));
    }
    const int bins = s.window / 2 + 1;
    std::vector<double> hat(static_cast<std::size_t>(bins * s.bands));
    std::vector<double> sum(static_cast<std::size_t>(s.bands));
    for (int k = 0; k < bins; ++k) {
        const double at = std::clamp((k * rate / s.window - 150.0) / (s.wide ? 6000.0 : 2750.0), 0.0, 1.0)
            * (s.bands - 1);
        for (int b = 0; b < s.bands; ++b) {
            const double v = std::max(0.0, 1.0 - std::fabs(at - b));
            hat[static_cast<std::size_t>(k * s.bands + b)] = v;
            sum[static_cast<std::size_t>(b)] += v;
        }
    }
    for (double v : hat) {
        p.push_back(static_cast<float>(v));
    }
    for (std::size_t i = 0; i < hat.size(); ++i) {
        p.push_back(static_cast<float>(
            hat[i] / std::max(sum[i % static_cast<std::size_t>(s.bands)], 1e-6)));
    }
    for (int b = 0; b < s.bands; ++b) {
        p.push_back(static_cast<float>(8.0 * b / s.bands - 4.0));
    }
    constexpr int kTaps = 81;
    const auto taps = [&p](double lo, double hi, double gain) {
        std::vector<double> h(kTaps);
        double dc = 0.0;
        for (int i = 0; i < kTaps; ++i) {
            const double t = i - kTaps / 2;
            const double x = kPi * (hi - lo) * t / 8000.0;
            h[static_cast<std::size_t>(i)] = (i == kTaps / 2 ? 1.0 : std::sin(x) / x)
                * (0.54 + 0.46 * std::cos(2.0 * kPi * t / (kTaps - 1)));
            dc += h[static_cast<std::size_t>(i)];
        }
        for (int i = 0; i < kTaps; ++i) {
            const double phase = kPi * (lo + hi) * (i - kTaps / 2) / 8000.0;
            p.push_back(static_cast<float>(gain * h[static_cast<std::size_t>(i)] / dc
                                           * std::cos(phase)));
            p.push_back(static_cast<float>(gain * h[static_cast<std::size_t>(i)] / dc
                                           * std::sin(phase)));
        }
    };
    if (s.wide) {
        for (int b = 0; b < s.bands; ++b) {
            p.push_back(static_cast<float>(150.0 + 6000.0 * b / (s.bands - 1)));
        }
    } else {
        taps(100.0, 2950.0, 2.0);
        taps(s.lowHz, s.highHz, 1.0);
    }
    const int learned = s.hidden * (2 * s.bands + (s.wide ? 3 : 1)) + s.hidden
        + 2 * (3 * s.hidden * s.hidden + 3 * s.hidden) + (s.bands + 1) * (s.hidden + 1);
    std::uint32_t rng = 1;
    for (int i = 0; i < learned; ++i) {
        rng = rng * 1664525u + 1013904223u;
        p.push_back(weightScale * (static_cast<float>(rng >> 8) / 8388608.0f - 1.0f));
    }

    const qsizetype header = s.wide ? 180 : 128;
    QByteArray bytes(header + static_cast<qsizetype>(p.size()) * 4, '\0');
    std::memcpy(bytes.data(), "AECLARTY", 8);
    qToLittleEndian<quint32>(ClarityModel::kFormatVersion, bytes.data() + 8);
    qToLittleEndian<quint32>(static_cast<quint32>(header), bytes.data() + 12);
    const int tapCount = s.wide ? 161 : kTaps;
    const std::array<int, 11> fields{s.wide ? 2 : 1, static_cast<int>(rate), s.window, s.hop, s.bands,
                                     s.hidden, s.look, s.passes, s.rotatorStages, tapCount, tapCount};
    for (std::size_t i = 0; i < fields.size(); ++i) {
        putU32(bytes, static_cast<int>(i), static_cast<quint32>(fields[i]));
    }
    const auto putFloat = [&bytes](qsizetype at, float v) {
        quint32 bits = 0;
        std::memcpy(&bits, &v, 4);
        qToLittleEndian(bits, bytes.data() + at);
    };
    putFloat(48 + 4 * 11, 338.0f);
    putFloat(48 + 4 * 12, s.driveDb);
    const std::array<float, 7> tracker{0.01f, 0.05f, 0.1f, 0.012f, 60.0f, s.leakDbPerSecond, -52.0f};
    for (std::size_t i = 0; i < tracker.size(); ++i) {
        putFloat(48 + 4 * (13 + static_cast<qsizetype>(i)), tracker[i]);
    }
    for (std::size_t i = 0; i < p.size(); ++i) {
        putFloat(header + 4 * static_cast<qsizetype>(i), p[i]);
    }
    for (std::size_t i = 0; s.wide && i < kWideConstants.size(); ++i) {
        putFloat(48 + 4 * (kWideFieldsAt + static_cast<qsizetype>(i)), kWideConstants[i]);
    }
    seal(bytes);
    return bytes;
}

std::unique_ptr<ClientClarity> makeStage(const QByteArray& weights, float amount = 1.0f,
                                         float outputDb = 0.0f)
{
    auto s = std::make_unique<ClientClarity>();
    if (!s->loadWeights(weights, QStringLiteral("test"))) {
        report("the test's own weights load", false);
    }
    s->setAmount(amount);
    s->setOutputDb(outputDb);
    s->prepare(kRate);
    s->setEnabled(true);
    return s;
}

// synthetic_voice() of tools/clarity_weights.py, constant for constant.
std::vector<float> voice(std::size_t n)
{
    constexpr double a1[3] = {1.9760, 1.9525, 1.8860};
    constexpr double a2[3] = {-0.9850, -0.9800, -0.9750};
    constexpr double gain[3] = {0.020, 0.012, 0.010};
    constexpr double level[10] = {1.0, 0.25, 1.5, 0.05, 0.05, 0.05, 0.05, 0.05, 0.6, 0.0};
    double st[3][2] = {};
    std::size_t nextPulse = 2400;
    std::size_t period = 380;
    std::int64_t noise = 1;
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        double x = 0.0;
        if (i == nextPulse) {
            x = level[(i / 7200) % 10];
            period = 340 + (period * 7 + 13) % 90;
            nextPulse = i + period;
        }
        if (i >= 2400) {
            noise = (noise * 16807) % 2147483647;
            x += 0.004 * (static_cast<double>(noise) / 2147483647.0 - 0.5);
        }
        double y = 0.0;
        for (int k = 0; k < 3; ++k) {
            const double v = x + a1[k] * st[k][0] + a2[k] * st[k][1];
            st[k][1] = st[k][0];
            st[k][0] = v;
            y += gain[k] * v;
        }
        out[i] = static_cast<float>(y);
    }
    return out;
}

template <typename NextBlock>
void runBlocks(ClientClarity& s, std::vector<float>& audio, NextBlock next)
{
    for (std::size_t at = 0; at < audio.size();) {
        const std::size_t n = std::min<std::size_t>(next(), audio.size() - at);
        s.process(audio.data() + at, static_cast<int>(n), 1);
        at += n;
    }
}

void run(ClientClarity& s, std::vector<float>& audio, std::size_t block = 480)
{
    runBlocks(s, audio, [block] { return block; });
}

double peakOf(const std::vector<float>& v)
{
    double p = 0.0;
    for (float x : v) {
        p = std::isfinite(x) ? std::max(p, std::fabs(static_cast<double>(x)))
                             : std::numeric_limits<double>::infinity();
    }
    return p;
}

struct Error {
    double worst{0.0};
    double sum{0.0};
    std::size_t count{0};
    std::size_t worstAt{0};
    void add(double got, double want)
    {
        const double e = std::fabs(got - want);
        if (e > worst) {
            worst = e;
            worstAt = count;
        }
        sum += e * e;
        ++count;
    }
    double rms() const { return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, count))); }
};

struct Parity {
    bool ran{false};
    Error base;
    Error output;
};

// Runs a reference's input through the engine (its 8 kHz signal against the
// prototype's) and through the stage (its output against the prototype's,
// up-sampled and limited). The reference's delays are all zero, so the same
// numbers also prove the stage's reported delay.
Parity compareWithReference(const QByteArray& weights, const QByteArray& ref)
{
    Parity result;
    QString error;
    const auto model = ClarityModel::parse(weights, &error);
    const bool wide = model && model->architecture == ClarityModel::kWide;
    const qsizetype header = wide ? 48 : 28;
    if (!model || ref.size() < header
        || std::memcmp(ref.constData(), wide ? "AECLREF2" : "AECLREF1", 8) != 0) {
        return result;
    }
    const auto u32 = [&ref](qsizetype at) {
        return static_cast<std::size_t>(qFromLittleEndian<quint32>(ref.constData() + at));
    };
    const auto f32 = [&ref](qsizetype at) {
        const quint32 bits = qFromLittleEndian<quint32>(ref.constData() + at);
        float v = 0.0f;
        std::memcpy(&v, &bits, 4);
        return v;
    };
    const std::size_t frames = u32(8), stored = u32(12), baseCount = u32(16), stride = u32(20);
    const float amount = f32(24);
    const std::size_t outCount = stride ? (frames + stride - 1) / stride : 0;
    if (frames == 0 || stride == 0
        || ref.size() != header + static_cast<qsizetype>(4 * (stored + 2 * baseCount + outCount))) {
        return result;
    }
    std::vector<float> input = voice(frames);
    qsizetype at = header;
    for (std::size_t i = 0; i < stored; ++i, at += 4) {
        input[i] = f32(at);
    }

    // The passband, and the one it changes to on the way.
    const auto passband = [&](qsizetype field) {
        return wide ? model->passbandFor(static_cast<int>(u32(field)), static_cast<int>(u32(field + 4)))
                    : model->reference;
    };
    const auto first = passband(28);
    const auto second = passband(40);
    const std::size_t changeAt = wide && u32(36) > 0 ? u32(36) : frames * 2;

    // The prototype cuts its signal to the file's length after every filter,
    // where a stream has the ringing before the start and past the end, so
    // what a filter or a gain can reach from either end is left out.
    const std::size_t baseEdge = static_cast<std::size_t>(model->window + model->lookahead * model->hop)
        + static_cast<std::size_t>(model->passes) * (first.clipTapsRe.size() / 2);
    ClarityEngine engine(model, first);
    const auto ratio = static_cast<std::size_t>(engine.ratio());
    const std::size_t outEdge = ratio * baseEdge + ClarityEngine::kResamplerTaps / 2
        + ClarityEngine::kLimiterLookahead;
    if (baseCount <= 2 * baseEdge || frames <= 2 * outEdge) {
        return result;
    }
    engine.setAmount(static_cast<double>(amount));
    engine.setDriveDb(static_cast<double>(ClientClarity::driveFraction(amount)) * model->driveDb);
    const std::size_t baseDelay = static_cast<std::size_t>(
        (engine.latencyFrames() - ClarityEngine::kLimiterLookahead - ClarityEngine::kResamplerTaps / 2)
        / engine.ratio());
    for (std::size_t i = 0; i < ratio * (baseCount + baseDelay); ++i) {
        if (i == changeAt) {
            engine.setPassband(second);
        }
        engine.tick(i < frames ? static_cast<double>(input[i]) : 0.0);
        if (i % ratio == 0 && i / ratio >= baseDelay) {
            const std::size_t n = i / ratio - baseDelay;
            if (n >= baseEdge && n < baseCount - baseEdge) {
                const auto z = engine.baseband();
                result.base.add(z.re, static_cast<double>(f32(at)));
                result.base.add(z.im, static_cast<double>(f32(at + 4)));
            }
            at += 8;
        }
    }

    auto stage = makeStage(weights, amount);
    const auto latency = static_cast<std::size_t>(stage->latencyFrames());
    input.resize(frames + latency, 0.0f);
    stage->setPassband(first.lowHz, first.highHz);
    std::size_t done = 0;
    runBlocks(*stage, input, [&]() -> std::size_t {
        if (done == changeAt) {
            stage->setPassband(second.lowHz, second.highHz);
        }
        const std::size_t n = done < changeAt ? std::min<std::size_t>(480, changeAt - done) : 480;
        done += n;
        return n;
    });
    for (std::size_t i = 0; i < outCount; ++i, at += 4) {
        const std::size_t n = i * stride;
        if (n >= outEdge && n < frames - outEdge) {
            result.output.add(static_cast<double>(input[n + latency]), static_cast<double>(f32(at)));
        }
    }
    result.ran = true;
    return result;
}

// The reference is the prototype as it runs, in 32-bit floats. Its own rounding
// is 1e-6 to 1e-5 of full scale (against the same code in 64 bits), so 1e-4
// (-80 dB) passes rounding on any compiler and fails any difference in the
// algorithm.
constexpr double kTolerance = 1.0e-4;
// The wide fixture is quieter inside: 2e-6 as committed.
constexpr double kWideTolerance = 3.0e-5;

void testParity()
{
    const Parity p = compareWithReference(fixture("small.bin"), fixture("small.ref"));
    report("the fixture loads and runs", p.ran);
    report("8 kHz signal equals the prototype's, sample for sample",
           p.ran && p.base.worst < kTolerance, fmt("worst %.2e rms %.2e", p.base.worst, p.base.rms()));
    report("48 kHz output equals the prototype's, at the reported delay",
           p.ran && p.output.worst < kTolerance,
           fmt("worst %.2e rms %.2e", p.output.worst, p.output.rms()));

    // From 215-2820 to 100-6000 Hz half way.
    const Parity w = compareWithReference(fixture("wide.bin"), fixture("wide.ref"));
    report("the wide fixture loads and runs", w.ran);
    report("wide: 16 kHz signal equals the prototype's, through a passband change",
           w.ran && w.base.worst < kWideTolerance, fmt("worst %.2e rms %.2e", w.base.worst, w.base.rms()));
    report("wide: 48 kHz output equals the prototype's, at the reported delay",
           w.ran && w.output.worst < kWideTolerance,
           fmt("worst %.2e rms %.2e", w.output.worst, w.output.rms()));
}

void testBlockSizes()
{
    const QByteArray weights = fixture("small.bin");
    const std::vector<float> input = voice(48000);
    std::vector<float> want = input;
    run(*makeStage(weights), want, 480);
    for (std::size_t block : {std::size_t{1}, std::size_t{64}, std::size_t{1024}}) {
        std::vector<float> got = input;
        run(*makeStage(weights), got, block);
        report("blocks of " + std::to_string(block) + " give the same bits as 480", got == want);
    }
    std::vector<float> got = input;
    std::uint32_t rng = 7;
    runBlocks(*makeStage(weights), got, [&rng] {
        rng = rng * 1664525u + 1013904223u;
        return 1 + (rng >> 8) % 1500;
    });
    report("random blocks give the same bits", got == want);

    std::vector<float> stereo(input.size() * 2);
    for (std::size_t i = 0; i < input.size(); ++i) {
        stereo[2 * i] = stereo[2 * i + 1] = input[i];
    }
    makeStage(weights)->process(stereo.data(), static_cast<int>(input.size()), 2);
    bool same = true;
    for (std::size_t i = 0; i < input.size(); ++i) {
        same = same && stereo[2 * i] == want[i] && stereo[2 * i + 1] == want[i];
    }
    report("stereo in one call gives the same bits on both channels", same);
}

void testLatency()
{
    report("the delays are the documented ones",
           makeStage(makeWeights({}))->latencyFrames() == 2712
               && makeStage(makeWeights(kWideShape))->latencyFrames() == 2682);
    // Amount 0 and no rotator: only linear-phase filters are left, so the
    // output is the input, delayed.
    std::vector<float> input(24000, 0.0f);
    for (std::size_t i = 2400; i < 14400; ++i) {
        const double t = static_cast<double>(i - 2400) / 12000.0;
        const double phase = 2.0 * kPi * (600.0 * t * 0.25 + 0.5 * 1500.0 * t * t * 0.25);
        input[i] = static_cast<float>(0.1 * std::pow(std::sin(kPi * t), 2.0) * std::sin(phase));
    }
    const Shape shapes[] = {{192, 64, 24, 32, 1, 3, 0}, {192, 64, 24, 32, 0, 1, 0},
                            {128, 64, 16, 8, 2, 4, 0},  {256, 64, 32, 48, 1, 2, 0},
                            {240, 80, 20, 24, 3, 3, 0}, kWideShape,
                            {512, 128, 40, 16, 0, 1, 0, 10.0f, 20.0f, 0.0, 0.0, true}};
    for (const Shape& s : shapes) {
        auto stage = makeStage(makeWeights(s), 0.0f);
        const int reported = stage->latencyFrames();
        std::vector<float> out = input;
        run(*stage, out);
        int best = -1;
        double bestSum = -1.0;
        for (int lag = reported - 400; lag <= reported + 400; ++lag) {
            double sum = 0.0;
            for (std::size_t i = 2400; i < 14400; ++i) {
                sum += static_cast<double>(input[i]) * out[i + static_cast<std::size_t>(lag)];
            }
            if (sum > bestSum) {
                bestSum = sum;
                best = lag;
            }
        }
        Error e;
        for (std::size_t i = 2400; i < 14400; ++i) {
            e.add(out[i + static_cast<std::size_t>(reported)], input[i]);
        }
        report("W " + std::to_string(s.window) + " H " + std::to_string(s.hop) + " look "
                   + std::to_string(s.look) + " passes " + std::to_string(s.passes)
                   + ": the delay is the reported one",
               best == reported, fmt("%.0f vs %.0f", best, reported));
        report("  and amount 0 leaves the audio as it was", e.worst < 0.002,
               fmt("worst error %.2e on 0.1", e.worst));
    }
}

std::vector<float> steadyTone(double hz, std::size_t frames = 96000)
{
    std::vector<float> x(frames);
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] = static_cast<float>(0.5 * std::cos(2.0 * kPi * hz * static_cast<double>(i) / kRate));
    }
    return x;
}

std::vector<float> hostile(int kind)
{
    std::vector<float> x(48000);
    std::uint32_t rng = 5;
    for (std::size_t i = 0; i < x.size(); ++i) {
        rng = rng * 1664525u + 1013904223u;
        const float noise = static_cast<float>(rng >> 8) / 8388608.0f - 1.0f;
        switch (kind) {
        case 0: x[i] = noise; break;                                         // full-scale noise
        case 1: x[i] = (i / 41) % 2 ? 1.0f : -1.0f; break;                   // full-scale square
        case 2: x[i] = i % 4800 == 0 ? 1.0e30f : 0.0f; break;                // huge impulses
        case 3: x[i] = (i / 4800) % 2 ? 1.0e6f * noise : 1.0e-4f * noise; break;
        case 4: x[i] = 1.0f; break;                                          // DC
        default:
            x[i] = i % 7 == 0 ? std::numeric_limits<float>::quiet_NaN()
                : i % 11 == 0 ? std::numeric_limits<float>::infinity()
                : i % 13 == 0 ? -std::numeric_limits<float>::infinity()
                              : noise;
            break;
        }
    }
    return x;
}

// The largest envelope an SSB transmitter builds from the audio: a linear-phase
// filter that passes one sideband (low..high Hz), then the magnitude.
double ssbEnvelopePeak(const std::vector<float>& audio, std::size_t skip, double lowHz,
                       double highHz)
{
    constexpr int kTaps = 1023;
    constexpr int kMid = kTaps / 2;
    const double center = M_PI * (lowHz + highHz) / kRate;
    const double half = M_PI * (highHz - lowHz) / kRate;
    std::vector<std::complex<double>> taps(kTaps);
    for (int n = 0; n < kTaps; ++n) {
        const int k = n - kMid;
        const double sinc = k == 0 ? half / M_PI : std::sin(half * k) / (M_PI * k);
        const double phase = 2.0 * M_PI * n / (kTaps - 1);
        const double window = 0.42 - 0.5 * std::cos(phase) + 0.08 * std::cos(2.0 * phase);
        taps[n] = std::polar(2.0 * sinc * window, center * k);
    }
    double peak = 0.0;
    for (std::size_t i = skip + kTaps; i < audio.size(); ++i) {
        std::complex<double> sum{};
        for (int n = 0; n < kTaps; ++n) {
            sum += taps[n] * static_cast<double>(audio[i - n]);
        }
        peak = std::max(peak, std::abs(sum));
    }
    return peak;
}

void testCeiling()
{
    const char* const names[] = {"noise", "square", "huge impulses", "level jumps", "DC", "NaN and Inf"};
    const QByteArray weights[] = {fixture("small.bin"), makeWeights({}, 50.0f)};
    for (int kind = 0; kind < 6; ++kind) {
        double worst = -200.0;
        double worstEnvelope = -200.0;
        for (const QByteArray& w : weights) {
            for (const auto& [amount, ceiling] :
                 {std::pair{0.0f, 0.0f}, std::pair{0.5f, -1.0f}, std::pair{1.0f, -6.0f}}) {
                auto s = makeStage(w, amount, ceiling);
                std::vector<float> x = hostile(kind);
                run(*s, x);
                worst = std::max(worst, db(peakOf(x)) - static_cast<double>(ceiling));
                worstEnvelope = std::max(
                    worstEnvelope, static_cast<double>(s->takeEnvelopePeakDb() - ceiling));
            }
        }
        report(std::string(names[kind]) + ": finite, and never above the ceiling",
               worst <= 1e-4 && worstEnvelope <= 1e-4,
               fmt("audio %+.4f dB, envelope %+.4f dB", worst, worstEnvelope));
    }

    double worst = -200.0;
    for (int kind = 0; kind < 6; ++kind) {
        auto s = makeStage(fixture("small.bin"), 1.0f, -6.0f);
        s->setEnabled(false);
        std::vector<float> x = hostile(kind);
        for (std::size_t at = 0; at < x.size(); at += 480) {
            if (at == 24000) {
                s->setEnabled(true);
            }
            s->process(x.data() + at, 480, 1);
        }
        x.erase(x.begin(), x.begin() + 24000);
        worst = std::max(worst, db(peakOf(x)) + 6.0);
    }
    report("nor from the first sample after enabling mid-stream", worst <= 1e-4,
           fmt("%+.4f dB", worst));

    // What a radio makes of the audio.
    auto s = makeStage(fixture("small.bin"), 1.0f, -1.0f);
    std::vector<float> x = voice(96000);
    run(*s, x);
    const double envelope = ssbEnvelopePeak(x, 9600, 100.0, 2950.0);
    report("the envelope a radio builds from it is at the ceiling",
           db(envelope) <= -1.0 + 0.25 && db(envelope) > -2.0,
           fmt("%.2f dBFS vs %.2f", db(envelope), -1.0));
}

void testRecovery()
{
    // Non-finite samples count as silence: nothing they touch stays behind.
    std::vector<float> clean = voice(48000);
    std::vector<float> dirty = clean;
    for (std::size_t i = 20000; i < 20600; ++i) {
        clean[i] = 0.0f;
        dirty[i] = i % 2 ? std::numeric_limits<float>::quiet_NaN()
                         : std::numeric_limits<float>::infinity();
    }
    const QByteArray weights = fixture("small.bin");
    run(*makeStage(weights), clean);
    run(*makeStage(weights), dirty);
    report("a burst of NaN and Inf leaves no trace", clean == dirty);

    // Speech, then silence: exact zeros, and no subnormal number on the way.
    const auto model = ClarityModel::parse(weights, nullptr);
    if (!model) {
        report("the fixture parses", false);
        return;
    }
    ClarityEngine engine(model);
    const std::vector<float> speech = voice(24000);
    bool subnormal = false;
    ClarityEngine::Sample last;
    for (std::size_t i = 0; i < 5 * 48000; ++i) {
        last = engine.tick(i < speech.size() ? static_cast<double>(speech[i]) : 0.0);
        const auto z = engine.baseband();
        subnormal = subnormal || std::fpclassify(z.re) == FP_SUBNORMAL
            || std::fpclassify(z.im) == FP_SUBNORMAL;
    }
    report("silence after speech decays to zero without subnormals",
           !subnormal && last.re == 0.0 && last.im == 0.0);
}

void testLevelRecovery()
{
    // With every learned weight at zero the gains follow the level tracker
    // alone. Half a second at full scale, then speech: within kRecovery the
    // output is as loud as if the burst had been silence.
    constexpr double kRecovery = 4.0;
    constexpr std::size_t kBurst = 24000;
    constexpr std::size_t kSpeech = 6 * 48000;
    const QByteArray weights = makeWeights({}, 0.0f);
    std::vector<float> speech = steadyTone(700.0, kSpeech);
    for (std::size_t i = 0; i < kSpeech; ++i) {
        const double t = static_cast<double>(i) / kRate;
        speech[i] *= static_cast<float>(2.0 * std::pow(std::sin(kPi * 4.0 * t), 2.0));  // syllables
    }
    for (double levelDb : {-20.0, -30.0}) {
        std::vector<float> plain(kBurst, 0.0f);
        std::vector<float> burst = steadyTone(700.0, kBurst);
        for (float& v : burst) {
            v *= 2.0f;
        }
        for (float v : speech) {
            const auto x = static_cast<float>(v * std::pow(10.0, levelDb / 20.0));
            plain.push_back(x);
            burst.push_back(x);
        }
        run(*makeStage(weights), plain);
        run(*makeStage(weights), burst);
        // In half-second windows, two syllables each.
        double recovered = 0.0;
        double worstAfter = 0.0;
        for (std::size_t at = kBurst; at + 24000 <= burst.size(); at += 2400) {
            double a = 0.0;
            double b = 0.0;
            for (std::size_t i = at; i < at + 24000; ++i) {
                a += static_cast<double>(plain[i]) * plain[i];
                b += static_cast<double>(burst[i]) * burst[i];
            }
            const double low = std::fabs(10.0 * std::log10(a / b));
            const double t = static_cast<double>(at - kBurst) / kRate;
            if (low > 1.0) {
                recovered = t + 0.05;
            }
            if (t >= kRecovery) {
                worstAfter = std::max(worstAfter, low);
            }
        }
        report("after a full-scale burst, speech at " + std::to_string(static_cast<int>(levelDb))
                   + " dBFS is back within 1 dB in 4 s",
               worstAfter < 1.0, fmt("back at %.2f s, worst after 4 s %.2f dB", recovered, worstAfter));
    }
}

void testLevelFloor()
{
    // Room noise under the gate: the level leaks to its floor and stays there,
    // so 10 dB less noise comes out 10 dB lower. A level that followed the
    // noise down would bring both up to the same.
    const auto levelAfter = [](double noiseDb) {
        std::vector<float> x(24000, 0.0f);
        for (float v : steadyTone(700.0, 6 * 48000)) {
            x.push_back(static_cast<float>(v * std::pow(10.0, noiseDb / 20.0)));
        }
        run(*makeStage(makeWeights({}, 0.0f)), x);
        double sum = 0.0;
        for (std::size_t i = x.size() - 48000; i < x.size(); ++i) {
            sum += static_cast<double>(x[i]) * x[i];
        }
        return 10.0 * std::log10(sum / 48000.0);
    };
    const double loud = levelAfter(-80.0);
    const double soft = levelAfter(-90.0);
    report("the level never leaks below its floor", std::fabs(loud - soft - 10.0) < 0.5,
           fmt("noise 10 dB apart comes out %.2f and %.2f dBFS", loud, soft));
}

// Two tones driven hard: what lands inside a band, and above `from`, in dB.
double spillDb(ClientClarity& stage, double secondHz, int from)
{
    std::vector<float> x = steadyTone(700.0);
    const std::vector<float> other = steadyTone(secondHz);
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] = 0.5f * (x[i] + other[i]);
    }
    const ClientClarity::Band band = stage.outputBand();
    run(stage, x);
    constexpr int kSize = 24000;
    double inside = 0.0;
    double outside = 0.0;
    for (int hz = 50; hz < 15000; hz += 50) {
        double re = 0.0;
        double im = 0.0;
        for (int i = 0; i < kSize; ++i) {
            const double window = 0.42 - 0.5 * std::cos(2.0 * kPi * i / kSize)
                + 0.08 * std::cos(4.0 * kPi * i / kSize);
            const double v = window * x[static_cast<std::size_t>(48000 + i)];
            re += v * std::cos(2.0 * kPi * hz * i / kRate);
            im += v * std::sin(2.0 * kPi * hz * i / kRate);
        }
        if (hz >= band.lowHz && hz <= band.highHz) {
            inside += re * re + im * im;
        } else if (hz < band.lowHz || hz >= from) {
            outside += re * re + im * im;
        }
    }
    return 10.0 * std::log10(outside / inside);
}

void testSpectrum()
{
    // The images of the 8 kHz signal start at 5.1 kHz, of the 16 kHz one at 9.8.
    const auto narrow = makeStage(makeWeights({}, 0.0f));
    double dbc = spillDb(*narrow, 1900.0, 0);
    report("two tones leave nothing above -70 dBc outside the sent band", dbc < -70.0,
           fmt("%.1f dBc", dbc));
    const auto wide = makeStage(makeWeights(kWideShape, 0.0f));
    wide->setPassband(100, 6000);
    dbc = spillDb(*wide, 5300.0, 6200);
    report("wide, to 6 kHz: nothing above -60 dBc from 6.2 kHz on", dbc < -60.0, fmt("%.1f dBc", dbc));
}

void testReset()
{
    const QByteArray weights = fixture("small.bin");
    const std::vector<float> input = voice(36000);
    std::vector<float> want = input;
    run(*makeStage(weights), want);
    auto s = makeStage(weights);
    std::vector<float> other = hostile(0);
    other.resize(20011);
    run(*s, other);
    s->reset();
    std::vector<float> got = input;
    run(*s, got);
    report("after reset() the output is a fresh stage's, bit for bit", got == want);
}

double largestStep(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double step = 0.0;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to; ++i) {
        step = std::max(step, std::fabs(static_cast<double>(x[i]) - x[i - 1]));
    }
    return step;
}

// Off, on, other weights, off again, at 0, 24000, 48000 and 72000. At amount 0
// a tone passes at its own level, so what the switches do to it stands out.
std::vector<float> runSwitches(ClientClarity& s, std::vector<float> x)
{
    s.loadWeights(makeWeights({192, 64, 24, 32, 1, 3, 0}), QStringLiteral("a"));
    s.setAmount(0.0f);
    s.setOutputDb(0.0f);
    s.prepare(kRate);
    for (std::size_t at = 0; at < x.size(); at += 480) {
        if (at == 24000) {
            s.setEnabled(true);
        } else if (at == 48000) {
            s.loadWeights(makeWeights({256, 64, 32, 16, 1, 2, 0}), QStringLiteral("b"));
        } else if (at == 72000) {
            s.setEnabled(false);
        }
        s.process(x.data() + at, 480, 1);
    }
    return x;
}

void testSwitching()
{
    const int before = ClientClarity::liveEngineCount();
    {
        // 1000 Hz crests at every switch and comes out of the stage inverted
        // (56.5 cycles late), so a cut between the two is as large as it gets.
        ClientClarity s;
        const std::vector<float> tone = steadyTone(1000.0);
        const std::vector<float> x = runSwitches(s, tone);
        const double natural = largestStep(tone, 0, tone.size());
        report("off, it returns the audio untouched and undelayed",
               std::equal(x.begin(), x.begin() + 24000, tone.begin())
                   && std::equal(x.begin() + 72480, x.end(), tone.begin() + 72480));
        const auto quiet = [&](const char* name, std::size_t from) {
            const double step = largestStep(x, from, from + 24000);
            report(name, step < 1.1 * natural, fmt("step %.4f, tone %.4f", step, natural));
        };
        quiet("enabling mid-stream does not click", 24000);
        quiet("new weights do not click", 48000);
        quiet("disabling does not click", 72000);
        report("the reported delay follows the new weights",
               s.latencyFrames() == makeStage(makeWeights({256, 64, 32, 16, 1, 2, 0}))->latencyFrames());
        s.collectRetiredEngines();
        report("the replaced engine is freed", ClientClarity::liveEngineCount() == before + 1);
    }
    report("no engine outlives its stage", ClientClarity::liveEngineCount() == before);

    // 57 cycles in the first delay and 60 in the second: the crossfades add in
    // phase, so any dip is a gap.
    ClientClarity s;
    const std::vector<float> x = runSwitches(s, steadyTone(57.0 * kRate / 2712.0));
    double quietest = 1.0;
    for (std::size_t at = 0; at + 48 <= x.size(); at += 48) {
        quietest = std::min(quietest, peakOf({x.begin() + static_cast<std::ptrdiff_t>(at),
                                              x.begin() + static_cast<std::ptrdiff_t>(at + 48)}));
    }
    report("none of the switches leaves a gap", quietest > 0.45,
           fmt("quietest millisecond %.3f of %.3f", quietest, 0.5));

    // A caller that skips the stage while it is off must not hear the audio it
    // held from before.
    auto skipped = makeStage(makeWeights({192, 64, 24, 32, 1, 3, 0}), 0.0f);
    std::vector<float> held = steadyTone(1000.0);
    held.resize(24000);
    run(*skipped, held);
    skipped->setEnabled(false);
    skipped->setEnabled(true);
    std::vector<float> after = steadyTone(700.0);
    const std::vector<float> dry = after;
    run(*skipped, after);
    report("re-enabled after skipped blocks, it starts from the live audio",
           std::equal(after.begin(), after.begin() + 2712, dry.begin())
               && largestStep(after, 1, 24000) < 1.1 * largestStep(dry, 1, 24000));
}

void testAllocations()
{
    auto s = makeStage(fixture("small.bin"));
    std::vector<float> x = voice(48000);
    s->process(x.data(), 24000, 1);
    s->loadWeights(makeWeights({}), QStringLiteral("other"));
    callbackAllocations = 0;
    inCallback = true;
    s->process(x.data() + 24000, 12000, 1);
    s->setAmount(0.3f);
    s->reset();
    s->process(x.data() + 36000, 6000, 1);
    s->setEnabled(false);
    s->process(x.data() + 42000, 6000, 1);
    inCallback = false;
    auto wide = makeStage(fixture("wide.bin"));
    x = voice(48000);
    for (std::size_t at = 0; at < x.size(); at += 480) {
        wide->setRadioFilter(100, 3000 + static_cast<int>(at / 20));
        inCallback = true;
        wide->process(x.data() + at, 480, 1);
        inCallback = false;
    }
    report("the audio path does not allocate", callbackAllocations == 0,
           fmt("%.0f allocations", static_cast<double>(callbackAllocations)));
}

// The reading a display takes is the band gains at the current amount, a new
// one per hop, and taking it changes no sample.
void testLiveReading()
{
    auto watched = makeStage(fixture("small.bin"));
    auto alone = makeStage(fixture("small.bin"));
    watched->setAmount(1.0f);
    alone->setAmount(1.0f);
    std::vector<float> a = voice(48000);
    std::vector<float> b = a;
    AetherSDR::ClarityLive live;
    bool read = true;
    bool advances = true;
    double furthest = 0.0;
    for (std::size_t at = 0; at < a.size(); at += 480) {
        alone->process(a.data() + at, 480, 1);
        watched->process(b.data() + at, 480, 1);
        const std::uint32_t before = live.hops;
        read = watched->readLive(live) && read;
        advances = advances && live.hops - before <= 2;
        for (int k = 0; k < live.bands; ++k) {
            furthest = std::max(furthest, std::fabs(static_cast<double>(
                live.gainDb[static_cast<std::size_t>(k)])));
        }
    }
    report("live reading: taking it changes no sample", read && a == b);
    report("live reading: one hop of the stage per 8 ms", advances && live.hops >= 120
               && live.hops <= 126, fmt("%.0f hops", live.hops));
    bool rising = live.bands > 0 && live.bands <= AetherSDR::ClarityLive::kMaxBands;
    for (int k = 1; k < live.bands; ++k) {
        rising = rising && live.hz[static_cast<std::size_t>(k)] > live.hz[static_cast<std::size_t>(k - 1)];
    }
    report("live reading: band centers rise, the sent band is the stage's",
           rising && live.highHz > live.lowHz && live.lowHz == watched->outputBand().lowHz
               && live.highHz == watched->outputBand().highHz);
    report("live reading: the gains are the network's", furthest > 0.5, fmt("%.1f dB", furthest));

    watched->setAmount(0.0f);
    std::vector<float> more = voice(9600);
    run(*watched, more);
    furthest = 0.0;
    if (watched->readLive(live)) {
        for (int k = 0; k < live.bands; ++k) {
            furthest = std::max(furthest, std::fabs(static_cast<double>(
                live.gainDb[static_cast<std::size_t>(k)])));
        }
    }
    report("live reading: no gain at 0 percent", furthest < 0.01, fmt("%.3f dB", furthest));
}

// Read from another thread while the audio thread writes: only whole readings.
// Every band's center is constant, so a torn one would show in hops alone;
// the hop count must never run backward.
void testLiveReadingAcrossThreads()
{
    auto s = makeStage(fixture("small.bin"));
    std::atomic<bool> done{false};
    std::thread audio([&]() {
        std::vector<float> x = voice(96000);
        run(*s, x, 64);
        done.store(true);
    });
    AetherSDR::ClarityLive live;
    bool ordered = true;
    long readings = 0;
    while (!done.load()) {
        const std::uint32_t before = live.hops;
        if (s->readLive(live)) {
            ++readings;
            ordered = ordered && live.hops >= before;
        }
    }
    audio.join();
    report("live reading: whole and in order across threads",
           ordered && readings > 0 && s->readLive(live) && live.hops > 200);
}

void testPassband()
{
    auto s = makeStage(fixture("small.bin"));
    const int top = s->outputBand().highHz;
    const auto covers = [&](int low, int high) {
        s->setRadioFilter(low, high);
        return s->coversRadioFilter() && s->radioFilter() == ClientClarity::Band{low, high};
    };
    report("passband: unknown or narrower than the stage's is covered",
           covers(0, 0) && covers(300, 2400) && covers(100, top)
               && covers(100, top + ClientClarity::kPassbandMarginHz));
    report("passband: a wider one is not",
           !covers(100, top + ClientClarity::kPassbandMarginHz + 1) && !covers(50, 6000));
    bool edges = true;
    std::string found;
    for (const auto& [low, high] : {std::pair{200, 2850}, std::pair{215, 2820},
                                    std::pair{300, 2400}}) {
        Shape shape;
        shape.lowHz = low;
        shape.highHz = high;
        const auto b = makeStage(makeWeights(shape))->outputBand();
        edges = edges && b.lowHz == low && b.highHz == high;
        found += std::to_string(b.lowHz) + "-" + std::to_string(b.highHz) + " ";
    }
    report("passband: the sent band is the weight file's", edges, found);
    // Radio filter in, band sent.
    using Band = ClientClarity::Band;
    const std::pair<Band, Band> mapped[] = {
        {{0, 0}, {215, 2820}},       {{100, 2900}, {215, 2820}},  {{300, 2700}, {215, 2820}},
        {{50, 3300}, {165, 3220}},   {{100, 4000}, {215, 3920}},  {{0, 5000}, {115, 4920}},
        {{50, 6000}, {165, 5920}},   {{50, 6080}, {165, 6000}},   {{50, 6500}, {165, 6000}}};
    auto wide = makeStage(fixture("wide.bin"));
    bool follows = true;
    for (const auto& [filter, sent] : mapped) {
        wide->setRadioFilter(filter.lowHz, filter.highHz);
        follows = follows && wide->outputBand() == sent && wide->coversRadioFilter();
    }
    report("wide passband: inside the radio's filter, from the reference to 6 kHz", follows);
    wide->setRadioFilter(50, 6501);
    report("wide passband: a filter past 6.5 kHz is not covered", !wide->coversRadioFilter());
    wide->setRadioFilter(100, 6000);
    wide->setPassband(215, 2820);
    report("wide passband: a band set directly does not make the filter too wide",
           wide->outputBand() == Band{215, 2820} && wide->coversRadioFilter());
    wide->setPassband(100, 9000);
    report("wide passband: never above 6 kHz", wide->outputBand() == Band{100, 6000});
    s->setRadioFilter(100, 3000);
    report("a narrow file sends its one band whatever the filter", s->outputBand().highHz == top);
    // The filter is known before the weights are.
    s->setRadioFilter(100, 5000);
    s->loadWeights(fixture("wide.bin"), QStringLiteral("wide"));
    report("wide weights take up the filter set before them",
           s->outputBand() == Band{215, 4920});
    ClientClarity empty;
    report("passband: no weights, no band", empty.outputBand().highHz == 0);
}

// Changing the passband under a tone, as an operator dragging the filter does.
void testPassbandChanges()
{
    auto s = makeStage(makeWeights(kWideShape), 0.0f);
    const std::vector<float> tone = steadyTone(1000.0);
    std::vector<float> x = tone;
    int step = 0;
    runBlocks(*s, x, [&]() -> std::size_t {
        if (++step > 50 && step < 150) {
            s->setRadioFilter(50 + step, step % 2 ? 2900 : 3000 + 30 * step);
        }
        return 480;
    });
    const double natural = largestStep(tone, 0, tone.size());
    const double worst = largestStep(x, 6000, x.size());
    double quietest = 1.0;
    for (std::size_t at = 6000; at + 48 <= x.size(); at += 48) {
        quietest = std::min(quietest, peakOf({x.begin() + static_cast<std::ptrdiff_t>(at),
                                              x.begin() + static_cast<std::ptrdiff_t>(at + 48)}));
    }
    report("a passband change neither clicks nor leaves a gap",
           worst < 1.02 * natural && quietest > 0.49,
           fmt("step %.4f of the tone's, quietest %.3f", worst / natural, quietest));

    // The other architecture, loaded while the narrow one plays.
    auto swapped = makeStage(makeWeights({}), 0.0f);
    swapped->setRadioFilter(100, 5000);
    x = tone;
    callbackAllocations = 0;
    for (std::size_t at = 0; at < x.size(); at += 480) {
        if (at == 48000) {
            swapped->loadWeights(makeWeights(kWideShape), QStringLiteral("wide"));
        }
        inCallback = true;
        swapped->process(x.data() + at, 480, 1);
        inCallback = false;
    }
    report("wide weights take over from narrow ones mid-stream, at the filter that is set",
           swapped->outputBand() == ClientClarity::Band{215, 4920} && swapped->latencyFrames() == 2682
               && callbackAllocations == 0 && largestStep(x, 6000, x.size()) < 1.1 * natural,
           fmt("step %.4f of the tone's, delay %.0f", largestStep(x, 6000, x.size()) / natural,
               static_cast<double>(swapped->latencyFrames())));

    // The network goes on: nothing starts again from silence.
    auto steady = makeStage(fixture("wide.bin"));
    auto moved = makeStage(fixture("wide.bin"));
    std::vector<float> a = voice(96000);
    std::vector<float> b = a;
    run(*steady, a);
    step = 0;
    runBlocks(*moved, b, [&]() -> std::size_t {
        ++step;
        if (step == 100) {
            moved->setPassband(100, 6000);
        } else if (step == 101) {
            moved->setPassband(215, 2820);
        }
        return 480;
    });
    double loudA = 0.0;
    double loudB = 0.0;
    double apart = 0.0;
    for (std::size_t i = 60000; i < a.size(); ++i) {
        loudA += static_cast<double>(a[i]) * a[i];
        loudB += static_cast<double>(b[i]) * b[i];
        apart += std::pow(static_cast<double>(a[i]) - static_cast<double>(b[i]), 2.0);
    }
    report("there and back within 10 ms, the level reference has stayed",
           std::fabs(10.0 * std::log10(loudA / loudB)) < 0.2 && apart < 0.02 * loudA,
           fmt("level %.2f dB, difference %.1f dB", 10.0 * std::log10(loudA / loudB),
               10.0 * std::log10(apart / loudA)));

    // Hostile audio while the filters move: still under the ceiling.
    double peak = 0.0;
    for (int kind = 0; kind < 3; ++kind) {
        auto h = makeStage(fixture("wide.bin"));
        std::vector<float> y = hostile(kind);
        step = 0;
        runBlocks(*h, y, [&]() -> std::size_t {
            ++step;
            h->setPassband(50 + step % 200, step % 2 ? 2400 : 6000);
            return 480;
        });
        peak = std::max(peak, peakOf(y));
    }
    report("the ceiling holds while the passband changes", peak <= 1.0 + 1e-6, fmt("peak %.6f", peak));

    // From another thread, with the last one set the one that stays.
    auto t = makeStage(fixture("wide.bin"));
    std::atomic<bool> done{false};
    std::thread audio([&]() {
        std::vector<float> y = voice(48000);
        run(*t, y, 64);
        done.store(true);
    });
    int moves = 0;
    while (!done.load()) {
        t->setRadioFilter(50 + moves % 100, 3000 + moves % 3000);
        ++moves;
    }
    audio.join();
    t->setRadioFilter(100, 5000);
    std::vector<float> rest = voice(4800);
    run(*t, rest);
    AetherSDR::ClarityLive live;
    report("the passband set last is the one that runs",
           moves > 0 && t->readLive(live) && live.lowHz == 215 && live.highHz == 4920);

    // The reading has the active bands only, and follows.
    const auto bandsAt = [&](int low, int high) {
        t->setPassband(low, high);
        std::vector<float> y = voice(4800);
        run(*t, y);
        t->readLive(live);
        return live.bands;
    };
    const int narrow = bandsAt(215, 2820);
    const float narrowTop = live.hz[static_cast<std::size_t>(narrow - 1)];
    const int full = bandsAt(100, 6000);
    report("live reading: the active bands, following the passband",
           narrow == 23 && full == 34 && narrowTop < 2910.0f
               && live.hz[static_cast<std::size_t>(full - 1)] > 5000.0f,
           fmt("%.0f and %.0f bands", narrow, full));
}

void testWeightFiles()
{
    const QByteArray good = fixture("small.bin");
    ClientClarity s;
    s.prepare(kRate);
    s.setEnabled(true);
    const auto refused = [&s](const QByteArray& bytes) {
        return !s.loadWeights(bytes, QStringLiteral("damaged")) && !s.hasWeights();
    };
    report("a missing file is refused", !s.loadWeights(QStringLiteral("/nonexistent/clarity.bin")));
    report("an empty or foreign file is refused",
           refused({}) && refused(QByteArray(4096, 'x')));
    report("a truncated file is refused", refused(good.first(good.size() - 4)));
    QByteArray bad = good;
    bad[bad.size() / 2] = static_cast<char>(bad[bad.size() / 2] ^ 1);
    report("one flipped bit is refused", refused(bad));
    bad = good;
    for (quint32 version : {ClarityModel::kFormatVersion - 1, ClarityModel::kFormatVersion + 1}) {
        qToLittleEndian(version, bad.data() + 8);
        report("format version " + std::to_string(version) + " is refused", refused(bad));
    }
    const QByteArray wide = fixture("wide.bin");
    for (const QByteArray& file : {good, wide}) {
        bad = file;
        qToLittleEndian<quint32>(file == good ? 180 : 128, bad.data() + 12);
        report("the other architecture's header size is refused", refused(bad));
    }
    for (std::size_t field = 0; field < kWideConstants.size(); ++field) {
        bad = wide;
        putU32(bad, kWideFieldsAt + static_cast<int>(field), 0xC3FA0000u);  // -500
        seal(bad);
        report("wide constant " + std::to_string(field) + " out of range is refused", refused(bad));
    }
    bad = wide;
    putU32(bad, 0, 1);
    seal(bad);
    report("a wide file that calls itself narrow is refused", refused(bad));
    putU32(bad, 0, 3);
    seal(bad);
    report("an unknown architecture is refused", refused(bad));
    for (int constant = 0; constant < 7; ++constant) {
        bad = good;
        putU32(bad, 13 + constant, 0xC3FA0000u);  // -500
        seal(bad);
        report("level tracker constant " + std::to_string(constant) + " out of range is refused",
               refused(bad));
    }
    for (const auto& [field, value] :
         {std::pair{0, 2u}, std::pair{1, 16000u}, std::pair{2, 100u}, std::pair{3, 0u},
          std::pair{4, 0xFFFFFFFFu}, std::pair{5, 13u}, std::pair{6, 99u}, std::pair{7, 0u},
          std::pair{9, 0u}}) {
        bad = good;
        putU32(bad, field, value);
        seal(bad);
        report("field " + std::to_string(field) + " = " + std::to_string(value) + " is refused",
               refused(bad));
    }
    bad = good;
    putU32(bad, 9, 80);  // 80 + 82 taps fill the same space as 81 + 81
    putU32(bad, 10, 82);
    seal(bad);
    report("filters without a center tap are refused", refused(bad));
    bad = good;
    qToLittleEndian<quint32>(0x7FC00000u, bad.data() + bad.size() - 4);
    seal(bad);
    report("a NaN weight is refused", refused(bad));

    std::vector<float> x = voice(9600);
    const std::vector<float> want = x;
    run(s, x);
    report("without weights the stage is bypassed and adds no delay",
           x == want && s.latencyFrames() == 0);
    report("good weights then load", s.loadWeights(good, QStringLiteral("good")) && s.hasWeights()
                                         && s.latencyFrames() > 0);
    const int latency = s.latencyFrames();
    report("a refused file leaves the running weights in place",
           !s.loadWeights(bad, QStringLiteral("damaged")) && s.hasWeights()
               && s.latencyFrames() == latency);
    s.prepare(44100.0);
    x = want;
    run(s, x);
    report("another sample rate bypasses the stage", x == want && s.latencyFrames() == 0);
}

void testParameters()
{
    ClientClarity s;
    report("ships off, amount 0.75, ceiling -1 dB",
           !s.isEnabled() && s.amount() == 0.75f && s.outputDb() == -1.0f);
    s.setAmount(7.0f);
    s.setOutputDb(-40.0f);
    report("amount and ceiling clamp", s.amount() == 1.0f && s.outputDb() == -12.0f);
    s.setAmount(std::numeric_limits<float>::quiet_NaN());
    report("a NaN amount becomes the default", s.amount() == 0.75f);
    bool rising = true;
    for (int i = 1; i <= 100; ++i) {
        rising = rising && ClientClarity::driveFraction(i / 100.0f)
                >= ClientClarity::driveFraction((i - 1) / 100.0f);
    }
    report("amount maps to drive: none at 0, the trained drive at 1, never falling",
           ClientClarity::driveFraction(0.0f) == 0.0f && ClientClarity::driveFraction(1.0f) == 1.0f
               && rising);
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc == 4 && std::strcmp(argv[1], "--parity") == 0) {
        const Parity p = compareWithReference(readFile(QString::fromLocal8Bit(argv[2])),
                                              readFile(QString::fromLocal8Bit(argv[3])));
        if (!p.ran) {
            std::fprintf(stderr, "cannot use these files\n");
            return 2;
        }
        std::printf("inside signal: worst %.3e rms %.3e over %zu values, worst at %zu\n", p.base.worst,
                    p.base.rms(), p.base.count, p.base.worstAt);
        std::printf("48 kHz output: worst %.3e rms %.3e over %zu values, worst at %zu\n", p.output.worst,
                    p.output.rms(), p.output.count, p.output.worstAt);
        // Trained weights amplify rounding: the prototype in 32 bits is up to
        // 3e-5 from itself in 64. A wrong look, drive or passes is over 3e-2
        // worst and 4e-3 rms.
        const auto close = [](const Error& e) { return e.worst < 1.0e-3 && e.rms() < 3.0e-5; };
        return close(p.base) && close(p.output) ? 0 : 1;
    }
    testParameters();
    testWeightFiles();
    testParity();
    testBlockSizes();
    testLatency();
    testCeiling();
    testRecovery();
    testLevelRecovery();
    testLevelFloor();
    testSpectrum();
    testReset();
    testSwitching();
    testAllocations();
    testLiveReading();
    testLiveReadingAcrossThreads();
    testPassband();
    testPassbandChanges();
    std::printf("%s: %d failed\n", g_failed ? "FAIL" : "PASS", g_failed);
    return g_failed ? 1 : 0;
}
