// TuningEstimator + TuningSteadiness (#1494): the tone reading, the search
// window, and the confidence rule that keeps the indicator at "no signal"
// on weak, absent, wandering or competing signals. Then TuningIndicatorModel
// on RadioModel with an injected backend (no socket, no TX transport): the
// CW/CWL mapping onto 40 Hz segments (the block follows the tuning), the
// transmit blank, the reset on a retune, the hold through gaps, hidden
// outside CW and RTTY, the audio back after a reconnect, and a narrow
// filter's own noise read as no signal. RTTY: one window per tone against
// the slice's Mark and Shift, the tones named by RF, "centered" only when
// both are, a tone's own keying sidebands not counted as a competing station.
//
// Every input here is CONSTRUCTED: made-up tones, keying and noise, or
// hand-built frames. They check the arithmetic and the rule only; how the
// estimator behaves on real recordings was measured separately (the #1494 PR
// body gives the numbers).

#include "TestSettingsProfile.h"
#include "core/PcmFrame.h"
#include "core/TuningEstimator.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/SliceDelta.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "models/TuningIndicatorModel.h"

#include <QCoreApplication>
#include <QEvent>
#include <QEventLoop>
#include <QObject>
#include <QTimer>
#include <QVector>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <numbers>
#include <span>
#include <utility>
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

// An RTTY station keying random letters: start bit (space), five data bits,
// 1.5 stop bits (mark), continuous phase. CONSTRUCTED, as the rest.
void addFsk(std::vector<float>& x, double markHz, double spaceHz, double baud, double amplitude, std::uint64_t seed)
{
    Noise letters(seed);
    const double bit = kRate / baud;
    double phase = 0.0;
    std::size_t i = 0;
    while (i < x.size()) {
        const int letter = 1 + static_cast<int>(std::abs(letters.next()) * 1000.0) % 30;
        std::vector<std::pair<double, bool>> bits{{1.0, false}};
        for (int b = 0; b < 5; ++b) {
            bits.push_back({1.0, ((letter >> b) & 1) != 0});
        }
        bits.push_back({1.5, true});
        double end = static_cast<double>(i);
        for (const auto& [length, mark] : bits) {
            end += length * bit;
            for (; i < x.size() && static_cast<double>(i) < end; ++i) {
                phase += 2.0 * std::numbers::pi * (mark ? markHz : spaceHz) / kRate;
                x[i] += static_cast<float>(amplitude * std::sin(phase));
            }
        }
    }
}

void addNoise(std::vector<float>& x, double sigma, std::uint64_t seed)
{
    Noise n(seed);
    for (float& s : x) {
        s += static_cast<float>(sigma * n.next());
    }
}

