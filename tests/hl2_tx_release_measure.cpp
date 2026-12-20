// Measurement, not a pass/fail test: the transient when the owner policy lets a
// radio (WDSP TXA) voice stage go mid-over, and the level of a function done by
// the radio against the same function done by the AetherTX strip. Offline,
// through the real Hl2TxDsp and WdspChannel; no socket, no radio, nothing keyed.
//
//   (1) strip takes a function mid-over. As the policy now runs it the strip
//       is told the radio holds the function (Hl2TxDsp::radioHeldFunctions) and
//       skips it: the facts say suppressed, the radio keeps it, the input is
//       unchanged ("strip-takes"). The race the hold cannot close: the strip
//       ran it before it heard the hold, the facts say ran, the radio releases
//       ("strip-takes-race", and "-with-onset" with the strip's own output).
//   (2) closed voice gate: setMode(Digu) before chunk kEvent while keyed.
//   A release ramps the stage to neutral over Config::txStageReleaseRampBlocks
//   (argv[2], default the Config's) and drops its flag at the next over;
//   "neutral-vs-off" runs each stage at its neutral setting all over.
//   (3) the strip (ClientEq / ClientComp at 24 kHz, mono) in front of Hl2TxDsp
//       with nothing wanted, against the raw stimulus with the radio stage on.
//
// Prints one JSON object per line on stdout; with a second argument, writes the
// 100 ms event windows (interleaved float32 I,Q) of the event run and control A
// into that directory. The click definition and the metric definitions are in
// hl2-lab streams/bench-runner/runs/maxi-release-steps-2026-11/RESULT.md and were
// fixed before this ran. Paced at real time like hl2_tx_voice_identity_test; a
// run with any fault block is retried.

#include "core/ClientComp.h"
#include "core/ClientEq.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

using AetherSDR::ClientComp;
using AetherSDR::ClientEq;
using AetherSDR::TxAudioSource;
using AetherSDR::TxStripFacts;
using AetherSDR::TxVoiceFunction;
using AetherSDR::hl2::Hl2TxDsp;
using Mode = WdspChannel::Mode;
using Stages = WdspChannel::TxVoiceStages;
using Iq = std::vector<std::complex<float>>;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kInRate = 24000.0;
constexpr double kOutRate = 48000.0;
constexpr std::size_t kChunk = 240;     // 10 ms at 24 kHz
constexpr std::size_t kChunks = 200;    // 2.0 s per over
constexpr std::size_t kEvent = 100;     // event before this chunk: 1.000 s of input

// ── stimuli, 24 kHz mono ─────────────────────────────────────────────────────

std::vector<float> toneStim()
{
    std::vector<float> x(kChunk * kChunks);
    for (std::size_t n = 0; n < x.size(); ++n)
        x[n] = static_cast<float>(0.5 * std::sin(2.0 * kPi * 1000.0 * n / kInRate));
    return x;
}

std::vector<float> twoToneStim()
{
    std::vector<float> x(kChunk * kChunks);
    for (std::size_t n = 0; n < x.size(); ++n) {
        const double t = n / kInRate;
        x[n] = static_cast<float>(0.25 * std::sin(2.0 * kPi * 700.0 * t)
                                  + 0.25 * std::sin(2.0 * kPi * 1900.0 * t));
    }
    return x;
}

