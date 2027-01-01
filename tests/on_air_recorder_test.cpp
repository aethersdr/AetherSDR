// What the sampler's IQ sounds like: signals whose audio is known go in, and
// the same audio has to come out.
#include "core/txlinearity/OnAirRecorder.h"

#include <cmath>
#include <complex>
#include <cstdio>
#include <functional>
#include <numbers>
#include <random>
#include <vector>

using namespace AetherSDR::txlin;

namespace {

int failures = 0;
void check(bool ok, const char* what, double got = 0.0)
{
    std::printf("%s %s (%.3f)\n", ok ? "[ OK ]" : "[FAIL]", what, got);
    failures += ok ? 0 : 1;
}

constexpr double kTau = 2.0 * std::numbers::pi;
constexpr double kScale = 32768.0;
using Complex = std::complex<double>;

OnAirRecorder::Signal signal(LiveMode mode, double carrier, double low, double high, double deviation = 0.0)
{ return {{mode, carrier, carrier + low, carrier + high}, deviation}; }

// `rf` gives the signal at each second of the capture, 0 Hz its center.
OnAirTake record(const std::function<Complex(double)>& rf, const OnAirRecorder::Signal& s, double seconds,
                 const std::vector<std::int16_t>& chain = {}, int rate = 192000, int block = 512,
                 const std::function<bool(double)>& lost = {})
{
    OnAirRecorder r;
    r.start(1000);
    for (long at = 0; at + block <= long(seconds * rate); at += block) {
        const double from = double(at) / rate;
        if (lost && lost(from)) { r.gap(); continue; }
        std::vector<float> iq(std::size_t(block) * 2);
        for (int i = 0; i < block; ++i) {
            const Complex z = rf(double(at + i) / rate) * kScale;
            iq[std::size_t(2 * i)] = float(z.real());
            iq[std::size_t(2 * i + 1)] = float(z.imag());
        }
        r.feed(iq, rate, kScale, 1000 + std::llround(1000.0 * double(at + block) / rate), s);
    }
    return r.finish(chain);
}

// Amplitude of `hz` in the take between two times, 1 = full scale.
double tone(const OnAirTake& t, double hz, double from, double to)
{
    Complex sum;
    const long a = long(from * 24000), b = std::min(long(to * 24000), long(t.stereo.size() / 2));
    for (long i = a; i < b; ++i) {
        sum += double(t.stereo[std::size_t(2 * i)]) / 32767.0 * std::polar(1.0, -kTau * hz * double(i) / 24000.0);
    }
    return b > a ? 2.0 * std::abs(sum) / double(b - a) : 0.0;
}
double db(double x) { return 20.0 * std::log10(std::max(x, 1e-9)); }
double loudness(const OnAirTake& t, double from, double to)
{
    double sum = 0.0;
    const long a = long(from * 24000), b = std::min(long(to * 24000), long(t.stereo.size() / 2));
    for (long i = a; i < b; ++i) { sum += std::pow(double(t.stereo[std::size_t(2 * i)]) / 32767.0, 2); }
    return b > a ? std::sqrt(sum / double(b - a)) : 0.0;
}

// Syllables: 150 ms of tone, uneven pauses.
double syllables(double t)
{
    if (t < 0.0) { return 0.0; }
    const double at = std::fmod(t, 0.31) + 0.05 * std::sin(t * 2.3);
    return at > 0.03 && at < 0.18 ? 1.0 : 0.0;
}
double voiceAt(double t) { return syllables(t) * (0.25 * std::sin(kTau * 500 * t) + 0.15 * std::sin(kTau * 1700 * t)); }

}  // namespace