// Random-phase sines every 0.25 Hz model receiver noise inside a narrow filter.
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
                                           TuningEstimator::Window noise = {0, 0},
                                           int competingSkipBins = TuningEstimator::kCompetingSkipBins)
{
    TuningEstimator est;
    TuningSteadiness steadiness;
    std::vector<TuningSteadiness::Reading> out;
    for (std::size_t end = static_cast<std::size_t>(est.fftSize()); end <= x.size(); end += kHop) {
        out.push_back(steadiness.push(est.analyze(std::span<const float>(x.data(), end), w, noise, competingSkipBins)));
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

// RTTY's skip leaves out a peak up to 5 bins (29 Hz) from the tone, where
// its keying sidebands sit; CW still counts an equal tone 25 Hz away as
// competing. At 45.45 Bd, the amateur rate, each tone of a keyed station is
// then trusted on every reading once the hold has filled; with CW's skip,
// readings drop out.
void testCompetingSkip()
{
    std::vector<float> x(4096, 0.0f);
    addTone(x, 600.0, 0.1);
    addTone(x, 625.0, 0.1);
    addNoise(x, 0.001, 5);
    TuningEstimator est;
    const auto close = [](const TuningEstimator::Frame& f) {
        return f.hasCompeting && f.peakDb - f.competingDb < 6.0;
    };
    check(close(est.analyze(x, {450, 750})), "CW: an equal tone 25 Hz away competes");
    check(!close(est.analyze(x, {450, 750}, {0, 0}, TuningEstimator::kRttyCompetingSkipBins)),
          "RTTY: a peak 25 Hz from the tone is left out");

    std::vector<float> fsk(static_cast<std::size_t>(60 * kRate), 0.0f);
    addFsk(fsk, 2125.0, 2295.0, 45.45, 0.1, 50);
    addNoise(fsk, 0.001, 1494);
    const auto settled = static_cast<std::size_t>((1.5 * kRate - 4096) / kHop) + 1; // the first reading past 1.5 s
    for (int tone : {2125, 2295}) {
        const auto readings = run(fsk, TuningEstimator::rttySearchWindow(tone, 170), {0, 0},
                                  TuningEstimator::kRttyCompetingSkipBins);
        bool always = readings.size() > settled;
        for (std::size_t i = settled; i < readings.size(); ++i) {
            always = always && readings[i].confident;
        }
        check(always, "RTTY 45.45 Bd keyed letters: each tone trusted on every reading after 1.5 s");
    }
}

// Estimate the noise from the filter's +/-25 Hz passband even when the
// search window extends to +/-50 Hz.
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

    // Just after a reset the noise reference rests on a few frames. These
    // seeds' noise clears 14 dB over it there (#7748).
    for (const std::uint64_t seed : {std::uint64_t{1015}, std::uint64_t{1116}}) {
        std::vector<float> fresh(static_cast<std::size_t>(2 * kRate), 0.0f);
        addFilteredNoise(fresh, pitch - 25, pitch + 25, 0.05, seed);
        bool lit = false;
        for (const auto& r : run(fresh, w, nb)) {
            lit = lit || r.confident;
        }
        check(!lit, "a 50 Hz filter's noise just after a reset never gives a reading");
    }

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

// ---- TuningIndicatorModel ----

using State = TuningIndicatorModel::State;

TuningSteadiness::Reading steadyAt(double hz)
{
    TuningSteadiness::Reading r;
    r.confident = true;
    r.toneHz = hz;
    return r;
}

void testMapping()
{
    const TuningEstimator::Window w{450, 750};
    auto map = [&](double hz, int sign) { return TuningIndicatorModel::mapReading(steadyAt(hz), 600, w, sign); };
    const auto none = TuningIndicatorModel::mapReading({}, 600, w, 1);
    check(none.state == State::NoSignal && none.segmentsPerSide == 3,
          "not confident: no signal, 3 segments each side at +/-150 Hz");
    check(TuningIndicatorModel::mapReading({}, 600, {500, 700}, 1).segmentsPerSide == 2
              && TuningIndicatorModel::mapReading({}, 600, {550, 650}, 1).segmentsPerSide == 1,
          "+/-100 Hz has 2 segments each side, +/-50 Hz has 1");
    auto r = map(620.0, 1);
    check(r.state == State::Centered && r.offsetHz == -20 && r.segment == 0, "20 Hz off is centered");
    r = map(621.0, 1);
    check(r.state == State::Off && r.offsetHz == -21 && r.segment == -1,
          "CWU: a tone 21 Hz above the pitch = tuned 21 Hz low: first segment left");
    check(map(660.0, 1).segment == -1 && map(661.0, 1).segment == -2 && map(700.0, 1).segment == -2
              && map(701.0, 1).segment == -3,
          "40 Hz segments: 21-60, 61-100, 101+");
    check(map(749.0, 1).segment == -3, "the outer segment holds everything past it");
    r = map(579.0, 1);
    check(r.offsetHz == 21 && r.segment == 1, "CWU: a tone below the pitch = tuned high: block right");
    r = map(630.0, -1);
    check(r.state == State::Off && r.offsetHz == 30 && r.segment == 1,
          "CWL: a tone above the pitch = the signal below the slice = tuned high: block right");
    check(map(570.0, -1).segment == -1, "CWL: a tone below the pitch = tuned low: block left");
}


void testRttyWindows()
{
    // ±60 Hz per tone, less at a narrow Shift: 12 Hz (two bins) short of half of it.
    auto w = TuningEstimator::rttySearchWindow(2125, 170);
    check(w.lowHz == 2065 && w.highHz == 2185, "RTTY: +/-60 Hz around a tone at 170 Hz shift");
    w = TuningEstimator::rttySearchWindow(2125, 850);
    check(w.lowHz == 2065 && w.highHz == 2185, "RTTY: still +/-60 Hz at 850 Hz shift");
    w = TuningEstimator::rttySearchWindow(2125, 100);
    check(w.lowHz == 2087 && w.highHz == 2163, "RTTY: 100 Hz shift: +/-38 Hz");
    bool apart = true;
    for (int shift = 24; shift <= 2000; ++shift) {
        const auto upper = TuningEstimator::rttySearchWindow(2125, shift);
        const auto lower = TuningEstimator::rttySearchWindow(2125 + shift, shift);
        apart = apart && lower.lowHz - upper.highHz >= 24;
    }
    check(apart, "RTTY: the two windows stay two main lobes apart at every Shift");
}

void testRttyMapping()
{
    const auto map = [](double lowerHz, double upperHz, int mark = 2125, int shift = 170) {
        return TuningIndicatorModel::mapRttyReading(lowerHz > 0 ? steadyAt(lowerHz) : TuningSteadiness::Reading{},
                                                    upperHz > 0 ? steadyAt(upperHz) : TuningSteadiness::Reading{},
                                                    mark, shift);
    };
    auto r = map(2295.0, 2125.0);
    check(r.rtty && r.state == State::Centered && r.lower.state == State::Centered
              && r.upper.state == State::Centered && r.segmentsPerSide == 1,
          "RTTY: the lower RF tone at mark + shift and the upper at mark: centered, 3 boxes per tone");
    r = map(2325.0, 2155.0);
    check(r.state == State::Off && r.lower.offsetHz == 30 && r.upper.offsetHz == 30 && r.lower.segment == 1
              && r.upper.segment == 1 && r.offsetHz == 30,
          "RTTY: both tones 30 Hz up in audio = the slice 30 Hz above the station: both blocks right");
    r = map(2265.0, 2095.0);
    check(r.state == State::Off && r.offsetHz == -30 && r.lower.segment == -1 && r.upper.segment == -1,
          "RTTY: both tones 30 Hz down in audio = tuned 30 Hz low: both blocks left");
    r = map(2320.0, 2160.0);
    check(r.offsetHz == 30 && r.lower.offsetHz == 25 && r.upper.offsetHz == 35, "RTTY: the overall offset is the mean");
    r = map(2325.0, 2125.0);
    check(r.state == State::Off && r.lower.state == State::Off && r.lower.segment == 1
              && r.upper.state == State::Centered && r.upper.segment == 0,
          "RTTY: a 200 Hz station on a 170 Hz slice: the upper tone centered, the lower one box right");
    r = map(0.0, 2125.0);
    check(r.state == State::Off && r.lower.state == State::NoSignal && r.upper.state == State::Centered,
          "RTTY: one tone only: never centered");
    r = map(0.0, 0.0);
    check(r.state == State::NoSignal, "RTTY: neither tone: no signal");
    r = map(2975.0, 2125.0, 2125, 850);
    check(r.state == State::Centered && r.segmentsPerSide == 1, "RTTY: 850 Hz shift, 3 boxes per tone");
    r = map(1170.0, 1000.0, 1000, 170);
    check(r.state == State::Centered, "RTTY: the targets follow the slice's mark");
}

class Source final : public IRadioBackend {
public:
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps;
        caps.maxSlices = 8;
        caps.hasDaxStreams = dax;
        if (carrierRelative) { caps.rxFilterControl.rttyCarrierLowCutHz = 150; }
        return caps;
    }
    bool ownsRxAudio() const override { return true; }
    void connectRadio(const RadioConnectRequest&) override { live = true; emit connected(); }
    void disconnectRadio() override { live = false; emit disconnected(); }
    bool isConnected() const override { return live; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override {} // no TX transport
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
    bool live = false;
    bool dax = false;
    bool carrierRelative = false;
    std::unique_ptr<PanadapterStream> stream;
};

struct ModelFixture {
    RadioModel radio;
    Source* source = nullptr;
    SliceModel* slice = nullptr;
    PcmProducer producer;
    Noise noise{1494};
    double phase = 0.0;

    explicit ModelFixture(bool withDax = false, bool transportAvailable = true, bool carrierRelative = false)
    {
        auto backend = std::make_unique<Source>();
        source = backend.get();
        source->dax = withDax;
        source->carrierRelative = carrierRelative;
        if (withDax && transportAvailable) {
            source->stream = std::make_unique<PanadapterStream>();
        }
        radio.setBackendForTest(std::move(backend), QStringLiteral("rtl"), source->stream.get());
        source->connectRadio({});
        slice = addCwSlice(3, 14.03);
        producer.start(PcmPurpose::Slice, 3, {24000, PcmLayout::Mono});
    }

    SliceModel* addCwSlice(int id, double mhz)
    {
        SliceDelta delta;
        delta.panId = QStringLiteral("tuning-pan");
        delta.frequency = mhz;
        delta.mode = QStringLiteral("CW");
        delta.filterLow = -250;
        delta.filterHigh = 250;
        delta.inUse = true;
        emit source->sliceChanged(id, delta);
        return radio.slice(id);
    }

    void apply(SliceDelta delta) { emit source->sliceChanged(3, delta); }

    // `seconds` of a steady tone (amplitude 0.1; 0 = the noise alone) in light
    // noise, in 50 ms frames.
    void feed(double seconds, double hz, double amplitude = 0.1)
    {
        const int blocks = static_cast<int>(seconds * 20.0 + 0.5);
        for (int b = 0; b < blocks; ++b) {
            QVector<float> block(1200);
            for (float& v : block) {
                v = static_cast<float>(amplitude * std::sin(phase) + 0.001 * noise.next());
                phase += 2.0 * std::numbers::pi * hz / kRate;
            }
            emit source->sliceAudioFrameReady(3, *producer.produce(block));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    }

    // Prepared audio, in 50 ms frames.
    void feedSamples(std::span<const float> x)
    {
        for (std::size_t at = 0; at + 1200 <= x.size(); at += 1200) {
            QVector<float> block(x.begin() + static_cast<std::ptrdiff_t>(at),
                                 x.begin() + static_cast<std::ptrdiff_t>(at + 1200));
            emit source->sliceAudioFrameReady(3, *producer.produce(block));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    }


    // `seconds` of both RTTY tones at once (amplitude 0.1 each; 0 = the noise
    // alone) in light noise. CONSTRUCTED: steady tones check the targets and
    // the per-tone rules; testRttyKeyedModel feeds a keyed station.
    void feedTones(double seconds, double upperHz, double lowerHz, double amplitude = 0.1)
    {
        const int blocks = static_cast<int>(seconds * 20.0 + 0.5);
        for (int b = 0; b < blocks; ++b) {
            QVector<float> block(1200);
            for (float& v : block) {
                v = static_cast<float>(amplitude * (std::sin(phase) + std::sin(lowerPhase)) + 0.001 * noise.next());
                phase += 2.0 * std::numbers::pi * upperHz / kRate;
                lowerPhase += 2.0 * std::numbers::pi * lowerHz / kRate;
            }
            emit source->sliceAudioFrameReady(3, *producer.produce(block));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        }
    }
    double lowerPhase = 0.0;
};

void testModel()
{
    ModelFixture f;
    check(f.slice != nullptr, "the injected backend creates a CW slice");
    if (!f.slice) {
        return;
    }
    TransmitModel& tx = f.radio.transmitModel();
    const int pitch = tx.cwPitch();
    TuningIndicatorModel model(f.radio);
    int changes = 0;
    QObject::connect(&model, &TuningIndicatorModel::readingChanged, [&] { ++changes; });
    check(model.reading().state == State::Hidden && model.sliceId() == -1, "no slice: hidden");
    model.setSlice(f.slice);
    check(model.reading().state == State::NoSignal && model.reading().segmentsPerSide == 3,
          "a CW slice with no audio yet: no signal, 7 segments on the 500 Hz filter");

    f.feed(1.0, pitch + 30.0);
    auto r = model.reading();
    check(r.state == State::Off && r.offsetHz == -30 && r.segment == -1,
          "a tone 30 Hz above the pitch: tuned 30 Hz low, one segment left");

    SliceDelta retune;
    retune.frequency = 14.031;
    f.apply(retune);
    check(model.reading().state == State::NoSignal, "a retune clears the reading at once");
    f.feed(0.6, pitch);
    check(model.reading().state == State::Centered, "the new tone on the pitch reads centered");

    // The hold through gaps: the steadiness lets go about 1 s
    // after the tone stops, then the reading stays kGapHoldMs (1.5 s) more.
    f.feed(2.0, pitch, 0.0);
    check(model.reading().state == State::Centered, "a 2 s gap: the trusted reading is still shown");
    f.feed(1.2, pitch, 0.0);
    check(model.reading().state == State::NoSignal, "a 3.2 s gap: no signal");
    f.feed(1.0, pitch);
    f.feed(1.5, pitch, 0.0);
    check(model.reading().state == State::Centered, "held again after a new reading");
    SliceDelta nudge;
    nudge.frequency = 14.03101;
    f.apply(nudge);
    check(model.reading().state == State::Centered && model.reading().offsetHz == 10,
          "a small retune moves the held reading at once");
    f.feed(1.0, pitch - 10.0);
    f.feed(1.5, pitch, 0.0);
    tx.setTransmitting(true);
    check(model.reading().state == State::NoSignal, "transmitting clears a held reading at once");
    tx.setTransmitting(false);
    f.feed(1.5, pitch);
    check(model.reading().state == State::Centered, "a reading again after transmitting");

    tx.setTransmitting(true);
    check(model.reading().state == State::NoSignal, "transmitting: no signal");
    f.feed(1.0, pitch);
    check(model.reading().state == State::NoSignal, "our own sending is never read");
    tx.setTransmitting(false);
    f.feed(0.45, pitch);
    check(model.reading().state == State::NoSignal, "still blank 0.45 s after transmitting");
    f.feed(1.0, pitch);
    check(model.reading().state == State::Centered, "back after the blank");

    SliceDelta narrow;
    narrow.filterLow = -50;
    narrow.filterHigh = 50;
    f.apply(narrow);
    r = model.reading();
    check(r.state == State::NoSignal && r.segmentsPerSide == 2,
          "a filter change clears the reading; a 100 Hz filter searches +/-100 Hz, 2 segments each side");
    f.feed(1.0, pitch);
    check(model.reading().state == State::Centered, "the reading returns on the new filter");

    QEventLoop wait;
    QTimer::singleShot(TuningIndicatorModel::kStaleMs + 200, &wait, &QEventLoop::quit);
    wait.exec();
    check(model.reading().state == State::NoSignal, "no audio for a second: no signal");

    SliceDelta usb;
    usb.mode = QStringLiteral("USB");
    f.apply(usb);
    check(model.reading().state == State::Hidden, "outside CW the bar is hidden");
    check(model.reading().routeStatus == DecoderAudioModel::RouteStatus::Inactive,
          "outside CW the indicator has no input route");
    f.feed(1.0, pitch);
    check(model.reading().state == State::Hidden, "audio outside CW is not read");

    SliceDelta cwl;
    cwl.mode = QStringLiteral("CWL");
    f.apply(cwl);
    f.feed(1.0, pitch + 30.0);
    r = model.reading();
    check(r.state == State::Off && r.offsetHz == 30 && r.segment == 1,
          "CWL: a tone above the pitch = the signal below the slice = tuned high, block right");

    SliceModel* other = f.addCwSlice(5, 14.04);
    model.setSlice(other);
    check(other && model.sliceId() == 5 && model.reading().state == State::NoSignal,
          "another CW slice: the old reading is not carried over");
    model.setSlice(f.slice);
    check(model.reading().state == State::NoSignal, "and back: the old frames are gone");
    f.feed(1.0, pitch);
    check(model.reading().state == State::Centered, "a reading on the slice again");
    emit f.source->sliceRemoved(3);
    check(model.reading().state == State::Hidden && model.sliceId() == -1,
          "the slice removed: hidden at once, before its deferred deletion");

    model.setSlice(other);
    model.setSlice(nullptr);
    check(model.reading().state == State::Hidden, "no slice again: hidden");
    check(changes > 0, "every change was announced");
}

void testReconnect()
{
    ModelFixture f;
    if (!f.slice) {
        return;
    }
    const int pitch = f.radio.transmitModel().cwPitch();
    TuningIndicatorModel model(f.radio);
    model.setSlice(f.slice);
    f.feed(1.0, pitch);
    check(model.reading().state == State::Centered, "before the reconnect: centered");

    f.source->disconnectRadio();
    emit f.radio.connectionStateChanged(false);
    check(model.reading().state == State::NoSignal, "disconnected: no signal");
    f.source->connectRadio({});
    f.radio.stageSessionModelsForReconnectForTest();
    emit f.radio.connectionStateChanged(true);
    check(!f.radio.slice(3), "the connect edge precedes slice reclaim");
    SliceModel* back = f.addCwSlice(3, 14.03);
    check(back == f.slice, "the reconnect brings back the same slice object");
    f.feed(1.0, pitch + 30.0);
    const auto r = model.reading();
    check(r.state == State::Off && r.offsetHz == -30,
          "after the reconnect the bar reads the slice's audio again");
}

void testRetune()
{
    for (const QString& mode : {QStringLiteral("CW"), QStringLiteral("CWL")}) {
        ModelFixture f;
        if (!f.slice) {
            check(false, "the injected backend creates a CW slice");
            return;
        }
        SliceDelta sideband;
        sideband.mode = mode;
        f.apply(sideband);
        TuningIndicatorModel model(f.radio);
        model.setSlice(f.slice);
        const int pitch = f.radio.transmitModel().cwPitch();
        const int sign = mode == QLatin1String("CW") ? 1 : -1;
        const double start = f.slice->frequency();
        f.feed(1.0, pitch + sign * 100.0);
        for (int step = 1; step <= 10; ++step) {
            SliceDelta retune;
            retune.frequency = start + step * 10.0e-6;
            f.apply(retune);
            const int offset = step * 10 - 100;
            check(model.reading().state != State::NoSignal && model.reading().offsetHz == offset,
                  "each dial step moves a trusted reading toward center in either sideband");
            f.feed(0.15, pitch - sign * (offset - 10));
            check(model.reading().offsetHz == offset && model.reading().state != State::NoSignal,
                  "in-flight audio cannot move the projected block");
        }
        f.feed(1.0, pitch + sign * 30.0);
        check(model.reading().state == State::Off && model.reading().offsetHz == -30,
              "new PCM replaces the projected reading after tuning stops");

        for (double lag : {0.15, 0.30}) {
            f.feed(1.0, pitch);
            check(model.reading().state == State::Centered, "before jumping to an empty frequency");
            SliceDelta jump;
            jump.frequency = f.slice->frequency() + 0.005;
            f.apply(jump);
            check(model.reading().state == State::NoSignal, "a jump out of range clears the reading");
            bool lit = false;
            const QMetaObject::Connection observed =
                QObject::connect(&model, &TuningIndicatorModel::readingChanged, [&] {
                    lit = lit || model.reading().state != State::NoSignal;
                });
            f.feed(lag, pitch);
            f.feed(3.0, pitch, 0.0);
            QObject::disconnect(observed);
            check(!lit, "up to 300 ms of old-frequency PCM cannot light the bar after a jump");
        }
    }
}

void testInputStatus()
{
    using Status = DecoderAudioModel::RouteStatus;
    for (bool transportAvailable : {true, false}) {
        ModelFixture f(true, transportAvailable);
        TuningIndicatorModel model(f.radio);
        model.setSlice(f.slice);
        check(model.reading().routeStatus == Status::SharedRxAudio, "unassigned Flex DAX uses shared audio");
        SliceDelta dax;
        dax.daxChannel = 2;
        f.apply(dax);
        check(model.reading().routeStatus == (transportAvailable ? Status::Bound : Status::DaxTransportUnavailable),
              "assigned DAX discloses whether its isolated input is available");
        if (transportAvailable) {
            check(f.source->stream->daxChannelHeldBy(2, PanadapterStream::DaxConsumer::TuningIndicator),
                  "the CW indicator holds its assigned DAX channel");
        }
        SliceDelta usb;
        usb.mode = QStringLiteral("USB");
        f.apply(usb);
        check(model.reading().state == State::Hidden && model.reading().routeStatus == Status::Inactive,
              "the DAX-backed indicator stops routing outside CW");
        if (transportAvailable) {
            check(!f.source->stream->daxChannelHeldBy(2, PanadapterStream::DaxConsumer::TuningIndicator),
                  "leaving CW releases the indicator's DAX channel");
        }
    }
}

// The model gives the estimator the filter's noise band, and a narrow band
// narrows how closely the keyed frames must agree.
void testNarrowFilterModel()
{
    struct Case {
        std::uint64_t seed;
        const char* what;
    };
    // 103: without the noise band, its noise reads as a tone. 1022: read as a
    // tone just after the filter change. 1669: read as a tone with a full hold
    // unless the frames agree to a sixth of the band (#7748).
    for (const Case& c : {Case{103, "the model on a 50 Hz filter, its noise alone: no signal throughout"},
                          Case{1022, "the model just after a change to a 50 Hz filter, its noise alone: no signal"},
                          Case{1669, "the model on a 50 Hz filter, its noise with a full hold: no signal"}}) {
        ModelFixture f;
        if (!f.slice) {
            check(false, "the injected backend creates a CW slice");
            return;
        }
        const int modelPitch = f.radio.transmitModel().cwPitch();
        TuningIndicatorModel model(f.radio);
        model.setSlice(f.slice);
        SliceDelta narrow;
        narrow.filterLow = -25;
        narrow.filterHigh = 25;
        f.apply(narrow);
        check(model.reading().segmentsPerSide == 1, "a 50 Hz filter: 3 segments");
        std::vector<float> slice(static_cast<std::size_t>(6 * kRate), 0.0f);
        addFilteredNoise(slice, modelPitch - 25, modelPitch + 25, 0.05, c.seed);
        bool lit = false;
        QObject::connect(&model, &TuningIndicatorModel::readingChanged,
                         [&] { lit = lit || model.reading().state != State::NoSignal; });
        f.feedSamples(slice);
        check(!lit && model.reading().state == State::NoSignal, c.what);
    }
}

void testWideFilterModel()
{
    struct Case {
        int halfWidthHz;
        double amplitude;
        int firstReadingFrame;
        const char* timingCheck;
    };
    // These weak tones reach the unadjusted threshold on the recorded frame
    // after a filter reset. A narrow-filter margin would delay each reading.
    for (const Case& c : {Case{60, 0.12, 7, "a 120 Hz filter reads the weak tone on frame 7"},
                         Case{250, 0.045, 10, "a 500 Hz filter reads the weak tone on frame 10"}}) {
        ModelFixture f;
        if (!f.slice) {
            check(false, "the injected backend creates a CW slice");
            return;
        }
        const int pitch = f.radio.transmitModel().cwPitch();
        TuningIndicatorModel model(f.radio);
        model.setSlice(f.slice);
        SliceDelta narrow;
        narrow.filterLow = -25;
        narrow.filterHigh = 25;
        f.apply(narrow);
        f.feed(1.0, pitch);
        check(model.reading().state == State::Centered, "the tone is centered before widening the filter");

        SliceDelta wide;
        wide.filterLow = -c.halfWidthHz;
        wide.filterHigh = c.halfWidthHz;
        f.apply(wide);
        check(model.reading().state == State::NoSignal, "widening the filter clears the old reading");
        f.feed(TuningIndicatorModel::kRetuneSkipMs / 1000.0, pitch, 0.0);

        std::vector<float> samples(c.firstReadingFrame * kHop, 0.0f);
        addFilteredNoise(samples, pitch - c.halfWidthHz, pitch + c.halfWidthHz, 0.05, 1494);
        addKeyedTone(samples, pitch, c.amplitude);
        const std::span<const float> audio(samples);
        f.feedSamples(audio.first(audio.size() - kHop));
        check(model.reading().state == State::NoSignal, "the wide-filter tone is not read before the expected frame");
        f.feedSamples(audio.last(kHop));
        check(model.reading().state == State::Centered, c.timingCheck);
    }
}


// RTTY (#1494): two tones against the slice's Mark and Shift, named by RF.
void testRttyModel()
{
    ModelFixture native(false, true, true);
    SliceDelta carrier;
    carrier.mode = QStringLiteral("RTTY");
    carrier.filterLow = -2550;
    carrier.filterHigh = -150;
    native.apply(carrier);
    TuningIndicatorModel indicator(native.radio);
    indicator.setSlice(native.slice);
    check(native.slice && !native.slice->rttyMarkRelative() && indicator.reading().state == State::Hidden,
          "a carrier-referenced FSK receiver supplies no mark or shift for the two-tone indicator");
    native.source->carrierRelative = false;
    emit native.radio.capabilitiesChanged(true, native.source->capabilities());
    check(indicator.reading().rtty && indicator.reading().state == State::NoSignal,
          "a mark-relative capability restores the indicator without another slice report");
    native.source->carrierRelative = true;
    emit native.radio.capabilitiesChanged(true, native.source->capabilities());
    check(indicator.reading().state == State::Hidden,
          "a late carrier-relative capability immediately hides the two-tone indicator");

    ModelFixture f;
    if (!f.slice) {
        check(false, "the injected backend creates a CW slice");
        return;
    }
    SliceDelta rtty;
    rtty.mode = QStringLiteral("RTTY");
    rtty.filterLow = -285; // what a FLEX-8400 reports in RTTY (SimBackend)
    rtty.filterHigh = 115;
    f.apply(rtty);
    TuningIndicatorModel model(f.radio);
    model.setSlice(f.slice);
    auto r = model.reading();
    check(r.rtty && r.state == State::NoSignal && r.segmentsPerSide == 1, "an RTTY slice: no signal yet, two tones");
    const int mark = f.slice->rttyMark();
    const int shift = f.slice->rttyShift();

    f.feedTones(1.5, mark, mark + shift);
    r = model.reading();
    check(r.state == State::Centered && r.lower.state == State::Centered && r.upper.state == State::Centered,
          "RTTY on its targets: both tones centered");

    SliceDelta retune;
    retune.frequency = f.slice->frequency() + 30.0e-6;
    f.apply(retune);
    r = model.reading();
    check(r.state == State::Off && r.offsetHz == 30 && r.lower.segment == 1 && r.upper.segment == 1,
          "the dial 30 Hz up: both trusted tones follow it at once, tuned 30 Hz high");
    f.feedTones(1.5, mark + 30, mark + shift + 30);
    r = model.reading();
    check(r.state == State::Off && r.lower.offsetHz == 30 && r.upper.offsetHz == 30,
          "new audio agrees with the projection");

    SliceDelta jump;
    jump.frequency = f.slice->frequency() + 0.005;
    f.apply(jump);
    check(model.reading().state == State::NoSignal, "a jump out of range clears both tones");
    f.feedTones(1.5, mark, mark + shift + 30);
    r = model.reading();
    check(r.state == State::Off && r.upper.state == State::Centered && r.lower.state == State::Off
              && r.lower.segment == 1,
          "a 200 Hz station on a 170 Hz slice: upper tone centered, lower tone one box right, never centered");

    SliceDelta back;
    back.frequency = f.slice->frequency() - 0.005;
    f.apply(back);
    f.feed(1.5, mark);
    r = model.reading();
    check(r.state == State::Off && r.upper.state == State::Centered && r.lower.state == State::NoSignal,
          "the mark tone alone (idle): the lower tone reads no signal, the bar is not centered");

    SliceDelta shiftOnly;
    shiftOnly.rttyShift = 200;
    f.apply(shiftOnly);
    check(model.reading().state == State::NoSignal, "a Shift change alone clears the reading");
    f.feedTones(1.5, mark, mark + 200);
    check(model.reading().state == State::Centered, "Shift 200, filter unchanged: the lower tone's target moves with it");

    SliceDelta wide;
    wide.rttyShift = 850;
    wide.filterLow = -925; // ModeFilterPresets' 1000 Hz preset at 850 Hz shift
    wide.filterHigh = 75;
    f.apply(wide);
    check(model.reading().state == State::NoSignal, "a Shift change clears the reading");
    f.feedTones(1.5, mark, mark + 850);
    check(model.reading().state == State::Centered, "850 Hz shift: the lower tone's target moves with it");

    SliceDelta markMove;
    markMove.rttyMark = 1000;
    f.apply(markMove);
    check(model.reading().state == State::NoSignal, "a Mark change clears the reading");
    f.feedTones(1.5, 1000, 1850);
    check(model.reading().state == State::Centered, "the targets follow the slice's Mark");

    TransmitModel& tx = f.radio.transmitModel();
    tx.setTransmitting(true);
    check(model.reading().state == State::NoSignal, "transmitting clears both tones");
    f.feedTones(1.0, 1000, 1850);
    check(model.reading().state == State::NoSignal, "our own sending is never read");
    tx.setTransmitting(false);
    f.feedTones(0.45, 1000, 1850);
    check(model.reading().state == State::NoSignal, "still blank 0.45 s after transmitting");
    f.feedTones(1.5, 1000, 1850);
    check(model.reading().state == State::Centered, "back after the blank");

    f.feedTones(2.0, 1000, 1850, 0.0);
    check(model.reading().state == State::Centered, "a 2 s gap: both trusted tones are still shown");
    f.feedTones(1.2, 1000, 1850, 0.0);
    check(model.reading().state == State::NoSignal, "a 3.2 s gap: no signal");

    SliceDelta digl;
    digl.mode = QStringLiteral("DIGL");
    f.apply(digl);
    check(model.reading().state == State::Hidden && !model.reading().rtty, "DIGL is not RTTY: hidden");
}

// Narrow Shifts (#1494): each tone's window ends 12 Hz short of half the Shift.
// Measured with steady CONSTRUCTED tones (Marks 1000-3400): from Shift 100 Hz a
// 30 Hz mistuning reads; a station on its targets reads centered at every Mark
// from 72 Hz, at some from 68 Hz, and below 68 Hz at none.
void testRttyNarrowShiftModel()
{
    struct Result {
        TuningIndicatorModel::Reading reading;
        bool lit = false;
    };
    // `offHz` moves both tones; a negative `offHz` feeds the passband's noise alone.
    const auto readAt = [](int shift, int offHz) {
        Result out;
        ModelFixture f;
        if (!f.slice) {
            return out;
        }
        SliceDelta rtty;
        rtty.mode = QStringLiteral("RTTY");
        rtty.filterLow = -285;
        rtty.filterHigh = 115;
        rtty.rttyShift = shift;
        f.apply(rtty);
        TuningIndicatorModel model(f.radio);
        model.setSlice(f.slice);
        QObject::connect(&model, &TuningIndicatorModel::readingChanged, [&] {
            out.lit = out.lit || model.reading().lower.state != State::NoSignal
                || model.reading().upper.state != State::NoSignal;
        });
        const int mark = f.slice->rttyMark();
        if (offHz < 0) {
            std::vector<float> x(static_cast<std::size_t>(6 * kRate), 0.0f);
            addFilteredNoise(x, mark - 115, mark + 285, 0.05, 103);
            f.feedSamples(x);
        } else {
            f.feedTones(1.5, mark + offHz, mark + shift + offHz);
        }
        out.reading = model.reading();
        return out;
    };
    auto r = readAt(50, 0);
    check(!r.lit && r.reading.state == State::NoSignal, "RTTY Shift 50: a station on its targets never lights the bar");
    r = readAt(75, 0);
    check(r.reading.state == State::Centered, "RTTY Shift 75: a station on its targets reads centered");
    r = readAt(75, 30);
    check(r.reading.state == State::NoSignal, "RTTY Shift 75: 30 Hz off is outside the +/-25 Hz windows");
    r = readAt(85, 0);
    check(r.reading.state == State::Centered, "RTTY Shift 85: on its targets reads centered");
    r = readAt(100, 30);
    check(r.reading.state == State::Off && r.reading.offsetHz == 30 && r.reading.lower.segment == 1
              && r.reading.upper.segment == 1,
          "RTTY Shift 100: a 30 Hz mistuning reads on both tones");
    r = readAt(75, -1);
    check(!r.lit && r.reading.state == State::NoSignal, "RTTY Shift 75: the passband's noise alone never lights the bar");
}

// RTTY's noise reference is the part of each window inside the filter (#1494).
// A preset can leave 35 Hz of a window outside the filter; CONSTRUCTED noise
// alone must not light the bar there.
void testRttyFilterNoiseModel()
{
    struct Case {
        int shift;
        int filterLow; // ModeFilterPresets: the preset centred between the two tones
        int filterHigh;
        const char* message;
    };
    for (const Case& c : {Case{450, -475, 25, "RTTY Shift 450, 500 Hz preset: noise alone never lights the bar"},
                          Case{200, -225, 25, "RTTY Shift 200, 250 Hz preset: noise alone never lights the bar"}}) {
        for (std::uint64_t seed : {101u, 102u, 103u}) {
            ModelFixture f;
            if (!f.slice) {
                check(false, "the injected backend creates a CW slice");
                return;
            }
            SliceDelta rtty;
            rtty.mode = QStringLiteral("RTTY");
            rtty.filterLow = c.filterLow;
            rtty.filterHigh = c.filterHigh;
            rtty.rttyShift = c.shift;
            f.apply(rtty);
            TuningIndicatorModel model(f.radio);
            model.setSlice(f.slice);
            bool lit = false;
            QObject::connect(&model, &TuningIndicatorModel::readingChanged, [&] {
                lit = lit || model.reading().lower.state != State::NoSignal
                    || model.reading().upper.state != State::NoSignal;
            });
            const int mark = f.slice->rttyMark();
            std::vector<float> x(static_cast<std::size_t>(10 * kRate), 0.0f);
            addFilteredNoise(x, mark - c.filterHigh, mark - c.filterLow, 0.05, seed);
            f.feedSamples(x);
            check(!lit, c.message);
        }
    }
}

// A keyed RTTY station through the model (#1494), CONSTRUCTED letters at 50
// and 75 Bd: a tone's keying sidebands are not a competing station, so the bar
// holds centered.
void testRttyKeyedModel()
{
    for (double baud : {50.0, 75.0}) {
        ModelFixture f;
        if (!f.slice) {
            check(false, "the injected backend creates a CW slice");
            return;
        }
        SliceDelta rtty;
        rtty.mode = QStringLiteral("RTTY");
        rtty.filterLow = -285;
        rtty.filterHigh = 115;
        f.apply(rtty);
        TuningIndicatorModel model(f.radio);
        model.setSlice(f.slice);
        const int mark = f.slice->rttyMark();
        std::vector<float> x(static_cast<std::size_t>(60 * kRate), 0.0f);
        addFsk(x, mark, mark + f.slice->rttyShift(), baud, 0.1, 50);
        addNoise(x, 0.001, 1494);
        bool always = true;
        for (std::size_t at = 0; at + kHop <= x.size(); at += kHop) {
            f.feedSamples(std::vector<float>(x.begin() + static_cast<std::ptrdiff_t>(at),
                                             x.begin() + static_cast<std::ptrdiff_t>(at + kHop)));
            if (at >= static_cast<std::size_t>(1.5 * kRate)) {
                always = always && model.reading().state == State::Centered;
            }
        }
        check(always, "RTTY keyed letters at 50 and 75 Bd: the bar centered on every reading after 1.5 s");
    }
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settings("tuning_estimator_test");
    QCoreApplication app(argc, argv);
    testSearchWindow();
    testPeak();
    testGate();
    testSteadiness();
    testCompeting();
    testOnAudio();
    testCompetingSkip();
    testNarrowFilter();
    testMapping();
    testModel();
    testReconnect();
    testRetune();
    testInputStatus();
    testNarrowFilterModel();
    testWideFilterModel();
    testRttyWindows();
    testRttyMapping();
    testRttyModel();
    testRttyNarrowShiftModel();
    testRttyKeyedModel();
    testRttyFilterNoiseModel();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("tuning_estimator_test: all checks passed\n");
    return 0;
}
