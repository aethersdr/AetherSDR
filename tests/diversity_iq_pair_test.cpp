// DiversityIqPair: the two antennas' samples of the same moment end up side by
// side, whatever the streams' starts, packet sizes and losses (#8354).

#include "core/DiversityIqPair.h"

#include <QtTest>

#include <cmath>
#include <vector>

using namespace AetherSDR;

namespace {

constexpr std::int64_t kStart = 1'798'750'000'123'456'789;  // ns, a radio's clock in 2026

// Band noise that tells which sample it is.
std::complex<float> sampleAt(std::int64_t n, std::uint64_t seed = 0)
{
    std::uint64_t z = static_cast<std::uint64_t>(n) * 0x9E3779B97F4A7C15ull + seed;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return {static_cast<float>(z >> 40) / 8388608.0f - 1.0f,
            static_cast<float>(z & 0xFFFFFF) / 8388608.0f - 1.0f};
}

// One antenna's stream in packets of `size`, stamped `off` samples wrong.
struct Stream {
    int rate;
    std::size_t size;
    std::int64_t at;  // the number of its next sample
    int off{0};
    std::uint64_t seed{0};
    void send(DiversityIqPair& pair, int antenna, bool lose = false)
    {
        std::vector<float> iq(size * 2);
        for (std::size_t i = 0; i < size; ++i) {
            const auto v = sampleAt(at + static_cast<std::int64_t>(i), seed);
            iq[2 * i] = v.real();
            iq[2 * i + 1] = v.imag();
        }
        const auto time = kStart + std::llround(static_cast<double>(at + off) * 1.0e9 / rate);
        if (!lose) pair.feed(antenna, time, rate, iq.data(), size);
        at += static_cast<std::int64_t>(size);
    }
};

// Both the same sample, and each the one after the last.
struct Follow {
    std::int64_t next{-1};
    bool operator()(const DiversityIqPair::Block& block)
    {
        if (block.a.size() != block.b.size()) return false;
        if (block.a.empty()) return true;
        if (block.restarted || next < 0) {
            for (next = std::max<std::int64_t>(next, 0); next < 400000; ++next) {
                if (sampleAt(next) == block.a[0]) break;
            }
        }
        for (std::size_t i = 0; i < block.a.size(); ++i, ++next) {
            if (block.a[i] != sampleAt(next) || block.b[i] != block.a[i]) return false;
        }
        return true;
    }
};

}  // namespace

class DiversityIqPairTest : public QObject {
    Q_OBJECT

private slots:
    void theSameMomentStandsSideBySide_data()
    {
        QTest::addColumn<int>("rate");
        QTest::addColumn<int>("lag");
        QTest::addColumn<int>("off");
        for (const int rate : {24000, 48000, 96000, 192000}) {
            for (const int lag : {0, 1, 137, -512, 3000}) {
                const int off = lag % 9;  // what the stamps leave over
                QTest::addRow("%d Hz, %d late, %d off", rate, lag, off) << rate << lag << off;
            }
        }
    }
    void theSameMomentStandsSideBySide()
    {
        QFETCH(int, rate);
        QFETCH(int, lag);
        QFETCH(int, off);
        DiversityIqPair pair;
        Follow follow;
        Stream a{rate, 512, 5000};
        Stream b{rate, 480, 5000 + lag, off};
        std::size_t count = 0;
        int restarts = 0;
        for (int i = 0; i < 400; ++i) {
            a.send(pair, 0);
            while (b.at < a.at) b.send(pair, 1);
            const auto block = pair.take();
            QVERIFY(follow(block));
            count += block.a.size();
            restarts += block.restarted ? 1 : 0;
        }
        QVERIFY(count > 150000);
        QCOMPARE(restarts, 1);  // the start itself
        QCOMPARE(pair.gaps(), 0);
        QCOMPARE(pair.trim(), -off);
    }

    void aLostPacketStartsBothOver_data()
    {
        QTest::addColumn<int>("antenna");
        QTest::newRow("first antenna") << 0;
        QTest::newRow("second antenna") << 1;
    }
    void aLostPacketStartsBothOver()
    {
        QFETCH(int, antenna);
        DiversityIqPair pair;
        Stream s[2] = {{48000, 512, 0}, {48000, 512, 200, 2}};
        Follow follow;
        int restarts = 0;
        std::size_t after = 0;
        for (int i = 0; i < 300; ++i) {
            s[0].send(pair, 0, antenna == 0 && i == 150);
            s[1].send(pair, 1, antenna == 1 && i == 150);
            const auto block = pair.take();
            QVERIFY(follow(block));
            restarts += block.restarted ? 1 : 0;
            if (i > 230) after += block.a.size();
        }
        QCOMPARE(pair.gaps(), 1);
        QCOMPARE(restarts, 2);
        QVERIFY(after > 69 * 512 - 1024);  // and goes on
    }

