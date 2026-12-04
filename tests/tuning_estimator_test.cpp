// TuningEstimator + TuningSteadiness (#1494): the tone reading, the search
// window, and the confidence rule that keeps the indicator at "no signal"
// on weak, absent, wandering or competing signals.
//
// Every input here is CONSTRUCTED: made-up tones, keying and noise, or
// hand-built frames. They check the arithmetic and the rule only; how the
// estimator behaves on real recordings was measured separately (the #1494 PR
// body gives the numbers).

#include "core/TuningEstimator.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <span>
#include <vector>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

constexpr double kRate = 24000.0;
constexpr int kHop = 1200; // 50 ms: the indicator's 20 Hz reading rate

// Deterministic Gaussian noise on every platform (std::normal_distribution
// is implementation-defined).
class Noise {
public:
    explicit Noise(std::uint64_t seed) : m_state(seed) {}
    double next()
    {
        const double u1 = (static_cast<double>(step() >> 11) + 1.0) / 9007199254740993.0;
        const double u2 = static_cast<double>(step() >> 11) / 9007199254740992.0;
        return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * std::numbers::pi * u2);
    }

private:
    std::uint64_t step()
    {
        m_state ^= m_state << 13;
        m_state ^= m_state >> 7;
        m_state ^= m_state << 17;
        return m_state;
    }
    std::uint64_t m_state;
};

void addTone(std::vector<float>& x, double hz, double amplitude)
{
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] += static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * hz * i / kRate));
    }
}

// 20 WPM keying (60 ms dits), on/off pattern of ".-- " repeated, 5 ms edges.
void addKeyedTone(std::vector<float>& x, double hz, double amplitude)
{
    static constexpr int kPattern[] = {1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 0, 0};
    const int dit = static_cast<int>(0.060 * kRate);
    const int edge = static_cast<int>(0.005 * kRate);
    for (std::size_t i = 0; i < x.size(); ++i) {
        const int unit = static_cast<int>(i / dit);
        if (!kPattern[unit % 12]) {
            continue;
        }
        const int inUnit = static_cast<int>(i % dit);
        const bool prevOn = kPattern[(unit + 11) % 12] != 0;
        const bool nextOn = kPattern[(unit + 1) % 12] != 0;
        double env = 1.0;
        if (!prevOn && inUnit < edge) {
            env = 0.5 - 0.5 * std::cos(std::numbers::pi * inUnit / edge);
        } else if (!nextOn && dit - inUnit < edge) {
            env = 0.5 - 0.5 * std::cos(std::numbers::pi * (dit - inUnit) / edge);
        }
        x[i] += static_cast<float>(env * amplitude * std::sin(2.0 * std::numbers::pi * hz * i / kRate));
    }
}

void addNoise(std::vector<float>& x, double sigma, std::uint64_t seed)
{
    Noise n(seed);
    for (float& s : x) {
        s += static_cast<float>(sigma * n.next());
    }
}

// Noise that only a filter from lowHz to highHz lets through, with nothing
// outside it: random-phase sines every 0.25 Hz. Stands for the receiver's own
// noise in a narrow CW filter (FLEX-8400, 50 Hz filter, 2026-12-05).
void addFilteredNoise(std::vector<float>& x, double lowHz, double highHz, double rms, std::uint64_t seed)
{
    Noise n(seed);
    const int count = static_cast<int>((highHz - lowHz) / 0.25) + 1;
    const double sigma = rms / std::sqrt(static_cast<double>(count));
    for (int j = 0; j < count; ++j) {
        const double w = 2.0 * std::numbers::pi * (lowHz + 0.25 * j) / kRate;
        const double a = sigma * n.next();
        const double b = sigma * n.next();
        for (std::size_t i = 0; i < x.size(); ++i) {
            x[i] += static_cast<float>(a * std::cos(w * i) + b * std::sin(w * i));
        }
    }
}

// Runs the estimator over `x` at the indicator's rate; returns each reading.
std::vector<TuningSteadiness::Reading> run(const std::vector<float>& x, TuningEstimator::Window w,
                                           TuningEstimator::Window noise = {0, 0})
{
    TuningEstimator est;
    TuningSteadiness steadiness;
    std::vector<TuningSteadiness::Reading> out;
    for (std::size_t end = static_cast<std::size_t>(est.fftSize()); end <= x.size(); end += kHop) {
        out.push_back(steadiness.push(est.analyze(std::span<const float>(x.data(), end), w, noise)));
    }
    return out;
}

TuningEstimator::Frame frame(double hz, double snrDb = 20.0)
{
    TuningEstimator::Frame f;
    f.valid = true;
    f.peakHz = hz;
    f.noiseDb = -60.0;
    f.peakDb = f.noiseDb + snrDb;
    f.snrDb = snrDb;
    return f;
}

