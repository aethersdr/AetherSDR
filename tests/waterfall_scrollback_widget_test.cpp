// Opt-in real-widget test of Display > Scrollback transitions (#8077): no
// sockets, radio or MainWindow. Rows come from the automation inject hooks.
// Every check is a sequence a reviewer ran on PR #8078: the rows on screen
// must survive a KiwiSDR profile or source switch, the 3D surface must stay
// whole, and rewind must reach only rows inside the Scrollback length.

#include "TestSettingsProfile.h"
#include "gui/SpectrumWidget.h"
#include "gui/WaterfallScrollback.h"

#include <QApplication>
#include <QDateTime>
#include <QThread>

#include <cstdio>

using namespace AetherSDR;

namespace AetherSDR {
struct SpectrumOffscreenTestAccess {
    // Rows of the on-screen waterfall with any pixel off the floor color.
    static int drawnRows(const SpectrumWidget& w)
    {
        const QImage& image = w.m_waterfall;
        const QRgb floor = w.waterfallFloorRgb();
        int drawn = 0;
        for (int y = 0; y < image.height(); ++y) {
            const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                if ((line[x] & 0xffffffu) != (floor & 0xffffffu)) {
                    ++drawn;
                    break;
                }
            }
        }
        return drawn;
    }
    // Rows of the on-screen 16-bit samples holding any captured code.
    static int valueRows(const SpectrumWidget& w)
    {
        const auto& v = w.m_wfVisibleValues;
        int rows = 0;
        for (int y = 0; y < v.height; ++y) {
            const quint16* row = v.primary.constData() + static_cast<qsizetype>(y) * v.width;
            if (std::any_of(row, row + v.width, [](quint16 c) { return c != 0; })) {
                ++rows;
            }
        }
        return rows;
    }
    static int waterfallRows(const SpectrumWidget& w) { return w.m_waterfall.height(); }
    // A row written to the Flex stream while it is hidden, the way TX and the
    // stale-tile fallback write it.
    static void pushHiddenNativeRow(SpectrumWidget& w, int peakBin)
    {
        QVector<float> bins(DssRenderer::kCols, -120.0f);
        bins[peakBin] = -30.0f;
        const bool visible = w.beginWaterfallStreamWrite(false);
        if (!w.m_waterfall.isNull()) {
            w.pushWaterfallRow(bins, w.m_waterfall.width());
        }
        w.endWaterfallStreamWrite(false, visible);
    }
    // Brightest column of each of the newest rows on screen.
    static QVector<int> newestPeaks(const SpectrumWidget& w, int rows)
    {
        const QImage& image = w.m_waterfall;
        QVector<int> peaks;
        for (int k = 0; k < rows && image.height() > 0; ++k) {
            const int y = (w.m_wfWriteRow + k) % image.height();
            const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            int best = 0;
            int bestX = -1;
            for (int x = 0; x < image.width(); ++x) {
                const int v = qRed(line[x]) + qGreen(line[x]) + qBlue(line[x]);
                if (v > best) {
                    best = v;
                    bestX = x;
                }
            }
            peaks.append(bestX);
        }
        return peaks;
    }
    // The resize settle timer's work, done now.
    static void settleResize(SpectrumWidget& w) { w.applySettledResizeBuffers(); }
    static int historyRows(const SpectrumWidget& w) { return w.m_wfHistoryRowCount; }
    static bool historyIsValues(const SpectrumWidget& w)
    {
        return w.m_waterfallHistory.format() == WaterfallHistoryBuffer::Format::Value16;
    }
    static int maxOffset(const SpectrumWidget& w) { return w.maxWaterfallHistoryOffsetRows(); }
    static int dssVisibleRows(const SpectrumWidget& w) { return w.m_dss.visibleRowCount(); }
    static int dssHistoryRows(const SpectrumWidget& w) { return w.m_dss.historyRowCount(); }
    // Restamp the retained rows as if captured every stepMs, newest now.
    static void spaceCaptureTimes(SpectrumWidget& w, qint64 stepMs)
    {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int age = 0; age < w.m_wfHistoryRowCount; ++age) {
            w.m_wfHistoryTimestamps[w.historyRowIndexForAge(age)] = now - age * stepMs;
        }
    }
};
}

