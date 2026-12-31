// Opt-in real-widget test of Display > Scrollback (#8077): no sockets, radio
// or MainWindow. Rows come from the automation inject hooks. Turning the
// setting on or off restarts the waterfall; with it off, rows are 16-bit and
// Black Level redraws them; 3D keeps no history in either mode.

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
    // Sum of every pixel's channels: changes when the rows are redrawn darker.
    static qint64 brightness(const SpectrumWidget& w)
    {
        const QImage& image = w.m_waterfall;
        qint64 sum = 0;
        for (int y = 0; y < image.height(); ++y) {
            const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                sum += qRed(line[x]) + qGreen(line[x]) + qBlue(line[x]);
            }
        }
        return sum;
    }
    static int waterfallRows(const SpectrumWidget& w) { return w.m_waterfall.height(); }
    // Rows of the on-screen 16-bit samples holding any captured code.
    static int valueRows(const SpectrumWidget& w)
    {
        const auto& v = w.m_wfVisibleValues;
        int rows = 0;
        for (int y = 0; y < v.height; ++y) {
            const quint16* row = v.primary.constData() + static_cast<qsizetype>(y) * v.width;
            rows += std::any_of(row, row + v.width, [](quint16 c) { return c != 0; });
        }
        return rows;
    }
    // Rows drawn in the parked Kiwi stream's picture, while Flex is on screen.
    static int parkedKiwiDrawn(SpectrumWidget& w)
    {
        const QImage& image = w.activeKiwiWaterfallState().waterfall;
        const QRgb floor = w.waterfallFloorRgb();
        int drawn = 0;
        for (int y = 0; y < image.height(); ++y) {
            const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            drawn += std::any_of(line, line + image.width(), [floor](QRgb p) {
                return (p & 0xffffffu) != (floor & 0xffffffu);
            });
        }
        return drawn;
    }
    static int historyRows(const SpectrumWidget& w) { return w.m_wfHistoryRowCount; }
    static bool historyIsValues(const SpectrumWidget& w)
    {
        return w.m_waterfallHistory.format() == WaterfallHistoryBuffer::Format::Value16;
    }
    static int maxOffset(const SpectrumWidget& w) { return w.maxWaterfallHistoryOffsetRows(); }
    static bool hasLiveBadge(const SpectrumWidget& w)
    {
        return !w.waterfallLiveButtonRect(QRect(0, 300, w.width(), 400)).isEmpty();
    }
    static int dssVisibleRows(const SpectrumWidget& w) { return w.m_dss.visibleRowCount(); }
    static int dssHistoryRows(const SpectrumWidget& w) { return w.m_dss.historyRowCount(); }
    // The resize settle timer's work, done now.
    static void settleResize(SpectrumWidget& w) { w.applySettledResizeBuffers(); }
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