// Glottal-flow-derivative pulse train (asymmetric peaks, as voice has), f0 with
// vibrato and drift, three moving formants, a 3.25 Hz syllable envelope that
// peaks at the event (1.0 s), a little breath noise. Peak normalised to 0.6.
std::vector<float> voiceStim()
{
    const std::size_t N = kChunk * kChunks;
    std::vector<double> src(N);
    double phase = 0.0, prevG = 0.0;
    std::uint32_t lcg = 0x2545F491u;
    for (std::size_t n = 0; n < N; ++n) {
        const double t = n / kInRate;
        const double f0 = 120.0 * (1.0 + 0.08 * std::sin(2.0 * kPi * 0.7 * t)
                                   + 0.03 * std::sin(2.0 * kPi * 5.3 * t));
        phase += f0 / kInRate;
        phase -= std::floor(phase);
        double g = 0.0;
        if (phase < 0.4)
            g = 0.5 * (1.0 - std::cos(kPi * phase / 0.4));
        else if (phase < 0.56)
            g = std::cos(kPi * (phase - 0.4) / 0.32);
        const double dg = g - prevG;
        prevG = g;
        lcg = lcg * 1664525u + 1013904223u;
        const double noise = (static_cast<double>(lcg >> 8) / 16777216.0 - 0.5) * 0.004;
        src[n] = dg + noise;
    }
    // Formants: two-pole resonators, centre moving slowly (a diphthong).
    std::vector<double> y(N, 0.0);
    struct Res { double f0, f1, bw, y1 = 0, y2 = 0; };
    Res res[3] = {{550, 750, 80}, {1100, 1700, 100}, {2400, 2600, 130}};
    for (std::size_t n = 0; n < N; ++n) {
        const double t = n / kInRate;
        const double m = 0.5 + 0.5 * std::sin(2.0 * kPi * 0.6 * t);
        double acc = 0.0;
        for (auto& r : res) {
            const double fc = r.f0 + (r.f1 - r.f0) * m;
            const double rad = std::exp(-kPi * r.bw / kInRate);
            const double a1 = 2.0 * rad * std::cos(2.0 * kPi * fc / kInRate);
            const double a2 = -rad * rad;
            const double out = (1.0 - rad) * src[n] + a1 * r.y1 + a2 * r.y2;
            r.y2 = r.y1;
            r.y1 = out;
            acc += out;
        }
        const double s = std::sin(2.0 * kPi * 3.25 * t);
        const double env = 0.08 + 0.92 * std::pow(std::max(0.0, s), 0.6);
        y[n] = acc * env;
    }
    double peak = 0.0;
    for (double v : y) peak = std::max(peak, std::fabs(v));
    std::vector<float> x(N);
    for (std::size_t n = 0; n < N; ++n) x[n] = static_cast<float>(0.6 * y[n] / peak);
    return x;
}

// ── stages ───────────────────────────────────────────────────────────────────

// The strip's EQ: two peaking bands. The radio's EQ is this curve sampled.
void stripEqBands(ClientEq& eq)
{
    ClientEq::BandParams hi;
    hi.freqHz = 2000.0f; hi.gainDb = 6.0f; hi.q = 0.9f; hi.type = ClientEq::FilterType::Peak;
    ClientEq::BandParams lo;
    lo.freqHz = 400.0f; lo.gainDb = -4.0f; lo.q = 1.0f; lo.type = ClientEq::FilterType::Peak;
    eq.setBand(0, hi);
    eq.setBand(1, lo);
    eq.setActiveBandCount(2);
    eq.setMasterGain(1.0f);
}

double stripEqDb(double hz)
{
    ClientEq eq;
    stripEqBands(eq);
    const double f = std::min(hz, kInRate / 2.0 - 10.0);
    return ClientEq::bandMagnitudeDb(eq.band(0), static_cast<float>(f), kInRate)
         + ClientEq::bandMagnitudeDb(eq.band(1), static_cast<float>(f), kInRate);
}

WdspChannel::TxEq radioEq()
{
    WdspChannel::TxEq eq;
    eq.enabled = true;
    std::vector<double> f;
    for (int h = 0; h <= 4000; h += 100) f.push_back(h);
    for (double h : {5000.0, 6000.0, 8000.0, 10000.0, 12000.0, 24000.0}) f.push_back(h);
    for (double h : f) eq.bands.push_back({h, stripEqDb(h)});
    return eq;
}

const char* kStageNames[] = {"phrot", "eq", "leveler", "cfc", "comp", "all"};
constexpr TxVoiceFunction kStageFn[] = {TxVoiceFunction::PhaseRotator, TxVoiceFunction::Eq,
                                        TxVoiceFunction::Leveler, TxVoiceFunction::Cfc,
                                        TxVoiceFunction::Compressor};