void testSearchWindow()
{
    // The 8400's CW filter is -250..+250 around the pitch: cwWindow() gives
    // 100..1100 Hz, capped at the decoder's +/-150 Hz.
    auto w = TuningEstimator::cwSearchWindow(-250, 250, 600, kRate);
    check(w.lowHz == 450 && w.highHz == 750, "-250..250 at 600 Hz searches 450..750");
    w = TuningEstimator::cwSearchWindow(-25, 25, 600, kRate);
    check(w.lowHz == 550 && w.highHz == 650, "a 50 Hz filter keeps cwWindow()'s +/-50 Hz");
    w = TuningEstimator::cwSearchWindow(-250, 250, 300, kRate);
    check(w.lowHz == 150 && w.highHz == 450, "a 300 Hz pitch searches 150..450");
    auto n = TuningEstimator::cwNoiseBand(-25, 25, 600);
    check(n.lowHz == 575 && n.highHz == 625, "a 50 Hz filter: noise from 575..625");
    n = TuningEstimator::cwNoiseBand(-100, 300, 600);
    check(n.lowHz == 500 && n.highHz == 700, "an off-center filter: the nearer edge on both sides");
    n = TuningEstimator::cwNoiseBand(50, 300, 600);
    check(n.lowHz == 0 && n.highHz == 0, "the pitch outside the filter: no noise band");
}

void testPeak()
{
    TuningEstimator est;
    check(est.fftSize() == 4096, "4096-point FFT");
    std::vector<float> x(8192, 0.0f);
    addTone(x, 613.3, 0.1);
    const auto f = est.analyze(x, {450, 750});
    check(f.valid, "a full block in a normal window is analyzed");
    check(std::abs(f.peakHz - 613.3) < 0.5, "a tone between bins reads within 0.5 Hz");
    check(std::abs(f.peakDb - (-20.0)) < 1.5, "a 0.1 sine reads about -20 dB");

    std::vector<float> y(8192, 0.0f);
    addTone(y, 800.0, 0.5);
    addTone(y, 600.0, 0.05);
    const auto g = est.analyze(y, {450, 750});
    check(std::abs(g.peakHz - 600.0) < 0.5, "a stronger tone above the window is not searched");
    std::vector<float> z(8192, 0.0f);
    addTone(z, 400.0, 0.5);
    addTone(z, 600.0, 0.05);
    check(std::abs(est.analyze(z, {450, 750}).peakHz - 600.0) < 0.5,
          "a stronger tone below the window is not searched");

    // A tone just outside the window (440 Hz against 450..750): its skirt is not read at the edge.
    std::vector<float> edge(8192, 0.0f);
    addTone(edge, 440.0, 0.5);
    check(!est.analyze(edge, {450, 750}).valid,
          "a tone just outside the window, alone: no frame, not a reading at the edge");
    addTone(edge, 700.0, 0.05);
    check(std::abs(est.analyze(edge, {450, 750}).peakHz - 700.0) < 0.5,
          "a weaker tone inside the window beside a stronger one just outside: the inside tone");

    check(!est.analyze(std::span<const float>(x.data(), 4095), {450, 750}).valid,
          "fewer samples than the FFT: no frame");
    check(!est.analyze(x, {600, 610}).valid, "a window under three bins: no frame");
}

void testGate()
{
    TuningSteadiness s;
    TuningSteadiness::Reading r;
    for (int i = 0; i < 20; ++i) {
        r = s.push(frame(600.0, 13.9));
    }
    check(!r.confident && r.keyedFrames == 0, "frames under 14 dB never count");
    s.reset();
    for (int i = 0; i < 20; ++i) {
        r = s.push(frame(600.0, 14.0));
    }
    check(r.confident && r.toneHz == 600.0, "steady frames at 14 dB give a reading");

    s.reset();
    s.push(frame(600.0));
    r = s.push(frame(600.0));
    check(!r.confident, "two keyed frames are not enough");
    r = s.push(frame(600.0));
    check(r.confident, "three keyed frames are");

    // The hold forgets: 20 empty frames later nothing is left.
    for (int i = 0; i < 20; ++i) {
        r = s.push(TuningEstimator::Frame{});
    }
    check(!r.confident && r.keyedFrames == 0, "a 1 s gap clears the reading");
}

