// The live transmit measurement on signals whose bandwidth, distortion and
// surroundings are known.
#include "TxLinearityTestSignals.h"

#include "core/txlinearity/LiveAnalyzer.h"
#include "core/txlinearity/LiveMonitor.h"
#include "core/txlinearity/ReferenceLimits.h"
#include "core/txlinearity/TwoToneEnvelope.h"

#include <QCoreApplication>
#include <QElapsedTimer>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>

using namespace AetherSDR::txlin;
using namespace txlin_test;

namespace {

int failures = 0;
void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}
void near(double got, double want, double tolerance, const char* what)
{
    const bool ok = std::abs(got - want) <= tolerance;
    std::printf("[%s] %s: %.2f, expected %.2f +/- %.2f\n", ok ? "PASS" : "FAIL", what, got, want, tolerance);
    failures += !ok;
}

constexpr double kRate = 192000.0;
constexpr double kCarrier = 12000.0;   // the panadapter is rarely centered on the operator

LiveConfig feedback(LiveMode mode = LiveMode::Voice, double low = 100.0, double high = 2900.0)
{
    LiveConfig c;
    c.source = LiveSource::RadioOutput;
    c.sampleRateHz = kRate;
    c.passband = {mode, kCarrier, kCarrier + low, kCarrier + high};
    return c;
}

struct Rig {
    LiveAnalyzer analyzer;
    std::int64_t now = 1'000'000;
    LiveSnapshot snap;
    std::uint64_t splatterSeen = 0;

    void feed(const std::vector<std::complex<double>>& x)
    {
        const std::size_t block = 6400;   // one picture at 192 kHz
        const double rate = analyzer.config().sampleRateHz;
        for (std::size_t at = 0; at < x.size(); at += block) {
            const std::size_t count = std::min(block, x.size() - at);
            const auto part = toFloat(x, at, count);
            analyzer.push(part, now);
            now += std::int64_t(1000.0 * double(count) / rate);
            analyzer.snapshot(now, double(count) / rate, snap);
        }
    }
};

std::vector<std::complex<double>> silence(double seconds, double sigma, unsigned seed)
{
    std::vector<std::complex<double>> x(std::size_t(seconds * kRate));
    addNoise(x, sigma, seed);
    return x;
}

// Energy ratio between two bands over the whole signal, without the analyzer.
double ratioDb(const std::vector<std::complex<double>>& x, double aLow, double aHigh, double bLow, double bHigh)
{
    TxSpectrumAnalyzer fft(16384, WindowKind::BlackmanHarris7);
    for (std::size_t at = 0; at + 16384 <= x.size(); at += 8192) {
        fft.accumulate(toFloat(x, at, 16384));
    }
    const auto sum = [&](double low, double high) {
        double s = 0.0;
        for (int k = fft.freqToBin(low, kRate); k <= fft.freqToBin(high, kRate); ++k) {
            s += fft.powerSpectrum()[std::size_t(k)];
        }
        return s;
    };
    return 10.0 * std::log10(sum(aLow, aHigh) / sum(bLow, bHigh));
}

constexpr double kNoise = 2e-5;

void reachFollowsTheFilter()
{
    for (const auto& [low, high, reach] : {std::array{100.0, 2900.0, 10000.0}, std::array{50.0, 6050.0, 19200.0}}) {
        Rig rig;
        rig.analyzer.configure(feedback(LiveMode::Voice, low, high));
        rig.feed(silence(1.0, kNoise, 5));
        rig.analyzer.setKeyed(true);
        rig.feed(voiceLike(std::size_t(3.0 * kRate), kRate, kCarrier + low + 200.0, kCarrier + high - 200.0, 0.2, 6));
        const double last = rig.snap.startHz + double(rig.snap.currentDb.size() - 1) * rig.snap.stepHz;
        near(rig.snap.startHz, low - reach, 150.0, "three filter widths below, 10 kHz at least");
        near(last, high + reach, 150.0, "and as much above");
    }
}

// The IQ rate drops before the passband that belongs to it arrives.
void rateDropsUnderThePassband()
{
    for (const double offset : {50000.0, -50000.0}) {
        LiveConfig c = feedback();
        c.passband = {LiveMode::Voice, offset, offset + 100.0, offset + 2900.0};
        Rig rig;
        rig.analyzer.configure(c);
        rig.analyzer.setKeyed(true);
        const std::vector<std::complex<double>> x(20000, 0.1);
        rig.feed(x);
        check(rig.snap.stepHz > 0.0, "the passband is measured at the first rate");

        c.sampleRateHz = 48000.0;
        rig.analyzer.configure(c);
        rig.feed(x);
        check(rig.snap.currentDb.empty() && !rig.snap.figuresValid && !rig.snap.reason.empty(),
              "outside the new rate there is nothing to measure, and it says so");

        c.passband = {LiveMode::Voice, 0.0, 100.0, 2900.0};
        rig.analyzer.configure(c);
        rig.feed(x);
        check(rig.snap.stepHz > 0.0 && !rig.snap.currentDb.empty(), "the next passband is measured again");
    }
}

