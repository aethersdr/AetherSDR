// ClientMultiband, AetherTX's four-band compressor (RFC #4836): flat while no
// band compresses, at any crossovers; no delay of its own; each band acting on
// its own part of the voice along the curve it shows; Amount from nothing to
// everything; the range limits; solo that never goes on the air; controls that
// move without a click; and the live view. Socket-free; no radio, no audio
// device.

#include "core/ClientMultiband.h"
#include "core/ClientMultibandJson.h"

#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using AetherSDR::ClientMultiband;
using AetherSDR::MultibandLive;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-70s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
    g_failed += ok ? 0 : 1;
}

std::string fmt(const char* format, double a, double b = 0.0)
{
    char buf[160];
    std::snprintf(buf, sizeof buf, format, a, b);
    return buf;
}

double db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

// Runs a mono signal through in 480-frame stereo blocks; the right channel
// must equal the left.
std::vector<float> run(ClientMultiband& mb, const std::vector<float>& in)
{
    std::vector<float> out;
    std::vector<float> block(960);
    for (std::size_t at = 0; at + 480 <= in.size(); at += 480) {
        for (std::size_t i = 0; i < 480; ++i) {
            block[2 * i] = block[2 * i + 1] = in[at + i];
        }
        mb.process(block.data(), 480, 2);
        for (std::size_t i = 0; i < 480; ++i) {
            out.push_back(block[2 * i] == block[2 * i + 1] ? block[2 * i] : 1e9f);
        }
    }
    return out;
}

std::vector<float> tone(double hz, double amplitude, double seconds)
{
    std::vector<float> x(static_cast<std::size_t>(seconds * kRate));
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(i) / kRate));
    }
    return x;
}

double peak(const std::vector<float>& x, std::size_t from)
{
    double p = 0.0;
    for (std::size_t i = from; i < x.size(); ++i) {
        p = std::max(p, std::fabs(static_cast<double>(x[i])));
    }
    return p;
}

double steadyGainDb(ClientMultiband& mb, double hz, double amplitude)
{
    const std::vector<float> out = run(mb, tone(hz, amplitude, 2.0));
    return db(peak(out, out.size() * 3 / 4) / amplitude);
}

// Band `b` alone compresses. The crossovers make it as wide as it goes, so
// that a tone in its middle is all in it.
constexpr std::array<double, 4> kMiddleHz{100.0, 400.0, 1414.0, 6000.0};
void onlyBand(ClientMultiband& mb, int b, const ClientMultiband::Band& settings)
{
    for (int i = 0; i < ClientMultiband::kBands; ++i) {
        ClientMultiband::Band s = ClientMultiband::defaultBand(i);
        s.bypass = true;
        mb.setBand(i, i == b ? settings : s);
    }
    constexpr std::array<std::array<float, 3>, 4> kWide{{
        {500.0f, 2000.0f, 5000.0f}, {80.0f, 2000.0f, 5000.0f},
        {80.0f, 400.0f, 5000.0f}, {80.0f, 400.0f, 1500.0f}}};
    mb.setCrossoversHz(kWide[static_cast<std::size_t>(b)]);
}

// The magnitude response of the linear stage: its impulse response's DFT.
double worstRippleDb(ClientMultiband& mb)
{
    std::vector<float> impulse(48000, 0.0f);
    impulse[0] = 1e-3f;  // far under every threshold
    const std::vector<float> h = run(mb, impulse);
    double worst = 0.0;
    for (double hz = 30.0; hz < 20000.0; hz *= 1.03) {
        double re = 0.0;
        double im = 0.0;
        for (std::size_t i = 0; i < 24000; ++i) {
            const double w = 2.0 * kPi * hz * static_cast<double>(i) / kRate;
            re += h[i] * std::cos(w);
            im += h[i] * std::sin(w);
        }
        worst = std::max(worst, std::fabs(db(std::hypot(re, im) / 1e-3)));
    }
    return worst;
}

void testDefaults()
{
    ClientMultiband mb;
    report("off by default, Amount 50 %, no output gain, no solo",
           !mb.isEnabled() && mb.amountPercent() == 50.0f && mb.outputDb() == 0.0f && !mb.solo(0));
    constexpr std::array<ClientMultiband::Band, 4> kTuned{{{-38.0f, 3.0f, 30.0f, 300.0f, 5.5f, false},
                                                           {-32.0f, 3.0f, 20.0f, 220.0f, 5.5f, false},
                                                           {-40.0f, 3.0f, 12.0f, 180.0f, 6.0f, false},
                                                           {-46.0f, 3.0f, 8.0f, 140.0f, 7.0f, false}}};
    bool tuned = mb.crossoverHz(0) == 250.0f && mb.crossoverHz(1) == 900.0f && mb.crossoverHz(2) == 2400.0f;
    for (int b = 0; b < ClientMultiband::kBands; ++b) {
        tuned = tuned && mb.band(b) == kTuned[static_cast<std::size_t>(b)];
    }
    report("the bands start from the tuned settings", tuned);
}