Stages stageSet(int which)   // 0..4 one stage, 5 all five
{
    Stages s;
    auto on = [&](int i) { return which == i || which == 5; };
    if (on(0)) s.phaseRotator = {true, 338.0, 8};
    if (on(1)) s.eq = radioEq();
    if (on(2)) s.leveler = {true, 5.0, 1, 500};
    if (on(3)) {
        s.cfc.enabled = true;
        s.cfc.precompDb = 6.0;
        for (const auto& [hz, c] : {std::pair{200.0, 4.0}, std::pair{1000.0, 6.0},
                                    std::pair{2000.0, 6.0}, std::pair{3000.0, 4.0},
                                    std::pair{4000.0, 4.0}})
            s.cfc.points.push_back({hz, c, 0.0});
    }
    if (on(4)) s.compressor = {true, 10.0, false};
    return s;
}

// ── one over through Hl2TxDsp ────────────────────────────────────────────────

struct Script {
    std::vector<float> audio;
    Stages wanted;
    std::function<TxStripFacts(const Hl2TxDsp&, std::size_t)> strip =
        [](const Hl2TxDsp&, std::size_t) {
            return TxStripFacts::assumedFor(TxAudioSource::Microphone);
        };
    std::function<void(Hl2TxDsp&, std::size_t)> before = [](Hl2TxDsp&, std::size_t) {};
};

struct Out {
    Iq iq;
    bool ok = false;
    bool stagesOnAfter = false;   // the channel's applied set at the end of the over
    bool compOnAfter = false;     // the compressor's run flag at the end of the over
    int attempts = 0;
    // Wall time of each processAudioBlock call (a keyed ramp's pushes run
    // inside it, on the calling thread), and the fault and stall-drop blocks
    // of every attempt, retried ones included.
    std::vector<double> blockMs;
    unsigned long long faultsAllAttempts = 0;
};

int g_rampBlocks = Hl2TxDsp::Config{}.txStageReleaseRampBlocks;

Out runOnce(const Script& s, unsigned long long* faults)
{
    TxTestAuthority authority;
    Hl2TxDsp tx;
    Hl2TxDsp::Config cfg;
    cfg.mode = Mode::Usb;
    cfg.filterLowHz = 300.0;
    cfg.filterHighHz = 2700.0;
    cfg.txStages = s.wanted;
    cfg.txStageReleaseRampBlocks = g_rampBlocks;
    Out out;
    std::string err;
    if (!tx.configure(cfg, &err)) {
        std::fprintf(stderr, "configure: %s\n", err.c_str());
        return out;
    }
    tx.setMicGain(1.0);
    QObject::connect(&tx, &Hl2TxDsp::iqReady, &tx,
                     [&](const Iq& iq) { out.iq.insert(out.iq.end(), iq.begin(), iq.end()); });
    for (std::size_t k = 0; k < kChunks; ++k) {
        s.before(tx, k);
        std::vector<float> chunk(s.audio.begin() + k * kChunk, s.audio.begin() + (k + 1) * kChunk);
        const TxStripFacts facts = s.strip(tx, k);
        const auto t0 = std::chrono::steady_clock::now();
        tx.processAudioBlock(chunk, TxAudioSource::Microphone, authority.context, facts);
        out.blockMs.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        std::this_thread::sleep_for(std::chrono::duration<double>(kChunk / kInRate));
    }
    *faults = tx.modulatorFaultBlocks() + tx.txVoiceStageFailures();
    const Stages* applied = tx.appliedTxVoiceStages();
    out.stagesOnAfter = applied && applied->anyEnabled();
    out.compOnAfter = applied && applied->compressor.enabled;
    out.ok = true;
    return out;
}

Out run(const Script& s)
{
    unsigned long long faultsSeen = 0;
    for (int attempt = 1; attempt <= 4; ++attempt) {
        unsigned long long faults = 0;
        Out o = runOnce(s, &faults);
        o.attempts = attempt;
        faultsSeen += faults;
        o.faultsAllAttempts = faultsSeen;
        if (o.ok && faults == 0) return o;
        std::fprintf(stderr, "RETRY attempt %d: %llu fault(s)\n", attempt, faults);
    }
    return {};
}

// ── analysis ─────────────────────────────────────────────────────────────────