namespace {

using Access = SpectrumOffscreenTestAccess;

int failures = 0;

void check(bool ok, const char* what, int got = 0, int want = 0)
{
    std::printf("[%s] %s (got %d, want %d)\n", ok ? " OK " : "FAIL", what, got, want);
    failures += !ok;
}

void settle()
{
    for (int i = 0; i < 4; ++i) {
        QApplication::processEvents();
        QThread::msleep(5);
    }
}

// Per-pan settings persist between widgets: start every test from the defaults.
void prepare(SpectrumWidget& w, float spectrumFrac = 0.5f)
{
    w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode2D));
    w.setWfScrollbackMinutes(WaterfallScrollback::kDefaultMinutes);
    w.setWfScrollbackEnabled(true);
    w.resize(1000, 720);
    w.setFrequencyRangeImmediate(14.100, 0.200);
    w.setSpectrumFrac(spectrumFrac);
    w.show();
    settle();
}

void inject(SpectrumWidget& w, int rows, bool kiwi)
{
    w.automationDssInjectRows(rows, 40, 1, kiwi, -1.0, -1.0);
}

void kiwiProfiles(SpectrumWidget& w)
{
    w.setKiwiSdrWaterfallProfile(QStringLiteral("A"));
    inject(w, 300, true);
    w.setKiwiSdrWaterfallProfile(QStringLiteral("B"));
    inject(w, 300, true);
    w.setKiwiSdrWaterfallProfile(QStringLiteral("A"));
}

// Ozy311, ON8ST, NF0T, rfoust: A -> B -> A, then Off, keeps A's rows.
void testKiwiReturnThenOff()
{
    for (const int newRows : {0, 1}) {
        SpectrumWidget w;
        prepare(w);
        kiwiProfiles(w);
        if (newRows > 0) {
            inject(w, newRows, true);
        }
        const int before = Access::drawnRows(w);
        w.setWfScrollbackEnabled(false);
        const int after = Access::drawnRows(w);
        check(before > 100 && after == before,
              newRows ? "Kiwi A->B->A, one new row, Off keeps the rows on screen"
                      : "Kiwi A->B->A, Off keeps the rows on screen",
              after, before);
    }
}

// NF0T, rfoust: with Scrollback already off, a Black Level move or a new Kiwi
// range after A -> B -> A recolors A from samples that are still there.
void testKiwiReturnThenRecolor()
{
    for (const bool range : {false, true}) {
        SpectrumWidget w;
        prepare(w);
        w.setWfScrollbackEnabled(false);
        kiwiProfiles(w);
        const int before = Access::drawnRows(w);
        if (range) {
            w.setKiwiSdrWaterfallDisplayRange(-140.0f, -30.0f, false);
        } else {
            w.setWfAutoBlack(false);
            w.setWfBlackLevel(30);
        }
        const int after = Access::drawnRows(w);
        check(before > 100 && after == before,
              range ? "Scrollback off, Kiwi A->B->A, new range keeps the rows"
                    : "Scrollback off, Kiwi A->B->A, Black Level keeps the rows",
              after, before);
    }
}

// NF0T, bot: Off while B is on screen, then back to A. A must come back with
// 16-bit samples behind its picture, which is what the shader draws.
void testKiwiOffWhileParked()
{
    SpectrumWidget w;
    prepare(w);
    w.setKiwiSdrWaterfallProfile(QStringLiteral("A"));
    inject(w, 300, true);
    w.setKiwiSdrWaterfallProfile(QStringLiteral("B"));
    inject(w, 300, true);
    w.setWfScrollbackEnabled(false);
    w.setKiwiSdrWaterfallProfile(QStringLiteral("A"));
    const int drawn = Access::drawnRows(w);
    const int values = Access::valueRows(w);
    check(Access::historyIsValues(w) && drawn > 100 && values == drawn,
          "Off while B shows, back to A: every drawn row has 16-bit samples",
          values, drawn);
    w.setWfAutoBlack(false);
    w.setWfBlackLevel(30);
    check(Access::drawnRows(w) == drawn,
          "Off while B shows, back to A: Black Level keeps the rows",
          Access::drawnRows(w), drawn);
}

// The native <-> Kiwi switch parks streams the same way.
void testNativeKiwiNativeThenOff()
{
    SpectrumWidget w;
    prepare(w);
    inject(w, 300, false);
    inject(w, 300, true);
    w.setKiwiSdrWaterfallActive(false);
    const int before = Access::drawnRows(w);
    w.setWfScrollbackEnabled(false);
    const int after = Access::drawnRows(w);
    check(before > 100 && after == before,
          "native -> Kiwi -> native, Off keeps the rows on screen", after, before);
}