void testFlat()
{
    using X = std::array<float, ClientMultiband::kCrossovers>;
    const X sets[] = {{250.0f, 900.0f, 2400.0f}, {80.0f, 400.0f, 1500.0f}, {500.0f, 2000.0f, 5000.0f},
                      {267.0f, 400.0f, 1500.0f}, {500.0f, 1000.0f, 1500.0f}};
    double worst = 0.0;
    for (const X& x : sets) {
        ClientMultiband mb;
        mb.setCrossoversHz(x);
        mb.setAmountPercent(100.0f);
        for (int b = 0; b < ClientMultiband::kBands; ++b) {
            ClientMultiband::Band s = ClientMultiband::defaultBand(b);
            s.makeupDb = 0.0f;
            mb.setBand(b, s);
        }
        mb.prepare(kRate);
        worst = std::max(worst, worstRippleDb(mb));
    }
    report("flat within 0.1 dB while no band compresses, 30 Hz to 20 kHz", worst < 0.1,
           fmt("%.4f dB", worst));
}

void testNoAddedDelay()
{
    // Nothing is buffered: the first sample in moves the first sample out.
    ClientMultiband mb;
    mb.prepare(kRate);
    std::vector<float> impulse(480, 0.0f);
    impulse[0] = 0.01f;
    const std::vector<float> out = run(mb, impulse);
    report("no buffering: the first sample out answers the first sample in",
           std::fabs(out[0]) > 1e-4f && ClientMultiband::latencyFrames() == 0);
}

void testCurve()
{
    bool follows = true;
    bool apart = true;
    std::string detail;
    for (int b = 0; b < ClientMultiband::kBands; ++b) {
        ClientMultiband mb;
        const ClientMultiband::Band s{-30.0f, 3.0f, 5.0f, 200.0f, 0.0f, false};
        onlyBand(mb, b, s);
        mb.setAmountPercent(100.0f);
        mb.prepare(kRate);
        // 20 dB over: two thirds of it come off.
        const double got = steadyGainDb(mb, kMiddleHz[static_cast<std::size_t>(b)], std::pow(10.0, -10.0 / 20.0));
        const double want = ClientMultiband::curveGainDb(-10.0f, -30.0f, 3.0f);
        follows = follows && std::fabs(got - want) < 1.0;
        detail += fmt("%.1f ", got);
        // A tone two bands away passes.
        ClientMultiband other;
        onlyBand(other, (b + 2) % 4, s);
        other.setCrossoversHz(ClientMultiband::kDefaultCrossoverHz);
        other.setAmountPercent(100.0f);
        other.prepare(kRate);
        apart = apart && std::fabs(steadyGainDb(other, kMiddleHz[static_cast<std::size_t>(b)], 0.1)) < 0.6;
    }
    report("each band compresses its own tone along the curve", follows, detail);
    report("and leaves a tone two bands away alone", apart);
    report("the curve starts half a knee under the threshold and is continuous",
           ClientMultiband::curveGainDb(-35.0f, -30.0f, 4.0f) == 0.0f
               && std::fabs(ClientMultiband::curveGainDb(-25.0f, -30.0f, 4.0f) + 3.75f) < 1e-4f
               && std::fabs(ClientMultiband::curveGainDb(-25.001f, -30.0f, 4.0f) + 3.75f) < 1e-2f);
}

void testAmount()
{
    const ClientMultiband::Band s{-30.0f, 3.0f, 5.0f, 200.0f, 6.0f, false};
    std::array<double, 3> gain{};
    for (int i = 0; i < 3; ++i) {
        ClientMultiband mb;
        onlyBand(mb, 1, s);
        mb.setAmountPercent(50.0f * static_cast<float>(i));
        mb.prepare(kRate);
        gain[static_cast<std::size_t>(i)] = steadyGainDb(mb, 400.0, std::pow(10.0, -10.0 / 20.0));
    }
    report("Amount 0 % changes nothing", std::fabs(gain[0]) < 0.1, fmt("%.3f dB", gain[0]));
    report("50 % is half the compression and makeup of 100 %",
           std::fabs(gain[1] - gain[2] / 2.0) < 0.3 && gain[2] < -5.0,
           fmt("%.2f, %.2f dB", gain[1], gain[2]));
}

