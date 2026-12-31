// ClientCfc, the AetherTX stage around WDSP's CFC (RFC #4836): unity on a flat
// profile, a delay equal to the latency it reports at every FFT size, per-band
// gain, pre-comp and post-EQ, the range limits, an FFT-size change with no gap
// and no leaked block, a clean restart after re-enabling, and the live
// compression display. Socket-free; no radio, no audio device.

#include "core/ClientCfc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using AetherSDR::ClientCfc;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-66s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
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

std::vector<ClientCfc::Band> flat()
{
    return {{200.0f, 0.0f, 0.0f}, {1000.0f, 0.0f, 0.0f}, {4000.0f, 0.0f, 0.0f}};
}

std::unique_ptr<ClientCfc> makeCfc(int fftSize, const std::vector<ClientCfc::Band>& bands)
{
    auto cfc = std::make_unique<ClientCfc>();
    cfc->setFftSize(fftSize);
    cfc->setBands(bands);
    cfc->setPrecompDb(0.0f);  // the bands alone, not the first-enable profile
    cfc->setPostEqEnabled(false);
    cfc->setPostGainDb(0.0f);
    cfc->prepare(kRate);
    cfc->setEnabled(true);
    return cfc;
}

// Runs `seconds` of a sine through in 480-frame stereo blocks and returns the
// output's peak over the last quarter (steady state) divided by the input's.
double steadyGainDb(ClientCfc& cfc, double hz, double amplitude, double seconds = 1.5)
{
    const int total = static_cast<int>(seconds * kRate);
    std::vector<float> block(480 * 2);
    double peak = 0.0;
    for (int at = 0; at < total; at += 480) {
        for (int i = 0; i < 480; ++i) {
            const float v = static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * (at + i) / kRate));
            block[static_cast<std::size_t>(i) * 2] = v;
            block[static_cast<std::size_t>(i) * 2 + 1] = v;
        }
        cfc.process(block.data(), 480, 2);
        if (at >= total * 3 / 4) {
            for (int i = 0; i < 480; ++i) {
                peak = std::max(peak, std::fabs(static_cast<double>(block[static_cast<std::size_t>(i) * 2])));
            }
        }
    }
    return 20.0 * std::log10(std::max(peak, 1e-12) / amplitude);
}

void testDefaults()
{
    ClientCfc cfc;
    report("ships off", !cfc.isEnabled());
    const std::vector<ClientCfc::Band> tuned{{200.0f, 0.0f, 3.5f}, {600.0f, 0.0f, 3.5f},
                                             {1200.0f, 5.0f, -2.0f}, {2200.0f, 7.0f, -4.5f},
                                             {3500.0f, 8.0f, -5.5f}};
    report("first-enable profile is the tuned one",
           cfc.bands() == tuned && ClientCfc::defaultBands() == tuned);
    report("post-EQ on, pre-comp 28 dB, post gain -29 dB",
           cfc.postEqEnabled() && cfc.precompDb() == 28.0f && cfc.postGainDb() == -29.0f);
    report("FFT size defaults to 2048 (43 ms)", cfc.fftSize() == 2048);
}

// Voiced syllables, four a second and unlike in loudness, with a pause after
// every sixth: 120 Hz harmonics through three formants, peaking at -9 dBFS. The
// harmonics' phases spread a little, so that the average lies 19 dB under the
// peak, as in recorded speech (20 dB); in phase it would be 23.
std::vector<float> speechLike(double seconds)
{
    constexpr std::array<double, 6> kSyllable{1.0, 0.5, 0.8, 0.35, 0.65, 0.25};
    std::vector<float> x(static_cast<std::size_t>(seconds * kRate));
    float peak = 0.0f;
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double t = static_cast<double>(i) / kRate;
        const int syllable = static_cast<int>(t * 4.0);
        if (syllable % 7 == 6) {
            continue;
        }
        double v = 0.0;
        for (int h = 1; h * 120.0 < 4000.0; ++h) {
            const double hz = h * 120.0;
            const auto formant = [hz](double at, double width, double level) {
                return level / (1.0 + (hz - at) * (hz - at) / (width * width));
            };
            v += (formant(500.0, 120.0, 1.0) + formant(1500.0, 150.0, 0.35)
                  + formant(2500.0, 200.0, 0.18) + 0.02)
                 * std::cos(2.0 * kPi * hz * t + 0.02 * h * h);
        }
        const double rise = std::sin(kPi * (t * 4.0 - syllable));
        x[i] = static_cast<float>(v * rise * rise * kSyllable[static_cast<std::size_t>(syllable % 7)]);
        peak = std::max(peak, std::fabs(x[i]));
    }
    const float scale = std::pow(10.0f, -9.0f / 20.0f) / peak;
    for (float& v : x) {
        v *= scale;
    }
    return x;
}