void check(bool ok, const char* what, long long got = 0, long long want = 0)
{
    std::printf("[%s] %s (got %lld, want %lld)\n", ok ? " OK " : "FAIL", what, got, want);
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
    w.setWfBlackLevel(50);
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

// Turning Scrollback off or on starts the waterfall over, in the new format.
void testToggleRestarts()
{
    SpectrumWidget w;
    prepare(w);
    inject(w, 600, false);
    w.setWfScrollbackEnabled(false);
    check(Access::drawnRows(w) == 0 && Access::historyRows(w) == 0,
          "Off restarts the waterfall", Access::drawnRows(w), 0);
    check(Access::historyIsValues(w), "Off keeps 16-bit rows", Access::historyIsValues(w), 1);
    check(!Access::hasLiveBadge(w), "Off hides the LIVE badge", Access::hasLiveBadge(w), 0);
    inject(w, 10, false);
    check(Access::drawnRows(w) == 10, "Off draws the new rows", Access::drawnRows(w), 10);
    w.setWfScrollbackEnabled(true);
    check(Access::drawnRows(w) == 0 && !Access::historyIsValues(w),
          "On restarts the waterfall in 8-bit", Access::drawnRows(w), 0);
    check(Access::hasLiveBadge(w), "On shows the LIVE badge", Access::hasLiveBadge(w), 1);
}

// A parked stream starts over too, so it never returns in the old format.
void testToggleRestartsParked()
{
    SpectrumWidget w;
    prepare(w);
    inject(w, 300, true);
    w.setKiwiSdrWaterfallActive(false);
    const int parkedBefore = Access::parkedKiwiDrawn(w);
    w.setWfScrollbackEnabled(false);
    check(parkedBefore > 100 && Access::parkedKiwiDrawn(w) == 0,
          "Off clears the parked Kiwi picture too", Access::parkedKiwiDrawn(w), 0);
    w.setKiwiSdrWaterfallActive(true);
    check(Access::drawnRows(w) == 0, "Kiwi parked across Off returns empty",
          Access::drawnRows(w), 0);
    inject(w, 5, true);
    check(Access::drawnRows(w) == 5 && Access::historyIsValues(w) && Access::valueRows(w) == 5,
          "Kiwi rows after the return are 16-bit, on screen and in the samples",
          Access::valueRows(w), 5);
}

// With Scrollback off, Black Level redraws the rows already on screen.
void testOffBlackLevelRedraws()
{
    SpectrumWidget w;
    prepare(w);
    w.setWfScrollbackEnabled(false);
    inject(w, 300, false);
    const int drawn = Access::drawnRows(w);
    const qint64 before = Access::brightness(w);
    w.setWfBlackLevel(90);
    settle();
    check(Access::brightness(w) != before && Access::drawnRows(w) >= drawn - 1,
          "Off: Black Level redraws the rows on screen", Access::drawnRows(w), drawn);
    check(Access::maxOffset(w) == 0, "Off: no rewind", Access::maxOffset(w), 0);
}

// With Scrollback on, rows already on screen keep their color, as before.
void testOnBlackLevelKeepsRows()
{
    SpectrumWidget w;
    prepare(w);
    inject(w, 300, false);
    const qint64 before = Access::brightness(w);
    w.setWfBlackLevel(90);
    settle();
    check(Access::brightness(w) == before, "On: Black Level leaves the rows on screen",
          Access::brightness(w), before);
}

// The length slider trims old rows, but never below what redraws the widget.
void testLengthTrimAndEnlarge()
{
    SpectrumWidget w;
    prepare(w, 0.8f);
    w.setWfScrollbackMinutes(1);
    inject(w, 1500, false);
    Access::spaceCaptureTimes(w, 200);   // 5 rows/s: 301 rows in a minute
    inject(w, 1, false);
    const int kept = Access::historyRows(w);
    check(kept < 1501 && kept >= 301, "1-minute length trims old rows", kept, 768);
    const int reachable = Access::maxOffset(w) + Access::waterfallRows(w);
    check(reachable <= 302, "1-minute length: rewind stops at the rows inside the minute",
          reachable, 301);
    w.setSpectrumFrac(0.1f);
    Access::settleResize(w);
    settle();
    check(Access::drawnRows(w) == Access::waterfallRows(w),
          "enlarged waterfall draws every row", Access::drawnRows(w), Access::waterfallRows(w));
}

// With Scrollback off, a smaller window and then the old size again still
// redraws every row: the kept rows follow the tallest the widget has been.
void testOffWidgetShrinkThenGrow()
{
    SpectrumWidget w;
    prepare(w);
    w.setWfScrollbackEnabled(false);
    inject(w, 850, false);
    const int tall = Access::waterfallRows(w);
    w.resize(1000, 200);   // 256 rows would be enough at this size
    Access::settleResize(w);
    settle();
    inject(w, 1, false);   // trims to the rows kept
    w.resize(1000, 720);
    Access::settleResize(w);
    settle();
    check(Access::drawnRows(w) == tall, "Off, window shrunk then restored: every row drawn",
          Access::drawnRows(w), tall);
}

// Scrollback Off saved for a pan is applied when the next widget loads it.
void testStartupWithOffSaved()
{
    {
        SpectrumWidget w;
        prepare(w);
        w.setWfScrollbackEnabled(false);
    }
    SpectrumWidget w;
    w.resize(1000, 720);
    w.show();
    settle();
    inject(w, 5, false);
    check(!w.wfScrollbackEnabled() && Access::historyIsValues(w) && Access::maxOffset(w) == 0,
          "Off saved: the next widget starts with 16-bit rows and no rewind",
          Access::historyIsValues(w), 1);
}

int snapInt(const SpectrumWidget& w, const char* key)
{
    return w.automationDssSnapshot().value(QString::fromLatin1(key)).toInt();
}

double snapDouble(const SpectrumWidget& w, const char* key)
{
    return w.automationDssSnapshot().value(QString::fromLatin1(key)).toDouble();
}

// While the waterfall is rewound, the 3D surface keeps showing new rows.
void test3DLiveWhileRewound()
{
    SpectrumWidget w;
    prepare(w);
    w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode3D));
    w.automationDssInjectRows(600, 100, 0, false);
    w.automationDssSetScrollback(false, 50);
    w.automationDssInjectRows(3, 420, 0, false);
    const int pausedPeak = snapInt(w, "dssVisiblePeakBin");
    w.automationDssSetScrollback(true, 0);
    check(pausedPeak == 420 && snapInt(w, "dssVisiblePeakBin") == 420,
          "3D while rewound: the surface shows the new rows", pausedPeak, 420);
}

