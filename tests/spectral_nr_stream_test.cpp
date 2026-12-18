#include "core/SpectralNR.h"

#include <QString>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

namespace AetherSDR {

class SpectralNrTestAccess {
public:
    static double scaledI0(double x) { return SpectralNR::bessI0e(x); }
    static double scaledI1(double x) { return SpectralNR::bessI1e(x); }
};

} // namespace AetherSDR

using AetherSDR::SpectralNR;
using AetherSDR::SpectralNrTestAccess;

namespace {

constexpr int kRate = 24000;
// Long enough that both supported geometries finish their one-second
// dry-to-processed startup ramp and then run in steady state.
constexpr int kStreamSamples = 36031;

std::vector<float> toneAndNoise(int samples, int onset, float amplitude, float noiseScale,
                                std::uint32_t seed = 20261215)
{
    std::vector<float> input(samples);
    std::uint32_t noise = seed;
    for (int i = 0; i < samples; ++i) {
        noise = 1664525u * noise + 1013904223u;
        const float white = static_cast<float>(noise >> 8) * (1.0f / 8388608.0f) - 1.0f;
        const double phase = 2.0 * std::numbers::pi * i / kRate;
        const double signal = i < onset ? 0.0
            : (std::sin(phase * 937.5) + 0.2 * std::sin(phase * 1734.375)) / 1.2;
        input[i] = amplitude * signal + noiseScale * white;
    }
    return input;
}

std::vector<float> process(SpectralNR& nr, std::span<const float> input, int blockSize)
{
    std::vector<float> output(input.size());
    const int samples = static_cast<int>(input.size());
    for (int offset = 0; offset < samples; offset += blockSize) {
        nr.process(input.data() + offset, output.data() + offset,
                   std::min(blockSize, samples - offset));
    }
    return output;
}

std::vector<float> processStereo(SpectralNR& nr, std::span<const float> interleaved,
                                 int blockFrames)
{
    std::vector<float> output(interleaved.size());
    const int frames = static_cast<int>(interleaved.size() / 2);
    for (int offset = 0; offset < frames; offset += blockFrames) {
        nr.processStereo(interleaved.data() + 2 * offset, output.data() + 2 * offset,
                         std::min(blockFrames, frames - offset));
    }
    return output;
}

std::vector<float> interleave(std::span<const float> left, std::span<const float> right)
{
    std::vector<float> stereo(2 * left.size());
    for (std::size_t i = 0; i < left.size(); ++i) {
        stereo[2 * i] = left[i];
        stereo[2 * i + 1] = right[i];
    }
    return stereo;
}

std::vector<float> channel(std::span<const float> interleaved, int index)
{
    std::vector<float> samples(interleaved.size() / 2);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = interleaved[2 * i + index];
    }
    return samples;
}

double rms(std::span<const float> samples)
{
    double sumSquares = 0.0;
    for (const double sample : samples) {
        sumSquares += sample * sample;
    }
    return std::sqrt(sumSquares / samples.size());
}

bool allFinite(std::span<const float> samples)
{
    return std::ranges::all_of(samples, [](float sample) { return std::isfinite(sample); });
}

double maxDifference(std::span<const float> a, std::span<const float> b)
{
    double largest = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        largest = std::max(largest, std::abs(double(a[i]) - b[i]));
    }
    return largest;
}

// Output level relative to the input over the same window, in dB. The output
// lags the input by one FFT frame.
double windowGainDb(std::span<const float> input, std::span<const float> output,
                    int first, int count, int latency)
{
    return 20.0 * std::log10(rms(output.subspan(first + latency, count))
                             / rms(input.subspan(first, count)));
}

void applyNonDefaultSettings(SpectralNR& nr)
{
    nr.setGainMethod(0);
    nr.setNpeMethod(1);
    nr.setQspp(0.35f);
    nr.setGainFloor(0.05f);
    nr.setGainMax(0.8f);
    nr.setGainSmooth(0.9f);
    nr.setAeFilter(false);
}

} // namespace

class SpectralNrStreamTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void scaledBesselMatchesReference()
    {
        struct Reference {
            double x;
            double i0;
            double i1;
        };
        // Reference values from the power series for I0 and I1, scaled by exp(-x).
        const Reference values[] = {
            {0.0, 1.0, 0.0},
            {0.5, 0.645035270449150, 0.156420803184872},
            {3.74, 0.214772648612819, 0.183141622320588},
            {3.76, 0.214142872424760, 0.182795563491230},
            {8.0, 0.143431781856850, 0.134142493292698},
            {40.0, 0.063278279875235, 0.062482229074442},
            {50.0, 0.056561626647454, 0.055993123892895},
        };
        for (const auto& [x, i0, i1] : values) {
            QVERIFY(std::abs(SpectralNrTestAccess::scaledI0(x) - i0) < 2e-7);
            QVERIFY(std::abs(SpectralNrTestAccess::scaledI1(x) - i1) < 2e-7);
            QCOMPARE(SpectralNrTestAccess::scaledI0(-x), SpectralNrTestAccess::scaledI0(x));
            QCOMPARE(SpectralNrTestAccess::scaledI1(-x), -SpectralNrTestAccess::scaledI1(x));
        }
    }

    void scaledBesselStaysFiniteBeyondTheUnscaledRange()
    {
        for (const double x : {800.0, 1420.0, 1e6, std::numeric_limits<double>::max()}) {
            const double asymptotic = 1.0 / (std::sqrt(2.0 * std::numbers::pi) * std::sqrt(x));
            for (const double term : {SpectralNrTestAccess::scaledI0(x), SpectralNrTestAccess::scaledI1(x)}) {
                QVERIFY(std::isfinite(term));
                QVERIFY(std::abs(term / asymptotic - 1.0) < 0.001);
            }
        }
    }

    void linearGainFormulaStaysBoundedAtExtremeSnr()
    {
        // The Gaussian-linear Ephraim-Malah gain, stressed far beyond the
        // runtime a-posteriori SNR cap. Unscaled Bessel terms overflow above
        // v = 1420, which would make the gain NaN and the gain stage would
        // substitute its 0.01 sentinel for a strong signal.
        constexpr double gf1p5 = 0.8862269254527580;
        constexpr double gamma = 1e4;
        for (const double v : {1419.0, 1420.0, 1421.0, 2000.0, 5000.0, 10000.0}) {
            const double gain = gf1p5 * std::sqrt(v) / gamma
                * ((1.0 + v) * SpectralNrTestAccess::scaledI0(0.5 * v)
                   + v * SpectralNrTestAccess::scaledI1(0.5 * v));
            QVERIFY2(std::isfinite(gain) && gain > 0.05 && gain <= 1.1,
                     qPrintable(QStringLiteral("v=%1 gain=%2").arg(v).arg(gain)));
        }
    }

    void clampsSettingsAtTheProcessor()
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        SpectralNR nr;

        nr.setGainMax(1.5f);
        nr.setGainMax(nan);
        QCOMPARE(nr.gainMax(), 1.0f);
        nr.setGainMax(4.0f);
        QCOMPARE(nr.gainMax(), 2.0f);
        nr.setGainMax(-1.0f);
        QCOMPARE(nr.gainMax(), 0.0f);

        nr.setGainFloor(0.5f);
        nr.setGainFloor(nan);
        QCOMPARE(nr.gainFloor(), 0.0f);
        nr.setGainFloor(1.25f);
        QCOMPARE(nr.gainFloor(), 1.0f);
        nr.setGainFloor(-1.0f);
        QCOMPARE(nr.gainFloor(), 0.0f);

        nr.setQspp(0.5f);
        nr.setQspp(nan);
        QCOMPARE(nr.qspp(), 0.20f);
        nr.setQspp(1.0f);
        QCOMPARE(nr.qspp(), 0.9999f);
        nr.setQspp(0.0f);
        QCOMPARE(nr.qspp(), 0.0001f);

        nr.setGainSmooth(0.5f);
        nr.setGainSmooth(nan);
        QCOMPARE(nr.gainSmooth(), 0.85f);
        nr.setGainSmooth(0.5f);
        nr.setGainSmooth(inf);
        QCOMPARE(nr.gainSmooth(), 0.85f);
        nr.setGainSmooth(-1.0f);
        QCOMPARE(nr.gainSmooth(), 0.0f);
        nr.setGainSmooth(1.0f);
        QCOMPARE(nr.gainSmooth(), 0.9999f);

        nr.setGainMethod(99);
        QCOMPARE(nr.gainMethod(), 3);
        nr.setGainMethod(-1);
        QCOMPARE(nr.gainMethod(), 0);
        nr.setNpeMethod(-3);
        QCOMPARE(nr.npeMethod(), 0);
        nr.setNpeMethod(42);
        QCOMPARE(nr.npeMethod(), 2);
    }

    void audioIsIndependentOfCallbackSize_data()
    {
        QTest::addColumn<int>("fftSize");
        QTest::addColumn<int>("overlap");
        QTest::addColumn<int>("blockSize");
        // Bursts are larger than the overlap-add rings and deliberately not hop
        // multiples, so the internal split leaves a partial hop for the next
        // call to complete.
        QTest::newRow("256/2 short") << 256 << 2 << 73;
        QTest::newRow("256/2 burst") << 256 << 2 << 1000;
        QTest::newRow("1024/4 short") << 1024 << 4 << 73;
        QTest::newRow("1024/4 burst") << 1024 << 4 << 4999;
    }

    void audioIsIndependentOfCallbackSize()
    {
        QFETCH(int, fftSize);
        QFETCH(int, overlap);
        QFETCH(int, blockSize);
        const auto input = toneAndNoise(kStreamSamples, 1111, 0.32f, 0.04f);
        SpectralNR atHop(fftSize, kRate, overlap);
        SpectralNR inBlocks(fftSize, kRate, overlap);
        QVERIFY(!atHop.hasPlanFailed());
        QVERIFY(!inBlocks.hasPlanFailed());

        const auto reference = process(atHop, input, fftSize / overlap);
        const auto blocked = process(inBlocks, input, blockSize);
        QVERIFY(allFinite(reference));
        QVERIFY(allFinite(blocked));
        QVERIFY(rms(reference) > 0.001);
        QVERIFY2(maxDifference(reference, blocked) < 1e-7,
                 qPrintable(QString::number(maxDifference(reference, blocked))));
    }

    void stereoIsIndependentOfCallbackSize_data()
    {
        audioIsIndependentOfCallbackSize_data();
    }

    // AudioEngine feeds every NR2 instance through processStereo(), which does
    // its own hop chunking into per-channel staging buffers.
    void stereoIsIndependentOfCallbackSize()
    {
        QFETCH(int, fftSize);
        QFETCH(int, overlap);
        QFETCH(int, blockSize);
        const auto stereo = interleave(toneAndNoise(kStreamSamples, 1111, 0.32f, 0.04f),
                                       toneAndNoise(kStreamSamples, 7000, 0.08f, 0.10f, 77));
        SpectralNR atHop(fftSize, kRate, overlap);
        SpectralNR inBlocks(fftSize, kRate, overlap);
        QVERIFY(!atHop.hasPlanFailed());
        QVERIFY(!inBlocks.hasPlanFailed());

        const auto reference = processStereo(atHop, stereo, fftSize / overlap);
        const auto blocked = processStereo(inBlocks, stereo, blockSize);
        QVERIFY(allFinite(reference));
        QVERIFY(allFinite(blocked));
        QVERIFY(rms(channel(reference, 0)) > 0.001);
        QVERIFY(rms(channel(reference, 1)) > 0.001);
        QVERIFY2(maxDifference(reference, blocked) < 1e-7,
                 qPrintable(QString::number(maxDifference(reference, blocked))));
    }

    void stereoChannelsMatchIndependentMonoInstances_data()
    {
        QTest::addColumn<int>("fftSize");
        QTest::addColumn<int>("overlap");
        QTest::addColumn<bool>("legacy");
        QTest::newRow("original 256/2") << 256 << 2 << true;
        QTest::newRow("improved 1024/4") << 1024 << 4 << false;
    }

    // Each stereo channel is its own processor, and every setter must reach
    // the right channel too, so both channels equal a mono instance given the
    // same settings.
    void stereoChannelsMatchIndependentMonoInstances()
    {
        QFETCH(int, fftSize);
        QFETCH(int, overlap);
        QFETCH(bool, legacy);
        const auto left = toneAndNoise(kStreamSamples, 1111, 0.32f, 0.04f);
        const auto right = toneAndNoise(kStreamSamples, 7000, 0.08f, 0.10f, 77);
        SpectralNR stereo(fftSize, kRate, overlap, legacy);
        SpectralNR leftMono(fftSize, kRate, overlap, legacy);
        SpectralNR rightMono(fftSize, kRate, overlap, legacy);
        for (SpectralNR* nr : {&stereo, &leftMono, &rightMono}) {
            QVERIFY(!nr->hasPlanFailed());
            applyNonDefaultSettings(*nr);
        }

        const auto output = processStereo(stereo, interleave(left, right), 73);
        const auto leftReference = process(leftMono, left, fftSize / overlap);
        const auto rightReference = process(rightMono, right, fftSize / overlap);
        QVERIFY(allFinite(output));
        QVERIFY2(maxDifference(channel(output, 0), leftReference) < 1e-7,
                 qPrintable(QString::number(maxDifference(channel(output, 0), leftReference))));
        QVERIFY2(maxDifference(channel(output, 1), rightReference) < 1e-7,
                 qPrintable(QString::number(maxDifference(channel(output, 1), rightReference))));
    }

    void linearGainPassesStrongSignalsAndReducesNoise()
    {
        constexpr int kFftSize = 1024;
        constexpr int kSamples = 3 * kRate + kRate / 2;
        constexpr int kOnset = 5 * kRate / 2;
        constexpr int kWindow = kRate / 2;
        // Both windows start more than a second after the startup ramp ends.
        constexpr int kNoiseStart = kOnset - kWindow - kFftSize;
        constexpr int kSignalStart = kOnset + kRate / 4;
        const auto input = toneAndNoise(kSamples, kOnset, 0.95f, 0.05f);
        SpectralNR nr(kFftSize, kRate, 4);
        nr.setGainMethod(0);
        nr.setAeFilter(false);
        QVERIFY(!nr.hasPlanFailed());

        const auto output = process(nr, input, 256);
        QVERIFY(allFinite(output));
        const double noiseGainDb = windowGainDb(input, output, kNoiseStart, kWindow, kFftSize);
        const double signalGainDb = windowGainDb(input, output, kSignalStart, kWindow, kFftSize);
        QVERIFY2(noiseGainDb < -12.0, qPrintable(QString::number(noiseGainDb)));
        QVERIFY2(signalGainDb > -1.0, qPrintable(QString::number(signalGainDb)));
        QVERIFY2(signalGainDb < 0.5, qPrintable(QString::number(signalGainDb)));
    }

    void linearGainStaysFiniteForAFullScaleTone()
    {
        // A full-scale tone that starts after a second of quiet noise drives
        // the a-posteriori SNR to its cap, where an overflowing gain term
        // would surface as NaN in the output.
        constexpr int kHop = 256;
        SpectralNR nr(1024, kRate, 4);
        nr.setGainMethod(0);
        QVERIFY(!nr.hasPlanFailed());

        const auto input = toneAndNoise(1000 * kHop, kRate, 1.0f, 0.001f);
        QVERIFY(allFinite(process(nr, input, kHop)));
    }

    void legacyAndCurrentGainSelections()
    {
        // Production pairs the legacy selector table with the original 256/2
        // geometry (AudioEngine::createNr2Filter).
        const auto input = toneAndNoise(12031, 5000, 0.18f, 0.09f);
        std::vector<float> current[4];
        std::vector<float> legacy[4];
        for (int method = 0; method < 4; ++method) {
            SpectralNR currentNr(256, kRate, 2, false);
            SpectralNR legacyNr(256, kRate, 2, true);
            QVERIFY(!currentNr.hasPlanFailed() && !legacyNr.hasPlanFailed());
            QVERIFY(!currentNr.usesLegacyGainMethods() && legacyNr.usesLegacyGainMethods());
            currentNr.setGainMethod(method);
            legacyNr.setGainMethod(method);
            current[method] = process(currentNr, input, 128);
            legacy[method] = process(legacyNr, input, 128);
            QVERIFY(allFinite(current[method]) && allFinite(legacy[method]));
        }

        // Legacy 0 is the original Wiener approximation and legacy 2 is
        // Gaussian-linear; 1 and 3 are shared with the current table.
        QVERIFY2(maxDifference(legacy[0], current[0]) > 1e-4,
                 qPrintable(QString::number(maxDifference(legacy[0], current[0]))));
        QVERIFY(maxDifference(legacy[1], current[1]) < 1e-7);
        QVERIFY(maxDifference(legacy[2], current[0]) < 1e-7);
        QVERIFY(maxDifference(legacy[3], current[3]) < 1e-7);
        QVERIFY2(maxDifference(current[2], current[0]) > 1e-4,
                 qPrintable(QString::number(maxDifference(current[2], current[0]))));
    }
};

QTEST_GUILESS_MAIN(SpectralNrStreamTest)
#include "spectral_nr_stream_test.moc"