void cleanAndCompressed()
{
    const std::size_t n = std::size_t(8.0 * kRate);
    const auto voice = voiceLike(n, kRate, kCarrier + 300.0, kCarrier + 2700.0, 0.2, 1);

    Rig clean;
    clean.analyzer.configure(feedback());
    clean.feed(silence(2.5, kNoise, 2));
    check(clean.snap.state == LiveState::Idle && !clean.snap.figuresValid, "nothing is claimed before transmitting");
    check(clean.analyzer.transforms() == 0, "and nothing is computed");
    clean.analyzer.setKeyed(true);
    auto x = voice;
    addNoise(x, kNoise, 3);
    const std::vector<std::complex<double>> first(x.begin(), x.begin() + std::ptrdiff_t(kRate));
    clean.feed(first);
    check(clean.snap.state == LiveState::Collecting && !clean.snap.figuresValid, "one second of speech is not enough");
    clean.feed({x.begin() + std::ptrdiff_t(kRate), x.end()});
    check(clean.snap.state == LiveState::Valid, "a clean voice is measured");
    near(clean.snap.occupiedHz(), 0.99 * 2400.0, 60.0, "clean occupied bandwidth");
    near(clean.snap.occupiedLowHz, 300.0, 40.0, "and its lower edge, relative to the carrier");
    check(clean.snap.lower.limitedByFloor && clean.snap.upper.limitedByFloor, "clean spill is reported as an upper bound");
    check(clean.snap.upper.shoulderDb < -55.0, "and the bound is low");
    check(clean.snap.events.empty(), "no splatter bursts");
    check(clean.snap.averageDb.size() == clean.snap.currentDb.size() && !clean.snap.heldDb.empty()
              && !clean.snap.baselineDb.empty(), "every trace of the picture is there");
    const double held = clean.snap.occupiedHz();
    clean.analyzer.setKeyed(false);
    clean.feed(silence(1.0, kNoise, 4));
    check(clean.snap.state == LiveState::Held && clean.snap.occupiedHz() == held && clean.snap.measuredAtMs > 0,
          "after unkeying the last figures stay, with their time");

    const MemoryPolynomialPa pa(1.0, -0.35, 0.0);
    auto y = pa.apply(voice);
    const double lowerTruth = ratioDb(y, kCarrier + 100.0 - 3500.0, kCarrier + 100.0 - 500.0, kCarrier + 100.0, kCarrier + 2900.0);
    const double upperTruth = ratioDb(y, kCarrier + 3400.0, kCarrier + 6400.0, kCarrier + 100.0, kCarrier + 2900.0);
    addNoise(y, kNoise, 5);
    Rig bent;
    bent.analyzer.configure(feedback());
    bent.feed(silence(2.5, kNoise, 6));
    bent.analyzer.setKeyed(true);
    bent.feed(y);
    check(bent.snap.state == LiveState::Valid && !bent.snap.upper.limitedByFloor && !bent.snap.lower.limitedByFloor,
          "a compressing amplifier's spill is measured");
    near(bent.snap.lower.adjacentDb, lowerTruth, 1.0, "lower adjacent channel");
    near(bent.snap.upper.adjacentDb, upperTruth, 1.0, "upper adjacent channel");
    check(bent.snap.upper.shoulderDb > clean.snap.upper.shoulderDb + 15.0, "and it stands clear of the clean one");
}

void otherStation()
{
    const std::size_t n = std::size_t(8.0 * kRate);
    const auto voice = voiceLike(n, kRate, kCarrier + 300.0, kCarrier + 2700.0, 0.2, 11);
    const auto station = voiceLike(std::size_t(12.0 * kRate), kRate, kCarrier + 3600.0, kCarrier + 6000.0, 0.01, 12);
    Rig rig;
    rig.analyzer.configure(feedback());
    auto before = silence(2.5, kNoise, 13);
    addSignal(before, station);
    rig.feed(before);
    rig.analyzer.setKeyed(true);
    auto x = voice;
    addNoise(x, kNoise, 14);
    addSignal(x, {station.begin() + std::ptrdiff_t(before.size()), station.end()});
    rig.feed(x);
    check(rig.snap.state == LiveState::Valid, "a voice beside another station is measured");
    check(rig.snap.upper.otherSignals, "the station is recognized");
    check(!rig.snap.upper.valid || rig.snap.upper.limitedByFloor || rig.snap.upper.shoulderDb < -50.0,
          "and is not called the operator's splatter");
    check(rig.snap.lower.limitedByFloor && !rig.snap.lower.otherSignals, "the other side is unaffected");
}

