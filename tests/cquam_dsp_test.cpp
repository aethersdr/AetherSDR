// Standalone tests for the C-QUAM AM-stereo decoder core (CquamDsp, #176).
// Run: ./build/cquam_dsp_test
//
// A reference C-QUAM modulator synthesises the composite (envelope 1+L+R,
// phase of (1+L+R)+j(L-R+pilot)) so separation, pilot gating, carrier
// acquisition and both IQ source rates (Flex DAX IQ, KiwiSDR) are pinned
// without a radio or an over-the-air station.

#include "core/CquamDsp.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdio>
#include <functional>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using AetherSDR::CquamDsp;

namespace {

int g_failed = 0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-64s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
    if (!ok) {
        ++g_failed;
    }
}

struct Program {
    std::function<double(double)> left;
    std::function<double(double)> right;
    double pilot{0.04};          // fraction of full L-R modulation
    double carrierOffsetHz{0.0}; // carrier position relative to the IQ centre
    double carrierErrorHz{0.0};  // transmitter/receiver frequency error
    double phase0{0.7};
    double noiseRms{0.0};        // per-component, relative to carrier = 1
    double amplitude{0.3};
};

std::vector<float> modulate(const Program& p, double rate, double seconds, unsigned seed = 1)
{
    const int frames = static_cast<int>(rate * seconds);
    std::vector<float> iq(2 * static_cast<size_t>(frames));
    std::mt19937 rng(seed);
    std::normal_distribution<double> gauss(0.0, 1.0);
    for (int n = 0; n < frames; ++n) {
        const double t = n / rate;
        const double l = p.left ? p.left(t) : 0.0;
        const double r = p.right ? p.right(t) : 0.0;
        const double inPhase = 1.0 + l + r;
        const double quad = (l - r) + p.pilot * std::sin(kTwoPi * 25.0 * t);
        const double phi = std::atan2(quad, inPhase);
        const double carrierPhase = kTwoPi * (p.carrierOffsetHz + p.carrierErrorHz) * t + p.phase0;
        const double a = p.amplitude * inPhase;
        double I = a * std::cos(phi + carrierPhase);
        double Q = a * std::sin(phi + carrierPhase);
        if (p.noiseRms > 0.0) {
            I += p.amplitude * p.noiseRms * gauss(rng);
            Q += p.amplitude * p.noiseRms * gauss(rng);
        }
        iq[2 * static_cast<size_t>(n)] = static_cast<float>(I);
        iq[2 * static_cast<size_t>(n) + 1] = static_cast<float>(Q);
    }
    return iq;
}

struct Run {
    std::vector<float> left;
    std::vector<float> right;
    bool pilotLocked{false};
    bool carrierLocked{false};
    double firstPilotLockSec{-1.0};
    bool everPilotLocked{false};
};

// Feeds the IQ in irregular chunks, like network packets.
Run demodulate(CquamDsp& dsp, const std::vector<float>& iq)
{
    Run run;
    std::vector<float> out;
    const int frames = static_cast<int>(iq.size() / 2);
    static constexpr int kChunks[] = {256, 512, 97, 1024, 333};
    int pos = 0;
    int k = 0;
    while (pos < frames) {
        const int n = std::min(kChunks[k++ % 5], frames - pos);
        dsp.process(iq.data() + 2 * static_cast<size_t>(pos), n, out);
        for (size_t i = 0; i + 1 < out.size(); i += 2) {
            run.left.push_back(out[i]);
            run.right.push_back(out[i + 1]);
        }
        if (dsp.pilotLocked() && !run.everPilotLocked) {
            run.everPilotLocked = true;
            run.firstPilotLockSec = static_cast<double>(run.left.size()) / CquamDsp::kAudioRate;
        }
        pos += n;
    }
    run.pilotLocked = dsp.pilotLocked();
    run.carrierLocked = dsp.carrierLocked();
    return run;
}

// Amplitude of a tone in the last `seconds` of a channel.
double toneAmplitude(const std::vector<float>& x, double hz, double seconds)
{
    const size_t n = static_cast<size_t>(seconds * CquamDsp::kAudioRate);
    const size_t from = x.size() > n ? x.size() - n : 0;
    double re = 0.0;
    double im = 0.0;
    for (size_t i = from; i < x.size(); ++i) {
        const double ph = kTwoPi * hz * static_cast<double>(i) / CquamDsp::kAudioRate;
        re += x[i] * std::cos(ph);
        im -= x[i] * std::sin(ph);
    }
    return 2.0 * std::hypot(re, im) / static_cast<double>(x.size() - from);
}

