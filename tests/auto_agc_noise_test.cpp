// AutoAgcThreshold: the threshold follows the noise, not the talker, the static
// or the transmitter; and with WcpAgc behind it the noise between words stays
// down while the words stay up.

#include "core/dsp/AutoAgcThreshold.h"
#include "core/dsp/WcpAgc.h"

#include <QtTest>

#include <cmath>
#include <numbers>
#include <random>
#include <vector>

using namespace AetherSDR;

namespace {

constexpr int kRate = 24000;
double lin(double db) { return std::pow(10.0, db / 20.0); }

struct Band {
    std::mt19937 random{7};
    std::normal_distribution<double> normal;
    double phase{0.0};
    int at{0};
    double noiseDb{-80.0};    // rms
    double voiceDb{-200.0};   // peak
    double pauseShare{0.25};  // of every 2 s
    double staticEverySec{0.0};
    double y1{0.0};

    static bool talks(int at, double pauseShare)
    {
        return (at % (2 * kRate)) >= pauseShare * 2 * kRate;
    }
    std::vector<float> play(double sec)
    {
        std::vector<float> x(static_cast<std::size_t>(sec * kRate) * 2);
        for (std::size_t i = 0; i < x.size(); i += 2, ++at) {
            double v = lin(noiseDb) * normal(random);
            if (talks(at, pauseShare)) {
                v += lin(voiceDb) * std::sin(phase += 2.0 * std::numbers::pi * 600.0 / kRate)
                    * (0.55 + 0.45 * std::sin(2.0 * std::numbers::pi * 4.0 * at / kRate));
            }
            if (staticEverySec > 0.0 && at % static_cast<int>(staticEverySec * kRate) < 240) {
                v += 0.3 * normal(random);
            }
            x[i] = x[i + 1] = static_cast<float>(v);
        }
        return x;
    }
};

void feed(AutoAgcThreshold& a, const std::vector<float>& x)
{
    for (std::size_t i = 0; i + 480 <= x.size(); i += 480) a.feed(x.data() + i, 240, kRate);
}

// Of this noise alone, after a while.
double settledDb(double noiseDb)
{
    Band band;
    band.noiseDb = noiseDb;
    AutoAgcThreshold a;
    feed(a, band.play(12.0));
    return a.thresholdDb().value_or(0.0);
}

}  // namespace

class AutoAgcNoiseTest : public QObject {
    Q_OBJECT

private slots:
    void itStandsOverTheNoise()
    {
        const double low = settledDb(-95.0);
        const double high = settledDb(-60.0);
        QVERIFY(std::abs(high - low - 35.0) < 0.5);
        // The noise's peaks over 0.1 s are some 11 dB over its rms.
        QVERIFY2(high > -60.0 + 16.0 && high < -60.0 + 22.0, qPrintable(QString::number(high)));
    }

    void itKnowsNothingAtFirst()
    {
        Band band;
        AutoAgcThreshold a;
        feed(a, band.play(1.5));
        QVERIFY(!a.thresholdDb() && !a.noiseDb());
        feed(a, band.play(1.0));
        QVERIFY(a.thresholdDb() && a.noiseDb());
    }

    void aTalkerIsNotNoise_data()
    {
        QTest::addColumn<double>("voiceDb");
        QTest::addColumn<double>("pauses");
        QTest::newRow("weak") << -62.0 << 0.25;
        QTest::newRow("strong") << -10.0 << 0.25;
        QTest::newRow("few pauses") << -30.0 << 0.17;
    }
    void aTalkerIsNotNoise()
    {
        QFETCH(double, voiceDb);
        QFETCH(double, pauses);
        Band band;
        band.voiceDb = voiceDb;
        band.pauseShare = pauses;
        AutoAgcThreshold a;
        feed(a, band.play(30.0));
        const double off = *a.thresholdDb() - settledDb(-80.0);
        QVERIFY2(std::abs(off) < 2.0, qPrintable(QString::number(off)));
    }

    void aTalkerWithoutPausesRaisesItSlowly()
    {
        Band band;
        AutoAgcThreshold a;
        feed(a, band.play(12.0));
        const double before = *a.thresholdDb();
        band.voiceDb = -20.0;
        band.pauseShare = 0.0;
        feed(a, band.play(20.0));
        const double raised = *a.thresholdDb() - before;
        QVERIFY2(raised < 8.0, qPrintable(QString::number(raised)));
        band.voiceDb = -200.0;
        feed(a, band.play(14.0));
        QVERIFY(std::abs(*a.thresholdDb() - before) < 1.0);
    }