void badInput()
{
    const std::size_t n = std::size_t(4.0 * kRate);
    Rig zeros;
    zeros.analyzer.configure(feedback());
    zeros.analyzer.setKeyed(true);
    zeros.feed(std::vector<std::complex<double>>(n));
    check(zeros.snap.state == LiveState::NoSignal && !zeros.snap.figuresValid, "all zeros are explained, not analyzed");

    const auto voice = voiceLike(n, kRate, kCarrier + 300.0, kCarrier + 2700.0, 0.2, 21);
    Rig loud;
    loud.analyzer.configure(feedback());
    loud.feed(silence(2.5, kNoise, 22));
    loud.analyzer.setKeyed(true);
    auto x = voice;
    for (auto& s : x) { s *= 1000.0; }
    loud.feed(x);
    check(loud.snap.state == LiveState::Overloaded && !loud.snap.figuresValid, "too much level blames the receiver");

    // An amplifier's -60 dB sample is stronger than nominal full scale and is
    // measured all the same.
    Rig strong;
    strong.analyzer.configure(feedback());
    strong.feed(silence(2.5, kNoise, 22));
    strong.analyzer.setKeyed(true);
    Rig usual;
    usual.analyzer.configure(feedback());
    usual.feed(silence(2.5, kNoise, 22));
    usual.analyzer.setKeyed(true);
    auto up = voice;
    for (auto& s : up) { s *= 20.0; }
    strong.feed(up);
    usual.feed(voice);
    check(strong.snap.peakDbfs > kFeedbackProvenDbfs && strong.snap.state == LiveState::Valid
              && strong.snap.reason.starts_with("Strong sample (+"), "a strong sample is measured, with a caution");
    check(usual.snap.reason.empty(), "a usual one has none");
    near(strong.snap.occupiedHz(), usual.snap.occupiedHz(), 30.0, "and the figures are the same");

    Rig weak;
    weak.analyzer.configure(feedback());
    weak.feed(silence(2.5, 6e-2, 23));
    weak.analyzer.setKeyed(true);
    auto w = voice;
    for (auto& s : w) { s *= 0.6; }
    addNoise(w, 6e-2, 24);
    weak.feed(w);
    check(weak.snap.figuresValid == false && weak.snap.state != LiveState::Valid, "too weak feedback gives no figure");

    Rig unknown;
    unknown.analyzer.configure(feedback());
    unknown.analyzer.setKeyed(true);
    const std::vector<std::complex<double>> firstWord(voice.begin(), voice.begin() + std::ptrdiff_t(0.85 * kRate));
    unknown.feed(firstWord);
    unknown.feed(firstWord);
    unknown.feed(firstWord);
    check(!unknown.snap.figuresValid, "without knowing the other signals there is no figure");
}

// A voice with 100 ms of wide noise at `atSeconds`, only above the filter.
std::vector<std::complex<double>> voiceWithBurst(double seconds, double atSeconds)
{
    const std::size_t n = std::size_t(seconds * kRate);
    auto x = voiceLike(n, kRate, kCarrier + 300.0, kCarrier + 2700.0, 0.2, 31);
    addNoise(x, kNoise, 32);
    const std::size_t at = std::size_t(atSeconds * kRate);
    const auto burst = voiceLike(std::size_t(0.5 * kRate), kRate, kCarrier + 3500.0, kCarrier + 6000.0, 0.05, 33);
    const std::size_t length = std::size_t(0.1 * kRate);
    for (std::size_t i = 0; i < length; ++i) {
        x[at + i] += (0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * double(i) / double(length)))
            * burst[std::size_t(0.2 * kRate) + i];
    }
    return x;
}