double db(double ratio) { return 20.0 * std::log10(std::max(ratio, 1e-12)); }

std::string fmt(const char* f, double a, double b = 0.0)
{
    char buf[128];
    std::snprintf(buf, sizeof buf, f, a, b);
    return buf;
}

auto tone(double amp, double hz)
{
    return [amp, hz](double t) { return amp * std::sin(kTwoPi * hz * t); };
}

void testFlexSeparation()
{
    // L-only 400 Hz, R-only 1 kHz; carrier 3 kHz above the IQ centre, 6 Hz off.
    Program p;
    p.left = tone(0.4, 400.0);
    p.right = tone(0.4, 1000.0);
    p.carrierOffsetHz = 3000.0;
    p.carrierErrorHz = 6.0;
    CquamDsp dsp(48000.0);
    dsp.setFreqOffsetHz(3000.0f);
    const Run run = demodulate(dsp, modulate(p, 48000.0, 5.0));

    report("flex 48k: carrier locks", run.carrierLocked);
    report("flex 48k: pilot locks within 3 s", run.everPilotLocked && run.firstPilotLockSec < 3.0,
           fmt("t=%.2fs", run.firstPilotLockSec));
    const double l400 = toneAmplitude(run.left, 400.0, 1.0);
    const double r400 = toneAmplitude(run.right, 400.0, 1.0);
    const double r1k = toneAmplitude(run.right, 1000.0, 1.0);
    const double l1k = toneAmplitude(run.left, 1000.0, 1.0);
    report("flex 48k: L channel separation >= 30 dB", db(l400 / r400) >= 30.0,
           fmt("%.1f dB", db(l400 / r400)));
    report("flex 48k: R channel separation >= 30 dB", db(r1k / l1k) >= 30.0,
           fmt("%.1f dB", db(r1k / l1k)));
    // 40 % single-channel modulation → 0.4 * kOutputGain.
    const double expected = 0.4 * CquamDsp::kOutputGain;
    report("flex 48k: output level tracks modulation (±1 dB)",
           std::abs(db(l400 / expected)) < 1.0, fmt("L=%.3f want %.3f", l400, expected));
    report("flex 48k: 25 Hz pilot removed from audio (< -40 dB)",
           db(toneAmplitude(run.left, 25.0, 1.0) / expected) < -40.0,
           fmt("%.1f dB", db(toneAmplitude(run.left, 25.0, 1.0) / expected)));
}

void testKiwiRate()
{
    // KiwiSDR "iq": ~12 kHz complex, already centred on the carrier.
    Program p;
    p.left = tone(0.5, 700.0);
    p.carrierErrorHz = -4.0;
    CquamDsp dsp(12001.135);
    const Run run = demodulate(dsp, modulate(p, 12001.135, 5.0));
    report("kiwi 12k: pilot locks", run.pilotLocked, fmt("t=%.2fs", run.firstPilotLockSec));
    const double l = toneAmplitude(run.left, 700.0, 1.0);
    const double r = toneAmplitude(run.right, 700.0, 1.0);
    report("kiwi 12k: separation >= 30 dB", db(l / r) >= 30.0, fmt("%.1f dB", db(l / r)));
}

void testNoPilotStaysMono()
{
    // Stereo-modulated phase but no pilot → mono output, never "ST".
    Program p;
    p.left = tone(0.5, 400.0);
    p.pilot = 0.0;
    CquamDsp dsp(48000.0);
    const Run run = demodulate(dsp, modulate(p, 48000.0, 5.0));
    report("no pilot: never pilot-locked", !run.everPilotLocked);
    const double l = toneAmplitude(run.left, 400.0, 1.0);
    const double r = toneAmplitude(run.right, 400.0, 1.0);
    report("no pilot: L == R (mono fallback)", std::abs(db(l / r)) < 0.1,
           fmt("L=%.3f R=%.3f", l, r));
}