// The first-enable profile works on ordinary speech and does not make it louder.
void testDefaultsOnSpeech()
{
    ClientCfc cfc;
    cfc.prepare(kRate);
    cfc.setEnabled(true);
    cfc.setCompressionDisplayEnabled(true);
    const std::vector<float> in = speechLike(7.0);
    std::vector<float> out = in;
    double most = 0.0;
    double sum = 0.0;
    int blocks = 0;
    for (std::size_t at = 0; at < out.size(); at += 480) {
        cfc.process(out.data() + at, 480, 1);
        AetherSDR::CfcLive live;
        if (cfc.readLive(live)) {
            const double held = -*std::min_element(live.gainDb.begin(), live.gainDb.end());
            most = std::max(most, held);
            sum += held;
            ++blocks;
        }
    }
    const auto power = [](const std::vector<float>& x) {
        double p = 0.0;
        for (float v : x) {
            p += static_cast<double>(v) * v;
        }
        return p;
    };
    const double louder = 10.0 * std::log10(power(out) / power(in));
    report("the defaults hold something back on speech at -9 dBFS",
           most > 3.0 && blocks > 0 && sum / blocks > 1.0,
           fmt("up to %.1f dB, %.1f dB on average", most, sum / std::max(blocks, 1)));
    report("and keep its average loudness within 1 dB", std::fabs(louder) < 1.0,
           fmt("%+.2f dB", louder));
}

// Post-EQ off, or switched off while talking, is another tone and not a jump.
void testPostEqOffOnSpeech()
{
    const std::vector<float> in = speechLike(7.0);
    const auto run = [&in](std::size_t offAt) {
        ClientCfc cfc;
        cfc.prepare(kRate);
        cfc.setEnabled(true);
        std::vector<float> out = in;
        for (std::size_t at = 0; at < out.size(); at += 480) {
            cfc.setPostEqEnabled(at < offAt);
            cfc.process(out.data() + at, 480, 1);
        }
        return out;
    };
    const auto peak = [](const std::vector<float>& x) {
        float p = 0.0f;
        for (float v : x) {
            p = std::max(p, std::fabs(v));
        }
        return static_cast<double>(p);
    };
    const auto power = [](const std::vector<float>& x) {
        double p = 0.0;
        for (float v : x) {
            p += static_cast<double>(v) * v;
        }
        return p;
    };
    const std::vector<float> on = run(in.size());
    const std::vector<float> off = run(0);
    const std::vector<float> switched = run(in.size() / 480 / 2 * 480);
    const double louder = 10.0 * std::log10(power(off) / power(on));
    const double higher = 20.0 * std::log10(std::max(peak(off), peak(switched)) / peak(on));
    report("post-EQ off changes the loudness of speech by less than 3 dB",
           std::fabs(louder) < 3.0 && on != off, fmt("%+.2f dB", louder));
    report("and its peak by no more than 6 dB, also when switched while talking", higher < 6.0,
           fmt("%+.2f dB", higher));
}

void testUnityAndDelay()
{
    for (int fft : {2048, 4096, 8192, 16384}) {
        auto cfc = makeCfc(fft, flat());
        // Mono, so the delay is easy to read: one impulse, then silence.
        const int total = fft + 4096;
        std::vector<float> x(static_cast<std::size_t>(total), 0.0f);
        x[100] = 0.01f;
        for (int at = 0; at < total; at += 480) {
            cfc->process(x.data() + at, std::min(480, total - at), 1);
        }
        int peakAt = -1;
        float peak = 0.0f;
        for (int i = 0; i < total; ++i) {
            if (std::fabs(x[static_cast<std::size_t>(i)]) > peak) {
                peak = std::fabs(x[static_cast<std::size_t>(i)]);
                peakAt = i;
            }
        }
        const std::string name = "FFT " + std::to_string(fft) + ": delay equals latencyFrames()";
        report(name.c_str(), peakAt - 100 == cfc->latencyFrames() && cfc->latencyFrames() == fft,
               fmt("delay %.0f, reported %.0f", peakAt - 100, cfc->latencyFrames()));
    }
    auto cfc = makeCfc(2048, flat());
    const double g = steadyGainDb(*cfc, 1000.0, 0.1);
    report("flat profile passes a tone at unity", std::fabs(g) < 0.1, fmt("%+.3f dB", g));
}