void bursts()
{
    const auto x = voiceWithBurst(6.0, 5.3);   // during the word at 5 s
    Rig rig;
    rig.analyzer.configure(feedback());
    rig.feed(silence(2.5, kNoise, 34));
    const std::int64_t start = rig.now;
    rig.analyzer.setKeyed(true);
    rig.feed(x);
    check(rig.snap.events.size() == 1 && rig.snap.events[0].upper, "one burst is one event, on the right side");
    if (!rig.snap.events.empty()) {
        near(double(rig.snap.events[0].atMs - start), 5330.0, 150.0, "at the right time, in ms");
    }

    // The same burst just after, and just before, the receiver is overloaded.
    for (const double overloadAt : {4.9, 5.8}) {
        const bool before = overloadAt > 5.3;
        Rig over;
        over.analyzer.configure(feedback());
        over.feed(silence(2.5, kNoise, 34));
        over.analyzer.setKeyed(true);
        auto loud = voiceWithBurst(9.0, 5.3);
        const std::size_t at = std::size_t(overloadAt * kRate);
        loud[at] = 200.0;
        const auto part = [&loud](double from, double to) {
            return std::vector<std::complex<double>>(loud.begin() + std::ptrdiff_t(from * kRate),
                                                     loud.begin() + std::ptrdiff_t(to * kRate));
        };
        over.feed(part(0.0, 5.7));
        check(over.snap.events.size() == (before ? 1u : 0u),
              before ? "a burst counts until the overload" : "no burst counts during an overload");
        over.feed(part(5.7, 6.2));
        check(over.snap.state == LiveState::Overloaded && over.snap.events.empty(),
              "and none is shown while the signal is too strong");
        over.feed(part(6.2, 9.0));
        check(over.snap.state == LiveState::Valid && over.snap.events.empty(), "nor does one come back after it");
    }
}

void modes()
{
    const std::size_t n = std::size_t(6.0 * kRate);
    const auto step = [](double hz, std::size_t i) {
        return std::polar(1.0, 2.0 * std::numbers::pi * hz * double(i) / kRate);
    };
    const auto audio = voiceLike(n, kRate, 300.0, 2700.0, 0.25, 41);

    std::vector<std::complex<double>> am(n);
    std::vector<std::complex<double>> fm(n);
    double phase = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        am[i] = 0.2 * (1.0 + 2.0 * audio[i].real()) * step(kCarrier, i);
        phase += 2.0 * std::numbers::pi * 5000.0 * std::clamp(2.5 * audio[i].real(), -1.0, 1.0) / kRate;
        fm[i] = 0.2 * std::polar(1.0, phase) * step(kCarrier, i);
    }
    const auto run = [&](std::vector<std::complex<double>> x, const LiveConfig& config) {
        addNoise(x, kNoise, 42);
        auto rig = std::make_unique<Rig>();
        rig->analyzer.configure(config);
        rig->feed(silence(2.5, kNoise, 43));
        rig->analyzer.setKeyed(true);
        rig->feed(x);
        return rig;
    };
    const auto a = run(am, feedback(LiveMode::Am, -2900.0, 2900.0));
    check(a->snap.state == LiveState::Valid && a->snap.powerValid && a->snap.lower.limitedByFloor, "AM is measured on both sidebands");
    check(a->snap.speechSeconds < 5.0, "and its bare carrier is not speech");
    const auto f = run(fm, feedback(LiveMode::Fm, -8000.0, 8000.0));
    check(f->snap.state == LiveState::Valid && !f->snap.powerValid, "FM shows bandwidth and spill, no peak power");
    check(f->snap.occupiedHz() > 4000.0 && f->snap.occupiedHz() < 16000.0, "with a plausible bandwidth");
    const auto d = run(voiceLike(n, kRate, kCarrier + 1000.0, kCarrier + 1500.0, 0.2, 44), feedback(LiveMode::Digital));
    check(d->snap.state == LiveState::Valid && !d->snap.powerValid, "digital shows bandwidth and spill only");
    near(d->snap.occupiedHz(), 495.0, 60.0, "digital occupied bandwidth");
}