void testMonoStationWithNoise()
{
    // Ordinary mono AM in noise (15 dB carrier SNR in the 48 kHz window).
    Program p;
    p.left = tone(0.3, 500.0);
    p.right = tone(0.3, 500.0);
    p.pilot = 0.0;
    p.noiseRms = 0.12;
    CquamDsp dsp(48000.0);
    const Run run = demodulate(dsp, modulate(p, 48000.0, 6.0, 7));
    report("mono+noise: carrier still locks", run.carrierLocked);
    report("mono+noise: no false pilot lock", !run.everPilotLocked,
           fmt("pilot=%.4f", dsp.pilotLevel()));
}

void testNoiseOnly()
{
    std::vector<float> iq(2 * 48000 * 3);
    std::mt19937 rng(3);
    std::normal_distribution<double> gauss(0.0, 0.05);
    for (float& v : iq) {
        v = static_cast<float>(gauss(rng));
    }
    CquamDsp dsp(48000.0);
    const Run run = demodulate(dsp, iq);
    report("noise only: no carrier lock", !run.carrierLocked,
           fmt("coherence=%.2f", dsp.carrierCoherence()));
    report("noise only: no pilot lock", !run.everPilotLocked);
}

void testPilotLossDropsToMono()
{
    Program on;
    on.left = tone(0.4, 400.0);
    Program off = on;
    off.pilot = 0.0;
    CquamDsp dsp(48000.0);
    Run first = demodulate(dsp, modulate(on, 48000.0, 4.0));
    Run second = demodulate(dsp, modulate(off, 48000.0, 4.0));
    report("pilot loss: locked while present", first.pilotLocked);
    report("pilot loss: unlocks after pilot stops", !second.pilotLocked);
}

void testStrongStereoModulationKeepsLock()
{
    // Heavy, wideband L-R content must not drag the carrier loop off.
    Program p;
    p.left = [](double t) {
        return 0.45 * std::sin(kTwoPi * 60.0 * t) + 0.3 * std::sin(kTwoPi * 2300.0 * t);
    };
    p.right = [](double t) { return -0.45 * std::sin(kTwoPi * 60.0 * t); };
    p.carrierErrorHz = 15.0;
    CquamDsp dsp(96000.0);
    const Run run = demodulate(dsp, modulate(p, 96000.0, 6.0));
    report("heavy L-R @96k, 15 Hz error: carrier and pilot lock",
           run.carrierLocked && run.pilotLocked, fmt("offset=%.1f Hz", dsp.carrierOffsetHz()));
    const double l60 = toneAmplitude(run.left, 60.0, 1.0);
    const double r60 = toneAmplitude(run.right, 60.0, 1.0);
    report("heavy L-R: 60 Hz anti-phase content kept in both channels",
           l60 > 0.3 * 0.45 * CquamDsp::kOutputGain && r60 > 0.3 * 0.45 * CquamDsp::kOutputGain,
           fmt("L=%.3f R=%.3f", l60, r60));
}




void testPinchOffNoSpikes()
{
    // Processed broadcast audio drives the carrier to ~0 on negative peaks;
    // the L-R correction must not turn the noisy phase there into spikes.
    Program p;
    p.left = [](double t) { return 0.34 * std::sin(kTwoPi * 400.0 * t) + 0.17 * std::sin(kTwoPi * 1300.0 * t); };
    p.right = [](double t) { return 0.34 * std::sin(kTwoPi * 700.0 * t) + 0.17 * std::sin(kTwoPi * 1900.0 * t); };
    p.noiseRms = 0.03;
    double trough = 0.0;
    for (int n = 0; n < 12000; ++n) {
        const double t = n / 11999.02;
        trough = std::min(trough, p.left(t) + p.right(t));
    }
    CquamDsp dsp(11999.02);
    const Run run = demodulate(dsp, modulate(p, 11999.02, 5.0, 21));
    float peak = 0.0f;
    for (size_t i = run.left.size() / 2; i < run.left.size(); ++i) {
        peak = std::max({peak, std::fabs(run.left[i]), std::fabs(run.right[i])});
    }
    report("pinch-off + noise: no correction spikes (peak < 0.4)",
           run.pilotLocked && peak < 0.4f, fmt("trough=%.2f peak=%.2f", trough, peak));
}