void fft(std::vector<std::complex<double>>& a)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * kPi / static_cast<double>(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0);
            for (std::size_t j = 0; j < len / 2; ++j) {
                const auto u = a[i + j], v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

struct Spec { double inband = 0, oob = 0, plus = 0, minus = 0; };

// sign: +1 or -1 = which sideband is "in band"; 0 = just report plus/minus.
Spec spectrum(const Iq& x, long start, long len, int sign)
{
    std::size_t n = 1;
    while (n < static_cast<std::size_t>(len)) n <<= 1;
    std::vector<std::complex<double>> a(n, 0.0);
    for (long i = 0; i < len; ++i) {
        const long k = start + i;
        if (k < 0 || k >= static_cast<long>(x.size())) continue;
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * i / (len - 1));
        a[static_cast<std::size_t>(i)] = std::complex<double>(x[k]) * w;
    }
    fft(a);
    Spec s;
    for (std::size_t k = 0; k < n; ++k) {
        const double f = (k <= n / 2 ? static_cast<double>(k) : static_cast<double>(k) - n) * kOutRate / n;
        const double e = std::norm(a[k]);
        const bool bandP = f >= 100.0 && f <= 2900.0;
        const bool bandM = f <= -100.0 && f >= -2900.0;
        if (bandP) s.plus += e;
        if (bandM) s.minus += e;
        const bool in = sign > 0 ? bandP : sign < 0 ? bandM : false;
        (in ? s.inband : s.oob) += e;
    }
    return s;
}

double rms(const Iq& x, long a, long b)
{
    double acc = 0; long n = 0;
    for (long i = std::max(0L, a); i < std::min<long>(b, x.size()); ++i, ++n) acc += std::norm(x[i]);
    return n ? std::sqrt(acc / n) : 0.0;
}
double peak(const Iq& x, long a, long b)
{
    double p = 0;
    for (long i = std::max(0L, a); i < std::min<long>(b, x.size()); ++i) p = std::max(p, (double)std::abs(x[i]));
    return p;
}
double maxDelta(const Iq& x, long a, long b)
{
    double p = 0;
    for (long i = std::max(1L, a); i < std::min<long>(b, x.size()); ++i)
        p = std::max(p, (double)std::abs(x[i] - x[i - 1]));
    return p;
}
double db20(double r) { return 20.0 * std::log10(std::max(r, 1e-300)); }
double db10(double r) { return 10.0 * std::log10(std::max(r, 1e-300)); }

struct Overs { long count = 0; double maxComp = 0.0; };
Overs int16Overs(const Iq& x)
{
    Overs o;
    for (const auto& v : x) {
        const double m = std::max(std::fabs(v.real()), std::fabs(v.imag()));
        o.maxComp = std::max(o.maxComp, m);
        if (m >= 1.0) ++o.count;
    }
    return o;
}

long firstDiff(const Iq& a, const Iq& b)
{
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i)
        if (std::abs(a[i] - b[i]) > 1e-6) return static_cast<long>(i);
    return -1;
}

void writeWindow(const std::string& dir, const std::string& name, const Iq& x, long a, long b)
{
    if (dir.empty()) return;
    std::ofstream f(dir + "/" + name + ".f32", std::ios::binary);
    for (long i = a; i < b; ++i) {
        const float v[2] = {i >= 0 && i < (long)x.size() ? x[i].real() : 0.0f,
                            i >= 0 && i < (long)x.size() ? x[i].imag() : 0.0f};
        f.write(reinterpret_cast<const char*>(v), sizeof v);
    }
}

