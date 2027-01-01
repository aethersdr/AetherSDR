#include "gui/WaterfallPanFilter.h"

#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

using AetherSDR::WaterfallPanFilter;

namespace {
int failures = 0;

void check(bool passed, const char* name)
{
    if (!passed) {
        std::fprintf(stderr, "FAIL: %s\n", name);
        ++failures;
    }
}

QVector<float> row(float level)
{
    return QVector<float>(128, level);
}

void zoomOut()
{
    WaterfallPanFilter filter;
    const QVector<float> baseline = row(72);
    check(filter.process(baseline, 7.0, 7.2, 10, 40) == baseline, "first observation");

    // Loud newly exposed edges must not set the reference for the shared band.
    QVector<float> dim = row(67);
    std::fill_n(dim.begin(), 32, 108);
    std::fill_n(dim.end() - 32, 32, 108);
    dim[58] = 116;
    dim[64] = 69;
    const QVector<float> corrected = filter.process(dim, 6.9, 7.3, 11, 40);
    check(corrected[42] == 72 && corrected[64] == 74, "lift the floor and retain detail");
    check(corrected[58] == 116 && corrected.first() == 108, "retain strong signals and edges");
    check(dim[42] == 67, "input samples remain unchanged");
    QVector<float> tail = row(70);
    tail[58] = 116;
    const QVector<float> second = filter.process(tail, 6.91, 7.31, 12, 40);
    check(second[50] == 72, "measure the second dip independently while the center moves");
    check(second[58] == 116, "keep a peak when zoom and center shift coincide");
    check(filter.process(row(68), 6.91, 7.31, 13, 40) == row(68), "expire after two rows");
}

void zoomIn()
{
    WaterfallPanFilter filter;
    QVector<float> wide = row(72);
    std::fill_n(wide.begin(), 32, 51);
    std::fill_n(wide.end() - 32, 32, 51);
    filter.process(wide, 6.9, 7.3, std::numeric_limits<quint32>::max(), 40);
    QVector<float> bright = row(77);
    bright[96] = 113;
    const QVector<float> result = filter.process(bright, 7.0, 7.2, 0, 40);
    check(result[20] == 72 && result[96] == 113, "zoom in at timecode wrap");
    check(filter.process(row(77), 7.0, 7.2, 1, 40) == row(72), "second bright row");
    check(filter.process(row(74), 7.0, 7.2, 2, 40) == row(72), "fading zoom-in tail");
    check(filter.process(row(74), 7.0, 7.2, 3, 40) == row(74), "zoom-in correction expires");

    filter.process(wide, 6.9, 7.3, 12, 40);
    filter.process(row(77), 7.0, 7.2, 13, 40);
    check(filter.process(row(72), 7.0, 7.2, 14, 40) == row(72), "settled second row");
    check(filter.process(row(75), 7.0, 7.2, 15, 40) == row(75), "stop when settled");
}

void guardConditions()
{
    const auto unchanged = [](double low, double high, quint32 tc, float value) {
        WaterfallPanFilter filter;
        filter.process(row(72), 7.0, 7.2, 2, 40);
        return filter.process(row(value), low, high, tc, 40) == row(value);
    };
    check(unchanged(7.0, 7.2, 3, 67), "steady resolution");
    check(unchanged(6.9, 7.3, 4, 67), "gap before zoom");
    check(unchanged(13.9, 14.3, 3, 67), "band change");
    check(unchanged(7.19, 7.59, 3, 67), "insufficient shared spectrum");
    check(unchanged(6.9, 7.3, 3, 77), "opposite direction");
    check(unchanged(6.9, 7.3, 3, 42), "large gain change");
    check(unchanged(6.9, 7.3, 3, 71.75f), "ordinary noise variation");
    WaterfallPanFilter filter;
    filter.process(row(72), 7.0, 7.2, 1, 40);
    filter.process(row(67), 6.9, 7.3, 2, 40);
    check(filter.process(row(68), 6.9, 7.3, 4, 40) == row(68), "gap during correction");
    filter.process(row(73), 7.0, 7.2, 5, 40);
    check(filter.process(row(63), 6.9, 7.3, 6, 40) == row(68), "rapid zoom reversal");
}

void zoomLevelTransients()
{
    const QVector<float> wide(1024, 39);
    const QVector<float> first(1024, 44);
    const auto replay = [&](const QVector<float>& next, quint32 timecode = 12) {
        WaterfallPanFilter filter;
        filter.process(wide, 3.8, 4.2, 10, 80);
        filter.process(first, 3.9, 4.1, 11, 80);
        return filter.process(next, 3.9, 4.1, timecode, 80);
    };

    QVector<float> slope(1024);
    for (int i = 0; i < 1024; ++i) {
        slope[i] = 82.0f - i / 128.0f;
    }
    slope[200] += 2;
    slope[700] = 117;
    const QVector<float> adjusted = replay(slope);
    check(adjusted[128] < 41 && adjusted[896] > 37 && adjusted[896] < 41,
          "remove the sloping bright band after a confirmed zoom-in");
    check(adjusted[200] > adjusted[201] + 1 && adjusted[700] == 117,
          "retain local variation and strong signals in the bright row");
    check(replay(slope, 13) == slope, "do not extend brightness correction over a gap");
    check(replay(QVector<float>(1024, 81)) == QVector<float>(1024, 81),
          "a uniform gain change is not a sloping zoom transient");
    QVector<float> partial = slope;
    std::fill_n(partial.begin(), 256, 39);
    check(replay(partial) == partial, "a partial-band rise is not a whole-row transient");

    QVector<float> narrow(1024);
    QVector<float> dim(1024);
    for (int i = 0; i < 1024; ++i) {
        narrow[i] = 41 + (i % 5 - 2);
        dim[i] = narrow[i] - 10;
    }
    dim[530] = 110;
    WaterfallPanFilter filter;
    filter.process(narrow, 3.95, 4.05, 20, 80);
    const QVector<float> lifted = filter.process(dim, 3.8, 4.2, 21, 80);
    check(lifted[320] == narrow[320] && lifted[530] == 110,
          "correct a fourfold floor step on a quiet band without moving peaks");
    std::fill_n(dim.begin() + 384, 64, 41);
    filter.process(narrow, 3.95, 4.05, 30, 80);
    check(filter.process(dim, 3.8, 4.2, 31, 80) == dim,
          "require the same dip across the entire shared band");
}

void zoomAutoBlack()
{
    constexpr float kPrior = 2133;
    constexpr float kSpike = 3149;
    WaterfallPanFilter filter;
    filter.process(row(39), 7.0, 7.2, 274, 80, kPrior);
    const auto feed = [&](quint32 tc, float value, float ms = 80) {
        filter.process(row(tc == 275 ? 44 : 39), 7.05, 7.15, tc, ms, value);
        return filter.displayBlackRaw();
    };
    for (quint32 tc = 275; tc < 279; ++tc) {
        check(feed(tc, kSpike) == kPrior, "keep the black point through one transient estimate");
    }
    check(feed(279, 2009) == 2009, "use the next radio estimate as soon as it arrives");
    check(feed(280, kSpike) == kSpike, "do not hold a second estimate outside the zoom");

    filter.process(row(39), 7.0, 7.2, 274, 80, kPrior);
    feed(275, kPrior);
    feed(276, kPrior);
    feed(277, kPrior);
    check(feed(278, kSpike) == kPrior, "a delayed black estimate can describe the zoom");
    check(feed(280, kSpike) == kSpike, "a timecode gap cancels the black point hold");
    filter.process(row(39), 7.0, 7.2, 274, 80, kPrior);
    for (quint32 tc = 275; tc < 280; ++tc) {
        feed(tc, kSpike);
    }
    check(feed(280, kSpike) == kSpike, "expire the hold if the radio keeps the new black point");
    filter.process(row(39), 7.0, 7.2, 274, 80, kPrior);
    check(feed(275, 2300) == 2300, "keep ordinary black point changes");
    check(feed(276, 0) == 0, "respect loss of radio auto black");
    filter.process(row(39), 7.0, 7.2, 274, 45, kPrior);
    for (quint32 tc = 275; tc < 282; ++tc) {
        check(feed(tc, kSpike, 45) == kPrior, "hold an estimate for the same time at faster rates");
    }
    check(feed(282, 2009, 45) == 2009, "accept the settled estimate at faster rates");

    filter.process(row(41), 7.05, 7.15, 300, 80, kPrior);
    filter.process(row(36), 7.0, 7.2, 301, 80, 1200);
    check(filter.process(row(43), 7.0, 7.2, 302, 80, 1200) == row(41),
          "limit a brief rebound after a confirmed zoom-out dip");
    filter.process(row(44), 7.05, 7.15, 303, 80, kSpike);
    check(filter.displayBlackRaw() == kPrior, "a quick reversal can produce a second bad estimate");
    check(feed(304, 2100) == 2100, "the first settled estimate ends a reversal");
}

void zoomCopies()
{
    WaterfallPanFilter filter;
    // The signal at 7.096 occupies bin 96 at 1 kHz and bin 80 at 2 kHz.
    QVector<float> narrow = row(72);
    narrow[96] = 110;
    filter.process(narrow, 7.0, 7.128, 1, 40);
    QVector<float> stale = row(67);
    stale[96] = 106;
    stale[26] = 111;
    const QVector<float> first = filter.process(stale, 6.936, 7.192, 2, 40);
    check(first[96] == 72 && first[80] == 106, "place old-grid peak at its RF frequency");
    check(first[26] == 111, "retain unrelated signal in new coverage");
    QVector<float> mixed = row(72);
    mixed[80] = 109;
    mixed[96] = 102;
    const QVector<float> second = filter.process(mixed, 6.936, 7.192, 3, 40);
    check(second[96] == 72 && second[80] == 109, "retain real peak when both grids appear");
    check(filter.process(mixed, 6.936, 7.192, 4, 40)[96] == 72, "mixed third row");
    check(filter.process(mixed, 6.936, 7.192, 5, 40) == mixed, "limit scale correction");

    filter.process(second, 6.936, 7.192, 10, 40);
    QVector<float> bright = row(77);
    bright[80] = 115;
    const QVector<float> restored = filter.process(bright, 7.0, 7.128, 11, 40);
    check(restored[80] == 72 && restored[96] == 109, "restore narrow-grid peak on zoom in");
    check(filter.process(row(72), 7.0, 7.128, 12, 40) == row(72),
          "do not recreate a signal that ended");

    filter.process(second, 6.936, 7.192, 20, 40);
    filter.process(row(72), 6.936, 7.192, 21, 40);
    filter.process(row(77), 7.0, 7.128, 22, 40);
    check(filter.process(bright, 7.0, 7.128, 23, 40)[80] == 72,
          "a one-row fade before a zoom must not leave a displaced dot");
}

void zoomWhileMoving()
{
    WaterfallPanFilter filter;
    QVector<float> early = row(72);
    early[18] = 112;
    filter.process(early, 7.012, 7.140, 1, 40);
    filter.process(row(72), 7.0, 7.128, 2, 40);
    QVector<float> stale = row(67);
    stale[30] = 108;
    const QVector<float> first = filter.process(stale, 6.936, 7.192, 3, 40);
    check(first[30] == 72 && first[47] == 108,
          "match a fading carrier by frequency after a twelve-bin pan");
    QVector<float> mixed = row(70);
    mixed[30] = 103;
    mixed[53] = 110;
    const QVector<float> next = filter.process(mixed, 6.924, 7.180, 4, 40);
    check(next[30] == 72 && next[53] == 110, "keep the carrier while the center keeps moving");

    // Three separated carriers identify a tile still on the narrow grid.
    // A fourth starts during the change and has no earlier peak to match.
    QVector<float> narrow = row(72);
    for (int i : {12, 44, 106}) {
        narrow[i] = 106;
        stale[i] = 103;
    }
    narrow[32] = 69;
    stale[32] = 64;
    stale[30] = 67;
    stale[90] = 110;
    filter.process(narrow, 7.0, 7.128, 10, 40);
    const QVector<float> switched = filter.process(stale, 6.936, 7.192, 11, 40);
    check(switched[90] == 72 && switched[77] == 110,
          "locate a newly started signal using the other carriers in the tile");
    check(switched[48] + 2 < switched[50] && switched[32] == switched[50],
          "the background dip follows its frequency when the spacing doubles");
    mixed = row(70);
    mixed[90] = 106;
    mixed[83] = 109;
    mixed[19] = 111;
    const QVector<float> tail = filter.process(mixed, 6.924, 7.180, 12, 40);
    check(tail[90] == 72 && tail[83] == 109 && tail[19] == 111,
          "a mixed tile retains new-grid signals and discards the old-grid copy");
    // A mixed row also contains a newly keyed carrier on both grids.
    stale[90] = 67;
    filter.process(narrow, 7.0, 7.128, 20, 40);
    filter.process(stale, 6.936, 7.192, 21, 40);
    stale[90] = 109;
    stale[77] = 94;
    stale[52] = 111;
    const QVector<float> paired = filter.process(stale, 6.936, 7.192, 22, 40);
    check(paired[90] == 72 && paired[77] == 109, "match a new peak on both grids");
    check(paired[52] == 111, "leave an unpaired new-grid signal alone");

    // A strong peak on its own cannot identify which grid it came from.
    filter.process(row(72), 7.0, 7.128, 30, 40);
    QVector<float> single = row(67);
    single[90] = 110;
    const QVector<float> ambiguous = filter.process(single, 6.936, 7.192, 31, 40);
    check(ambiguous[90] == 110 && ambiguous[77] == 72, "require independent evidence");
}

void variableTileWidth()
{
    // The 6700 places center one bin to the right of the midpoint.
    constexpr double kCenter = 3.925772;
    constexpr double kBin = 46.875e-6;
    constexpr double kNarrowLow = kCenter - 1681 * kBin;
    constexpr double kWideLow = kCenter - 1231 * (2 * kBin);
    constexpr double kNarrowHigh = kNarrowLow + 3360 * kBin;
    constexpr double kWideHigh = kWideLow + 2460 * (2 * kBin);
    QVector<float> narrow(3360, 70);
    narrow[811] = 122;
    QVector<float> wide(2460, 65);
    wide[361] = 117;

    WaterfallPanFilter filter;
    filter.process(narrow, kNarrowLow, kNarrowHigh, 1, 48);
    const QVector<float> out = filter.process(wide, kWideLow, kWideHigh, 2, 48);
    check(out.size() == 2460 && out[0] == 70 && out.last() == 70, "variable width zoom-out level");
    check(out[361] == 70 && out[796] == 117, "align the old center after losing 450 bins per side");

    QVector<float> bright(3360, 75);
    bright[1246] = 112;
    const QVector<float> in = filter.process(bright, kNarrowLow, kNarrowHigh, 3, 48);
    check(in.size() == 3360 && in.first() == 70 && in.last() == 70, "variable width zoom-in level");
    check(in[1246] == 70 && in[811] == 112, "align the old center after gaining 450 bins per side");
    check(filter.process(wide, kWideLow, kWideHigh, 5, 48) == wide, "size change across a gap");
    check(filter.process(narrow, kWideLow, kWideLow + 3360 * 2 * kBin, 6, 48) == narrow,
          "a resize at unchanged resolution is not a zoom");
}

void skippedZoomSpacing()
{
    // A 6700 can switch directly from 3360 bins at 46.875 Hz to 2460
    // bins at 187.5 Hz. The received row still uses the narrower grid.
    constexpr double kCenter = 3.893335;
    constexpr double kBin = 46.875e-6;
    constexpr double kLow = kCenter - 1681 * kBin;
    constexpr double kHigh = kLow + 3360 * kBin;
    constexpr double kWideLow = kCenter - 1231 * (4 * kBin);
    constexpr double kWideHigh = kWideLow + 2460 * (4 * kBin);
    QVector<float> narrow(3360, 71);
    QVector<float> wide(2460, 61);
    for (int bin : {618, 1195, 1385, 1425}) {
        narrow[bin + 450] = 120;
        wide[bin] = 112;
    }
    WaterfallPanFilter filter;
    filter.process(narrow, kLow, kHigh, 204, 48);
    const QVector<float> result = filter.process(wide, kWideLow, kWideHigh, 205, 48);
    check(result[1000] == 71 && result[2000] == 71, "correct a two-step dip on a single row");
    check(result[618] == 71 && result[1078] == 112,
          "keep the carrier between coarse bin centers after a fourfold spacing change");
    check(result[1195] == 71 && result[1222] == 112, "account for both center and tile width");
    check(result[1385] == 71 && (result[1269] == 112 || result[1270] == 112),
          "include all four old bins when a carrier falls exactly between two centers");

    QVector<float> settled(2460, 71);
    settled[1078] = 114;
    check(filter.process(settled, kWideLow, kWideHigh, 206, 48) == settled,
          "stop adjusting once the level and spacing have settled");

    filter.process(narrow, kLow, kHigh, 210, 48);
    const QVector<float> quiet(2460, 61);
    check(filter.process(quiet, kWideLow, kWideHigh, 211, 48) == quiet,
          "a fourfold change without matching carriers cannot justify lifting a quiet row");
    filter.process(narrow, kLow, kHigh, 220, 48);
    check(filter.process(wide, kWideLow, kWideHigh, 222, 48) == wide,
          "four carriers are insufficient to correct a zoom across a gap");
}

void consecutiveZoomSteps()
{
    WaterfallPanFilter filter;
    QVector<float> original(256, 70);
    QVector<float> first(256, 75);
    QVector<float> second(256, 79);
    for (int k : {80, 108, 152, 180}) {
        original[k] = 110;
        first[k] = 109;
        second[2 * k - 128] = 108;
    }
    filter.process(original, 7.0, 7.512, 1, 48);
    filter.process(first, 7.128, 7.384, 2, 48);
    const QVector<float> result = filter.process(second, 7.192, 7.320, 3, 48);
    check(result[128] == 70 && result[48] == 108 && result[88] == 70,
          "overlapping level shifts require evidence at the intermediate spacing");

    // The 7.216 MHz carrier can appear on both earlier grids at once.
    second[108] = 107;
    filter.process(original, 7.0, 7.512, 5, 48);
    filter.process(first, 7.128, 7.384, 6, 48);
    const QVector<float> nested = filter.process(second, 7.192, 7.320, 7, 48);
    check(nested[48] == 108 && nested[88] == 70 && nested[108] == 70,
          "the oldest spacing cannot corroborate a second displaced copy");

    filter.process(original, 7.0, 7.512, 10, 48);
    filter.process(first, 7.128, 7.384, 11, 48);
    const QVector<float> raised(256, 79);
    check(filter.process(raised, 7.192, 7.320, 12, 48) == raised,
          "a second zoom alone cannot justify a large gain correction");

    QVector<float> narrow(256, 70);
    QVector<float> middle(256, 64);
    QVector<float> wide(256, 58);
    for (int bin : {32, 88, 168, 216}) {
        narrow[bin] = 112;
        middle[bin] = 111;
        wide[bin / 2 + 64] = 110;
    }
    wide[128] = 63;
    wide[129] = 66;
    filter.process(narrow, 7.192, 7.320, 20, 48);
    filter.process(middle, 7.128, 7.384, 21, 48);
    const QVector<float> lifted = filter.process(wide, 7.0, 7.512, 22, 48);
    check(lifted[126] == 70 && lifted[128] < lifted[129],
          "a double zoom-out must not reverse the brightness of weak signals");
}

void panDuringZoomTail()
{
    WaterfallPanFilter filter;
    QVector<float> narrow(256, 70);
    QVector<float> switching(256, 65);
    QVector<float> wide(256, 70);
    for (int bin : {24, 96, 228}) {
        narrow[bin] = 115;
        switching[bin] = 110;
        wide[bin / 2 + 64] = 108;
    }
    filter.process(narrow, 7.0, 7.256, 1, 48);
    filter.process(switching, 6.872, 7.384, 2, 48);
    filter.process(wide, 6.872, 7.384, 3, 48);
    const QVector<float> shifted = filter.process(wide, 6.920, 7.432, 4, 48);
    check(shifted[76] == 70 && shifted[52] == 108,
          "pan at the new resolution while the zoom correction is active");

    // A carrier outside the narrower view can follow a center step on
    // the old grid before the last of its energy disappears.
    wide.fill(70);
    wide[9] = 120;
    switching.fill(75);
    switching[9] = 116;
    filter.process(wide, 6.872, 7.384, 10, 48);
    filter.process(switching, 7.0, 7.256, 11, 48);
    narrow.fill(70);
    narrow[21] = 115;
    narrow[191] = 111;
    const QVector<float> tail = filter.process(narrow, 6.976, 7.232, 12, 48);
    check(tail[21] == 70 && tail[191] == 111,
          "remove the shifted off-screen carrier and retain an unrelated peak");
}

void shiftedZoomCopies()
{
    // 7.032 MHz is at bin 80 on the wide grid, then at bin 56 on
    // the narrower grid. The old grid can follow the new center too.
    const auto replay = [](bool paired, bool mixed = false) {
        WaterfallPanFilter filter;
        QVector<float> wide(256, 70);
        wide[80] = 118;
        if (mixed) {
            for (int bin : {72, 145, 171}) {
                wide[bin] = 110;
            }
        }
        filter.process(wide, 6.872, 7.384, 1, 48);
        QVector<float> first(256, 75);
        first[80] = 112;
        filter.process(first, 7.0, 7.256, 2, 48);
        QVector<float> second(256, 70);
        second[92] = 111;
        if (mixed) {
            for (int bin : {72, 145, 171}) {
                second[bin] = 109;
                second[2 * bin - 104] = 108;
            }
        }
        if (paired) {
            second[56] = 109;
        }
        return filter.process(second, 6.976, 7.232, 3, 48);
    };
    const QVector<float> paired = replay(true);
    check(paired[92] == 70 && paired[56] == 109, "remove the shifted copy within the zoom");
    check(replay(false, true)[92] == 70,
          "three matched pairs confirm a fading copy on the second zoom row");
    check(replay(false)[92] == 111, "preserve an unpaired signal inside the zoom");
}

void panDuringFade()
{
    WaterfallPanFilter filter;
    QVector<float> first = row(72);
    first[55] = 110;
    first[80] = 113;
    first[100] = 109;
    filter.process(first, 7.0, 7.128, 1, 40);
    QVector<float> fade = row(72);
    fade[45] = 80;
    fade[65] = 76;
    fade[70] = 80;
    fade[90] = 76;
    filter.process(fade, 7.01, 7.138, 2, 40);
    QVector<float> moved = row(72);
    moved[45] = 98;
    moved[70] = 106;
    const QVector<float> result = filter.process(moved, 7.03, 7.158, 3, 40);
    check(result[45] == 76, "use the earlier frequency during a one-row fade");
    check(result[70] == 106, "keep a returning carrier at its actual frequency");
}

void delayedPan()
{
    const auto replay = [](bool mixed) {
        WaterfallPanFilter filter;
        QVector<float> first(256, 70);
        for (int bin : {32, 68, 104, 140, 176, 212}) {
            first[bin] = 110;
        }
        filter.process(first, 7.0, 7.256, 1, 40);
        QVector<float> moved = first;
        moved[104] = 103;
        moved[60] = 120;
        if (mixed) {
            moved[12] = 114;
        }
        return filter.process(moved, 7.02, 7.276, 2, 40);
    };
    const QVector<float> delayed = replay(false);
    check(delayed[104] == 70 && delayed[84] == 103,
          "realign a fully delayed pan using measured signal strengths");
    check(delayed[40] == 70 && delayed[60] == 120,
          "leave a new signal with no corroborating peak at its reported frequency");
    const QVector<float> mixed = replay(true);
    check(mixed[12] == 114 && mixed[84] == 70,
          "a signal on the new grid prevents moving the entire pan");
}

void delayedZoomIn()
{
    constexpr int kCenter = 385;
    const auto tile = [](float floor, int move) {
        QVector<float> bins(768, floor);
        for (int offset : {-72, -52, -31, -13, 18, 42, 65}) {
            bins[kCenter + offset - move] = 112;
        }
        return bins;
    };
    const auto replay = [&](int ratio, float level, quint32 timecode, float period = 48) {
        WaterfallPanFilter filter;
        filter.process(tile(70, 0), 3.9615, 4.0383, 10, period);
        return filter.process(tile(level, 0), 4.0 - 0.0385 / ratio, 4.0 + 0.0383 / ratio,
                              timecode, period);
    };

    for (int ratio : {2, 4}) {
        for (float floor : {70.0f, 80.0f}) {
            const QVector<float> result = replay(ratio, floor, 11);
            check(result[kCenter + 65 * ratio] == 112 && result[kCenter + 65] == 70,
                  "align old spacing independently of the background change");
        }
    }
    const QVector<float> recovered = replay(2, 75, 12);
    check(recovered[kCenter + 130] == 112 && recovered[kCenter + 65] == 70,
          "several carriers corroborate a zoom across one missing fast row");
    check(replay(2, 75, 13) == tile(75, 0), "expire the reference after a longer gap");
    check(replay(2, 75, 12, 200) == tile(75, 0), "do not bridge a gap at slow rates");
    check(replay(2, 90, 11) == tile(90, 0), "an unrelated gain change exceeds the limit");

    WaterfallPanFilter filter;
    filter.process(tile(70, 0), 3.9615, 4.0383, 10, 48);
    filter.process(tile(75, 0), 3.98075, 4.01915, 11, 48);
    const QVector<float> moved = filter.process(tile(75, 7), 3.98145, 4.01985, 12, 48);
    check(moved[kCenter + 116] == 112 && moved[kCenter + 58] == 70,
          "track a new center while the spacing is still delayed");
}

void alignedZoomOut()
{
    // The carrier 3850 Hz below center falls halfway between 100 Hz bins.
    // A nearby peak on the previous grid must not displace this carrier.
    QVector<float> narrow(768, 70);
    for (int offset : {-134, -77, -34, 28, 79, 110, 146}) {
        narrow[385 + offset] = 112;
    }
    QVector<float> wide(512, 65);
    for (int offset : {-67, -38, -17, 14, 40, 55, 73}) {
        wide[257 + offset] = 112;
    }
    WaterfallPanFilter filter;
    filter.process(narrow, 3.98075, 4.01915, 10, 48);
    const QVector<float> aligned = filter.process(wide, 3.9743, 4.0255, 11, 48);
    check(aligned[219] == 112, "keep a genuine peak rounded to the neighboring bin");

    // The 4.01315 MHz carrier is beyond the central 512 old bins but
    // remains visible at the new spacing, next to a possible old copy.
    narrow.fill(70);
    narrow[497] = 112;
    narrow[648] = 112;
    wide.fill(65);
    wide[327] = 112;
    wide[402] = 112;
    filter.process(narrow, 3.98075, 4.01915, 20, 48);
    const QVector<float> resized = filter.process(wide, 3.9729, 4.0241, 21, 48);
    check(resized[402] == 112, "check the full old tile before removing a peak near an edge");
}

void movingZoomPair()
{
    // A 12-bin center step moves the delayed 3.9861 MHz carrier from
    // bin 246 to 258. Only the latter maps to bin 155 on the old center.
    QVector<float> wide(768, 70);
    QVector<float> first(768, 75);
    QVector<float> second(768, 75);
    for (int bin : {416, 427, 438, 449, 470, 481, 492, 503, 514, 610, 622, 634, 646, 658}) {
        wide[bin] = first[bin] = second[bin] = 111;
    }
    wide[246] = first[246] = 110;
    second[258] = 106;
    second[131] = 108;
    second[155] = 88;
    WaterfallPanFilter filter;
    filter.process(wide, 3.9615, 4.0383, 10, 48);
    filter.process(first, 3.98075, 4.01915, 11, 48);
    const QVector<float> moved = filter.process(second, 3.97955, 4.01795, 12, 48);
    check(moved[131] >= 108 && moved[155] <= 88,
          "a confirmed carrier cannot also seed a copy around the previous center");
}

void pan()
{
    WaterfallPanFilter filter;
    QVector<float> prior = row(72);
    prior[60] = 110;
    filter.process(prior, 7.0, 7.128, 1, 40);
    QVector<float> moved = prior;
    moved[50] = 109;
    const QVector<float> result = filter.process(moved, 7.01, 7.138, 2, 40);
    check(result[60] == 72 && result[50] == 109, "retain RF peak and remove old bin copy");
    check(filter.process(moved, 7.01, 7.138, 3, 40)[60] == 72, "pan tail");
    check(filter.process(moved, 7.01, 7.138, 4, 40) == moved, "pan tail expires");

    for (int dir : {-1, 1}) {
        // A 1.6-bin step can move a narrow carrier by just one bin.
        const double shift = dir * 0.0016;
        filter.process(prior, 7.0, 7.128, 10, 40);
        QVector<float> narrow = prior;
        narrow[60 - dir] = 109;
        const QVector<float> small = filter.process(narrow, 7.0 + shift, 7.128 + shift, 11, 40);
        QVector<float> expected = narrow;
        expected[60] = 72;
        check(small == expected, "keep a rounded RF match but remove its copy");
        check(filter.process(narrow, 7.0 + shift, 7.128 + shift, 12, 40) == expected,
              "preserve the carrier when the small pan stops");

        // A second station starts one pan step away from the first.
        const auto checkPair = [&](double step, int extra) {
            filter.process(prior, 7.0, 7.128, 20, 40);
            for (int n = 1; n <= 4; ++n) {
                const double low = 7.0 + n * dir * step * 0.001;
                QVector<float> pair = row(72);
                pair[60 - dir * std::lround(n * step)] = 110;
                pair[60 - dir * std::lround((n - 1) * step) + extra] = 108;
                const QVector<float> out = filter.process(pair, low, low + 0.128, 20 + n, 40);
                check(n == 1 || out == pair, "recover a new station while the pan is still moving");
            }
        };
        for (int extra : {-1, 0, 1}) {
            checkPair(12.0, extra);
            checkPair(5.5, extra);
        }
    }

    filter.process(prior, 7.0, 7.128, 30, 40);
    filter.process(moved, 7.01, 7.138, 31, 40);
    moved[60] = 72;
    check(filter.process(moved, 7.02, 7.148, 32, 40)[50] == 72,
          "a displaced sample alone cannot confirm another copy on the next step");
}
} // namespace

int main()
{
    zoomOut();
    zoomIn();
    guardConditions();
    zoomLevelTransients();
    zoomAutoBlack();
    zoomCopies();
    zoomWhileMoving();
    variableTileWidth();
    skippedZoomSpacing();
    delayedZoomIn();
    alignedZoomOut();
    movingZoomPair();
    consecutiveZoomSteps();
    panDuringZoomTail();
    shiftedZoomCopies();
    panDuringFade();
    delayedPan();
    pan();
    return failures == 0 ? 0 : 1;
}