void testAcquisitionRangeAndWeakPilot()
{
    // 50 Hz mistuning and a pilot at the 3 % low end of the injection spec.
    Program p;
    p.left = tone(0.3, 900.0);
    p.right = tone(0.2, 1500.0);
    p.pilot = 0.03;
    p.carrierErrorHz = 50.0;
    p.noiseRms = 0.02;
    CquamDsp dsp(48000.0);
    const Run run = demodulate(dsp, modulate(p, 48000.0, 6.0, 11));
    report("50 Hz error, 3 % pilot: locks within 4 s",
           run.everPilotLocked && run.firstPilotLockSec < 4.0 && run.pilotLocked,
           fmt("t=%.2fs offset=%.1f Hz", run.firstPilotLockSec, dsp.carrierOffsetHz()));
}

// Skywave: the signal plus a delayed copy of itself whose phase drifts.
std::vector<float> twoPath(const std::vector<float>& iq, double rate, double gain,
                           double delaySec, double driftHz)
{
    const size_t d = static_cast<size_t>(std::lround(delaySec * rate));
    std::vector<float> out = iq;
    for (size_t n = d; n < iq.size() / 2; ++n) {
        const double ph = kTwoPi * driftHz * static_cast<double>(n) / rate;
        const double c = gain * std::cos(ph);
        const double s = gain * std::sin(ph);
        const double I = iq[2 * (n - d)];
        const double Q = iq[2 * (n - d) + 1];
        out[2 * n] += static_cast<float>(I * c - Q * s);
        out[2 * n + 1] += static_cast<float>(I * s + Q * c);
    }
    return out;
}

struct Path {
    double gain;
    double delaySec;
    double driftHz;
};
constexpr Path kFadingPaths[] = {
    {0.7, 0.0005, 0.2}, {0.9, 0.001, 0.5}, {0.9, 0.002, 1.0}, {1.0, 0.001, 0.3}};

// Speech-like programme: a dense, non-harmonic set of tones from 60 Hz to
// 3 kHz (so the fading products fill the region around 25 Hz, as real audio
// does) under a syllabic envelope. Tabulated once: it is slow to synthesise.
double syllabic(double t)
{
    static const std::vector<double> table = [] {
        std::mt19937 rng(5);
        std::uniform_real_distribution<double> phase(0.0, kTwoPi);
        std::uniform_real_distribution<double> jitter(0.97, 1.03);
        std::vector<double> x(48000 * 20, 0.0);
        for (double hz = 60.0; hz < 3000.0; hz *= 1.09) {
            const double f = hz * jitter(rng);
            const double ph = phase(rng);
            const double a = 1.0 / std::sqrt(1.0 + hz / 300.0);
            for (size_t n = 0; n < x.size(); ++n) {
                x[n] += a * std::sin(kTwoPi * f * n / 48000.0 + ph);
            }
        }
        double sq = 0.0;
        for (const double v : x) {
            sq += v * v;
        }
        const double scale = 0.2 / std::sqrt(sq / x.size());
        for (size_t n = 0; n < x.size(); ++n) {
            const double s = n / 48000.0;
            const double env = 0.6 + 0.4 * std::sin(kTwoPi * 3.7 * s)
                                         * std::sin(kTwoPi * 0.9 * s + 1.0);
            x[n] = std::clamp(x[n] * scale * env, -0.48, 0.48);
        }
        return x;
    }();
    return table[static_cast<size_t>(t * 48000.0) % table.size()];
}

double lockedSeconds(const std::vector<float>& iq, double rate)
{
    CquamDsp dsp(rate);
    std::vector<float> out;
    const int frames = static_cast<int>(iq.size() / 2);
    int locked = 0;
    for (int pos = 0; pos < frames; pos += 480) {
        const int n = std::min(480, frames - pos);
        dsp.process(iq.data() + 2 * static_cast<size_t>(pos), n, out);
        if (dsp.pilotLocked()) {
            locked += n;
        }
    }
    return locked / rate;
}

void testFadingMonoStaysMono()
{
    // Selective fading turns a mono carrier's phase into L-R noise, part of it
    // near 25 Hz. That must not read as a pilot: the false stereo is anti-phase.
    Program p;
    p.left = syllabic;
    p.right = syllabic;
    p.pilot = 0.0;
    p.noiseRms = 0.01;
    for (const Path& path : kFadingPaths) {
        double locked = 0.0;
        for (const unsigned seed : {1u, 2u}) {
            const auto iq = twoPath(modulate(p, 48000.0, 120.0, seed), 48000.0,
                                    path.gain, path.delaySec, path.driftHz);
            locked += lockedSeconds(iq, 48000.0);
        }
        report("fading mono: no pilot lock", locked == 0.0,
               fmt("g=%.1f locked %.1f s of 240", path.gain, locked));
    }
}

