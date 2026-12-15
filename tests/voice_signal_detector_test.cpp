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

        QVERIFY(detector.detect(QVector<float>(19, kFloorDbm), kCenterMhz, kBandwidthMhz).isEmpty());
        QVERIFY(detector.detect(bins, kCenterMhz, 0.0).isEmpty());
        QVERIFY(detector.detect(QVector<float>(500, kFloorDbm), kCenterMhz, kBandwidthMhz, ssb).isEmpty());

        const auto fullAgain = detector.detect(bins, kCenterMhz, kBandwidthMhz, ssb);
        QCOMPARE(fullAgain.size(), 1);
        QCOMPARE(fullAgain.front().freqMhz, full.front().freqMhz);
        QCOMPARE(fullAgain.front().widthHz, full.front().widthHz);
        QCOMPARE(fullAgain.front().peakDbm, full.front().peakDbm);
    }
};

QTEST_GUILESS_MAIN(VoiceSignalDetectorTest)
#include "voice_signal_detector_test.moc"