    // Switched on while somebody talks: right within a second of the first pause.
    void itMayStartInTheMiddleOfSpeech()
    {
        Band band;
        band.voiceDb = -20.0;
        band.pauseShare = 0.0;
        AutoAgcThreshold a;
        feed(a, band.play(4.0));
        QVERIFY(*a.thresholdDb() > settledDb(-80.0) + 15.0);
        band.voiceDb = -200.0;
        feed(a, band.play(1.5));
        const double off = *a.thresholdDb() - settledDb(-80.0);
        QVERIFY2(std::abs(off) < 2.0, qPrintable(QString::number(off)));
    }

    void staticDoesNotMoveIt()
    {
        Band band;
        band.staticEverySec = 0.7;
        AutoAgcThreshold a;
        feed(a, band.play(20.0));
        QVERIFY(std::abs(*a.thresholdDb() - settledDb(-80.0)) < 1.0);
    }

    void itHoldsOnTransmit()
    {
        Band band;
        AutoAgcThreshold a;
        feed(a, band.play(12.0));
        const double before = *a.thresholdDb();
        a.setHolding(true);
        band.noiseDb = -30.0;  // whatever comes while transmitting
        feed(a, band.play(30.0));
        QCOMPARE(*a.thresholdDb(), before);
        a.setHolding(false);
        feed(a, band.play(0.4));  // and while the receiver recovers
        band.noiseDb = -80.0;
        feed(a, band.play(8.0));
        QVERIFY(std::abs(*a.thresholdDb() - before) < 0.7);
    }

    void silenceIsSkipped()
    {
        Band band;
        AutoAgcThreshold a;
        feed(a, band.play(12.0));
        const double before = *a.thresholdDb();
        feed(a, std::vector<float>(kRate * 2 * 20, 0.0f));
        QCOMPARE(*a.thresholdDb(), before);
        AutoAgcThreshold muted;
        feed(muted, std::vector<float>(kRate * 2 * 5, 0.0f));
        QVERIFY(!muted.thresholdDb());
    }

    void aRememberedStartStands()
    {
        Band band;
        AutoAgcThreshold a;
        feed(a, band.play(12.0));
        a.restart(-50.0);
        QCOMPARE(*a.thresholdDb(), -50.0);
        QVERIFY(!a.noiseDb());
        feed(a, band.play(20.0));
        QVERIFY(std::abs(*a.thresholdDb() - settledDb(-80.0)) < 1.0);
        a.restart();
        QVERIFY(!a.thresholdDb());
    }

    void theMarginActsAtOnce()
    {
        Band band;
        AutoAgcThreshold a;
        feed(a, band.play(12.0));
        const double before = *a.thresholdDb();
        a.setMarginDb(14.0);
        QCOMPARE(*a.thresholdDb(), before + 6.0);
        feed(a, band.play(5.0));
        QVERIFY(std::abs(*a.thresholdDb() - before - 6.0) < 1.0);
    }

    // The point of it all: how far under the words the noise comes out in the
    // pauses, with a threshold left deep in the noise and with Auto AGC.
    void theNoiseStaysDownBetweenWords()
    {
        const auto wordsOverNoise = [](bool automatic) {
            Band band;
            band.voiceDb = -45.0;
            band.pauseShare = 0.5;
            AutoAgcThreshold a;
            WcpAgc agc(kRate);
            agc.setThresholdDb(-95.0);
            double word = 0.0, pause = 0.0;
            for (int block = 0; block < 100 * 24; ++block) {
                const int from = band.at;
                auto x = band.play(0.01);
                a.feed(x.data(), 240, kRate);
                if (automatic && a.thresholdDb()) agc.setThresholdDb(*a.thresholdDb());
                agc.process(x.data(), 240);
                if (block < 1200) continue;
                double power = 0.0;
                for (const float v : x) power += v * v;
                const int place = from % (2 * kRate);
                if (place > 0.75 * kRate && place < 0.95 * kRate) pause += power;
                if (place > 1.2 * kRate && place < 1.4 * kRate) word += power;
            }
            return 10.0 * std::log10(word / pause);
        };
        const double before = wordsOverNoise(false);
        const double after = wordsOverNoise(true);
        qInfo("words over noise: %.1f dB, with Auto AGC %.1f dB", before, after);
        QVERIFY(after > before + 6.0);
    }
};

QTEST_APPLESS_MAIN(AutoAgcNoiseTest)
#include "auto_agc_noise_test.moc"