void testPerBandGain()
{
    // 20 dB from 800 to 1250 Hz only. A quiet tone is raised there and nowhere else; a
    // loud one at 1 kHz is held at the block's ceiling instead.
    const std::vector<ClientCfc::Band> peak{{200.0f, 0.0f, 0.0f}, {600.0f, 0.0f, 0.0f},
                                            {800.0f, 20.0f, 0.0f}, {1250.0f, 20.0f, 0.0f},
                                            {1500.0f, 0.0f, 0.0f}, {4000.0f, 0.0f, 0.0f}};
    auto atBand = makeCfc(2048, peak);
    const double quietAt1k = steadyGainDb(*atBand, 1000.0, 0.001);
    auto offBand = makeCfc(2048, peak);
    const double quietAt3k = steadyGainDb(*offBand, 3000.0, 0.001);
    auto loud = makeCfc(2048, peak);
    const double loudAt1k = steadyGainDb(*loud, 1000.0, 0.5);
    report("a band's compression raises a quiet tone by its level", std::fabs(quietAt1k - 20.0) < 1.0,
           fmt("%+.2f dB at 1 kHz", quietAt1k));
    report("and leaves other frequencies alone", std::fabs(quietAt3k) < 0.5,
           fmt("%+.2f dB at 3 kHz", quietAt3k));
    report("a loud tone in that band is held, not raised 20 dB", loudAt1k < 10.0,
           fmt("%+.2f dB at 1 kHz, 0.5 in", loudAt1k));

    auto pre = makeCfc(2048, flat());
    pre->setPrecompDb(10.0f);
    const double preLow = steadyGainDb(*pre, 500.0, 0.001);
    auto pre2 = makeCfc(2048, flat());
    pre2->setPrecompDb(10.0f);
    const double preHigh = steadyGainDb(*pre2, 2500.0, 0.001);
    report("pre-comp raises every frequency alike",
           std::fabs(preLow - 10.0) < 1.0 && std::fabs(preHigh - 10.0) < 1.0,
           fmt("%+.2f dB at 500 Hz, %+.2f dB at 2.5 kHz", preLow, preHigh));
}

void testPostEq()
{
    const std::vector<ClientCfc::Band> plus6{{200.0f, 0.0f, 6.0f}, {1000.0f, 0.0f, 6.0f},
                                             {4000.0f, 0.0f, 6.0f}};
    auto off = makeCfc(2048, plus6);
    const double gOff = steadyGainDb(*off, 1000.0, 0.01);
    auto on = makeCfc(2048, plus6);
    on->setPostEqEnabled(true);
    const double gOn = steadyGainDb(*on, 1000.0, 0.01);
    auto gained = makeCfc(2048, plus6);
    gained->setPostEqEnabled(true);
    gained->setPostGainDb(3.0f);
    const double gGain = steadyGainDb(*gained, 1000.0, 0.01);
    auto alone = makeCfc(2048, plus6);
    alone->setPostGainDb(-30.0f);
    const double gAlone = steadyGainDb(*alone, 1000.0, 0.01);
    report("post gain works with post-EQ off", std::fabs(gAlone + 30.0) < 0.2,
           fmt("%+.2f dB", gAlone));
    report("post-EQ off ignores its curve", std::fabs(gOff) < 0.1, fmt("%+.2f dB", gOff));
    report("post-EQ on applies it", std::fabs(gOn - 6.0) < 0.2, fmt("%+.2f dB", gOn));
    report("post gain adds to it", std::fabs(gGain - 9.0) < 0.2, fmt("%+.2f dB", gGain));
}