// Measured, not asserted against main: with no 3D history, a pan away and
// back cannot refill bins that went off screen.
void test3DPanRoundTrip()
{
    SpectrumWidget w;
    prepare(w);
    w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode3D));
    w.setFrequencyRangeImmediate(14.1000, 0.008);
    settle();
    w.automationDssReset(false);
    w.automationDssInjectRows(650, 300, 0, false);
    const int rowsBefore = snapInt(w, "dssVisibleNonFlatRows");
    w.setFrequencyRangeImmediate(14.1084, 0.008);
    settle();
    w.setFrequencyRangeImmediate(14.1000, 0.008);
    settle();
    std::printf("MEASURE 3D pan round trip: %d of %d traces with the signal, peak %.0f dBm\n",
                snapInt(w, "dssVisibleNonFlatRows"), rowsBefore,
                snapDouble(w, "dssVisiblePeakDbm"));
    w.automationDssReset(false);
    w.automationDssInjectRows(650, 300, 0, false);
    w.setFrequencyRangeImmediate(14.1000, 0.032);
    settle();
    w.setFrequencyRangeImmediate(14.1000, 0.008);
    settle();
    std::printf("MEASURE 3D zoom out x4 and back: %d traces with the signal, peak %.0f dBm\n",
                snapInt(w, "dssVisibleNonFlatRows"), snapDouble(w, "dssVisiblePeakDbm"));
}

// 3D keeps no history: rewinding moves only the waterfall.
void test3DKeepsNoHistory()
{
    for (const bool on : {true, false}) {
        SpectrumWidget w;
        prepare(w);
        w.setSpectrumRenderMode(static_cast<int>(SpectrumRenderMode::Mode3D));
        w.setWfScrollbackEnabled(on);
        inject(w, 600, false);
        check(Access::dssHistoryRows(w) == 0, on ? "3D, On: no 3D history" : "3D, Off: no 3D history",
              Access::dssHistoryRows(w), 0);
        if (on) {
            w.automationDssSetScrollback(false, 50);
            check(Access::dssVisibleRows(w) == 96, "3D rewind: the surface stays live",
                  Access::dssVisibleRows(w), 96);
            w.automationDssSetScrollback(true, 0);
            check(Access::dssVisibleRows(w) == 96, "3D back at Live: surface whole",
                  Access::dssVisibleRows(w), 96);
        }
    }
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
    testToggleRestarts();
    testToggleRestartsParked();
    testOffBlackLevelRedraws();
    testOnBlackLevelKeepsRows();
    testLengthTrimAndEnlarge();
    testOffWidgetShrinkThenGrow();
    test3DKeepsNoHistory();
    test3DLiveWhileRewound();
    test3DPanRoundTrip();
    testStartupWithOffSaved();
    std::printf("waterfall_scrollback_widget_test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
