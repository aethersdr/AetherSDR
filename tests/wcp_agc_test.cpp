// WcpAgc: WDSP's AGC outside a channel. Weak audio gets one gain, strong audio
// one level, both channels the same gain, and nothing overshoots.

#include "core/dsp/WcpAgc.h"

#include <QtTest>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

using namespace AetherSDR;

namespace {

double toDb(double x) { return 20.0 * std::log10(std::max(x, 1.0e-12)); }

struct Rig {
    int rate;
    WcpAgc agc;
    int at{0};
    explicit Rig(int sampleRate = 24000, const WcpAgc::Speed& speed = WcpAgc::kMedium)
        : rate(sampleRate), agc(sampleRate, speed) {}

    // A 700 Hz tone of `db` peak, the right channel `rightDb` below the left.
    std::vector<float> tone(double db, int ms, double rightDb = 0.0, int block = 240)
    {
        const int frames = rate * ms / 1000;
        std::vector<float> x(static_cast<std::size_t>(frames) * 2);
        for (int i = 0; i < frames; ++i, ++at) {
            const double v = std::pow(10.0, db / 20.0)
                * std::sin(2.0 * std::numbers::pi * 700.0 * at / rate);
            x[2 * i] = static_cast<float>(v);
            x[2 * i + 1] = static_cast<float>(v * std::pow(10.0, -rightDb / 20.0));
        }
        for (int i = 0; i < frames; i += block) {
            agc.process(x.data() + 2 * i, std::min(block, frames - i));
        }
        return x;
    }
    // Peak of the last 50 ms.
    double end(const std::vector<float>& x, int channel = 0) const
    {
        const std::size_t frames = x.size() / 2;
        double peak = 0.0;
        for (std::size_t i = frames - rate / 20; i < frames; ++i) {
            peak = std::max(peak, std::abs(static_cast<double>(x[2 * i + channel])));
        }
        return toDb(peak);
    }
};

}  // namespace

class WcpAgcTest : public QObject {
    Q_OBJECT

private slots:
    void levels_data()
    {
        QTest::addColumn<int>("rate");
        for (const int rate : {8000, 24000, 48000, 192000}) {
            QTest::addRow("%d", rate) << rate;
        }
    }
    void levels()
    {
        QFETCH(int, rate);
        Rig rig(rate);
        QVERIFY(rig.agc.isValid());
        rig.agc.setThresholdDb(-60.0);
        rig.agc.setOutputDb(-12.0);
        // Under the threshold: the same gain for all, so weaker stays weaker.
        const double weak = rig.end(rig.tone(-90.0, 1500)) + 90.0;
        const double weaker = rig.end(rig.tone(-100.0, 1500)) + 100.0;
        QVERIFY2(std::abs(weak - weaker) < 0.2, qPrintable(QString::number(weak - weaker)));
        QVERIFY(std::abs(weak - (-12.0 - 3.52 + 60.0)) < 0.5);
        // Over it: 50 dB more come out as the slope's 3 dB.
        const double low = rig.end(rig.tone(-55.0, 1500));
        const double high = rig.end(rig.tone(-5.0, 1500));
        QVERIFY2(high > low && high - low < 3.6, qPrintable(QString::number(high - low)));
        QVERIFY(std::abs(high + 12.0) < 1.0);
    }

    void theGainShownIsTheGainApplied()
    {
        Rig rig;
        for (const double db : {-95.0, -70.0, -40.0, -10.0}) {
            const double applied = rig.end(rig.tone(db, 2000)) - db;
            QVERIFY2(std::abs(rig.agc.gainDb() - applied) < 0.7,
                     qPrintable(QString("%1: %2, applied %3").arg(db).arg(rig.agc.gainDb()).arg(applied)));
        }
    }

    void aLoudStartDoesNotOvershoot()
    {
        Rig rig;
        rig.tone(-90.0, 1000);
        const auto x = rig.tone(-3.0, 200);
        double peak = 0.0;
        for (const float v : x) peak = std::max(peak, std::abs(static_cast<double>(v)));
        QVERIFY2(toDb(peak) < -11.0, qPrintable(QString::number(toDb(peak))));
    }

    void theStereoImageStays()
    {
        Rig rig;
        const auto x = rig.tone(-20.0, 1000, 9.0);
        QVERIFY(std::abs(rig.end(x, 0) - rig.end(x, 1) - 9.0) < 0.05);
    }

    void theBlockLengthDoesNotMatter()
    {
        Rig one, other;
        const auto a = one.tone(-30.0, 300, 0.0, 240);
        const auto b = other.tone(-30.0, 300, 0.0, 77);
        QCOMPARE(a, b);
    }

    void theDelayIsTheOneItNames()
    {
        WcpAgc agc(24000);
        std::vector<float> x(2000, 0.0f);
        x[0] = x[1] = 0.5f;
        agc.process(x.data(), 1000);
        const auto first = std::ranges::find_if(x, [](float v) { return v != 0.0f; });
        QCOMPARE(static_cast<int>((first - x.begin()) / 2), agc.delaySamples());
    }

    void fastLetsGoSooner()
    {
        const auto gainAfter = [](const WcpAgc::Speed& speed) {
            Rig rig(24000, speed);
            rig.tone(-10.0, 1000);
            const double held = rig.agc.gainDb();
            rig.tone(-90.0, 300);
            return rig.agc.gainDb() - held;
        };
        const double slow = gainAfter(WcpAgc::kSlow);
        const double medium = gainAfter(WcpAgc::kMedium);
        const double fast = gainAfter(WcpAgc::kFast);
        QVERIFY2(slow < medium && medium < fast,
                 qPrintable(QString("%1 %2 %3").arg(slow).arg(medium).arg(fast)));
    }

    void aBadSampleDoesNoHarm()
    {
        Rig rig;
        std::vector<float> bad(20, std::numeric_limits<float>::quiet_NaN());
        bad[3] = std::numeric_limits<float>::infinity();
        rig.agc.process(bad.data(), 10);
        const auto x = rig.tone(-20.0, 500);
        QVERIFY(std::ranges::all_of(x, [](float v) { return std::isfinite(v); }));
        QVERIFY(rig.end(x) > -20.0);
    }

    void aRateOutOfRangeIsRefused()
    {
        WcpAgc agc(384000);
        QVERIFY(!agc.isValid());
        std::vector<float> x{0.25f, 0.5f};
        agc.process(x.data(), 1);
        QCOMPARE(x[1], 0.5f);
        agc.setSpeed(WcpAgc::kFast);
        QVERIFY(!agc.isValid());
    }

    void cost()
    {
        Rig rig(48000);
        std::vector<float> x(48000 * 2, 0.1f);
        QElapsedTimer clock;
        clock.start();
        for (int i = 0; i < 10; ++i) rig.agc.process(x.data(), 48000);
        qInfo() << "ms per second of audio:" << clock.nsecsElapsed() / 1.0e7;
    }
};

QTEST_APPLESS_MAIN(WcpAgcTest)
#include "wcp_agc_test.moc"