// TX or fallback rows drawn into the parked Flex picture while Kiwi shows
// stay the newest rows after the return and a redraw, and are not rewindable.
void hiddenRowsCase(const char* name, bool scrollbackOn, int flexRowsFirst,
                    bool resizeWhileParked)
{
    SpectrumWidget w;
    prepare(w);
    w.setWfScrollbackEnabled(scrollbackOn);
    if (flexRowsFirst > 0) {
        inject(w, flexRowsFirst, false);
    }
    inject(w, 300, true);
    if (resizeWhileParked) {
        w.setSpectrumFrac(0.1f);
        Access::settleResize(w);
        settle();
    }
    for (int i = 0; i < 20; ++i) {
        Access::pushHiddenNativeRow(w, 100);   // one column, unlike the injected rows
    }
    w.setKiwiSdrWaterfallActive(false);
    settle();
    const QVector<int> before = Access::newestPeaks(w, 10);
    w.setWfScrollbackEnabled(!scrollbackOn);
    const QVector<int> after = Access::newestPeaks(w, 10);
    const bool hiddenNewest = !before.isEmpty() && before.first() > 0
        && std::all_of(before.cbegin(), before.cend(),
                       [&before](int x) { return x == before.first(); });
    const QByteArray label(name);
    check(hiddenNewest, (label + ": the newest rows are the ones drawn while hidden").constData(),
          before.value(9), before.value(0));
    check(hiddenNewest && after == before,
          (label + ": they stay the newest after a redraw").constData(),
          after.value(0), before.value(0));
    // A resize while the stream is parked starts its picture over (older
    // behavior), so only the hidden rows remain after one.
    const int wantDrawn = resizeWhileParked || flexRowsFirst == 0 ? 20 : Access::waterfallRows(w);
    check(Access::drawnRows(w) == wantDrawn,
          (label + ": rows on screen").constData(), Access::drawnRows(w), wantDrawn);
    w.setWfScrollbackEnabled(true);
    check(Access::maxOffset(w) == 0, (label + ": hidden rows are not rewindable").constData(),
          Access::maxOffset(w), 0);
}

void testHiddenRowsSurviveRedraw()
{
    hiddenRowsCase("hidden rows, Scrollback on", true, 600, false);
    hiddenRowsCase("hidden rows, Scrollback off (16-bit)", false, 600, false);
    hiddenRowsCase("hidden rows, Kiwi before any Flex row", true, 0, false);
    hiddenRowsCase("hidden rows, resized while Kiwi shows", true, 600, true);
}

// rfoust 2: a waterfall shorter than the 3D surface keeps a whole surface
// through On, rewind and Live, and rewind reaches only the new rows.
void testShortWaterfall3D()
{
    SpectrumWidget w;
    prepare(w, 0.9f);
    w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode3D));
    w.setWfScrollbackEnabled(false);
    inject(w, 360, false);
    w.setWfScrollbackEnabled(true);
    inject(w, 3, false);
    const int wfRows = Access::waterfallRows(w);
    check(wfRows < 96, "waterfall shorter than the 3D surface", wfRows, 95);
    check(Access::maxOffset(w) == 3, "after On, rewind reaches only the 3 new rows",
          Access::maxOffset(w), 3);
    w.automationDssSetScrollback(false, 3);
    check(Access::dssVisibleRows(w) == 96, "3D surface whole while rewound",
          Access::dssVisibleRows(w), 96);
    w.automationDssSetScrollback(true, 0);
    check(Access::dssVisibleRows(w) == 96, "3D surface whole back at Live",
          Access::dssVisibleRows(w), 96);
}

// rfoust 3: each Kiwi row adds one 3D trace and one waterfall row.
void testKiwi3DPairedCounts()
{
    SpectrumWidget w;
    prepare(w);
    w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode3D));
    w.automationDssReset(true);
    for (const int rows : {1, 50}) {
        const QVariantMap snap = w.automationDssInjectRows(rows, 100, 0, true, -1.0, -1.0);
        const int wf = snap.value(QStringLiteral("waterfallHistoryRowsAdded")).toInt();
        const int dss = snap.value(QStringLiteral("dssHistoryRowsAdded")).toInt();
        check(wf == rows && dss == rows,
              rows == 1 ? "Kiwi 3D after reset: one trace per row"
                        : "Kiwi 3D batch: one trace per row",
              dss, wf);
    }
}