void testSteadiness()
{
    TuningSteadiness s;
    TuningSteadiness::Reading r;
    // Two stations taking turns 50 Hz apart: half the frames each.
    for (int i = 0; i < 20; ++i) {
        r = s.push(frame(i % 2 ? 650.0 : 600.0));
    }
    check(!r.confident, "two alternating tones 50 Hz apart: no signal");

    // 12 of 20 within 20 Hz (60 %) is steady; 11 of 20 is not.
    s.reset();
    for (int i = 0; i < 20; ++i) {
        r = s.push(frame(i < 12 ? 600.0 + (i % 3) : 700.0 + 9.0 * i));
    }
    check(r.confident, "60 % of the frames within 20 Hz: a reading");
    s.reset();
    for (int i = 0; i < 20; ++i) {
        r = s.push(frame(i < 11 ? 600.0 + (i % 3) : 700.0 + 9.0 * i));
    }
    check(!r.confident, "55 % within 20 Hz: no signal");

    // The reading is the median of the steady frames, not of all of them.
    s.reset();
    for (double hz : {598.0, 600.0, 602.0, 604.0, 700.0}) {
        r = s.push(frame(hz));
    }
    check(r.confident && r.toneHz == 601.0, "the outlier is left out of the reading");
}

void testCompeting()
{
    TuningSteadiness s;
    TuningSteadiness::Reading r;
    auto f = frame(600.0);
    f.hasCompeting = true;
    f.competingHz = 640.0;
    f.competingDb = f.peakDb - 5.9;
    for (int i = 0; i < 20; ++i) {
        r = s.push(f);
    }
    check(!r.confident && r.competing, "a second peak within 6 dB: no signal");
    s.reset();
    f.competingDb = f.peakDb - 6.0;
    for (int i = 0; i < 20; ++i) {
        r = s.push(f);
    }
    check(r.confident, "a second peak 6 dB down: a reading");
}

void testOnAudio()
{
    const auto w = TuningEstimator::cwSearchWindow(-250, 250, 600, kRate);

    std::vector<float> keyed(static_cast<std::size_t>(10 * kRate), 0.0f);
    addKeyedTone(keyed, 587.7, 0.1);
    addNoise(keyed, 0.01, 1494);
    auto readings = run(keyed, w);
    int first = -1;
    bool allClose = true;
    for (std::size_t i = 0; i < readings.size(); ++i) {
        if (readings[i].confident) {
            if (first < 0) {
                first = static_cast<int>(i);
            }
            allClose = allClose && std::abs(readings[i].toneHz - 587.7) < 1.0;
        }
    }
    check(first >= 0 && first < 10, "a keyed tone gives a reading within half a second");
    check(allClose, "every reading of the keyed tone is within 1 Hz");

    std::vector<float> noise(static_cast<std::size_t>(10 * kRate), 0.0f);
    addNoise(noise, 0.01, 7);
    bool anyConfident = false;
    for (const auto& r : run(noise, w)) {
        anyConfident = anyConfident || r.confident;
    }
    check(!anyConfident, "noise alone never gives a reading");

    std::vector<float> two(static_cast<std::size_t>(10 * kRate), 0.0f);
    addTone(two, 560.0, 0.1);
    addTone(two, 640.0, 0.1);
    addNoise(two, 0.01, 11);
    anyConfident = false;
    for (const auto& r : run(two, w)) {
        anyConfident = anyConfident || r.confident;
    }
    check(!anyConfident, "two equal tones in the window never give a reading");
}

// A 50 Hz filter: the search window is +/-50 Hz, the filter passes +/-25 Hz.
// On the radio its noise alone read "centered" (2026-12-05) because the bins
// outside the filter pulled the noise reference down.
void testNarrowFilter()
{
    const int pitch = 600;
    const auto w = TuningEstimator::cwSearchWindow(-25, 25, pitch, kRate);
    const auto nb = TuningEstimator::cwNoiseBand(-25, 25, pitch);

    std::vector<float> noise(static_cast<std::size_t>(6 * kRate), 0.0f);
    addFilteredNoise(noise, pitch - 25, pitch + 25, 0.05, 50);
    bool anyConfident = false;
    for (const auto& r : run(noise, w, nb)) {
        anyConfident = anyConfident || r.confident;
    }
    check(!anyConfident, "a 50 Hz filter's own noise never gives a reading");

    // A weak keyed tone: counted in the noise median, its own bins (half the
    // filter) would hide it most of the time.
    std::vector<float> keyed = noise;
    addKeyedTone(keyed, pitch + 12.0, 0.14);
    int confident = 0;
    int total = 0;
    bool allClose = true;
    for (const auto& r : run(keyed, w, nb)) {
        ++total;
        if (r.confident) {
            ++confident;
            allClose = allClose && std::abs(r.toneHz - (pitch + 12.0)) < 2.0;
        }
    }
    check(2 * confident > total && allClose, "a weak keyed tone in that noise reads most of the time, within 2 Hz");
}

} // namespace

int main()
{
    testSearchWindow();
    testPeak();
    testGate();
    testSteadiness();
    testCompeting();
    testOnAudio();
    testNarrowFilter();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("tuning_estimator_test: all checks passed\n");
    return 0;
}