// Block-call timing: the largest processAudioBlock wall time in the event's
// chunks (kEvent .. kEvent+7, which hold every push of a ramp up to 7 blocks)
// and over the rest of the over after the first 5 chunks (the channel's warm-up),
// for the event run and control A; plus the fault blocks of every attempt.
std::string timingJson(const Out& ev, const Out& A)
{
    const auto maxIn = [](const std::vector<double>& v, std::size_t a, std::size_t b) {
        double m = 0.0;
        for (std::size_t i = a; i < std::min(b, v.size()); ++i) m = std::max(m, v[i]);
        return m;
    };
    const auto maxOut = [](const std::vector<double>& v, std::size_t a, std::size_t b) {
        double m = 0.0;
        for (std::size_t i = 5; i < v.size(); ++i)
            if (i < a || i >= b) m = std::max(m, v[i]);
        return m;
    };
    char buf[320];
    std::snprintf(buf, sizeof buf,
                  ",\"block_ms_max_event_window\":%.3f,\"block_ms_max_A_window\":%.3f,"
                  "\"block_ms_max_event_rest\":%.3f,\"block_ms_max_A_rest\":%.3f,"
                  "\"faults_all_attempts_event\":%llu,\"comp_on_at_end\":%s",
                  maxIn(ev.blockMs, kEvent, kEvent + 8), maxIn(A.blockMs, kEvent, kEvent + 8),
                  maxOut(ev.blockMs, kEvent, kEvent + 8), maxOut(A.blockMs, kEvent, kEvent + 8),
                  ev.faultsAllAttempts, ev.compOnAfter ? "true" : "false");
    return buf;
}

// Event metrics. A = stage on, no event; B = optional second OOB reference;
// off = nothing wanted, no event.
void report(const std::string& event, const std::string& stim, const std::string& stage,
            const Out& ev, const Out& A, const Out* B, const Out& off, const std::string& dir)
{
    const long ms = 48;   // samples per ms at 48 kHz
    const long tE = firstDiff(ev.iq, A.iq);
    std::printf("{\"event\":\"%s\",\"stim\":\"%s\",\"stage\":\"%s\",\"ramp_blocks\":%d",
                event.c_str(), stim.c_str(), stage.c_str(), g_rampBlocks);
    std::printf("%s", timingJson(ev, A).c_str());
    if (ev.ok && A.ok && tE < 0 && ev.iq.size() == A.iq.size()) {
        // Identical to A to 1e-6 everywhere: no OOB change, no level step.
        std::printf(",\"identical_to_A\":true,\"oob_rise_dB\":0.00,\"level_step_dB\":0.000,"
                    "\"int16_overs_event\":%ld,\"max_component_event\":%.4f,\"stages_on_at_end\":%s,"
                    "\"attempts\":%d,\"click_oob\":false,\"click_step\":false,\"CLICK\":false}\n",
                    int16Overs(ev.iq).count, int16Overs(ev.iq).maxComp,
                    ev.stagesOnAfter ? "true" : "false", ev.attempts);
        std::fflush(stdout);
        return;
    }
    if (!ev.ok || !A.ok || tE < 0) {
        std::printf(",\"error\":\"%s\"}\n", tE < 0 ? "no divergence from A" : "run failed");
        std::fflush(stdout);
        return;
    }
    const long w0 = tE - 50 * ms, w1 = tE + 50 * ms;
    // Sideband from A's energy around the event.
    const Spec sa0 = spectrum(A.iq, w0, w1 - w0, 0);
    const int sign = sa0.plus >= sa0.minus ? 1 : -1;
    const Spec se = spectrum(ev.iq, w0, w1 - w0, sign);
    const Spec sA = spectrum(A.iq, w0, w1 - w0, sign);
    const double oobEv = db10(se.oob / se.inband);
    const double oobA = db10(sA.oob / sA.inband);
    double oobRef = oobA;
    double oobB = NAN;
    if (B && B->ok) {
        const Spec sB = spectrum(B->iq, w0, w1 - w0, sign);
        oobB = db10(sB.oob / sB.inband);
        oobRef = std::max(oobA, oobB);
    }
    const double step = db20(rms(ev.iq, tE + 10 * ms, tE + 60 * ms) / rms(A.iq, tE + 10 * ms, tE + 60 * ms));
    const double stepOff = db20(rms(ev.iq, tE + 10 * ms, tE + 60 * ms) / rms(off.iq, tE + 10 * ms, tE + 60 * ms));
    // Later settling: 200..400 ms after the event, against A and against off.
    const double lateA = db20(rms(ev.iq, tE + 200 * ms, tE + 400 * ms) / rms(A.iq, tE + 200 * ms, tE + 400 * ms));
    const double lateOff = db20(rms(ev.iq, tE + 200 * ms, tE + 400 * ms) / rms(off.iq, tE + 200 * ms, tE + 400 * ms));
    const double pkEvBefore = peak(ev.iq, tE - 50 * ms, tE), pkEvAfter = peak(ev.iq, tE, tE + 50 * ms);
    const double pkABefore = peak(A.iq, tE - 50 * ms, tE), pkAAfter = peak(A.iq, tE, tE + 50 * ms);
    const double dEv = maxDelta(ev.iq, w0, w1), dA = maxDelta(A.iq, w0, w1);
    const Overs ovEv = int16Overs(ev.iq), ovA = int16Overs(A.iq);
    const bool clickA = oobEv - oobRef > 20.0;
    const bool clickB = std::fabs(step) > 1.0;
    std::printf(",\"tE_ms\":%.3f,\"sideband\":%d,\"oob_dBc_event\":%.2f,\"oob_dBc_A\":%.2f,\"oob_dBc_B\":%.2f,"
                "\"oob_rise_dB\":%.2f,\"level_step_dB\":%.3f,\"step_vs_off_dB\":%.3f,"
                "\"late_vs_A_dB\":%.3f,\"late_vs_off_dB\":%.3f,"
                "\"peak_event_before\":%.4f,\"peak_event_after\":%.4f,\"peak_A_before\":%.4f,\"peak_A_after\":%.4f,"
                "\"max_dIQ_event\":%.5f,\"max_dIQ_A\":%.5f,\"dIQ_ratio_dB\":%.2f,"
                "\"int16_overs_event\":%ld,\"max_component_event\":%.4f,\"int16_overs_A\":%ld,\"max_component_A\":%.4f,"
                "\"stages_on_at_end\":%s,\"attempts\":%d,\"click_oob\":%s,\"click_step\":%s,\"CLICK\":%s}\n",
                tE / 48.0, sign, oobEv, oobA, oobB, oobEv - oobRef, step, stepOff, lateA, lateOff,
                pkEvBefore, pkEvAfter, pkABefore, pkAAfter, dEv, dA, db20(dEv / dA),
                ovEv.count, ovEv.maxComp, ovA.count, ovA.maxComp,
                ev.stagesOnAfter ? "true" : "false", ev.attempts,
                clickA ? "true" : "false", clickB ? "true" : "false", (clickA || clickB) ? "true" : "false");
    std::fflush(stdout);
    writeWindow(dir, event + "_" + stim + "_" + stage + "_event", ev.iq, w0, w1);
    writeWindow(dir, event + "_" + stim + "_" + stage + "_A", A.iq, w0, w1);
}

