// Display > Scrollback (gui/WaterfallScrollback.h): how a length in minutes
// becomes a number of kept rows, which ring chunks those rows occupy, and the
// stored settings document. Pure logic.

#include "gui/WaterfallScrollback.h"

#include <cstdio>
#include <vector>

namespace WS = AetherSDR::WaterfallScrollback;

static int g_failed = 0;

static void check(bool ok, const char* name)
{
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", name);
    }
}

static int keptRows(int rowCount, int minimumRows, int minutes, qint64 msPerRow)
{
    constexpr qint64 kNewestMs = 1'800'000'000'000;
    return WS::rowsWithinLength(
        rowCount, minimumRows, minutes,
        [msPerRow](int age) { return kNewestMs - age * msPerRow; });
}

static void testLength()
{
    // Rows 0 ms .. length apart are kept, both ends included.
    check(keptRows(WS::kMaxRows, 400, 5, 40) == 5 * 60 * 25 + 1,
          "five minutes at 25 rows per second");
    check(keptRows(WS::kMaxRows, 400, 5, 677) == 300'000 / 677 + 1,
          "five minutes at the mid waterfall rate");
    check(keptRows(WS::kMaxRows, 400, 20, 40) == WS::kMaxRows,
          "twenty minutes at 25 rows per second fits the row limit");
    check(keptRows(5000, 400, 1, 6000) == 400,
          "a slow waterfall still fills the screen");
    check(keptRows(100, 400, 1, 6000) == 100, "never more rows than there are");
    check(keptRows(0, 400, 1, 40) == 0, "no rows");
    check(keptRows(5000, 0, 99, 1000) == 20 * 60 + 1,
          "a length past the limit is clamped");

    // The rate changed from 1 s to 40 ms per row: the span is what counts.
    std::vector<qint64> timestamps;
    qint64 now = 1'800'000'000'000;
    for (int i = 0; i < 750; ++i, now -= 40) {
        timestamps.push_back(now);
    }
    for (int i = 0; i < 600; ++i, now -= 1000) {
        timestamps.push_back(now);
    }
    const int kept = WS::rowsWithinLength(
        static_cast<int>(timestamps.size()), 100, 2,
        [&timestamps](int age) { return timestamps[static_cast<size_t>(age)]; });
    const qint64 span = timestamps.front()
        - timestamps[static_cast<size_t>(kept - 1)];
    check(span <= 120'000 && span > 118'000,
          "the span is right across a rate change");

    check(WS::liveRows(1) == 256 && WS::liveRows(256) == 256
              && WS::liveRows(257) == 512, "live rows cover the height in steps");
    check(WS::liveRows(1 << 30) == WS::kMaxRows, "live rows stay in the ring");
}

static void testTurnedOn()
{
    // 406 rows on screen and 768 held for redraw: only the screen becomes
    // history, so nothing is rewindable until a new row arrives.
    check(WS::rowsWhenTurnedOn(768, 406) == 406,
          "turning on starts from the rows on screen");
    check(WS::rowsWhenTurnedOn(120, 406) == 120
              && WS::rowsWhenTurnedOn(0, 406) == 0
              && WS::rowsWhenTurnedOn(120, 0) == 0,
          "never more rows than there are");
}

static void testChunks()
{
    // Against a brute-force scan of a ring with a partial last chunk.
    constexpr int kCapacity = 25;
    constexpr int kChunk = 8;
    bool matches = true;
    for (int newest = 0; newest < kCapacity; ++newest) {
        for (int count = 0; count <= kCapacity; ++count) {
            for (int first = 0; first < kCapacity; first += kChunk) {
                const int rows = std::min(kChunk, kCapacity - first);
                bool expected = false;
                for (int age = 0; age < count; ++age) {
                    const int row = (newest + age) % kCapacity;
                    expected = expected || (row >= first && row < first + rows);
                }
                matches = matches
                    && WS::ringRowsTouchChunk(newest, count, kCapacity, first,
                                              rows) == expected;
            }
        }
    }
    check(matches, "chunk occupancy matches a scan of the ring");
}

static void testSettings()
{
    const WS::Settings defaults = WS::fromJson(QString());
    check(defaults.enabled && defaults.minutes == 20,
          "nothing stored means on, 20 minutes");
    check(WS::fromJson(QStringLiteral("not json")) == defaults,
          "an unreadable document falls back to the defaults");
    const WS::Settings chosen{false, 7};
    check(WS::fromJson(WS::toJson(chosen)) == chosen, "a choice round-trips");
    check(WS::fromJson(QStringLiteral(R"({"enabled":"True","minutes":0})")).minutes
                  == 1
              && WS::fromJson(QStringLiteral(R"({"minutes":500})")).minutes == 20,
          "a stored length outside 1..20 is clamped");
}

int main()
{
    testLength();
    testTurnedOn();
    testChunks();
    testSettings();
    return g_failed == 0 ? 0 : 1;
}