int main()
{
    for (const bool lower : {false, true}) {
        // Two tones in the sideband, one in the other, one beside the filter.
        const double side = lower ? -1.0 : 1.0;
        const auto rf = [side](double t) {
            const auto at = [&](double hz, double a) { return std::polar(a, kTau * (12345.0 + side * hz) * t); };
            return at(400, 0.01) + at(2500, 0.01) + at(-1000, 0.01) + at(4500, 0.01);
        };
        const auto s = lower ? signal(LiveMode::Voice, 12345, -2900, -100) : signal(LiveMode::Voice, 12345, 100, 2900);
        const OnAirTake t = record(rf, s, 1.5);
        const double low = tone(t, 400, 0.3, 1.3);
        check(low > 0.1 && std::abs(db(tone(t, 2500, 0.3, 1.3) / low)) < 0.3,
              lower ? "LSB: both tones, at their pitch and alike" : "USB: both tones, at their pitch and alike", low);
        check(db(tone(t, 1000, 0.3, 1.3) / low) < -50, "the other sideband is not heard", db(tone(t, 1000, 0.3, 1.3) / low));
        check(db(tone(t, 4500, 0.3, 1.3) / low) < -60, "nor what lies outside the filter", db(tone(t, 4500, 0.3, 1.3) / low));
        check(!t.overloaded, "and it was not too strong");
    }
    {
        // Folding: a strong tone where the lower rate would put it on 1 kHz.
        const OnAirTake t = record([](double t) { return std::polar(0.001, kTau * 700 * t) + std::polar(0.1, kTau * 25000 * t); },
                                   signal(LiveMode::Voice, 0, 100, 2900), 1.0);
        check(db(tone(t, 1000, 0.3, 0.9) / tone(t, 700, 0.3, 0.9)) < -30, "a strong neighbor does not fold in",
              db(tone(t, 1000, 0.3, 0.9) / tone(t, 700, 0.3, 0.9)));
    }
    {
        const auto env = [](double t) { return t < 0.4 || t > 1.6 ? 0.0 : 1.0 + 0.8 * std::sin(kTau * 1000 * t); };
        const OnAirTake t = record([&](double t) { return std::polar(0.02 * env(t) + 1e-6, kTau * -8000 * t); },
                                   signal(LiveMode::Am, -8000, -3000, 3000), 2.0);
        const double a = tone(t, 1000, 0.6, 1.4);
        check(a > 0.3 && db(tone(t, 2000, 0.6, 1.4) / a) < -45, "AM: the audio, undistorted", a);
        check(std::abs(tone(t, 0, 0.6, 1.4)) < 0.01 * a, "without the carrier");
        double most = 0.0;
        for (std::size_t i = 0; i < t.stereo.size(); ++i) { most = std::max(most, std::abs(double(t.stereo[i])) / 32767.0); }
        check(most < 1.25 * a, "and without a thump when it comes or goes", most / a);
    }
    {
        // Pre-emphasized, as transmitted: 1 kHz and 2 kHz of equal loudness.
        std::mt19937 gen(3);
        std::normal_distribution<double> noise(0.0, 1e-5);
        double phase = 0.0, last = 0.0;
        const auto rf = [&](double t) {
            phase += kTau * (1000.0 * std::sin(kTau * 1000 * t) + 2000.0 * std::sin(kTau * 2000 * t)) * (t - last);
            last = t;
            const Complex n{noise(gen), noise(gen)};
            return n + (t > 0.4 && t < 1.6 ? std::polar(0.02, kTau * 5000 * t + phase) : Complex{});
        };
        const OnAirTake t = record(rf, signal(LiveMode::Fm, 5000, -8000, 8000, 5000), 2.0);
        const double a = tone(t, 1000, 0.6, 1.4);
        check(a > 0.1 && std::abs(db(tone(t, 2000, 0.6, 1.4) / a)) < 0.6, "FM: both tones, the pre-emphasis undone",
              db(tone(t, 2000, 0.6, 1.4) / a));
        check(loudness(t, 0.05, 0.35) < 0.001 && loudness(t, 1.65, 1.95) < 0.001, "and no roar without a carrier");
    }
    {
        // The same words, 280 ms later and 40 dB away, are put beside the chain's.
        std::vector<std::int16_t> chain;
        for (int i = 0; i < 24000 * 6; ++i) {
            const auto s = std::int16_t(std::lround(voiceAt(double(i) / 24000.0) * 32767.0));
            chain.insert(chain.end(), {s, s});
        }
        for (const double gain : {0.003, 3.0}) {
            const OnAirTake t = record([gain](double t) {
                const double at = t - 0.28;
                return gain * syllables(at) * (0.25 * std::polar(1.0, kTau * (3000 + 500) * at) + 0.15 * std::polar(1.0, kTau * (3000 + 1700) * at));
            }, signal(LiveMode::Voice, 3000, 100, 2900), 6.0, chain);
            // Where the chain is silent the take is, and the other way around.
            double in = 0.0, out = 0.0, sent = 0.0, heard = 0.0;
            long nIn = 0, nOut = 0;
            for (long i = 24000; i < 24000 * 5; ++i) {
                const double v = std::pow(double(t.stereo[std::size_t(2 * i)]) / 32767.0, 2);
                const double at = double(i) / 24000.0;
                if (syllables(at - 0.015) > 0 && syllables(at + 0.015) > 0) { in += v; ++nIn; }
                if (syllables(at - 0.015) == 0 && syllables(at + 0.015) == 0) { out += v; ++nOut; }
                sent += std::pow(double(chain[std::size_t(2 * i)]) / 32767.0, 2);
                heard += v;
            }
            check(10 * std::log10((in / double(nIn)) / (out / double(nOut) + 1e-12)) > 30, "the take lies on the chain's words",
                  10 * std::log10((in / double(nIn)) / (out / double(nOut) + 1e-12)));
            check(std::abs(10 * std::log10(heard / sent)) < 0.5, "and is as loud", 10 * std::log10(heard / sent));
        }
    }
    {
        // Loud then soft stays loud then soft: no AGC.
        const OnAirTake t = record([](double t) { return std::polar(t < 1.0 ? 0.1 : 0.01, kTau * 1000 * t); },
                                   signal(LiveMode::Voice, 0, 100, 2900), 2.0);
        const double step = db(tone(t, 1000, 0.3, 0.8) / tone(t, 1000, 1.3, 1.8));
        check(std::abs(step - 20.0) < 0.3, "20 dB apart stays 20 dB apart", step);
    }
    {
        const OnAirTake t = record([](double t) { return std::polar(0.1, kTau * 1000 * t); },
                                   signal(LiveMode::Voice, 0, 100, 2900), 3.0, {}, 192000, 512,
                                   [](double t) { return t > 1.0 && t < 1.5; });
        check(loudness(t, 1.1, 1.4) < 0.001 && loudness(t, 1.6, 2.6) > 0.2 && loudness(t, 0.2, 0.9) > 0.2,
              "lost samples are silence, and what follows keeps its time");
        check(std::abs(double(t.stereo.size()) / 48000.0 - 3.0) < 0.05, "the length is the time that passed", double(t.stereo.size()) / 48000.0);
    }
    {
        // The receiver's noise after the unkey is not part of it.
        OnAirRecorder r;
        r.start(0);
        const auto s = signal(LiveMode::Voice, 0, 100, 2900);
        for (int at = 0; at < 48000 * 2; at += 480) {
            std::vector<float> iq(960);
            for (int i = 0; i < 480; ++i) {
                const Complex z = std::polar(0.1 * kScale, kTau * 1000 * double(at + i) / 48000.0);
                iq[std::size_t(2 * i)] = float(z.real());
                iq[std::size_t(2 * i + 1)] = float(z.imag());
            }
            r.feed(iq, 48000, kScale, (at + 480) / 48, s);
            if (at == 48000) { r.end(1000); }
        }
        const double length = double(r.finish({}).stereo.size()) / 48000.0;
        check(length > 0.99 && length < 1.3, "it ends with the transmission", length);
    }
    check(record([](double t) { return std::polar(60.0, kTau * 1000 * t); }, signal(LiveMode::Voice, 0, 100, 2900), 0.5).overloaded,
          "a receiver driven too hard is said so");
    check(record([](double) { return Complex{0.1, 0}; }, signal(LiveMode::Cw, 0, -100, 100), 0.5).empty(), "CW makes no take");
    check(record([](double) { return Complex{}; }, signal(LiveMode::Voice, 0, 100, 2900), 0.5).empty(), "nor does silence");
    for (const int rate : {24000, 48000, 96000}) {
        const OnAirTake t = record([](double t) { return std::polar(0.1, kTau * 1500 * t); }, signal(LiveMode::Voice, 0, 100, 2900), 0.8, {}, rate, 500);
        check(tone(t, 1500, 0.3, 0.7) > 0.4, "other stream rates work", rate);
    }
    {
        const OnAirTake t = record([](double t) { return std::polar(0.1, kTau * 1500 * t); }, signal(LiveMode::Voice, 0, 100, 2900), 33.0, {}, 24000, 480);
        check(t.stereo.size() <= std::size_t(2 * 24000 * 30), "never more than 30 s", double(t.stereo.size()) / 48000.0);
    }
    std::printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