// ── (3) the strip in front ───────────────────────────────────────────────────

std::vector<float> throughStrip(const std::vector<float>& in, int which)
{
    std::vector<float> x = in;
    if (which == 1) {
        ClientEq eq;
        eq.prepare(kInRate);
        stripEqBands(eq);
        eq.setEnabled(true);
        for (std::size_t k = 0; k + kChunk <= x.size(); k += kChunk) eq.process(x.data() + k, kChunk, 1);
    } else {
        ClientComp comp;
        comp.prepare(kInRate);
        comp.setEnabled(false);   // curve off; the parts the strip facts count
        if (which == 0) {
            comp.setPhaseRotatorStages(4);
            comp.setLimiterEnabled(false);
        } else {   // which == 4: drive 10 dB into the limiter at 0 dBFS
            comp.setDriveDb(10.0f);
            comp.setLimiterEnabled(true);
            comp.setLimiterCeilingDb(0.0f);
        }
        for (std::size_t k = 0; k + kChunk <= x.size(); k += kChunk) comp.process(x.data() + k, kChunk, 1);
    }
    return x;
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const std::string dir = argc >= 2 && std::string(argv[1]) != "-" ? argv[1] : "";
    if (argc >= 3)
        g_rampBlocks = std::atoi(argv[2]);
    const std::map<std::string, std::vector<float>> stims = {
        {"tone", toneStim()}, {"twotone", twoToneStim()}, {"voice", voiceStim()}};

    for (const auto& [stimName, audio] : stims) {
        Script offS;
        offS.audio = audio;
        const Out off = run(offS);
        // Bare mode change, nothing wanted (control B), and its own step.
        Script bS = offS;
        bS.before = [](Hl2TxDsp& tx, std::size_t k) { if (k == kEvent) tx.setMode(Mode::Digu); };
        const Out B = run(bS);
        {
            const long tB = firstDiff(B.iq, off.iq);
            const long ms = 48;
            double stepB = NAN, oobB = NAN, oobOff = NAN;
            int sign = 0;
            if (tB >= 0) {
                const Spec s0 = spectrum(off.iq, tB - 50 * ms, 100 * ms, 0);
                sign = s0.plus >= s0.minus ? 1 : -1;
                const Spec sb = spectrum(B.iq, tB - 50 * ms, 100 * ms, sign);
                const Spec so = spectrum(off.iq, tB - 50 * ms, 100 * ms, sign);
                stepB = db20(rms(B.iq, tB + 10 * ms, tB + 60 * ms) / rms(off.iq, tB + 10 * ms, tB + 60 * ms));
                oobB = db10(sb.oob / sb.inband);
                oobOff = db10(so.oob / so.inband);
            }
            std::printf("{\"event\":\"bare-mode-change\",\"stim\":\"%s\",\"tE_ms\":%.3f,\"sideband\":%d,"
                        "\"level_step_vs_off_dB\":%.3f,\"oob_dBc_B\":%.2f,\"oob_dBc_off\":%.2f,"
                        "\"max_dIQ_B\":%.5f,\"max_dIQ_off\":%.5f,\"int16_overs\":%ld,\"max_component\":%.4f}\n",
                        stimName.c_str(), tB / 48.0, sign, stepB, oobB, oobOff,
                        maxDelta(B.iq, tB - 50 * ms, tB + 50 * ms), maxDelta(off.iq, tB - 50 * ms, tB + 50 * ms),
                        int16Overs(B.iq).count, int16Overs(B.iq).maxComp);
            std::fflush(stdout);
            writeWindow(dir, "bare-mode-change_" + stimName + "_B", B.iq, tB - 50 * ms, tB + 50 * ms);
            writeWindow(dir, "bare-mode-change_" + stimName + "_off", off.iq, tB - 50 * ms, tB + 50 * ms);
        }
        for (int which = 0; which <= 5; ++which) {
            Script aS;
            aS.audio = audio;
            aS.wanted = stageSet(which);
            const Out A = run(aS);
            if (which < 5) {
                // (1) the strip takes this function from chunk kEvent on.
                const TxVoiceFunction f = kStageFn[which];
                // As the policy runs it: the strip asks the radio's hold first
                // (TxVoiceProcessor reads it per block) and skips the function.
                Script e1s = aS;
                e1s.strip = [f](const Hl2TxDsp& tx, std::size_t k) {
                    TxStripFacts s = TxStripFacts::assumedFor(TxAudioSource::Microphone);
                    if (k >= kEvent) {
                        if (tx.radioHeldFunctions() >> AetherSDR::txIndex(f) & 1u)
                            s.markSuppressed(f);
                        else
                            s.markRan(f);
                    }
                    return s;
                };
                report("strip-takes", stimName, kStageNames[which], run(e1s), A, nullptr, off, dir);
                // The race: the strip ran it before it heard the hold.
                Script e1 = aS;
                e1.strip = [f](const Hl2TxDsp&, std::size_t k) {
                    TxStripFacts s = TxStripFacts::assumedFor(TxAudioSource::Microphone);
                    if (k >= kEvent) s.markRan(f);
                    return s;
                };
                report("strip-takes-race", stimName, kStageNames[which], run(e1), A, nullptr, off, dir);
                // (1b) the same, with the strip's own onset: from chunk kEvent the
                // input is the strip's output, the strip starting cold there.
                if (which == 0 || which == 1 || which == 4) {
                    Script e1b = e1;
                    std::vector<float> tail(audio.begin() + kEvent * kChunk, audio.end());
                    tail = throughStrip(tail, which);
                    std::copy(tail.begin(), tail.end(), e1b.audio.begin() + kEvent * kChunk);
                    report("strip-takes-race-with-onset", stimName, kStageNames[which], run(e1b), A, nullptr, off, dir);
                }
            }
            // (2) USB -> DIGU keyed.
            Script e2 = aS;
            e2.before = bS.before;
            report("gate-closes", stimName, kStageNames[which], run(e2), A, &B, off, dir);

            // A stage running at its neutral setting all over, against off:
            // what "neutral" leaves of the stage (it is not byte-identical).
            if (which >= 1 && which <= 4) {
                Script nS = offS;
                nS.wanted = AetherSDR::hl2::hl2TxNeutralised(
                    stageSet(which), AetherSDR::hl2::txFunctionBit(kStageFn[which]), 1.0);
                const Out N = run(nS);
                const long a = static_cast<long>(0.5 * kOutRate), b = static_cast<long>(1.9 * kOutRate);
                const int sign = spectrum(off.iq, a, b - a, 0).plus >= spectrum(off.iq, a, b - a, 0).minus ? 1 : -1;
                Iq diff(std::min(N.iq.size(), off.iq.size()));
                for (std::size_t i = 0; i < diff.size(); ++i) diff[i] = N.iq[i] - off.iq[i];
                const Spec sn = spectrum(N.iq, a, b - a, sign), so = spectrum(off.iq, a, b - a, sign);
                std::printf("{\"event\":\"neutral-vs-off\",\"stim\":\"%s\",\"stage\":\"%s\","
                            "\"rms_neutral_minus_off_dB\":%.3f,\"peak_neutral_minus_off_dB\":%.3f,"
                            "\"residual_rms_dBr\":%.2f,\"oob_dBc_neutral\":%.2f,\"oob_dBc_off\":%.2f}\n",
                            stimName.c_str(), kStageNames[which],
                            db20(rms(N.iq, a, b) / rms(off.iq, a, b)), db20(peak(N.iq, a, b) / peak(off.iq, a, b)),
                            db20(rms(diff, a, b) / rms(off.iq, a, b)),
                            db10(sn.oob / sn.inband), db10(so.oob / so.inband));
                std::fflush(stdout);
            }

            // (3) level match, steady part 0.5 .. 1.9 s of output.
            if (which == 0 || which == 1 || which == 4) {
                Script sS = offS;
                sS.audio = throughStrip(audio, which);
                const Out S = run(sS);
                const long a = static_cast<long>(0.5 * kOutRate), b = static_cast<long>(1.9 * kOutRate);
                const Overs ovS = int16Overs(S.iq), ovR = int16Overs(A.iq);
                std::printf("{\"event\":\"level-match\",\"stim\":\"%s\",\"stage\":\"%s\","
                            "\"rms_radio\":%.5f,\"rms_strip\":%.5f,\"rms_off\":%.5f,\"rms_strip_minus_radio_dB\":%.3f,"
                            "\"peak_radio\":%.5f,\"peak_strip\":%.5f,\"peak_off\":%.5f,\"peak_strip_minus_radio_dB\":%.3f,"
                            "\"radio_gain_vs_off_dB\":%.3f,\"strip_gain_vs_off_dB\":%.3f,"
                            "\"int16_overs_radio\":%ld,\"max_component_radio\":%.4f,\"int16_overs_strip\":%ld,\"max_component_strip\":%.4f}\n",
                            stimName.c_str(), kStageNames[which],
                            rms(A.iq, a, b), rms(S.iq, a, b), rms(off.iq, a, b),
                            db20(rms(S.iq, a, b) / rms(A.iq, a, b)),
                            peak(A.iq, a, b), peak(S.iq, a, b), peak(off.iq, a, b),
                            db20(peak(S.iq, a, b) / peak(A.iq, a, b)),
                            db20(rms(A.iq, a, b) / rms(off.iq, a, b)), db20(rms(S.iq, a, b) / rms(off.iq, a, b)),
                            ovR.count, ovR.maxComp, ovS.count, ovS.maxComp);
                std::fflush(stdout);
            }
        }
    }
    return 0;
}
