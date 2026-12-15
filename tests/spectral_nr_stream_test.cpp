#include "core/SpectralNR.h"

#include <QTest>

#include <algorithm>
#include <cmath>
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

std::vector<float> toneAndNoise(int samples, int onset, float amplitude, float noiseScale)
{
    std::vector<float> input(samples);
    std::uint32_t noise = 20261215;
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

double rms(std::span<const float> samples)
{
    double sumSquares = 0.0;
    for (const double sample : samples) {
        sumSquares += sample * sample;
    }
    return std::sqrt(sumSquares / samples.size());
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

    void clampsSettingsAtTheProcessor()
    {
        SpectralNR nr;
        nr.setGainMax(std::numeric_limits<float>::quiet_NaN());
        nr.setGainFloor(-1.0f);
        nr.setGainSmooth(std::numeric_limits<float>::infinity());
        nr.setQspp(1.0f);
        nr.setGainMethod(99);
        nr.setNpeMethod(-3);

        QCOMPARE(nr.gainMax(), 1.0f);
        QCOMPARE(nr.gainFloor(), 0.0f);
        QCOMPARE(nr.gainSmooth(), 0.85f);
        QCOMPARE(nr.qspp(), 0.9999f);
        QCOMPARE(nr.gainMethod(), 3);
        QCOMPARE(nr.npeMethod(), 0);

        nr.setGainMax(4.0f);
        nr.setGainFloor(1.25f);
        nr.setGainSmooth(-1.0f);
        nr.setQspp(0.0f);
        nr.setGainMethod(-1);
        nr.setNpeMethod(42);

        QCOMPARE(nr.gainMax(), 2.0f);
        QCOMPARE(nr.gainFloor(), 1.0f);
        QCOMPARE(nr.gainSmooth(), 0.0f);
        QCOMPARE(nr.qspp(), 0.0001f);
        QCOMPARE(nr.gainMethod(), 0);
        QCOMPARE(nr.npeMethod(), 2);
    }

    void audioIsIndependentOfCallbackSize_data()
    {
        QTest::addColumn<int>("fftSize");
        QTest::addColumn<int>("overlap");
        QTest::addColumn<int>("packetSize");
        QTest::newRow("256/2 short") << 256 << 2 << 73;
        QTest::newRow("256/2 burst") << 256 << 2 << 1024;
        QTest::newRow("1024/4 short") << 1024 << 4 << 73;
        QTest::newRow("1024/4 burst") << 1024 << 4 << 4096;
    }

    void audioIsIndependentOfCallbackSize()
    {
        QFETCH(int, fftSize);
        QFETCH(int, overlap);
        QFETCH(int, packetSize);
        const auto input = toneAndNoise(12031, 1111, 0.32f, 0.04f);
        SpectralNR atHop(fftSize, kRate, overlap);
        SpectralNR inPackets(fftSize, kRate, overlap);
        QVERIFY(!atHop.hasPlanFailed());
        QVERIFY(!inPackets.hasPlanFailed());

        const auto reference = process(atHop, input, fftSize / overlap);
        const auto packetized = process(inPackets, input, packetSize);
        QVERIFY(std::ranges::all_of(reference, [](float sample) { return std::isfinite(sample); }));
        QVERIFY(std::ranges::all_of(packetized, [](float sample) { return std::isfinite(sample); }));
        QVERIFY(rms(reference) > 0.001);
        for (std::size_t i = 0; i < reference.size(); ++i) {
            QVERIFY(std::abs(reference[i] - packetized[i]) < 1e-7);
        }
    }

    void linearGainPassesAHighSignalAboveTheNoiseFloor()
    {
        constexpr int kOnset = 12000;
        constexpr int kWindow = 4100;
        const auto input = toneAndNoise(24000, kOnset, 0.95f, 0.00003f);
        SpectralNR nr(1024, kRate, 4);
        nr.setGainMethod(0);
        nr.setAeFilter(false);
        QVERIFY(!nr.hasPlanFailed());

        const auto output = process(nr, input, 256);
        QVERIFY(std::ranges::all_of(output, [](float sample) { return std::isfinite(sample); }));
        const double quiet = rms(std::span(output).subspan(4096, kWindow));
        const double wanted = rms(std::span(output).subspan(kOnset + 2048, kWindow));
        QVERIFY(quiet < 0.001);
        QVERIFY2(wanted > 0.4, qPrintable(QString::number(wanted)));
    }

    void legacyAndCurrentGainSelections()
    {
        const auto input = toneAndNoise(12031, 5000, 0.18f, 0.09f);
        SpectralNR linear(1024, kRate, 4);
        SpectralNR gamma(1024, kRate, 4);
        SpectralNR legacy(1024, kRate, 4, true);
        linear.setGainMethod(0);
        gamma.setGainMethod(2);
        legacy.setGainMethod(2);
        QVERIFY(!linear.hasPlanFailed() && !gamma.hasPlanFailed() && !legacy.hasPlanFailed());

        const auto linearOutput = process(linear, input, 256);
        const auto legacyOutput = process(legacy, input, 256);
        const auto gammaOutput = process(gamma, input, 256);
        QVERIFY(std::ranges::all_of(gammaOutput, [](float sample) { return std::isfinite(sample); }));
        double maxDifference = 0.0;
        for (std::size_t i = 0; i < linearOutput.size(); ++i) {
            QVERIFY(std::abs(linearOutput[i] - legacyOutput[i]) < 1e-7);
            maxDifference = std::max(maxDifference, std::abs(double(linearOutput[i]) - gammaOutput[i]));
        }
        QVERIFY(maxDifference > 0.0001);
    }
};

QTEST_GUILESS_MAIN(SpectralNrStreamTest)
#include "spectral_nr_stream_test.moc"