void twoToneCurve()
{
    const std::size_t n = 16384;
    const double f1 = kCarrier + 710.0;
    const double f2 = kCarrier + 1900.0;
    auto x = twoTone(n, kRate, f1, f2, 0.4, -1.0, 0.7);
    // Compression with phase conversion: y = x (1 - 0.3 r^2 + j 0.2 r^2).
    const std::complex<double> a3(-0.3, 0.2);
    for (auto& s : x) { s *= 1.0 + a3 * std::norm(s); }
    addNoise(x, 1e-4, 61);
    const EnvelopeResult r = measureEnvelope(toFloat(x, 0, n), kRate, f1 + 1.5, f2 - 1.5);
    check(r.valid && r.points.size() >= 20, "the drive curve is recovered");
    double worstGain = 0.0;
    double worstPhase = 0.0;
    // The reference is the lowest eighth to quarter of the range.
    const auto gain = [&](double drive) { const double e = 0.8 * drive; return 1.0 + a3 * e * e; };
    const std::complex<double> reference = gain(0.18);
    for (const EnvelopePoint& p : r.points) {
        const std::complex<double> want = gain(std::pow(10.0, p.driveDb / 20.0)) / reference;
        worstGain = std::max(worstGain, std::abs(p.gainDb - 20.0 * std::log10(std::abs(want))));
        worstPhase = std::max(worstPhase, std::abs(p.phaseDeg - std::arg(want) * 180.0 / std::numbers::pi));
    }
    near(worstGain, 0.0, 0.1, "gain against drive, dB");
    near(worstPhase, 0.0, 0.5, "phase against drive, degrees");
    const EnvelopeResult lopsided = measureEnvelope(toFloat(twoTone(n, kRate, f1, f2, 0.4, 0.3), 0, n), kRate, f1, f2);
    check(!lopsided.valid && !lopsided.invalidReason.empty(), "unequal tones are refused");
}

void limits()
{
    LinearityResult r;
    r.valid = true;
    const auto set = [&](double d3, double d5, double d7, bool floor7 = false) {
        r.products.clear();
        for (const auto& [order, level] : {std::pair{3, d3}, {5, d5}, {7, d7}}) {
            ImdProduct p;
            p.order = order;
            p.dbcPerTone = level;
            p.limitedByNoiseFloor = floor7 && order == 7;
            r.products.push_back(p);
        }
        return checkCsiLimits(r);
    };
    check(set(-37.0, -45.0, -55.0).verdict == Verdict::WithinLimits, "within the published limits");
    const LimitCheck over = set(-37.0, -40.0, -55.0);
    check(over.verdict == Verdict::OverLimits && over.worstOrder == 5, "one product over is over");
    check(set(-37.0, -45.0, -46.0, true).verdict == Verdict::None, "a floor above the limit gives no verdict");
    check(set(-37.0, -45.0, -55.0, true).verdict == Verdict::WithinLimits, "a floor below the limit does");
    r.clipped = true;
    check(set(-37.0, -45.0, -55.0).verdict == Verdict::None, "an overloaded receiver gives none");
}

void cost()
{
    auto x = voiceLike(std::size_t(10.0 * kRate), kRate, kCarrier + 300.0, kCarrier + 2700.0, 0.2, 71);
    Rig rig;
    rig.analyzer.configure(feedback());
    rig.analyzer.setKeyed(true);
    const auto from = std::chrono::steady_clock::now();
    rig.feed(x);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    std::printf("[INFO] 10 s of 192 kHz feedback at 30 pictures a second: %.0f ms, %.1f %% of one core\n", ms, ms / 100.0);
}

// The monitor on its own thread, as the app runs it: views open and close while
// the operator retunes. Under ThreadSanitizer this covers the hand-over of the
// configuration.
void configHandover()
{
    LiveMonitor monitor;
    double seenHigh = 0.0;
    QObject::connect(&monitor, &LiveMonitor::snapshotReady, qApp, [&](const LiveMonitor::SnapshotPtr& s) {
        seenHigh = s->filterHighHz;
    });
    const auto pictures = [&](int ms) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) { QCoreApplication::processEvents(QEventLoop::AllEvents, 10); }
    };
    LiveConfig c = feedback();
    monitor.setConfig(c);
    for (int i = 0; i < 20; ++i) {
        monitor.setRunning(true);
        monitor.submitIq(QVector<float>(4096, 0.01f), int(kRate));
        c.passband.highHz += 10.0;
        monitor.setConfig(c);
        if (i % 2) { pictures(40); }
        c.passband.highHz += 10.0;
        monitor.setConfig(c);
        monitor.setRunning(false);   // the last view closes right after the change
        c.conditions = std::to_string(i);
        if (i % 3 == 0) { monitor.setConfig(c); }
    }
    pictures(10);
    seenHigh = 0.0;
    monitor.setRunning(true);
    pictures(300);
    monitor.setRunning(false);
    near(seenHigh, c.passband.highHz - kCarrier, 0.01, "a change just before the last view closes is kept for the next one");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    configHandover();
    reachFollowsTheFilter();
    rateDropsUnderThePassband();
    cleanAndCompressed();
    otherStation();
    badInput();
    bursts();
    modes();
    twoToneCurve();
    limits();
    cost();
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