void testRangeLimits()
{
    ClientCfc cfc;
    cfc.setFftSize(100);
    const int low = cfc.fftSize();
    cfc.setFftSize(99999);
    const int high = cfc.fftSize();
    cfc.setFftSize(1024);  // the old minimum, as an older profile saved it
    const int old1024 = cfc.fftSize();
    cfc.setFftSize(2800);
    const int near2048 = cfc.fftSize();
    cfc.setFftSize(3300);
    const int near4096 = cfc.fftSize();
    report("FFT size snaps to a power of two in 2048..16384; a saved 1024 loads as 2048",
           low == 2048 && high == 16384 && old1024 == 2048 && near2048 == 2048 && near4096 == 4096);

    cfc.setPrecompDb(50.0f);
    const float preHigh = cfc.precompDb();
    cfc.setPrecompDb(-5.0f);
    const float preLow = cfc.precompDb();
    cfc.setPrecompDb(std::numeric_limits<float>::quiet_NaN());
    report("pre-comp clamps to 0..36 dB; NaN becomes the default",
           preHigh == 36.0f && preLow == 0.0f && cfc.precompDb() == ClientCfc::kDefaultPrecompDb);

    cfc.setPostGainDb(30.0f);
    const float gainHigh = cfc.postGainDb();
    cfc.setPostGainDb(-50.0f);
    report("post gain clamps to -40..+20 dB", gainHigh == 20.0f && cfc.postGainDb() == -40.0f);

    cfc.setBands({{20000.0f, 50.0f, 50.0f}, {1.0f, -3.0f, -50.0f}});
    const auto clamped = cfc.bands();
    report("bands clamp and sort",
           clamped.size() == 2 && clamped[0] == ClientCfc::Band{10.0f, 0.0f, -20.0f}
               && clamped[1] == ClientCfc::Band{9990.0f, 20.0f, 20.0f});

    cfc.setBands({{500.0f, 3.0f, 0.0f}});
    report("fewer than two bands falls back to the default profile",
           cfc.bands() == ClientCfc::defaultBands());

    std::vector<ClientCfc::Band> twelve;
    for (int i = 0; i < 12; ++i) {
        twelve.push_back({100.0f * (i + 1), 1.0f, 0.0f});
    }
    cfc.setBands(twelve);
    report("more than ten bands keeps the first ten", cfc.bands().size() == 10);
}

void testFftSizeChangeWhileRunning()
{
    const int before = ClientCfc::liveBlockCount();
    {
        auto cfc = makeCfc(2048, flat());
        std::vector<float> block(480 * 2);
        bool finite = true;
        double quietestAfterFill = 1.0;
        long n = 0;
        for (int b = 0; b < 400; ++b) {  // 4 s
            if (b == 100) {
                cfc->setFftSize(4096);
            }
            for (int i = 0; i < 480; ++i, ++n) {
                const float v = static_cast<float>(0.1 * std::sin(2.0 * kPi * 1000.0 * n / kRate));
                block[static_cast<std::size_t>(i) * 2] = v;
                block[static_cast<std::size_t>(i) * 2 + 1] = v;
            }
            cfc->process(block.data(), 480, 2);
            double blockPeak = 0.0;
            for (float v : block) {
                finite = finite && std::isfinite(v);
                blockPeak = std::max(blockPeak, std::fabs(static_cast<double>(v)));
            }
            if (b > 10) {
                quietestAfterFill = std::min(quietestAfterFill, blockPeak);
            }
        }
        cfc->collectRetiredBlocks();
        report("an FFT change mid-stream stays finite", finite);
        report("and has no gap: every 10 ms block keeps the tone", quietestAfterFill > 0.09,
               fmt("quietest block peak %.4f", quietestAfterFill));
        report("and the reported latency follows it", cfc->latencyFrames() == 4096);
        report("and only the live block remains", ClientCfc::liveBlockCount() == before + 1,
               fmt("%.0f live", ClientCfc::liveBlockCount()));
    }
    report("destroying the stage frees every block", ClientCfc::liveBlockCount() == before);
}

void testReenableStartsClean()
{
    auto cfc = makeCfc(2048, flat());
    steadyGainDb(*cfc, 1000.0, 0.5, 0.5);
    cfc->setEnabled(false);
    cfc->setEnabled(true);
    std::vector<float> silence(480, 0.0f);
    cfc->process(silence.data(), 480, 1);
    const bool clean = std::all_of(silence.begin(), silence.end(), [](float v) { return v == 0.0f; });
    report("re-enabling does not replay audio from the last run", clean);
}