// Bot, NF0T, rfoust 4: enlarging a short waterfall at a 1-minute length draws
// every row, and the rows kept only for that redraw cannot be rewound to.
void testEnlargeAtShortLength()
{
    SpectrumWidget w;
    prepare(w, 0.8f);
    w.setWfScrollbackMinutes(1);
    inject(w, 850, false);
    Access::spaceCaptureTimes(w, 200);   // 5 rows/s: 301 rows in a minute
    inject(w, 1, false);
    const int small = Access::waterfallRows(w);
    const int reachable = Access::maxOffset(w) + small;
    check(reachable <= 302 && reachable >= 300,
          "1-minute length: rewind stops at the rows inside the minute", reachable, 301);
    w.setSpectrumFrac(0.1f);
    Access::settleResize(w);
    settle();
    const int big = Access::waterfallRows(w);
    check(big > small && Access::drawnRows(w) == big,
          "enlarged waterfall draws every row", Access::drawnRows(w), big);
    check(Access::maxOffset(w) == std::max(0, reachable + 1 - big)
              || Access::maxOffset(w) == std::max(0, reachable - big),
          "enlarged waterfall: no expired row became rewindable",
          Access::maxOffset(w), std::max(0, reachable - big));
}

// 3D rewind right after a Kiwi profile returns keeps a whole surface.
void testKiwiReturn3DRewind()
{
    SpectrumWidget w;
    prepare(w);
    w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode3D));
    w.setKiwiSdrWaterfallProfile(QStringLiteral("A"));
    inject(w, 600, true);   // more than the waterfall's height
    w.setKiwiSdrWaterfallProfile(QStringLiteral("B"));
    inject(w, 300, true);
    w.setKiwiSdrWaterfallProfile(QStringLiteral("A"));
    inject(w, 3, true);
    check(Access::maxOffset(w) == 3, "Kiwi A->B->A in 3D: rewind reaches the 3 new rows",
          Access::maxOffset(w), 3);
    w.automationDssSetScrollback(false, 3);
    check(Access::dssVisibleRows(w) == 96,
          "Kiwi A->B->A in 3D: rewind 3 shows a whole surface",
          Access::dssVisibleRows(w), 96);
}

// The earlier proof: turning On after Off makes only new rows rewindable.
void testOnRewindsOnlyNewRows()
{
    SpectrumWidget w;
    prepare(w);
    w.setWfScrollbackEnabled(false);
    inject(w, 600, false);   // more than the waterfall's height
    w.setWfScrollbackEnabled(true);
    inject(w, 6, false);
    check(Access::maxOffset(w) == 6, "Off -> On: rewind reaches only the 6 new rows",
          Access::maxOffset(w), 6);
    w.setWfScrollbackEnabled(false);
    check(Access::maxOffset(w) == 0, "Off: no rewind", Access::maxOffset(w), 0);
}

int snapInt(const SpectrumWidget& w, const char* key)
{
    return w.automationDssSnapshot().value(QString::fromLatin1(key)).toInt();
}

double snapDouble(const SpectrumWidget& w, const char* key)
{
    return w.automationDssSnapshot().value(QString::fromLatin1(key)).toDouble();
}

// In 3D with Scrollback Off, panning away and back brings the live surface
// back from the rows it was drawn from, not from the cropped surface.
void testPanRoundTrip3D()
{
    for (const bool on : {true, false}) {
        SpectrumWidget w;
        prepare(w);
        w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode3D));
        w.setWfScrollbackEnabled(on);
        w.setFrequencyRangeImmediate(14.1000, 0.008);
        settle();
        w.automationDssReset(false);
        w.automationDssInjectRows(650, 300, 0, false);
        const int rowsBefore = snapInt(w, "dssVisibleNonFlatRows");
        const double peakBefore = snapDouble(w, "dssVisiblePeakDbm");
        w.setFrequencyRangeImmediate(14.1084, 0.008);
        settle();
        w.setFrequencyRangeImmediate(14.1000, 0.008);
        settle();
        const int rowsAfter = snapInt(w, "dssVisibleNonFlatRows");
        const double peakAfter = snapDouble(w, "dssVisiblePeakDbm");
        check(rowsBefore >= 90 && rowsAfter >= rowsBefore - 6,
              on ? "3D pan away and back, Scrollback On: traces with the signal"
                 : "3D pan away and back, Scrollback Off: traces with the signal",
              rowsAfter, rowsBefore);
        check(peakAfter >= peakBefore - 3.0,
              on ? "3D pan away and back, Scrollback On: peak level (dBm)"
                 : "3D pan away and back, Scrollback Off: peak level (dBm)",
              static_cast<int>(peakAfter), static_cast<int>(peakBefore));
    }
}