void testRangeLimits()
{
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    ClientMultiband mb;
    mb.setAmountPercent(500.0f);
    mb.setOutputDb(-99.0f);
    mb.setBand(0, {99.0f, 99.0f, 0.0f, 1e9f, 99.0f, false});
    const ClientMultiband::Band high = mb.band(0);
    mb.setBand(0, {-999.0f, -3.0f, 1e9f, 0.0f, -99.0f, false});
    const ClientMultiband::Band low = mb.band(0);
    report("values are clamped to their ranges",
           mb.amountPercent() == 100.0f && mb.outputDb() == -12.0f
               && high == ClientMultiband::Band{0.0f, 10.0f, 1.0f, 2000.0f, 12.0f, false}
               && low == ClientMultiband::Band{-60.0f, 1.0f, 200.0f, 20.0f, -12.0f, false});
    mb.setBand(0, {nan, inf, nan, -inf, nan, false});
    mb.setAmountPercent(nan);
    mb.setOutputDb(inf);
    report("a value that is not a number becomes the default",
           mb.band(0) == ClientMultiband::defaultBand(0) && mb.amountPercent() == 50.0f
               && mb.outputDb() == 0.0f);
    mb.setBand(9, {});
    mb.setCrossoverHz(-1, 100.0f);
    mb.setSolo(7, true);

    mb.setCrossoverHz(1, 10.0f);  // the first is at 250 Hz
    const float held = mb.crossoverHz(1);
    mb.setCrossoversHz({500.0f, 400.0f, 1500.0f});
    bool ordered = true;
    for (int i = 0; i + 1 < ClientMultiband::kCrossovers; ++i) {
        ordered = ordered && mb.crossoverHz(i + 1) >= mb.crossoverHz(i) * 1.4999f;
    }
    report("crossovers keep their distance", held == 400.0f && ordered);

    // Loud noise at every extreme stays finite and bounded.
    bool finite = true;
    for (const float extreme : {0.0f, 1.0f}) {
        ClientMultiband hard;
        for (int b = 0; b < ClientMultiband::kBands; ++b) {
            hard.setBand(b, {-60.0f, 10.0f, extreme > 0.0f ? 1.0f : 200.0f,
                             extreme > 0.0f ? 20.0f : 2000.0f, 12.0f, false});
        }
        hard.setAmountPercent(100.0f);
        hard.setOutputDb(12.0f);
        hard.prepare(kRate);
        std::vector<float> noise(48000);
        std::uint32_t seed = 1;
        for (float& v : noise) {
            seed = seed * 1664525u + 1013904223u;
            v = static_cast<float>(static_cast<std::int32_t>(seed)) / 2147483648.0f;
        }
        for (const float v : run(hard, noise)) {
            finite = finite && std::isfinite(v) && std::fabs(v) < 64.0f;
        }
    }
    report("full-scale noise at the range limits stays finite", finite);
}

void testSolo()
{
    std::vector<float> two = tone(480.0, 0.01, 1.0);
    const std::vector<float> other = tone(4200.0, 0.01, 1.0);
    for (std::size_t i = 0; i < two.size(); ++i) {
        two[i] += other[i];
    }
    ClientMultiband plain;
    plain.prepare(kRate);
    const std::vector<float> want = run(plain, two);

    ClientMultiband mb;
    mb.setCrossoversHz({80.0f, 2000.0f, 5000.0f});
    mb.setAmountPercent(0.0f);
    mb.prepare(kRate);
    mb.setSolo(1, true);
    const double alone = peak(run(mb, two), 24000);
    report("a soloed band is heard alone", std::fabs(db(alone / 0.01)) < 0.5,
           fmt("%.2f dB", db(alone / 0.01)));
    MultibandLive live;
    report("and the live view says so", mb.readLive(live) && live.soloHeard == 1);

    ClientMultiband onAir;
    onAir.prepare(kRate);
    onAir.setSolo(1, true);
    onAir.setOnAir(true);
    onAir.reset();
    report("on the air, solo does nothing, bit for bit", run(onAir, two) == want);
    onAir.setOnAir(false);
    run(onAir, two);
    onAir.setOnAir(true);
    const std::vector<float> back = run(onAir, two);
    double late = 0.0;
    for (std::size_t i = 4800; i < back.size(); ++i) {
        late = std::max(late, std::fabs(static_cast<double>(back[i] - want[i])));
    }
    report("a key-down brings every band back within 100 ms", late < 1e-3, fmt("%.5f", late));
}