void testCompressionDisplay()
{
    const std::vector<ClientCfc::Band> peak{{200.0f, 0.0f, 0.0f}, {600.0f, 0.0f, 0.0f},
                                            {800.0f, 20.0f, 0.0f}, {1250.0f, 20.0f, 0.0f},
                                            {1500.0f, 0.0f, 0.0f}, {4000.0f, 0.0f, 0.0f}};
    auto cfc = makeCfc(2048, peak);
    std::array<float, ClientCfc::kDisplayPoints> display{};
    report("nothing is displayed before it is asked for", !cfc->compressionDisplay(display));
    cfc->setCompressionDisplayEnabled(true);
    steadyGainDb(*cfc, 1000.0, 0.5);
    const bool got = cfc->compressionDisplay(display);
    // The most compression shown between two frequencies.
    const auto most = [&](double fromHz, double toHz) {
        float m = 0.0f;
        for (int i = 0; i < ClientCfc::kDisplayPoints; ++i) {
            const double hz = 24000.0 * i / (ClientCfc::kDisplayPoints - 1);
            if (hz >= fromHz && hz <= toHz) {
                m = std::max(m, display[static_cast<std::size_t>(i)]);
            }
        }
        return m;
    };
    report("the display shows compression at the loud band and none away from it",
           got && most(900.0, 1100.0) > 6.0f && most(2500.0, 3500.0) < 0.5f,
           fmt("%.1f dB near 1 kHz, %.1f dB near 3 kHz", most(900.0, 1100.0), most(2500.0, 3500.0)));

    // The same frame at the snapshot's points: 1 kHz at -6 dBFS is 14 dB over
    // what a +20 dB curve lets through.
    AetherSDR::CfcLive live;
    const bool read = cfc->readLive(live);
    int loudest = 0;
    float quietest = 0.0f;
    for (int i = 0; i < AetherSDR::CfcLive::kPoints; ++i) {
        if (live.inputDb[static_cast<std::size_t>(i)] > live.inputDb[static_cast<std::size_t>(loudest)]) {
            loudest = i;
        }
        if (AetherSDR::CfcLive::pointHz(i) > 2500.0f) {
            quietest = std::min(quietest, live.gainDb[static_cast<std::size_t>(i)]);
        }
    }
    const auto at = static_cast<std::size_t>(loudest);
    report("the live points show the tone where it is, and its compression",
           read && live.frames > 100 && std::fabs(live.frameMs - 10.67f) < 0.1f
               && std::fabs(AetherSDR::CfcLive::pointHz(loudest) - 1000.0f) < 60.0f
               && live.inputDb[at] < 0.0f && live.inputDb[at] > -12.0f
               && std::fabs(live.gainDb[at] + 20.0f + live.inputDb[at]) < 1.0f && quietest > -0.5f,
           fmt("%.1f dB in, %.1f dB", live.inputDb[at], live.gainDb[at]));
}

void testABrokenSampleDoesNotStay()
{
    auto cfc = std::make_unique<AetherSDR::ClientCfc>();
    cfc->prepare(kRate);
    cfc->setEnabled(true);
    bool finite = true;
    float loudest = 0.0f;
    for (int block = 0; block < 100; ++block) {
        std::vector<float> audio(480, 0.1f);
        if (block == 5) {
            audio[7] = std::numeric_limits<float>::quiet_NaN();
            audio[8] = std::numeric_limits<float>::infinity();
        }
        cfc->process(audio.data(), 480, 1);
        for (float v : audio) {
            finite = finite && std::isfinite(v);
            loudest = std::max(loudest, std::fabs(v));
        }
    }
    report("a NaN and an infinity in the input never come out", finite && loudest > 0.0f, {});
}

}  // namespace

int main()
{
    testDefaults();
    testDefaultsOnSpeech();
    testPostEqOffOnSpeech();
    testUnityAndDelay();
    testPerBandGain();
    testPostEq();
    testRangeLimits();
    testFftSizeChangeWhileRunning();
    testReenableStartsClean();
    testCompressionDisplay();
    testABrokenSampleDoesNotStay();
    std::printf("%s\n", g_failed ? "FAILED" : "PASSED");
    return g_failed ? 1 : 0;
}