// Switching streams while rewound in 3D: back on the stream, a short rewind
// shows the rows it really received, not the surface that was paused.
void testPausedSwitch3D()
{
    SpectrumWidget w;
    prepare(w);
    w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode3D));
    w.automationDssInjectRows(600, 100, 0, true);
    w.automationDssInjectRows(180, 300, 0, true);
    w.automationDssSetScrollback(false, 200);
    const int pausedPeak = snapInt(w, "dssVisiblePeakBin");
    w.setKiwiSdrWaterfallActive(false);
    w.automationDssInjectRows(3, 300, 0, true);
    w.automationDssSetScrollback(false, 3);
    check(pausedPeak == 100 && snapInt(w, "dssVisiblePeakBin") == 300,
          "paused, switch away and back, rewind 3: 3D shows the stream's own rows",
          snapInt(w, "dssVisiblePeakBin"), 300);
    check(Access::dssVisibleRows(w) == 96, "paused switch: 3D surface whole after rewind 3",
          Access::dssVisibleRows(w), 96);
}

// Scrollback turned On while Kiwi is hidden: on return, rewind reaches the
// new rows straight away, as it does for the stream on screen.
void testOnWhileHidden()
{
    SpectrumWidget w;
    prepare(w);
    w.setWfScrollbackEnabled(false);
    inject(w, 600, true);
    w.setKiwiSdrWaterfallActive(false);
    w.setWfScrollbackEnabled(true);
    inject(w, 3, true);
    check(Access::maxOffset(w) == 3, "On while Kiwi is hidden: rewind reaches the 3 new rows",
          Access::maxOffset(w), 3);
}

// The reverse of the enlarge case: a shrink must not make expired rows
// rewindable, before any new row arrives.
void testShrinkAtShortLength()
{
    SpectrumWidget w;
    prepare(w, 0.1f);
    w.setWfScrollbackMinutes(1);
    inject(w, 850, false);
    Access::spaceCaptureTimes(w, 200);   // 5 rows/s: 301 rows in a minute
    inject(w, 1, false);
    const int big = Access::waterfallRows(w);
    w.setSpectrumFrac(0.8f);
    Access::settleResize(w);
    settle();
    const int small = Access::waterfallRows(w);
    const int reachable = Access::maxOffset(w) + small;
    check(small < big && reachable <= 302,
          "shrunk waterfall: rewind stops at the rows inside the minute", reachable, 301);
    w.setSpectrumFrac(0.1f);
    Access::settleResize(w);
    settle();
    check(Access::drawnRows(w) == big, "shrink then grow back: every row drawn",
          Access::drawnRows(w), big);
}

// With Scrollback Off, a smaller window and then the old size again still
// redraws every row: the kept rows follow the tallest the widget has been.
void testOffWidgetShrinkThenGrow()
{
    SpectrumWidget w;
    prepare(w);
    w.setWfScrollbackEnabled(false);
    inject(w, 850, false);
    const int tall = Access::waterfallRows(w);
    w.resize(1000, 200);   // keeps 256 rows: fewer than the waterfall at 720
    Access::settleResize(w);
    settle();
    w.resize(1000, 720);
    Access::settleResize(w);
    settle();
    check(Access::waterfallRows(w) == tall && Access::drawnRows(w) == tall,
          "Off, window shrunk then restored: every row drawn", Access::drawnRows(w), tall);
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile("waterfall-scrollback-widget");
    if (!profile.isValid()) {
        return 1;
    }
    qputenv("AETHER_AUTOMATION", "1");
    QApplication app(argc, argv);
    testKiwiReturnThenOff();
    testKiwiReturnThenRecolor();
    testKiwiOffWhileParked();
    testNativeKiwiNativeThenOff();
    testHiddenRowsSurviveRedraw();
    testShortWaterfall3D();
    testKiwi3DPairedCounts();
    testEnlargeAtShortLength();
    testKiwiReturn3DRewind();
    testOnRewindsOnlyNewRows();
    testPanRoundTrip3D();
    testPausedSwitch3D();
    testOnWhileHidden();
    testShrinkAtShortLength();
    testOffWidgetShrinkThenGrow();
    std::printf("waterfall_scrollback_widget_test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
