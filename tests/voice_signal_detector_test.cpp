#include "core/VoiceSignalDetector.h"

#include <QTest>

#include <algorithm>
#include <cmath>

using namespace AetherSDR;

namespace {

constexpr double kCenterMhz = 14.200;
constexpr double kBandwidthMhz = 0.020;
constexpr int kBinCount = 2000;
constexpr float kFloorDbm = -120.0f;

void setBins(QVector<float>& bins, int first, int pastLast, float dbm)
{
    std::fill(bins.begin() + first, bins.begin() + pastLast, dbm);
}

// A reused detector must return exactly what a new one returns.
void expectSameAsFresh(VoiceSignalDetector& reused, const QVector<float>& bins, int expected)
{
    const auto got = reused.detect(bins, kCenterMhz, kBandwidthMhz);
    const auto want = VoiceSignalDetector().detect(bins, kCenterMhz, kBandwidthMhz);
    QCOMPARE(want.size(), expected);
    QCOMPARE(got.size(), want.size());
    for (qsizetype i = 0; i < want.size(); ++i) {
        QCOMPARE(got[i].freqMhz, want[i].freqMhz);
        QCOMPARE(got[i].peakDbm, want[i].peakDbm);
        QCOMPARE(got[i].widthHz, want[i].widthHz);
        QCOMPARE(got[i].mode, want[i].mode);
    }
}

} // namespace

class VoiceSignalDetectorTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void bridgesSpeechGap()
    {
        QVector<float> bins(kBinCount, kFloorDbm);
        setBins(bins, 500, 600, -106.0f);
        setBins(bins, 600, 640, -115.0f);
        setBins(bins, 640, 725, -109.0f);
        VoiceSignalDetector detector;

        const auto detected = detector.detect(bins, kCenterMhz, kBandwidthMhz, {},
                                             kFloorDbm, QStringLiteral("USB"));
        QCOMPARE(detected.size(), 1);
        QVERIFY(detected.front().widthHz >= 1800.0);
        QCOMPARE(detected.front().peakDbm, -106.0f);
    }

    void fillsFourHundredHertzEachSideWithinTheFrame()
    {
        QVector<float> bins(kBinCount, kFloorDbm);
        bins[5] = -90.0f;
        bins[1000] = -90.0f;
        bins[kBinCount - 5] = -90.0f;
        VoiceSignalDetector detector;

        // 10 Hz bins: each tone widens by 40 bins a side, clipped at the edges.
        const auto tones = detector.detect(bins, kCenterMhz, kBandwidthMhz, {}, kFloorDbm);
        QCOMPARE(tones.size(), 3);
        QCOMPARE(tones[0].widthHz, 460.0);
        QCOMPARE(tones[1].widthHz, 810.0);
        QCOMPARE(tones[2].widthHz, 450.0);
    }

    void splitsOnlyAfterAnEightDecibelValley()
    {
        QVector<float> bins(kBinCount, kFloorDbm);
        // Place the far side of the second signal at the FFT boundary.
        setBins(bins, 1600, 1750, -89.0f);
        bins[1670] = -82.0f;
        setBins(bins, 1760, kBinCount, -94.0f);
        bins[1870] = -89.0f;

        VoiceSignalDetector detector;
        setBins(bins, 1750, 1760, -96.0f);
        const auto shallow = detector.detect(bins, kCenterMhz, kBandwidthMhz, {},
                                             kFloorDbm, QStringLiteral("USB"));
        QCOMPARE(shallow.size(), 1);

        setBins(bins, 1750, 1760, -97.0f);
        const auto deep = detector.detect(bins, kCenterMhz, kBandwidthMhz, {},
                                          kFloorDbm, QStringLiteral("USB"));
        QCOMPARE(deep.size(), 2);
        QCOMPARE(deep[0].peakDbm, -82.0f);
        QCOMPARE(deep[1].peakDbm, -89.0f);
        QVERIFY(deep[0].freqMhz < deep[1].freqMhz);
    }

    void masksVoiceWidthsOnly()
    {
        QVector<float> bins(kBinCount, kFloorDbm);
        setBins(bins, 600, 800, -90.0f);
        const QVector<QPair<double, double>> ssb{{14.195, 14.199}};
        const QVector<QPair<double, double>> digital{{14.202, 14.205}};
        VoiceSignalDetector detector;

        QCOMPARE(detector.detect(bins, kCenterMhz, kBandwidthMhz, ssb, kFloorDbm).size(), 1);
        QVERIFY(detector.detect(bins, kCenterMhz, kBandwidthMhz, digital, kFloorDbm).isEmpty());
        QCOMPARE(detector.detect(bins, kCenterMhz, kBandwidthMhz, {}, kFloorDbm).size(), 1);
        // Ranges that all miss the pan still mask; only an empty list means the whole pan.
        const QVector<QPair<double, double>> otherBand{{7.125, 7.300}};
        QVERIFY(detector.detect(bins, kCenterMhz, kBandwidthMhz, otherBand, kFloorDbm).isEmpty());

        bins.fill(kFloorDbm);
        bins[700] = -90.0f;
        const auto carrier = detector.detect(bins, kCenterMhz, kBandwidthMhz, digital, kFloorDbm);
        QCOMPARE(carrier.size(), 1);
        QVERIFY(carrier.front().widthHz < 1800.0);
    }

    void sidebandHeuristicAndOverride()
    {
        QVector<float> bins(kBinCount, kFloorDbm);
        VoiceSignalDetector detector;
        setBins(bins, 700, 800, -90.0f);
        setBins(bins, 800, 900, -101.0f);
        const auto usb = detector.detect(bins, kCenterMhz, kBandwidthMhz, {}, kFloorDbm);
        QCOMPARE(usb.size(), 1);
        QCOMPARE(usb.front().mode, QStringLiteral("USB"));

        setBins(bins, 700, 800, -101.0f);
        setBins(bins, 800, 900, -90.0f);
        const auto lsb = detector.detect(bins, kCenterMhz, kBandwidthMhz, {}, kFloorDbm);
        QCOMPARE(lsb.size(), 1);
        QCOMPARE(lsb.front().mode, QStringLiteral("LSB"));

        const auto forced = detector.detect(bins, kCenterMhz, kBandwidthMhz, {},
                                            kFloorDbm, QStringLiteral("USB"));
        QCOMPARE(forced.size(), 1);
        QCOMPARE(forced.front().mode, QStringLiteral("USB"));
    }

    void reportsOneMarkerForWidebandInterference()
    {
        QVector<float> bins(kBinCount, kFloorDbm);
        setBins(bins, 400, 1600, -95.0f);
        bins[500] = -80.0f;
        VoiceSignalDetector detector;
        const auto wideband = detector.detect(bins, kCenterMhz, kBandwidthMhz, {}, kFloorDbm);

        QCOMPARE(wideband.size(), 1);
        QCOMPARE(wideband.front().peakDbm, -80.0f);
        QVERIFY(wideband.front().widthHz >= 12000.0);
        QVERIFY(std::abs(wideband.front().freqMhz - kCenterMhz) < 0.00001);
    }

    void appliesMeasuredFloorAndPeakGate()
    {
        QVector<float> bins(kBinCount, -115.0f);
        setBins(bins, 400, 620, -103.0f);
        VoiceSignalDetector detector;

        QVERIFY(detector.detect(bins, kCenterMhz, kBandwidthMhz).isEmpty());
        bins[511] = -102.0f;
        QCOMPARE(detector.detect(bins, kCenterMhz, kBandwidthMhz).size(), 1);
        QVERIFY(detector.detect(bins, kCenterMhz, kBandwidthMhz, {}, -108.0f).isEmpty());
    }

    void reusesBuffersAcrossFrameSizes()
    {
        VoiceSignalDetector detector;
        QVector<float> bins(kBinCount, kFloorDbm);
        setBins(bins, 400, 620, -88.0f);
        const QVector<QPair<double, double>> ssb{{14.193, 14.198}};
        const auto full = detector.detect(bins, kCenterMhz, kBandwidthMhz, ssb);
        QCOMPARE(full.size(), 1);

        // Without the size guard, 19 strong bins would be one wideband marker.
        QVERIFY(detector.detect(QVector<float>(19, -80.0f), kCenterMhz, kBandwidthMhz, {},
                                kFloorDbm).isEmpty());
        QVERIFY(detector.detect(bins, kCenterMhz, 0.0).isEmpty());
        QVERIFY(detector.detect(QVector<float>(500, kFloorDbm), kCenterMhz, kBandwidthMhz, ssb).isEmpty());

        const auto fullAgain = detector.detect(bins, kCenterMhz, kBandwidthMhz, ssb);
        QCOMPARE(fullAgain.size(), 1);
        QCOMPARE(fullAgain.front().freqMhz, full.front().freqMhz);
        QCOMPARE(fullAgain.front().widthHz, full.front().widthHz);
        QCOMPARE(fullAgain.front().peakDbm, full.front().peakDbm);
    }

    void growsScratchAfterASmallFrame()
    {
        VoiceSignalDetector detector;
        QVERIFY(detector.detect(QVector<float>(500, kFloorDbm), kCenterMhz, kBandwidthMhz).isEmpty());

        // A percentile taken from the first 500 bins alone would sit 20 dB
        // high and gate out the signal at bin 1400.
        QVector<float> bins(kBinCount, kFloorDbm);
        setBins(bins, 0, 500, kFloorDbm + 20.0f);
        setBins(bins, 1400, 1620, -88.0f);
        expectSameAsFresh(detector, bins, 2);
    }

    void growsTheWindowScratchForAFallingFrame()
    {
        VoiceSignalDetector detector;
        QVERIFY(detector.detect(QVector<float>(500, kFloorDbm), kCenterMhz, kBandwidthMhz).isEmpty());

        // A falling ramp keeps every bin of the fill window queued, so the
        // window scratch is used to its full frame length.
        QVector<float> bins(kBinCount);
        for (int i = 0; i < kBinCount; ++i) { bins[i] = -60.0f - 0.05f * static_cast<float>(i); }
        expectSameAsFresh(detector, bins, 1);
    }

    void shrinksScratchForASmallerFrame()
    {
        VoiceSignalDetector detector;
        // Leaves 2000 very low values in the percentile scratch.
        QVERIFY(detector.detect(QVector<float>(kBinCount, -150.0f), kCenterMhz, kBandwidthMhz).isEmpty());

        QVector<float> bins(500, kFloorDbm);
        setBins(bins, 200, 260, -100.0f);
        expectSameAsFresh(detector, bins, 1);
    }
};

QTEST_GUILESS_MAIN(VoiceSignalDetectorTest)
#include "voice_signal_detector_test.moc"