void testFadingStereoStillLocks()
{
    // The same paths with a real pilot: a stereo station must still be found.
    Program p;
    p.left = syllabic;
    p.noiseRms = 0.01;
    for (const Path& path : kFadingPaths) {
        const auto iq = twoPath(modulate(p, 48000.0, 60.0), 48000.0,
                                path.gain, path.delaySec, path.driftHz);
        const double locked = lockedSeconds(iq, 48000.0);
        report("fading stereo: pilot still found", locked > 0.0,
               fmt("g=%.1f locked %.1f s of 60", path.gain, locked));
    }
}

} // namespace

void testZeroIqAfterLockStaysFinite()
{
    // A stopped DAX stream sends exact zeros. Once the filters have decayed to
    // 0 while the envelope average (80 ms time constant, about 1.5 s down to
    // the 1e-9 floor) is still up, the phase term is 0/0; a NaN there used to
    // latch in the carrier loop and reach the shared output mix. The gap that
    // trips it depends on the filter decay, so try several. The tone before the
    // zeros is 3 s long on purpose: at exactly 4 s or 5 s the same gaps happen
    // not to trip it.
    Program p;
    p.left = tone(0.4, 400.0);
    const std::vector<float> signal = modulate(p, 48000.0, 3.0);
    bool finite = true;
    bool relocked = true;
    for (const double gapSec : {0.3, 0.6, 0.9, 1.2, 1.4}) {
        CquamDsp dsp(48000.0);
        std::vector<float> iq = signal;
        iq.insert(iq.end(), static_cast<size_t>(2.0 * 48000.0 * gapSec), 0.0f);
        iq.insert(iq.end(), signal.begin(), signal.end());
        const Run run = demodulate(dsp, iq);
        for (size_t i = 0; i < run.left.size(); ++i) {
            finite = finite && std::isfinite(run.left[i]) && std::isfinite(run.right[i]);
        }
        relocked = relocked && run.carrierLocked && run.pilotLocked;
    }
    report("zeros after lock (0.3-1.4 s): every output sample stays finite", finite);
    report("zeros after lock: stereo locks again when the signal returns", relocked);
}

void testNonFiniteInputRecovers()
{
    // A corrupt payload (for example from a KiwiSDR) can carry NaN or inf. It
    // must not latch in the filters: the decoder has to relock on clean IQ.
    Program p;
    p.left = tone(0.4, 400.0);
    const std::vector<float> signal = modulate(p, 48000.0, 4.0);
    std::vector<float> iq = signal;
    std::vector<float> bad(2 * 480, 0.0f);   // 10 ms
    for (size_t i = 0; i + 1 < bad.size(); i += 8) {
        bad[i] = std::numeric_limits<float>::quiet_NaN();
        bad[i + 1] = std::numeric_limits<float>::infinity();
    }
    iq.insert(iq.end(), bad.begin(), bad.end());
    iq.insert(iq.end(), signal.begin(), signal.end());
    CquamDsp dsp(48000.0);
    const Run run = demodulate(dsp, iq);
    bool finite = true;
    for (size_t i = 0; i < run.left.size(); ++i) {
        finite = finite && std::isfinite(run.left[i]) && std::isfinite(run.right[i]);
    }
    report("non-finite input: every output sample stays finite", finite);
    report("non-finite input: stereo locks again on clean IQ",
           run.carrierLocked && run.pilotLocked);
    const double l400 = toneAmplitude(run.left, 400.0, 1.0);
    report("non-finite input: the tone is back after the burst", l400 > 0.1,
           fmt("L=%.3f", l400));
}

int main()
{
    testFlexSeparation();
    testKiwiRate();
    testNoPilotStaysMono();
    testMonoStationWithNoise();
    testNoiseOnly();
    testPilotLossDropsToMono();
    testStrongStereoModulationKeepsLock();
    testAcquisitionRangeAndWeakPilot();
    testPinchOffNoSpikes();
    testZeroIqAfterLockStaysFinite();
    testNonFiniteInputRecovers();
    testFadingMonoStaysMono();
    testFadingStereoStillLocks();
    std::printf("\n%s (%d failure%s)\n", g_failed ? "FAILED" : "PASSED", g_failed,
                g_failed == 1 ? "" : "s");
    return g_failed ? 1 : 0;
}