    void withoutATimeNothingComesOut()
    {
        DiversityIqPair pair;
        const std::vector<float> iq(1024);
        pair.feed(0, 0, 48000, iq.data(), 512);
        pair.feed(1, 0, 48000, iq.data(), 512);
        QVERIFY(pair.take().a.empty());
    }

    void antennasWithNothingInCommonStayApart()
    {
        DiversityIqPair pair;
        Stream a{48000, 512, 0};
        Stream b{48000, 512, 0, 0, 99};
        std::size_t apart = 0;
        for (int i = 0; i < 300; ++i) {
            a.send(pair, 0);
            b.send(pair, 1);
            const auto block = pair.take();
            QCOMPARE(block.a.size(), block.b.size());
            QCOMPARE(block.restarted, !block.a.empty() && apart == 0);
            apart += block.a.size();
        }
        QVERIFY(!pair.aligned() && apart > 100000);  // still good for levels
        b.seed = 0;  // until they do hear the same
        int restarts = 0;
        std::size_t count = 0;
        for (int i = 0; i < 300; ++i) {
            a.send(pair, 0);
            b.send(pair, 1);
            const auto block = pair.take();
            // The first may reach back to before that.
            QVERIFY(!pair.aligned() || block.restarted || block.a == block.b);
            restarts += block.restarted ? 1 : 0;
            count += block.a.size();
        }
        QCOMPARE(restarts, 1);  // what came before was not lined up
        QVERIFY(pair.aligned() && count > 20000);
    }

    void aSilentStreamDoesNotPileUpTheOther()
    {
        DiversityIqPair pair;
        Stream a{48000, 512, 0};
        Stream b{48000, 512, 0};
        for (int i = 0; i < 100; ++i) { a.send(pair, 0); b.send(pair, 1); }
        QVERIFY(!pair.take().a.empty());
        for (int i = 0; i < 1000; ++i) { a.send(pair, 0); b.send(pair, 1, true); }
        QVERIFY(pair.take().a.empty());
        std::size_t count = 0;
        for (int i = 0; i < 300; ++i) {  // back, after a gap
            a.send(pair, 0);
            b.send(pair, 1);
            const auto block = pair.take();
            for (std::size_t n = 0; n < block.a.size(); ++n) QVERIFY(block.a[n] == block.b[n]);
            count += block.a.size();
        }
        QVERIFY(count > 100000);
    }

    // As a FLEX-8600 did: the first packet of a new stream still had the time of
    // an earlier one, 5201 s before the second (0x6b36c9ae, 0x6b36ddff).
    void anOldTimeOnTheFirstPacketCostsNothingElse_data()
    {
        QTest::addColumn<int>("antenna");
        QTest::newRow("first antenna") << 0;
        QTest::newRow("second antenna") << 1;
    }
    void anOldTimeOnTheFirstPacketCostsNothingElse()
    {
        QFETCH(int, antenna);
        DiversityIqPair pair;
        Stream s[2] = {{48000, 176, 1000}, {48000, 176, 1000}};
        const std::vector<float> stale(2 * 176, 0.5f);
        pair.feed(1 - antenna, kStart, 48000, stale.data(), 176);
        pair.feed(antenna, kStart - 5201'000'000'000, 48000, stale.data(), 176);
        std::size_t count = 0;
        for (int i = 0; i < 400; ++i) {
            s[0].send(pair, 0);
            s[1].send(pair, 1);
            const auto block = pair.take();
            QVERIFY(block.a == block.b);
            count += block.a.size();
        }
        QVERIFY(pair.gaps() <= 2);
        QVERIFY(count > 60000);
    }

    void aNewRateStartsOver()
    {
        DiversityIqPair pair;
        Stream a{48000, 512, 0};
        Stream b{48000, 512, 0};
        for (int i = 0; i < 70; ++i) { a.send(pair, 0); b.send(pair, 1); }
        QVERIFY(pair.take().restarted);
        Stream c{96000, 512, 90000};
        Stream d{96000, 512, 90000};
        for (int i = 0; i < 70; ++i) { c.send(pair, 0); d.send(pair, 1); }
        const auto block = pair.take();
        QVERIFY(block.restarted && block.a == block.b);
        QCOMPARE(block.a.size(), std::size_t{70 * 512});
        QCOMPARE(pair.sampleRate(), 96000);
    }
};

QTEST_APPLESS_MAIN(DiversityIqPairTest)
#include "diversity_iq_pair_test.moc"