void testControlsMoveWithoutAClick()
{
    // A low tone while everything moves: no step larger than the tone's own.
    ClientMultiband mb;
    mb.setAmountPercent(0.0f);
    mb.prepare(kRate);
    const std::vector<float> x = tone(200.0, 0.3, 0.5);
    run(mb, x);
    double worst = 0.0;
    float last = 0.0f;
    bool first = true;
    const auto listen = [&] {
        for (const float v : run(mb, x)) {
            worst = first ? 0.0 : std::max(worst, std::fabs(static_cast<double>(v - last)));
            first = false;
            last = v;
        }
    };
    listen();
    const double still = worst;
    mb.setAmountPercent(100.0f);
    listen();
    mb.setOutputDb(-12.0f);
    listen();
    mb.setCrossoversHz({500.0f, 2000.0f, 5000.0f});
    listen();
    mb.setSolo(0, true);
    listen();
    mb.setSolo(0, false);
    listen();
    report("Amount, output, crossovers and solo move without a click", worst < 1.3 * still,
           fmt("largest step %.4f, at rest %.4f", worst, still));
}

void testRestartIsClean()
{
    ClientMultiband mb;
    mb.prepare(kRate);
    mb.setEnabled(true);
    run(mb, tone(480.0, 0.9, 0.5));
    mb.setEnabled(false);
    mb.setEnabled(true);
    const std::vector<float> silence(4800, 0.0f);
    report("switched on again, nothing is left of the last run", peak(run(mb, silence), 0) == 0.0);
}

void testLive()
{
    ClientMultiband mb;
    MultibandLive live;
    report("no live view before audio", !mb.readLive(live));
    const ClientMultiband::Band s{-30.0f, 3.0f, 5.0f, 200.0f, 3.0f, false};
    onlyBand(mb, 1, s);
    mb.setAmountPercent(100.0f);
    mb.prepare(kRate);
    run(mb, tone(400.0, std::pow(10.0, -10.0 / 20.0), 1.0));
    const bool read = mb.readLive(live);
    const auto& hop = live.recent[(live.hops - 1) % MultibandLive::kHops];
    const auto& b = hop.bands[1];
    report("a hop every 5 ms, with the band's input, compression and output",
           read && live.hops == 200 && std::fabs(b.inputDb + 10.0f) < 0.6f
               && std::fabs(b.detectorDb + 10.0f) < 0.6f && std::fabs(b.gainDb + 13.3f) < 0.6f
               && std::fabs(b.outputDb - (b.inputDb + b.gainDb + 3.0f)) < 0.6f,
           fmt("in %.1f, gain %.1f", b.inputDb, b.gainDb));
    report("a bypassed band shows no compression", hop.bands[0].gainDb == 0.0f
               && live.crossoversHz[0] == 80.0f && live.soloHeard == 0);
}

void testJson()
{
    ClientMultiband mb;
    mb.setAmountPercent(80.0f);
    mb.setOutputDb(-2.5f);
    mb.setCrossoversHz({200.0f, 700.0f, 3000.0f});
    mb.setBand(2, {-20.0f, 4.0f, 7.0f, 90.0f, -1.5f, true});
    mb.setEnabled(true);
    mb.setSolo(2, true);
    const QJsonObject saved = clientMultibandToJson(mb);
    ClientMultiband back;
    back.setSolo(0, true);
    applyClientMultibandJson(back, saved);
    report("the settings come back from JSON",
           back.isEnabled() && std::fabs(back.amountPercent() - 80.0f) < 1e-3f && back.outputDb() == -2.5f
               && back.crossoverHz(1) == 700.0f && back.band(2) == mb.band(2)
               && clientMultibandToJson(back) == saved);
    report("solo is not among them, and loading clears it",
           !back.solo(0) && !back.solo(2) && !QJsonObject(saved).contains("solo"));
    applyClientMultibandJson(back, QJsonObject{{"amount", "all"}, {"enabled", 1}, {"bands", 7},
                                               {"crossoversHz", QJsonArray{"x"}}});
    report("values of the wrong type change nothing", clientMultibandToJson(back) == saved);
}

void testABrokenSampleDoesNotStay()
{
    ClientMultiband mb;
    mb.prepare(kRate);
    mb.setEnabled(true);
    bool finite = true;
    for (int block = 0; block < 20; ++block) {
        std::vector<float> audio(480, 0.1f);
        if (block == 5) {
            audio[7] = std::numeric_limits<float>::quiet_NaN();
            audio[8] = std::numeric_limits<float>::infinity();
        }
        mb.process(audio.data(), 480, 1);
        for (float v : audio) {
            finite = finite && std::isfinite(v);
        }
    }
    report("a NaN and an infinity in the input never come out", finite);
}

}  // namespace

int main()
{
    testDefaults();
    testFlat();
    testNoAddedDelay();
    testCurve();
    testAmount();
    testRangeLimits();
    testSolo();
    testControlsMoveWithoutAClick();
    testRestartIsClean();
    testLive();
    testJson();
    testABrokenSampleDoesNotStay();
    std::printf("%s\n", g_failed ? "FAILED" : "PASSED");
    return g_failed ? 1 : 0;
}
