// The unified 52 px title bar: geometry, radio tabs, and the accessibility
// contract the design leans on.
//
// WHY THESE ASSERTIONS AND NOT OTHERS
// -----------------------------------
// Three of these pin down defects that actually shipped during development and
// were invisible to every other check:
//
//   * BAR HEIGHT / OFFSET.  The bar replaced a 32 px strip whose background
//     token was identical to the window backdrop, which hid a 32 px band of
//     reserved-but-empty space above it for as long as the two matched.  Give
//     the bar its own colour and the band becomes a dead row next to the window
//     controls.  `offsetInWindow` is asserted at 0 because that band is exactly
//     what a regression would restore.
//
//   * STATUS IS NOT COLOUR-ONLY.  WCAG 1.4.1, and this project's audience,
//     forbid encoding state in a dot's colour alone.  The tab's rendered second
//     line and its accessible name both have to name the state in words.  A
//     screenshot review passes happily without them, so the guard lives here.
//
//   * UNICODE ENCODING.  The status line's U+00B7 and the discovery popover's
//     U+2026 must be Unicode escapes or source characters inside QStringLiteral.
//     Raw UTF-8 bytes land as mojibake, look like a font problem, and are only
//     visible if something compares the actual string.
//
// Runs headless (offscreen); asserts on widget state.  The one pixel check is
// the bar's own fill: a stylesheet rule that never matches (the bar shipped that
// way — `TitleBar {}` cannot select a namespaced class) is invisible to every
// state assertion, so only the rendered bar can catch it.

#include "gui/RadioTabBar.h"
#include "gui/ExperimentalRadioSupport.h"
#include "gui/TitleBar.h"
#include "gui/WindowCaptionButtons.h"
#include "gui/WindowChrome.h"
#include "core/ThemeManager.h"

#include <QTimer>
#include <QAbstractButton>
#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QAction>
#include <QMouseEvent>
#include <QMenuBar>
#include <QOperatingSystemVersion>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSize>
#include <QSlider>
#include <QTest>
#include <QWheelEvent>

#include <cstdio>

using namespace AetherSDR;

static int g_failures = 0;

static void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

static void checkEqual(int got, int want, const char* what)
{
    if (got != want) {
        std::fprintf(stderr, "FAIL: %s (got %d, want %d)\n", what, got, want);
        ++g_failures;
    }
}

static int paintedPixelCount(const QImage& image)
{
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(line[x]) > 0) {
                ++count;
            }
        }
    }
    return count;
}

static RadioTab* tabWithId(TitleBar& bar, const QString& id)
{
    const auto tabs = bar.findChildren<RadioTab*>();
    for (RadioTab* t : tabs) {
        if (t->entry().id == id) {
            return t;
        }
    }
    return nullptr;
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    // Standalone widget tests bypass main.cpp's bundled-font registration.
    // Without Inter, Windows offscreen resolves no font and measures text about
    // twice too wide, so the radio-strip fit check fails there (#6880).
    for (const char* font : {":/fonts/Inter-Regular.ttf", ":/fonts/Inter-Bold.ttf"}) {
        if (QFontDatabase::addApplicationFont(QString::fromLatin1(font)) < 0) {
            std::fprintf(stderr, "Could not load bundled test font: %s\n", font);
            return 1;
        }
    }
    check(QFontMetrics(QApplication::font()).inFontUcs4(U'A'),
          "the default font has real glyphs once Inter is registered");

    QWidget host;
    // MainWindow carries a window-wide `QWidget { background-color }` rule,
    // which styles every plain QWidget container inside the bar.  Mirror it so
    // the bar is tested under the cascade it actually ships in.
    host.setStyleSheet(QStringLiteral("QWidget { background-color: %1; }")
        .arg(ThemeManager::instance().color(QStringLiteral("color.background.app")).name()));
    // ── Window-chrome policy per platform (pure; runs on any host) ─────────
    {
        const Qt::WindowFlags base = Qt::Window;
        const QString win = QStringLiteral("windows");
        const Qt::WindowFlags winOn = WindowChrome::chromeFlags(base, true, win);
        check(winOn.testFlag(Qt::ExpandedClientAreaHint) && winOn.testFlag(Qt::CustomizeWindowHint),
              "Windows frameless uses Qt's expanded client area");
        check(!winOn.testFlag(Qt::WindowTitleHint) && !winOn.testFlag(Qt::WindowMinimizeButtonHint)
                  && !winOn.testFlag(Qt::WindowMaximizeButtonHint)
                  && !winOn.testFlag(Qt::WindowCloseButtonHint),
              "Windows frameless drops the hints that make Qt draw its own title and buttons");
        check(!WindowChrome::usesNativeCaption(winOn, win),
              "Windows frameless shows the bar's own caption buttons");
        const Qt::WindowFlags winOff = WindowChrome::chromeFlags(winOn, false, win);
        check(!winOff.testFlag(Qt::ExpandedClientAreaHint) && !winOff.testFlag(Qt::CustomizeWindowHint)
                  && winOff.testFlag(Qt::WindowTitleHint) && winOff.testFlag(Qt::WindowCloseButtonHint),
              "turning frameless off on Windows restores the system title and buttons");
        check(WindowChrome::usesNativeCaption(winOff, win),
              "Windows system decorations hide the bar's caption buttons");
        check(WindowChrome::claimsWholeWindowAsClient(winOn),
              "Windows frameless paints through the resize band");
        check(!WindowChrome::claimsWholeWindowAsClient(winOff),
              "turning frameless off leaves native client sizing to Windows");
        using OSV = QOperatingSystemVersion;
        check(!WindowChrome::reservesClientInsets(winOn, OSV(OSV::Windows, 10, 0, 19045)),
              "Windows 10 frameless reserves no client insets");
        check(WindowChrome::reservesClientInsets(winOn, OSV(OSV::Windows, 10, 0, 22000)),
              "Windows 11's first build reserves the client insets");
        check(!WindowChrome::reservesClientInsets(winOff, OSV(OSV::Windows, 10, 0, 22000)),
              "turning frameless off reserves no client insets on Windows 11");
        const Qt::WindowFlags macOn = WindowChrome::chromeFlags(base, true, QStringLiteral("cocoa"));
        check(WindowChrome::usesNativeCaption(macOn, QStringLiteral("cocoa")),
              "macOS frameless keeps the native traffic lights");
        const Qt::WindowFlags linuxOn = WindowChrome::chromeFlags(base, true, QStringLiteral("wayland"));
        check(linuxOn.testFlag(Qt::FramelessWindowHint)
                  && !WindowChrome::usesNativeCaption(linuxOn, QStringLiteral("wayland")),
              "Linux frameless draws the bar's caption buttons");
    }

    {
        // With the whole window as client the frame is zero, so restoring a
        // client rect sets the window to exactly that rect (#6303 over #6266).
        const QRect whole(157, 44, 1115, 348);
        check(WindowChrome::windowRectForClient(QRect(300, 200, 1000, 300), whole, whole)
                  == QRect(300, 200, 1000, 300),
              "a zero frame restores the client rect as the window rect");
    }

    // ── The non-client resize band, which Qt reports as zero (#7077) ──
    {
        // An 8-device-pixel resize band at 100%, measured on Windows 11.
        const QMargins at100 = WindowChrome::nonClientBandInsets(8, 1.0);
        check(at100 == QMargins(8, 0, 8, 8),
              "a 8 px band at dpr 1.0 insets left, right and bottom by 8");
        check(at100.top() == 0,
              "the top is left to the caption's own row");

        // 125% display: a 9 device-px band through dpr 1.25 is 7.2 logical,
        // which must round UP — 7 clips by a fraction, 8 does not.
        check(WindowChrome::nonClientBandInsets(9, 1.25) == QMargins(8, 0, 8, 8),
              "a fractional band rounds up rather than clipping by a sliver");

        // The measured dpr on a 100%-scaled display here was 1.0625, not 1.0,
        // so a hardcoded logical constant lands wrong even at 100%.
        check(WindowChrome::nonClientBandInsets(8, 1.0625) == QMargins(8, 0, 8, 8),
              "a non-unit dpr at nominal 100% still yields a whole-pixel inset");

        // Degenerate inputs must not produce a negative or junk margin: a
        // zero band means there is nothing to reserve.
        check(WindowChrome::nonClientBandInsets(0, 1.0) == QMargins(),
              "no band means no inset");
        check(WindowChrome::nonClientBandInsets(-4, 1.0) == QMargins(),
              "a negative band is refused rather than inverted");
        check(WindowChrome::nonClientBandInsets(8, 0.0) == QMargins(),
              "a zero dpr is refused rather than dividing by zero");
    }

    {
        check(WindowChrome::maximizedClientInsets({3077, 1680}, {3840, 2100}, 1.25)
                  == QMargins(0, 0, 5, 0), "125% maximized rail fits the native client");
        check(WindowChrome::maximizedClientInsets({2567, 1392}, {3840, 2088}, 1.5)
                  == QMargins(0, 0, 7, 0), "150% maximized rail fits the native client");
        check(WindowChrome::maximizedClientInsets({1200, 800}, {1500, 999}, 1.25)
                  == QMargins(0, 0, 0, 1), "fractional bottom edge stays inside the client");
        check(WindowChrome::maximizedClientInsets({1000, 800}, {1600, 1200}, 1.5).isNull(),
              "a layout inside the client needs no inset");
    }

    // ── The frameless size grip, which sits inside that band ──
    {
        // The grip is pinned to the bottom-right corner. Under the inset the
        // corner it belongs in is the contents rect's, not the window's, or it
        // is drawn over the empty strip the inset just reserved.
        const QSize window(1200, 800);
        const QMargins band(8, 0, 8, 8);

        const QPoint inset = WindowChrome::sizeGripOrigin(window, 16, band);
        check(inset == QPoint(1200 - 8 - 16 - 1, 800 - 8 - 16 - 1),
              "the grip clears the band on the right and bottom");
        check(inset.x() + 16 + 1 + band.right() == window.width(),
              "the grip's right edge lands on the contents rect, not the window");

        // With no inset the grip sits at the window corner.
        check(WindowChrome::sizeGripOrigin(window, 16, QMargins())
                  == QPoint(1200 - 16 - 1, 800 - 16 - 1),
              "with no band the grip is in the window corner, as on main");

        // The left and top margins are irrelevant to a bottom-right anchor;
        // only a mistake would let them move it.
        check(WindowChrome::sizeGripOrigin(window, 16, QMargins(40, 40, 8, 8))
                  == inset,
              "the left and top insets do not move a bottom-right grip");
    }

    // ── The main window's own WM_NCHITTEST under the expanded frame (#6272) ──
    {
        using Hit = WindowChrome::FrameHit;
        // A 1000x600 window at (100,50), 8 px resize band (96 dpi on Windows 10).
        const QRect win(100, 50, 1000, 600);
        const int band = 8;
        // Where the title bar's controls, menus and the panadapter sit: client,
        // so Windows delivers the click to the app untouched.
        check(WindowChrome::expandedFrameHit(QPoint(120, 70), win, band, band) == Hit::Client,
              "the hamburger's corner of the title bar is client area");
        check(WindowChrome::expandedFrameHit(QPoint(600, 350), win, band, band) == Hit::Client,
              "the middle of the window is client area");
        check(WindowChrome::expandedFrameHit(QPoint(108, 350), win, band, band) == Hit::Client,
              "the first pixel past the band is client area");
        // The band resizes from every edge and corner.
        check(WindowChrome::expandedFrameHit(QPoint(100, 350), win, band, band) == Hit::Left
                  && WindowChrome::expandedFrameHit(QPoint(107, 350), win, band, band) == Hit::Left,
              "the left band is 8 px wide");
        check(WindowChrome::expandedFrameHit(QPoint(1099, 350), win, band, band) == Hit::Right,
              "the right edge resizes");
        check(WindowChrome::expandedFrameHit(QPoint(600, 50), win, band, band) == Hit::Top,
              "the top edge resizes");
        check(WindowChrome::expandedFrameHit(QPoint(600, 649), win, band, band) == Hit::Bottom,
              "the bottom edge resizes");
        check(WindowChrome::expandedFrameHit(QPoint(101, 51), win, band, band) == Hit::TopLeft
                  && WindowChrome::expandedFrameHit(QPoint(1098, 51), win, band, band) == Hit::TopRight
                  && WindowChrome::expandedFrameHit(QPoint(101, 648), win, band, band) == Hit::BottomLeft
                  && WindowChrome::expandedFrameHit(QPoint(1098, 648), win, band, band) == Hit::BottomRight,
              "the corners resize diagonally");
        // Maximized or fullscreen: no band, all client.
        check(WindowChrome::expandedFrameHit(QPoint(100, 50), win, 0, 0) == Hit::Client,
              "no resize band while maximized");
        check(WindowChrome::expandedFrameHit(QPoint(20, 20), win, band, band) == Hit::Client,
              "a point outside the window is not an edge");
        // Horizontal and vertical bands are separate metrics (SM_CX/SM_CYSIZEFRAME).
        check(WindowChrome::expandedFrameHit(QPoint(105, 350), win, 8, 4) == Hit::Left
                  && WindowChrome::expandedFrameHit(QPoint(600, 53), win, 8, 4) == Hit::Top
                  && WindowChrome::expandedFrameHit(QPoint(600, 55), win, 8, 4) == Hit::Client,
              "the left/right band and the top/bottom band follow their own widths");
    }

    // ── The title bar answers as the caption so Windows offers Snap (#6825) ──
    {
        using Hit = WindowChrome::FrameHit;
        const QRect win(100, 50, 1000, 600);
        const int band = 8;
        const int caption = 52;

        // Without a caption height nothing changes: every existing caller
        // (and every window that is not the main window) keeps the old answer.
        check(WindowChrome::expandedFrameHit(QPoint(600, 70), win, band, band) == Hit::Client,
              "the title bar is client area when no caption height is given");

        // The bar's background drags the window, which is what Windows needs
        // before it offers drag-to-edge Snap and the Snap Assist picker.
        check(WindowChrome::expandedFrameHit(QPoint(600, 70), win, band, band, caption)
                  == Hit::Caption,
              "the title bar's background is the caption");
        check(WindowChrome::expandedFrameHit(QPoint(600, 101), win, band, band, caption)
                  == Hit::Caption,
              "the last pixel of the caption strip still drags");
        check(WindowChrome::expandedFrameHit(QPoint(600, 102), win, band, band, caption)
                  == Hit::Client,
              "the first pixel below the caption is client area");

        // The resize band wins over the caption, or the top edge and the top
        // corners would stop resizing the moment the caption was introduced.
        check(WindowChrome::expandedFrameHit(QPoint(600, 50), win, band, band, caption) == Hit::Top,
              "the top resize band still wins over the caption");
        check(WindowChrome::expandedFrameHit(QPoint(101, 51), win, band, band, caption)
                  == Hit::TopLeft
                  && WindowChrome::expandedFrameHit(QPoint(1098, 51), win, band, band, caption)
                      == Hit::TopRight,
              "the top corners still resize under the caption");
        check(WindowChrome::expandedFrameHit(QPoint(101, 70), win, band, band, caption)
                  == Hit::Left,
              "the side band still resizes alongside the caption");

        // Maximized: no resize band, but the caption must still answer or the
        // window cannot be dragged back down off the top of the screen.
        check(WindowChrome::expandedFrameHit(QPoint(600, 70), win, 0, 0, caption) == Hit::Caption,
              "the caption answers while maximized, so the window can be dragged free");
        check(WindowChrome::expandedFrameHit(QPoint(600, 350), win, 0, 0, caption) == Hit::Client,
              "the body is still client area while maximized");

        // A point outside the window is never the caption.
        check(WindowChrome::expandedFrameHit(QPoint(20, 20), win, band, band, caption)
                  == Hit::Client,
              "a point outside the window is not the caption");
    }

    // ── WM_NCHITTEST answers for the point it carries, not the cursor (#6825) ──
    {
        // The message's coordinate is physical; isSystemMoveAreaAt() needs Qt's
        // logical global space. The conversion anchors on the CLIENT origin,
        // because GetWindowRect carries the invisible DWM resize border that
        // Qt's frame geometry does not.
        //
        // Real Windows 11 geometry measured on this PR, 100% scale: a window
        // rect of x=253 w=1414 around a client at x=259 w=1401 — 6 px of
        // border on the left. The widget origin is the same corner as Qt sees
        // it, so these two describe the same area and cannot skew.
        const QPoint clientOrigin(259, 300);
        const QPoint widgetOrigin(259, 300);

        check(WindowChrome::logicalScreenPoint(clientOrigin, clientOrigin, widgetOrigin, 1.0)
                  == widgetOrigin,
              "the client origin maps to the widget origin");

        // The regression this replaces: scaling GetWindowRect onto Qt's frame
        // geometry shifted every point by the border inset, so a press on the
        // right of the ☰ glyph answered HTCAPTION and started a window move.
        // Anchored on the client, a point 36 px into the client stays 36 px in.
        check(WindowChrome::logicalScreenPoint(QPoint(259 + 36, 326), clientOrigin,
                                               widgetOrigin, 1.0)
                  == QPoint(259 + 36, 326),
              "a point inside the client keeps its offset, with no border skew");

        // The window rect's own left edge is 6 px outside the client, and must
        // map to a negative offset rather than to the widget origin.
        check(WindowChrome::logicalScreenPoint(QPoint(253, 300), clientOrigin, widgetOrigin, 1.0)
                  == QPoint(253, 300),
              "a point in the resize border maps outside the widget, not onto its origin");

        // DPR 2: offsets halve, and the origin still anchors the result.
        const QPoint hiClient(400, 200);
        const QPoint hiWidget(200, 100);
        check(WindowChrome::logicalScreenPoint(QPoint(400, 200), hiClient, hiWidget, 2.0)
                  == hiWidget,
              "at DPR 2 the client origin still maps to the widget origin");
        check(WindowChrome::logicalScreenPoint(QPoint(600, 400), hiClient, hiWidget, 2.0)
                  == QPoint(300, 200),
              "a point at DPR 2 halves its offset from the client origin");

        // A fractional ratio (150% scaling) must not drift.
        const QPoint p150 = WindowChrome::logicalScreenPoint(QPoint(400 + 150, 200),
                                                             hiClient, hiWidget, 1.5);
        check(p150.x() == 300 && p150.y() == 100,
              "a non-integer scale divides the offset without drifting");

        // A zero or negative ratio must not divide by zero.
        check(WindowChrome::logicalScreenPoint(QPoint(7, 9), clientOrigin, widgetOrigin, 0.0)
                  == QPoint(7, 9),
              "a zero device pixel ratio returns the point unchanged");

        // The whole point of the conversion: two different physical points in
        // the same message stream map to two different logical points, so the
        // caption test can distinguish them while the cursor sits elsewhere.
        const QPoint a = WindowChrome::logicalScreenPoint(QPoint(400, 160), clientOrigin,
                                                          widgetOrigin, 1.0);
        const QPoint b = WindowChrome::logicalScreenPoint(QPoint(1800, 160), clientOrigin,
                                                          widgetOrigin, 1.0);
        check(a != b && a.y() == b.y(),
              "two queried points stay distinct after conversion");

        // ── The gate itself, not just the conversion ───────────────────────
        // Real Windows 11 maximized geometry: the window rect starts 6 px
        // above and left of the client and overhangs the screen.
        const int windowTop = 294;              // GetWindowRect top
        const QPoint maxClient(259, 300);       // client origin, 6 px inside
        const QPoint maxWidget(259, 300);
        const int barHeight = 52;

        // Which point the gate asks about: record it, so a revert to the live
        // cursor (or to the window rect) is visible as a different answer.
        QPoint asked(-1, -1);
        auto recording = [&asked](const QPoint& p) {
            asked = p;
            return true;
        };
        const int h = WindowChrome::captionHeightForHitTest(
            QPoint(259 + 36, 326), windowTop, maxClient, maxWidget, barHeight, 1.0, recording);
        check(asked == QPoint(259 + 36, 326),
              "the gate asks about the message's own point, client-anchored");
        checkEqual(h, (300 - 294) + 52,
                   "the caption spans the frame inset plus the bar, measured from the client top");

        // A point the move-area test rejects yields no caption at all.
        auto never = [](const QPoint&) { return false; };
        checkEqual(WindowChrome::captionHeightForHitTest(QPoint(300, 326), windowTop, maxClient,
                                                         maxWidget, barHeight, 1.0, never),
                   0, "a point outside the move area gives no caption");

        // No bar (or a hidden one) must never produce a caption, and must not
        // consult the move-area test at all.
        bool consulted = false;
        auto noting = [&consulted](const QPoint&) {
            consulted = true;
            return true;
        };
        checkEqual(WindowChrome::captionHeightForHitTest(QPoint(300, 326), windowTop, maxClient,
                                                         maxWidget, 0, 1.0, noting),
                   0, "a hidden title bar gives no caption");
        check(!consulted, "a hidden title bar does not consult the move-area test");
    }

    // ── A tooltipped drag handle stays client, so its tooltip survives ──────
    // Over a caption Windows sends WM_NCMOUSEMOVE, which Qt delivers as
    // NonClientAreaMouseMove; that never starts the tooltip timer. Measured on
    // Windows 11: every HTCAPTION point suppressed its tooltip, every HTCLIENT
    // point showed it. So isCaptionMoveAreaAt() excludes the drag handles that
    // carry one, while isSystemMoveAreaAt() — the bar's own drag, shared with
    // Linux — still accepts them. (#6830 review)
    {
        QWidget tipHost;
        auto* tipBar = new TitleBar(&tipHost);
        tipHost.resize(1400, 200);
        tipHost.show();
        app.processEvents();

        tipBar->setOperatorTransmitting(true);
        app.processEvents();

        auto* timer = tipBar->findChild<QLabel*>(QStringLiteral("txTimerLabel"));
        auto* gutter = tipBar->findChild<QWidget*>(QStringLiteral("titleBarDragGutter"));
        check(timer && gutter, "tooltip probe finds the transmit timer and the drag gutter");
        // Assert visibility rather than folding it into the guard: if the timer
        // ever stops showing while transmitting, these checks must fail loudly
        // instead of quietly not running.
        check(timer && timer->isVisible(), "the transmit timer shows while transmitting");
        if (timer && gutter && timer->isVisible()) {
            check(!timer->toolTip().isEmpty(), "the transmit timer carries a tooltip");
            check(gutter->toolTip().isEmpty(), "the drag gutter carries no tooltip");

            const QPoint onTimer = timer->mapToGlobal(timer->rect().center());
            const QPoint onGutter = gutter->mapToGlobal(gutter->rect().center());

            // Both are drag handles: the bar's own drag accepts either.
            check(tipBar->isSystemMoveAreaAt(onTimer),
                  "the transmit timer is still a drag handle for the bar's own move");
            check(tipBar->isSystemMoveAreaAt(onGutter),
                  "the drag gutter is a drag handle");

            // Only the tooltip-free one may answer HTCAPTION.
            check(!tipBar->isCaptionMoveAreaAt(onTimer),
                  "a tooltipped drag handle does not become the caption, so its tooltip shows");
            check(tipBar->isCaptionMoveAreaAt(onGutter),
                  "the bare drag gutter still becomes the caption, so Snap works");
        }
        const QPoint origin = tipHost.mapToGlobal(QPoint(0, 0));
        const QRect nativeWindow(origin, tipHost.size());
        const auto checkClientControl = [&](QWidget* control) {
            const QPoint samples[] = {
                QPoint(0, control->height() / 2),
                control->rect().center(),
                QPoint(control->width() - 1, control->height() / 2),
            };
            for (const QPoint& local : samples) {
                const QPoint point = control->mapToGlobal(local);
                check(!tipBar->isCaptionMoveAreaAt(point),
                      "interactive audio controls stay outside the caption move area");
                const int captionHeight = WindowChrome::captionHeightForHitTest(
                    point, nativeWindow.top(), origin, origin, tipBar->height(), 1.0,
                    [tipBar](const QPoint& logical) {
                        return tipBar->isCaptionMoveAreaAt(logical);
                    });
                check(WindowChrome::expandedFrameHit(point, nativeWindow, 8, 8, captionHeight)
                          == WindowChrome::FrameHit::Client,
                      "restored-window audio controls answer client across their width");
                check(WindowChrome::expandedFrameHit(point, nativeWindow, 0, 0, captionHeight)
                          == WindowChrome::FrameHit::Client,
                      "maximized-window audio controls answer client across their width");
            }
        };

        for (const char* name : {"Master volume", "Headphone volume"}) {
            QSlider* slider = nullptr;
            for (QSlider* candidate : tipBar->findChildren<QSlider*>()) {
                if (candidate->accessibleName() == QLatin1String(name)) {
                    slider = candidate;
                }
            }
            check(slider && slider->isVisible(), "caption probe finds each visible volume slider");
            if (slider && slider->isVisible()) {
                const QString tooltip = slider->toolTip();
                slider->setToolTip(QString());
                checkClientControl(slider);
                slider->setToolTip(tooltip);
            }
        }

        auto* pcAudio = tipBar->findChild<QPushButton*>(QStringLiteral("pcAudioBtn"));
        check(pcAudio && pcAudio->isVisible(), "caption probe finds the PC Audio button");
        if (pcAudio && pcAudio->isVisible()) {
            const QString tooltip = pcAudio->toolTip();
            pcAudio->setToolTip(QString());
            checkClientControl(pcAudio);
            pcAudio->setToolTip(tooltip);
        }
        tipBar->setOperatorTransmitting(false);
    }

    // ── Native client-rect save/restore for the Windows expanded frame (#6303) ──
    {
        // Rects measured on Windows 10: the expanded frame keeps an 8 px resize
        // border left, right and bottom, none on top.
        const QRect expandedWindow(157, 44, 1115, 348);
        const QRect expandedClient(165, 44, 1099, 340);
        check(WindowChrome::windowRectForClient(expandedClient, expandedWindow, expandedClient)
                  == expandedWindow,
              "the current client rect maps back to the current window rect");
        check(WindowChrome::windowRectForClient(QRect(300, 200, 1000, 300),
                                                expandedWindow, expandedClient)
                  == QRect(292, 200, 1016, 308),
              "a new client rect keeps the expanded frame's uneven borders");
        // System decorations: 8 px sides and bottom, 31 px caption.
        check(WindowChrome::windowRectForClient(expandedClient, QRect(157, 13, 1115, 379),
                                                QRect(165, 44, 1099, 340))
                  == QRect(157, 13, 1115, 379),
              "the caption height goes above the client rect");
        // Left 3 px, right 11 px: swapping the two sides moves the window.
        check(WindowChrome::windowRectForClient(QRect(100, 100, 500, 300),
                                                QRect(0, 0, 614, 308), QRect(3, 0, 600, 300))
                  == QRect(97, 100, 514, 308),
              "the left and right borders are kept apart");

        const qreal dpr = 0.85;
        const QJsonObject doc = WindowChrome::withNativeClientRect({}, QStringLiteral("main"),
                                                                   expandedClient, dpr);
        // Through the store's compact JSON, as AppSettings round-trips it.
        const QJsonObject stored = QJsonDocument::fromJson(
            QJsonDocument(doc).toJson(QJsonDocument::Compact)).object();
        check(WindowChrome::savedNativeClientRect(stored, QStringLiteral("main"), dpr)
                  == expandedClient,
              "a saved native client rect reads back at the same scale");
        check(!WindowChrome::savedNativeClientRect(stored, QStringLiteral("fullMode"), dpr).isValid(),
              "another window role is not read from this one");
        check(!WindowChrome::savedNativeClientRect(stored, QStringLiteral("main"), 1.0).isValid(),
              "a different scale falls back to Qt's restore");
        check(!WindowChrome::savedNativeClientRect({}, QStringLiteral("main"), dpr).isValid(),
              "nothing saved gives no rect");

        // A custom 110 DPI under a 0.85 UI scale needs more than six digits.
        const qreal oddDpr = 110.0 / 96.0 * 0.85;
        const QJsonObject oddStored = QJsonDocument::fromJson(QJsonDocument(
            WindowChrome::withNativeClientRect({}, QStringLiteral("main"), expandedClient, oddDpr))
            .toJson(QJsonDocument::Compact)).object();
        check(WindowChrome::savedNativeClientRect(oddStored, QStringLiteral("main"), oddDpr)
                  == expandedClient,
              "the scale survives storage at full precision");

        const auto withMain = [&](const QJsonObject& rect) {
            QJsonObject d = doc;
            d.insert(QStringLiteral("main"), rect);
            return WindowChrome::savedNativeClientRect(d, QStringLiteral("main"), dpr);
        };
        const QJsonObject good = doc.value(QStringLiteral("main")).toObject();
        QJsonObject huge = good;
        huge.insert(QStringLiteral("width"), 100000);
        check(!withMain(huge).isValid(), "a width past the Win32 coordinate range gives no rect");
        QJsonObject far = good;
        far.insert(QStringLiteral("x"), -40000);
        check(!withMain(far).isValid(), "a position past the Win32 coordinate range gives no rect");
        QJsonObject text = good;
        text.insert(QStringLiteral("y"), QStringLiteral("44"));
        check(!withMain(text).isValid(), "a malformed value gives no rect");
        QJsonObject fractional = good;
        fractional.insert(QStringLiteral("height"), 340.5);
        check(!withMain(fractional).isValid(), "a fractional pixel gives no rect");
        QJsonObject future = doc;
        future.insert(QStringLiteral("schemaVersion"), 2);
        check(!WindowChrome::savedNativeClientRect(future, QStringLiteral("main"), dpr).isValid(),
              "a document from a newer schema is not read");
        QJsonObject empty = good;
        empty.insert(QStringLiteral("width"), 0);
        check(!withMain(empty).isValid(), "an empty rect gives no rect");
    }

    {
        using Source = WindowChrome::NativeRectSource;
        const auto source = [](Qt::WindowStates state, bool hasResizeFrame) {
            return WindowChrome::nativeRectSource(
                WindowChrome::chromeFlags(Qt::Window, true, QStringLiteral("windows")),
                state, hasResizeFrame);
        };
        check(source(Qt::WindowNoState, true) == Source::Client,
              "a normal window keeps its client rect");
        check(source(Qt::WindowMaximized, true) == Source::NormalPlacement,
              "a maximized window keeps the normal rect it returns to");
        check(source(Qt::WindowFullScreen, true) == Source::Client,
              "a normal window that fills the screen keeps its client rect");
        check(source(Qt::WindowMaximized | Qt::WindowFullScreen, true) == Source::NormalPlacement,
              "a maximized window that fills the screen keeps the normal rect it returns to");
        check(source(Qt::WindowFullScreen, false) == Source::None,
              "a full-screen window has no rect to keep");
        check(source(Qt::WindowMaximized | Qt::WindowFullScreen, false) == Source::None,
              "a window made full screen from maximized has no rect to keep");
        check(source(Qt::WindowMinimized, true) == Source::None
                  && source(Qt::WindowMinimized | Qt::WindowMaximized, true) == Source::None,
              "a minimized window has no rect to keep");
        check(WindowChrome::nativeRectSource(
                  WindowChrome::chromeFlags(Qt::Window, false, QStringLiteral("windows")),
                  Qt::WindowMaximized, true) == Source::None,
              "system decorations leave the geometry to Qt");

        using Restore = WindowChrome::NativeRectRestore;
        const QString role = QStringLiteral("fullMode");
        const auto restoreAfterSave = [&role](Source saved, Source current) {
            const QJsonObject doc = WindowChrome::withNativeClientRect(
                {}, role, QRect(157, 44, 1115, 348), 1.0, saved == Source::NormalPlacement);
            const QJsonObject stored = QJsonDocument::fromJson(
                QJsonDocument(doc).toJson(QJsonDocument::Compact)).object();
            return WindowChrome::nativeRectRestore(
                current, WindowChrome::savedNativeRectIncludesFrame(stored, role));
        };
        check(restoreAfterSave(Source::NormalPlacement, Source::Client) == Restore::WindowRect,
              "a rect saved while maximized returns a normal window by its outer rect");
        check(restoreAfterSave(Source::Client, Source::Client) == Restore::ClientRect,
              "a rect saved from a normal window returns by its client rect");
        check(restoreAfterSave(Source::NormalPlacement, Source::NormalPlacement)
                  == Restore::NormalPlacement,
              "a rect saved while maximized returns to a maximized window's placement");
        check(restoreAfterSave(Source::Client, Source::NormalPlacement) == Restore::None,
              "a client rect is never used as a maximized window's placement");
        check(restoreAfterSave(Source::NormalPlacement, Source::None) == Restore::None,
              "a window with no rect to keep restores none");

        const QRect normal(100, 200, 1364, 742);
        const QRect monitor(-1920, 0, 1920, 1080);
        const QRect leftBar(-1858, 0, 1858, 1080);
        const QRect topBar(-1920, 40, 1920, 1040);
        check(WindowChrome::screenRectFromPlacement(normal, monitor, leftBar)
                  == QRect(162, 200, 1364, 742),
              "a left taskbar shifts the placement right onto the screen");
        check(WindowChrome::screenRectFromPlacement(normal, monitor, topBar)
                  == QRect(100, 240, 1364, 742),
              "a top taskbar shifts the placement down onto the screen");
        for (const QRect& workArea : {monitor, leftBar, topBar}) {
            check(WindowChrome::placementFromScreenRect(
                      WindowChrome::screenRectFromPlacement(normal, monitor, workArea),
                      monitor, workArea) == normal,
                  "a maximized window's normal rect survives a save and restore");
        }
    }

    WindowChrome::configure(&host, true);
    auto* bar = new TitleBar(&host);
    host.resize(1400, 200);
    host.show();
    app.processEvents();
    for (const QString& model : {QStringLiteral("IC-7610"), QStringLiteral("IC-7760"), QStringLiteral("IC-7851")}) {
        QWidget fixtureHost;
        auto* previewBar = new TitleBar(&fixtureHost);
        fixtureHost.resize(1400,100);
        fixtureHost.show();
        app.processEvents();
        const auto descriptor = experimentalRadioDescriptor(QStringLiteral("icom"), model);
        check(descriptor.has_value(), "new dual-receiver Icom retains experimental support classification");
        RadioTabEntry receiver;
        receiver.id = model;
        receiver.name = model;
        receiver.model = model;
        receiver.status = RadioTabStatus::Connected;
        previewBar->setRadioTabs({receiver});
        previewBar->setActiveRadio(model);
        previewBar->setExperimentalRadioFamily(descriptor ? descriptor->displayName : QString{});
        auto* badge = previewBar->findChild<QLabel*>(QStringLiteral("experimentalRadioBadge"));
        check(badge && !badge->isHidden() && badge->text() == QStringLiteral("EXPERIMENTAL")
                  && !badge->accessibleDescription().isEmpty(),
              "IC-7610/7760 shows the accessible EXPERIMENTAL badge in the radio-tab strip");
        const QString screenshotDir = qEnvironmentVariable("AETHER_TEST_SCREENSHOT_DIR");
        if (!screenshotDir.isEmpty()) {
            QDir().mkpath(screenshotDir);
            app.processEvents();
            check(previewBar->grab().save(screenshotDir + QLatin1Char('/') + model.toLower()
                                  + QStringLiteral("-experimental.png")),
                  "offline Icom radio-tab fixture screenshot is saved");
        }
    }

#ifdef Q_OS_MACOS
    QWidget uncreatedHost;
    mac::updateNativeTitleVisibility(&uncreatedHost);
    check(mac::nativeCaptionBounds(&uncreatedHost).isEmpty(), "uncreated window has no native caption bounds");
    check(!uncreatedHost.internalWinId(), "native caption inspection does not create a window");
    if (QGuiApplication::platformName() != QStringLiteral("cocoa")) {
        check(mac::nativeCaptionBounds(&host).isEmpty(), "offscreen window IDs never reach AppKit");
    } else {
        const QRectF controls = mac::nativeCaptionBounds(&host);
        QWidget* mark = bar->findChild<QWidget*>(QStringLiteral("brandMark"));
        check(!controls.isEmpty() && mark, "native caption and brand expose measurable bounds");
        if (!controls.isEmpty() && mark) {
            checkEqual(mark->x() - qCeil(controls.right()), 16, "brand follows native controls with one 16 px gap");
            check(qAbs(controls.center().y() - 26.0) <= 1.0, "native traffic lights center in the 52 px bar");
        }
    }
#endif

    // ── Geometry ────────────────────────────────────────────────────────────
    checkEqual(bar->height(), TitleBar::kUnifiedBarHeight,
               "bar is kUnifiedBarHeight tall");
    checkEqual(TitleBar::kUnifiedBarHeight, 52, "kUnifiedBarHeight is 52");

    const QVariantMap state = bar->barState();
    checkEqual(state.value(QStringLiteral("height")).toInt(), 52,
               "barState reports 52 px");
    checkEqual(state.value(QStringLiteral("offsetInWindow")).toInt(), 0,
               "nothing reserves a strip above the bar");

    // The bar paints its own fill and bottom hairline, opaque, so a tab's
    // heartbeat repaint stops at the bar instead of repainting the window.
    check(bar->testAttribute(Qt::WA_OpaquePaintEvent),
          "bar paints opaquely so child repaints stop at the bar");
    const QString startTheme = ThemeManager::instance().activeTheme();
    for (const QString& theme : {QStringLiteral("AetherSDR 2026"), QStringLiteral("AetherSDR 2027")}) {
        check(ThemeManager::instance().setActiveTheme(theme), "title bar theme loads");
        const QImage painted = bar->grab().toImage();
        const qreal dpr = painted.devicePixelRatio();
        // The bar without its children: what must show through every container.
        QImage alone(painted.size(), QImage::Format_ARGB32_Premultiplied);
        alone.setDevicePixelRatio(dpr);
        alone.fill(Qt::transparent);
        bar->render(&alone, QPoint(), QRegion(), QWidget::DrawWindowBackground);

        const QColor app = ThemeManager::instance().color(bar, QStringLiteral("color.background.app"));
        // Sample inside the bar's 16 px left margin, where no child can sit.
        const QColor fill = painted.pixelColor(4, painted.height() / 2);
        const QColor edge = painted.pixelColor(4, painted.height() - 1);
        check(fill.alpha() == 255, "bar fill is opaque");
        check(fill.rgb() != app.rgb(), "bar fill differs from the window background");
        check(edge.rgb() != fill.rgb(), "bar draws a bottom border distinct from its fill");

        // No container inside the bar may paint its own ground over it.
        for (const char* name : {"titleBarDragGutter", "titleBarAudioCluster", "radioTabScroller"}) {
            QWidget* w = bar->findChild<QWidget*>(QLatin1String(name));
            check(w != nullptr, "bar container exists");
            if (!w || w->width() <= 0) continue;
            const QPoint at = w->mapTo(bar, QPoint(w->width() / 2, 2)) * dpr;
            const QColor seen = painted.pixelColor(at);
            const QColor ground = alone.pixelColor(at);
            if (seen.rgb() != ground.rgb()) {
                std::fprintf(stderr, "  %s: %s paints %s over the bar's %s\n", qPrintable(theme), name,
                             qPrintable(seen.name()), qPrintable(ground.name()));
            }
            check(seen.rgb() == ground.rgb(), "bar containers are transparent over the bar fill");
        }
    }
    ThemeManager::instance().setActiveTheme(startTheme);

    // ── Brand ───────────────────────────────────────────────────────────────
    const QVariantMap brand = state.value(QStringLiteral("brand")).toMap();
    check(brand.value(QStringLiteral("wordmark")).toString()
              == QLatin1String("AetherSDR"),
          "wordmark reads AetherSDR");
    check(brand.value(QStringLiteral("logoLoaded")).toBool(),
          "brand logo resource resolves (qrc alias :/images/logo-96.png)");

    // ── Audio cluster ───────────────────────────────────────────────────────
    // 64 px is the design's slider width; the app-wide default is wider, so a
    // stylesheet regression that dropped the per-bar metrics would show here.
    const QVariantMap audio = state.value(QStringLiteral("audio")).toMap();
    checkEqual(audio.value(QStringLiteral("sliderWidth")).toInt(), 64,
               "audio-cluster sliders are 64 px wide");

    // ── Window controls ─────────────────────────────────────────────────────
    WindowCaptionButtons* caption = bar->captionButtons();
    check(caption != nullptr, "the bar owns caption controls");
    if (caption) {
        const QVariantMap chrome = caption->state();
        for (const char* role : {"close", "minimize", "maximize"}) {
            const QVariantMap b = chrome.value(QLatin1String(role)).toMap();
            check(!b.value(QStringLiteral("accessibleName")).toString().isEmpty(),
                  "every caption control is screen-reader named");
        }
        const auto buttons = caption->findChildren<CaptionButton*>();
        checkEqual(int(buttons.size()), 3, "three caption controls");
        for (CaptionButton* b : buttons) {
            check(b->focusPolicy() != Qt::NoFocus,
                  "every caption control is keyboard-reachable");
        }
    }

    struct CaptionContract {
        const char* stateName;
        int buttonWidth;
        int buttonHeight;
    };
    const CaptionContract captionContracts[] = {
        {"shared", 36, 36},
    };
    for (const CaptionContract& contract : captionContracts) {
        WindowCaptionButtons controls;
        controls.adjustSize();
        controls.show();
        app.processEvents();
        const QVariantMap controlState = controls.state();
        check(controlState.value(QStringLiteral("style")).toString()
                  == QLatin1String(contract.stateName),
              "caption cluster reports the shared fallback style");
        for (const char* role : {"close", "minimize", "maximize"}) {
            const QVariantMap button = controlState.value(QLatin1String(role)).toMap();
            checkEqual(button.value(QStringLiteral("width")).toInt(),
                       contract.buttonWidth,
                       "caption button width matches its platform contract");
            checkEqual(button.value(QStringLiteral("height")).toInt(),
                       contract.buttonHeight,
                       "caption button height matches its platform contract");
        }
        QImage rendered(controls.size(), QImage::Format_ARGB32_Premultiplied);
        rendered.fill(Qt::transparent);
        controls.render(&rendered);
        check(paintedPixelCount(rendered) > 0,
              "caption cluster paints visible platform controls");
    }

    // Minimal mode hides the dock trio — and the separator that leads it,
    // which once dangled alone at the end of the bar because the member that
    // should have hidden it was never assigned.
    {
        auto visibleSeparators = [bar]() {
            int n = 0;
            for (QFrame* f : bar->findChildren<QFrame*>(QString(), Qt::FindDirectChildrenOnly)) {
                if (f->isVisible() && f->width() == 1) ++n;
            }
            return n;
        };
        check(visibleSeparators() > 0, "dock separator shows in the full bar");
        bar->setMinimalMode(true);
        app.processEvents();
        checkEqual(visibleSeparators(), 0, "minimal mode leaves no dangling separator");
        bar->setMinimalMode(false);
        app.processEvents();
        check(visibleSeparators() > 0, "dock separator returns after minimal mode");
    }

    // ── UPDATE badge ────────────────────────────────────────────────────────
    // Hidden until a version is set; only parsed digits reach its text and the
    // bridge; minimal mode hides it without forgetting the version.
    {
        auto updateState = [bar]() {
            return bar->barState().value(QStringLiteral("update")).toMap();
        };
        auto* badge = bar->findChild<QPushButton*>(QStringLiteral("updateAvailableBadge"));
        check(badge != nullptr, "UPDATE badge exists");
        check(!updateState().value(QStringLiteral("visible")).toBool(), "badge hidden by default");
        bar->setUpdateAvailable(QStringLiteral("26.10.3<b>x"));
        app.processEvents();
        check(updateState().value(QStringLiteral("version")).toString() == QLatin1String("26.10.3"),
              "badge keeps parsed digits only");
        check(updateState().value(QStringLiteral("visible")).toBool(), "badge shows for a version");
        check(badge && !badge->toolTip().contains(QLatin1Char('<')), "tooltip carries no markup");
        check(badge && !badge->accessibleDescription().isEmpty(), "badge states its version to a screen reader");
        bar->setMinimalMode(true);
        app.processEvents();
        check(!updateState().value(QStringLiteral("visible")).toBool(), "minimal mode hides the badge");
        bar->setMinimalMode(false);
        app.processEvents();
        check(updateState().value(QStringLiteral("visible")).toBool(), "badge returns after minimal mode");
        bar->setUpdateAvailable(QString());
        app.processEvents();
        check(!updateState().value(QStringLiteral("visible")).toBool(), "empty version clears the badge");
        // Staged: RESTART TO UPDATE, shown whatever the check says (Check
        // daily off clears the available version, not a staged release).
        bar->setUpdateStaged(QStringLiteral("26.10.3"));
        app.processEvents();
        check(updateState().value(QStringLiteral("staged")).toString() == QLatin1String("26.10.3")
                  && updateState().value(QStringLiteral("visible")).toBool(),
              "a staged release shows the badge");
        check(badge && badge->text() == QLatin1String("RESTART TO UPDATE")
                  && badge->accessibleName() == QLatin1String("AetherSDR update ready to install")
                  && badge->accessibleDescription().contains(QLatin1String("26.10.3")),
              "the staged badge says so, to a screen reader too");
        bar->setUpdateAvailable(QStringLiteral("26.10.3"));
        bar->setUpdateStaged(QString());
        app.processEvents();
        check(badge && badge->text() == QLatin1String("UPDATE") && badge->isVisible(),
              "discarded, the badge is UPDATE again");
        bar->setUpdateAvailable(QString());
    }

    // ── Radio tabs ──────────────────────────────────────────────────────────
    RadioTabEntry connected;
    connected.id = QStringLiteral("SERIAL-1");
    connected.name = QStringLiteral("Hermes-Lite 2");
    connected.transport = QStringLiteral("192.168.1.21");
    connected.status = RadioTabStatus::Connected;
    connected.canRename = true;

    RadioTabEntry inUse;
    inUse.id = QStringLiteral("SERIAL-2");
    inUse.name = QStringLiteral("FLEX-6600");
    inUse.transport = QStringLiteral("SmartLink");
    inUse.status = RadioTabStatus::InUse;

    bar->setRadioTabs({connected, inUse});
    bar->setActiveRadio(connected.id);

    RadioTab* connectedTab = tabWithId(*bar, connected.id);
    RadioTab* inUseTab = tabWithId(*bar, inUse.id);
    check(connectedTab != nullptr && inUseTab != nullptr, "a tab per radio");

    if (connectedTab && inUseTab) {
        check(connectedTab->isChecked(), "the active radio's tab is checked");
        check(!inUseTab->isChecked(), "only the active radio's tab is checked");
        check(connectedTab->focusPolicy() != Qt::NoFocus,
              "radio tabs are keyboard-reachable");

        // Status in words, not just in the dot's colour — and in sentence case
        // (#6280): what the tab renders is prose, so only the first letter is
        // capitalized, even for the two-word state.
        check(connectedTab->accessibleDescription().contains(
                  QLatin1String("Connected")),
              "connected tab spells its state on the rendered status line");
        check(connectedTab->accessibleName().contains(QLatin1String("Connected")),
              "connected tab spells its state in its accessible name");
        check(inUseTab->accessibleDescription().contains(QLatin1String("In use")),
              "in-use tab spells its state on the rendered status line");
        check(!inUseTab->accessibleDescription().contains(QLatin1String("In Use")),
              "only the first letter of a multiword state is capitalized");

        // Line two is the state, not the name again: the name is line one, and
        // repeating it pushed the state off the end of every narrow tab.
        check(!connectedTab->statusLine().contains(connected.name),
              "rendered status line does not repeat the tab's name");
        check(connectedTab->statusLine() == QLatin1String("Connected"),
              "status line with no model or detail is just the state");
        check(connectedTab->accessibleDescription().contains(connected.name),
              "accessible description still carries the name");

        // #6280: the display casing changed, the bridge token did not.  Drivers
        // match on `status`, which docs/automation-bridge.md pins to the
        // lower-case spelling, so the two must be allowed to disagree.
        if (RadioTabBar* strip = bar->radioTabBar()) {
            const QVariantList stateTabs =
                strip->state().value(QStringLiteral("tabs")).toList();
            bool sawConnected = false;
            for (const QVariant& entry : stateTabs) {
                const QVariantMap tab = entry.toMap();
                if (tab.value(QStringLiteral("id")).toString() != connected.id) {
                    continue;
                }
                sawConnected = true;
                check(tab.value(QStringLiteral("status")).toString()
                          == QLatin1String("connected"),
                      "the bridge status token stays lower-case");
                check(tab.value(QStringLiteral("statusLine")).toString()
                          == QLatin1String("Connected"),
                      "the rendered status line is sentence case");
                check(tab.value(QStringLiteral("accessibleName")).toString()
                          == QStringLiteral("Radio %1, Connected").arg(connected.name),
                      "the accessible name uses the display casing");
            }
            check(sawConnected, "the bridge reports the connected tab");
            for (const QVariant& entry : stateTabs) {
                const QVariantMap tab = entry.toMap();
                if (tab.value(QStringLiteral("id")).toString() == inUse.id) {
                    check(tab.value(QStringLiteral("status")).toString()
                              == QLatin1String("in use"),
                          "the two-word bridge token is unchanged");
                }
            }
        }

        // Keep tabs 8 px clear of the bar's edges: Qt's Windows frame keeps a
        // ~8 px top resize border, and a tab there would start a resize.
        app.processEvents();
        const int tabTop = connectedTab->mapTo(bar, QPoint()).y();
        check(tabTop >= 8, "radio tab starts below the top resize border");
        check(tabTop + connectedTab->height() <= TitleBar::kUnifiedBarHeight - 8,
              "radio tab ends above the bar's bottom 8 px");

        // U+00B7, one code unit — not the two that raw UTF-8 bytes would give.
        const QString line = connectedTab->accessibleDescription();
        check(line.contains(QChar(0x00B7)),
              "status line joins with a real MIDDLE DOT");
        check(!line.contains(QChar(0x00C2)),
              "status line is not mojibake (Â from byte-escaped UTF-8)");
    }

    // A nickname hides the hardware, so the model rides on line two.
    {
        RadioTabEntry nick = inUse;
        nick.id = QStringLiteral("SERIAL-NICK");
        nick.name = QStringLiteral("Shack Rig");
        nick.model = QStringLiteral("FLEX-6600");
        RadioTab probe(nick);
        check(probe.statusLine().startsWith(nick.model),
              "nicknamed radio shows its model on the status line");
        check(!probe.statusLine().contains(nick.name),
              "nicknamed radio does not repeat the nickname");
        RadioTabEntry plain = nick;
        plain.name = plain.model;
        RadioTab plainProbe(plain);
        check(!plainProbe.statusLine().contains(plain.model),
              "model is not shown twice when it is the name");
    }

    // The "+" rings for keyboard focus only — it is the window's first
    // focusable widget, so a plain :focus rule lit it on every launch.
    if (QAbstractButton* add = bar->findChild<QAbstractButton*>(QStringLiteral("radioTabAddButton"))) {
        // Delivered directly: an offscreen window is never active, so
        // setFocus() alone would never send these.
        auto focus = [add](QEvent::Type type, Qt::FocusReason reason) {
            QFocusEvent ev(type, reason);
            QApplication::sendEvent(add, &ev);
        };
        focus(QEvent::FocusIn, Qt::ActiveWindowFocusReason);
        check(!add->property("focusVisible").toBool(), "+ shows no ring for initial window focus");
        focus(QEvent::FocusOut, Qt::OtherFocusReason);
        focus(QEvent::FocusIn, Qt::TabFocusReason);
        check(add->property("focusVisible").toBool(), "+ shows its ring for keyboard focus");
        focus(QEvent::FocusOut, Qt::TabFocusReason);
        check(!add->property("focusVisible").toBool(), "+ drops its ring on focus out");
    } else {
        check(false, "+ button exists");
    }

    // Re-pushing an identical list must not rebuild the widgets: discovery
    // re-announces every radio every 5 s, and a rebuild would drop keyboard
    // focus and restart the connected dot's pulse forty times a minute.
    bar->setRadioTabs({connected, inUse});
    check(tabWithId(*bar, connected.id) == connectedTab,
          "an unchanged radio list reuses the existing tab widgets");

    // A status change reuses the widget too, and updates what it announces.
    RadioTabEntry nowAvailable = connected;
    nowAvailable.status = RadioTabStatus::Available;
    bar->setRadioTabs({nowAvailable, inUse});
    check(tabWithId(*bar, connected.id) == connectedTab,
          "a status-only change reuses the tab widget");
    if (connectedTab) {
        check(connectedTab->accessibleName().contains(QLatin1String("Available")),
              "the tab re-announces its new state");
    }

    // ── Tab activation is a request, not a switch (PR #4906 review) ─────────
    // Three defects that a scratch harness caught and nothing in CI did.
    {
        RadioTabBar* strip = bar->radioTabBar();
        bar->setRadioTabs({connected, inUse});
        bar->setActiveRadio(connected.id);
        RadioTab* activeTab = tabWithId(*bar, connected.id);
        RadioTab* otherTab = tabWithId(*bar, inUse.id);

        if (activeTab && otherTab && strip) {
            // Clicking the ALREADY-active tab must not leave it unchecked.
            // RadioTab is checkable and in no exclusive group, so QAbstractButton
            // toggles it off on press; setActiveRadio() then early-returns on an
            // unchanged id, so without an explicit re-assert nothing ever
            // re-checks it and the strip stops showing which radio you are on.
            activeTab->click();
            check(activeTab->isChecked(),
                  "re-clicking the active tab leaves it checked");

            // Clicking an INACTIVE tab must not claim it as active: MainWindow
            // opens the picker rather than switching, so an optimistic claim
            // would have the strip (and the bridge's activeId) assert a radio
            // the client never connected to.
            otherTab->click();
            check(strip->activeRadioId() == connected.id,
                  "clicking an inactive tab does not move the active radio");
            check(!otherTab->isChecked(),
                  "clicking an inactive tab does not check it");

            // The link indicator needs a carrier even with nothing connected —
            // "searching" is reported precisely when no radio is active, and
            // that is the state the indicator exists for.
            bar->setActiveRadio(QString());
            strip->setLinkIndicator(QColor("#e0a020"), /*alarm=*/false);
            int carriers = 0;
            for (RadioTab* t : bar->findChildren<RadioTab*>()) {
                if (t->isLinkCarrier()) ++carriers;
            }
            checkEqual(carriers, 1,
                       "exactly one tab carries the link state with no active radio");
        }
        // Put the fixture back for whatever runs after this block.
        bar->setActiveRadio(connected.id);
    }

    {
        RadioTabEntry lab;
        lab.kind = RadioTabEntry::Kind::Workspace;
        lab.id = QStringLiteral("aetherlab");
        lab.name = QStringLiteral("AetherLab");
        lab.detail = QStringLiteral("Antenna Analyzer · USB");
        bar->setRadioTabs({connected, inUse, lab});
        bar->setActiveRadio(connected.id);
        bar->setActiveRadio(lab.id);
        RadioTab* labTab = tabWithId(*bar, lab.id);
        check(labTab && labTab->isChecked(), "workspace can be selected independently of the radio");
        check(labTab && !labTab->isLinkCarrier(), "workspace never carries the radio heartbeat");
        check(tabWithId(*bar, connected.id)->isLinkCarrier(), "radio retains heartbeat while lab is selected");
        check(labTab && labTab->statusLine() == lab.detail, "workspace has its own status description");
        bar->radioTabBar()->setLinkIndicator(QColor(Qt::red), true);
        check(labTab && !labTab->accessibleName().contains(QStringLiteral("Link lost")), "radio loss never labels the analyzer as lost");
        bar->radioTabBar()->setLinkIndicator(QColor(), false);
        bar->setRadioTabs({lab});
        bar->setActiveRadio(lab.id);
        check(!tabWithId(*bar, lab.id)->isLinkCarrier(), "workspace-only strip has no fake radio carrier");
        bar->setRadioTabs({connected, inUse});
        bar->setActiveRadio(connected.id);
    }

    {
        RadioTabEntry a = connected; a.id = "recent-a";
        RadioTabEntry b = inUse; b.id = "recent-b";
        RadioTabEntry c = inUse; c.id = "recent-c";
        RadioTabEntry d = inUse; d.id = "recent-d";
        RadioTabEntry lab; lab.id = "aetherlab"; lab.kind = RadioTabEntry::Kind::Workspace;
        const auto ids = [](const QList<RadioTabEntry>& entries) {
            QStringList result; for (const auto& entry : entries) { result.append(entry.id); } return result;
        };
        check(ids(recentRadioShortcuts({a,b,c,d,lab}, {d.id,c.id}, a.id)) == QStringList{a.id,d.id,lab.id},
            "two recent shortcuts retain the active radio and independent workspace tabs");
        check(ids(recentRadioShortcuts({a,b,c,d}, {d.id,c.id}, {})) == QStringList{c.id,d.id},
            "recent selection retains saved visual order after restart");
        b.canCancel = true;
        check(ids(recentRadioShortcuts({a,b,c,d}, {d.id,c.id}, a.id)) == QStringList{a.id,b.id},
            "a pending target replaces the second shortcut without hiding the active radio");
        b.canCancel = false; d.visibleInTabs = false;
        check(ids(recentRadioShortcuts({a,b,c,d}, {d.id,c.id}, {})) == QStringList{a.id,c.id},
            "hidden recent radios stay in the drawer and another shortcut fills the slot");
    }

    // Reordering works without overflow and preserves widget/connection identity.
    {
        RadioTabBar reorder;
        RadioTabEntry a = connected; a.id = "order-a";
        RadioTabEntry b = inUse; b.id = "order-b";
        RadioTabEntry c = inUse; c.id = "order-c";
        reorder.setRadios({a, b, c});
        reorder.resize(900, 40);
        reorder.show();
        reorder.setActiveRadio(a.id);
        app.processEvents();
        int activations = 0;
        QStringList savedOrder;
        int saves = 0;
        QObject::connect(&reorder, &RadioTabBar::radioActivated, [&activations](const QString&) { ++activations; });
        QObject::connect(&reorder, &RadioTabBar::radioOrderChanged, [&savedOrder, &saves](const QStringList& order) { savedOrder = order; ++saves; });
        RadioTab* first = nullptr;
        RadioTab* last = nullptr;
        for (RadioTab* tab : reorder.findChildren<RadioTab*>()) {
            if (tab->entry().id == a.id) { first = tab; }
            if (tab->entry().id == c.id) { last = tab; }
        }
        const QPointF pressGlobal = first->mapToGlobal(QPointF(first->width() / 2.0, first->height() / 2.0));
        const QPointF endGlobal = last->mapToGlobal(QPointF(last->width() / 2.0 + 20, last->height() / 2.0));
        const auto send = [](RadioTab* tab, QEvent::Type type, QPointF global, Qt::MouseButtons held) {
            QMouseEvent event(type, tab->mapFromGlobal(global), global,
                type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, held, Qt::NoModifier);
            QApplication::sendEvent(tab, &event);
        };
        send(first, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton);
        send(first, QEvent::MouseMove, endGlobal, Qt::LeftButton);
        b.detail = "updated during drag";
        reorder.setRadios({a, b, c});
        send(first, QEvent::MouseButtonRelease, endGlobal, Qt::NoButton);
        check(savedOrder == QStringList{b.id, c.id, a.id} && saves == 1, "dragging past tab centers emits one complete saved order");
        check(activations == 0 && reorder.activeRadioId() == a.id && first->entry().id == a.id,
            "reordering and discovery refresh preserve the active radio and dragged widget");
        const auto visualOrder = [&reorder] {
            QStringList result;
            for (const QVariant& tab : reorder.state().value("tabs").toList()) { result.append(tab.toMap().value("id").toString()); }
            return result;
        };
        check(visualOrder() == savedOrder, "bridge inspection exposes tabs in visual order");
        const QPointF newPress = first->mapToGlobal(QPointF(first->width() / 2.0, first->height() / 2.0));
        send(first, QEvent::MouseButtonPress, newPress, Qt::LeftButton);
        send(first, QEvent::MouseMove, pressGlobal, Qt::LeftButton);
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(first, &escape);
        check(visualOrder() == savedOrder && saves == 1, "Escape cancels a reorder without persisting it");
        QKeyEvent menuKey(QEvent::KeyPress, Qt::Key_F10, Qt::ShiftModifier);
        QApplication::sendEvent(first, &menuKey);
        check(reorder.state().value("contextMenuVisible").toBool() && reorder.activeRadioId() == a.id,
            "Shift+F10 opens the tab menu without switching radios");
        // The tab menu is the keyboard path for the same reorder.
        QAction* left = reorder.findChild<QAction*>(QStringLiteral("radioSwitcher_moveLeft_") + a.id);
        QAction* right = reorder.findChild<QAction*>(QStringLiteral("radioSwitcher_moveRight_") + a.id);
        check(left && right && left->isEnabled() && !right->isEnabled(),
            "the last tab's menu offers Move left but not Move right");
        if (left) { left->trigger(); }
        check(savedOrder == QStringList{b.id, a.id, c.id} && saves == 2 && visualOrder() == savedOrder
                && reorder.activeRadioId() == a.id,
            "Move left swaps with the neighbor and saves the order like a drag");
        if (QMenu* menu = reorder.findChild<QMenu*>()) { menu->close(); }
        check(!reorder.moveRadioTab(b.id, -1) && saves == 2, "the first tab cannot move further left");
    }

    // A tab's menu targets that tab, including with keyboard activation.
    {
        RadioTabBar* tabs = bar->radioTabBar();
        QString requestedId;
        QString requestedAction;
        const auto request = QObject::connect(tabs, &RadioTabBar::radioActionRequested,
            [&requestedId, &requestedAction](const QString& id, const QString& action) {
                requestedId = id; requestedAction = action;
            });
        const QString active = tabs->activeRadioId();
        check(tabs->showRadioContextMenu(inUse.id), "an inactive tab opens its own context menu");
        QMenu* menu = tabs->findChild<QMenu*>(QStringLiteral("radioSwitcherMenu_") + inUse.id);
        QAction* connect = menu ? menu->findChild<QAction*>(QStringLiteral("radioSwitcher_connect_") + inUse.id) : nullptr;
        check(connect && connect->text() == QStringLiteral("Switch to this radio…"), "context connect names the replacement action");
        if (connect) { connect->trigger(); }
        check(requestedId == inUse.id && requestedAction == QStringLiteral("connect"), "context action targets the clicked radio");
        check(tabs->activeRadioId() == active, "opening or invoking a menu cannot optimistically change the active radio");
        if (menu) { menu->close(); }
        QObject::disconnect(request);
        RadioTabEntry pending = inUse;
        pending.canCancel = true;
        pending.canConnect = false;
        pending.status = RadioTabStatus::Connecting;
        tabs->setRadios({connected, pending});
        app.processEvents();
        tabs->showRadioContextMenu(pending.id);
        QMenu* pendingMenu = tabs->findChildren<QMenu*>().last();
        check(pendingMenu && pendingMenu->findChild<QAction*>(QStringLiteral("radioSwitcher_cancel_") + pending.id), "a connecting tab exposes Cancel connection");
        if (pendingMenu) { pendingMenu->close(); }
        tabs->setRadios({connected, inUse});
        app.processEvents();
    }

    // A global accent-menu foreground must not leak onto a canon selection.
    {
        RadioTabBar* tabs = bar->radioTabBar();
        const QString priorSheet = app.styleSheet();
        // Subpixel antialiasing fringes every glyph pixel with color, so an
        // exact-ink pixel count only means something with grayscale text.
        const QFont priorFont = app.font();
        QFont grayscaleFont = priorFont;
        grayscaleFont.setStyleStrategy(QFont::NoSubpixelAntialias);
        app.setFont(grayscaleFont);
        for (const QString& theme : {QStringLiteral("Default Dark"), QStringLiteral("Default Light")}) {
            auto& tm = ThemeManager::instance();
            check(tm.setActiveTheme(theme), "context menu render theme loads");
            app.setStyleSheet(priorSheet + QStringLiteral("QMenu::item:selected { color: %1; }")
                .arg(tm.color(QStringLiteral("color.canon.onAccent")).name()));
            tabs->showRadioContextMenu(inUse.id);
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            QAction* action = menu ? menu->findChild<QAction*>(QStringLiteral("radioSwitcher_connect_") + inUse.id) : nullptr;
            check(menu && action, "the theme render uses the actual radio tab menu");
            if (menu && action) {
                menu->setActiveAction(action);
                app.processEvents();
                const QImage rendered = menu->grab().toImage().convertToFormat(QImage::Format_ARGB32);
                const qreal dpr = rendered.devicePixelRatio();
                const QRect row = menu->actionGeometry(action);
                const QRect pixels(qRound(row.x() * dpr), qRound(row.y() * dpr), qRound(row.width() * dpr), qRound(row.height() * dpr));
                const QColor ink = tm.color(menu, QStringLiteral("color.canon.ink"));
                int inkPixels = 0;
                for (int y = pixels.top(); y <= pixels.bottom() && y < rendered.height(); ++y) {
                    for (int x = pixels.left(); x <= pixels.right() && x < rendered.width(); ++x) {
                        const QColor actual = rendered.pixelColor(x, y);
                        if (qAbs(actual.red() - ink.red()) < 12 && qAbs(actual.green() - ink.green()) < 12
                            && qAbs(actual.blue() - ink.blue()) < 12) { ++inkPixels; }
                    }
                }
                check(inkPixels > 10, "highlighted menu text renders with the theme's canon ink");
                check(!menu->styleSheet().contains(QStringLiteral("{{")), "all menu theme tokens resolve");
                menu->close();
            }
        }
        app.setStyleSheet(priorSheet);
        app.setFont(priorFont);
        ThemeManager::instance().setActiveTheme(QStringLiteral("Default Dark"));
    }

    // The 2027 wave does not wake the GUI thread while the window is minimized.
    {
        const QString before = ThemeManager::instance().activeTheme();
        const auto waveRuns = [bar] {
            for (const QTimer* timer : bar->findChildren<QTimer*>(Qt::FindDirectChildrenOnly)) {
                if (timer->interval() == 50 && timer->isActive()) { return true; }
            }
            return false;
        };
        ThemeManager::instance().setActiveTheme(QStringLiteral("AetherSDR 2027"));
        QWidget* top = bar->window();
        top->showNormal();
        QCoreApplication::processEvents();
        check(waveRuns(), "the title bar wave runs while the window is shown");
        top->showMinimized();
        QCoreApplication::processEvents();
        check(!waveRuns(), "the title bar wave stops while the window is minimized");
        top->showNormal();
        QCoreApplication::processEvents();
        check(waveRuns(), "the title bar wave restarts with the window");
        ThemeManager::instance().setActiveTheme(before);
    }

    // ── Discovered-radios popover ───────────────────────────────────────────
    RadioTabBar* tabs = bar->radioTabBar();
    check(tabs != nullptr, "the bar owns a radio tab strip");
    if (tabs) {
        check(!tabs->isDiscoveryPopoverVisible(), "popover starts closed");
        tabs->setDiscoveredRadios({connected, inUse});
        tabs->showDiscoveryPopover();
        check(tabs->isDiscoveryPopoverVisible(), "the + popover opens");
        const QVariantMap radios = tabs->state();
        checkEqual(radios.value(QStringLiteral("discovered")).toList().size(), 2,
                   "the popover lists every discovered radio");
        if (QWidget* popover = tabs->findChild<QWidget*>(
                QStringLiteral("discoveredRadiosPopover"))) {
            QPushButton* manual = popover->findChild<QPushButton*>(
                QStringLiteral("connectManuallyRow"));
            QLabel* heading = popover->findChild<QLabel*>(
                QStringLiteral("discoveredRadiosHeading"));
            check(manual != nullptr, "the popover exposes its manual-connect row");
            QPushButton* lab = popover->findChild<QPushButton*>(QStringLiteral("radioSwitcherAetherLab"));
            QPushButton* rescan = popover->findChild<QPushButton*>(QStringLiteral("radioSwitcherRescan"));
            check(lab && rescan && lab->y() > rescan->y(), "AetherLab is offered below Rescan radios");
            check(heading != nullptr, "the popover exposes its heading");
            if (manual) {
                check(manual->text() == QStringLiteral("Locations and connections\u2026"),
                      "the manual-connect ellipsis is valid Unicode");
                check(!manual->styleSheet().contains(QStringLiteral("{{")),
                      "the popover row resolves every theme token");
            }
            const QString panelColor = ThemeManager::instance()
                .color(popover, QStringLiteral("color.background.1"))
                .name(QColor::HexRgb);
            if (manual) {
                check(manual->styleSheet().contains(panelColor, Qt::CaseInsensitive),
                      "the manual row explicitly paints the panel background");
            }
            if (heading) {
                check(heading->styleSheet().contains(panelColor, Qt::CaseInsensitive),
                      "the heading explicitly paints the panel background");
            }
            QLineEdit* search = popover->findChild<QLineEdit*>(QStringLiteral("radioSwitcherSearch"));
            QPushButton* connectedRow = popover->findChild<QPushButton*>(QStringLiteral("radioSwitcherRow_SERIAL-1"));
            QPushButton* otherRow = popover->findChild<QPushButton*>(QStringLiteral("radioSwitcherRow_SERIAL-2"));
            QLabel* empty = popover->findChild<QLabel*>(QStringLiteral("radioSwitcherEmpty"));
            check(search && connectedRow && otherRow && empty, "search and radio rows have stable automation targets");
            if (search && connectedRow && otherRow && empty) {
                search->setText(QStringLiteral("smartlink"));
                check(!connectedRow->isVisible() && otherRow->isVisible(), "search filters transport case-insensitively");
                search->setText(QStringLiteral("unmatched-radio"));
                check(empty->isVisible(), "no matches is explicit");
                search->clear();
                check(connectedRow->isVisible() && otherRow->isVisible() && !empty->isVisible(), "clearing search restores all radios");
            }
            QMenu* connectedMenu = popover->findChild<QMenu*>(QStringLiteral("radioSwitcherMenu_SERIAL-1"));
            QMenu* otherMenu = popover->findChild<QMenu*>(QStringLiteral("radioSwitcherMenu_SERIAL-2"));
            check(connectedMenu && otherMenu, "each radio owns an action menu");
            if (connectedMenu && otherMenu) {
                auto actionFor = [](QMenu* menu, const QString& action, const QString& id) {
                    return menu->findChild<QAction*>(QStringLiteral("radioSwitcher_") + action + '_' + id);
                };
                QAction* disconnect = actionFor(connectedMenu, QStringLiteral("disconnect"), connected.id);
                QAction* remove = actionFor(connectedMenu, QStringLiteral("remove"), connected.id);
                QAction* rename = actionFor(connectedMenu, QStringLiteral("rename"), connected.id);
                QAction* otherDisconnect = actionFor(otherMenu, QStringLiteral("disconnect"), inUse.id);
                QAction* otherRemove = actionFor(otherMenu, QStringLiteral("remove"), inUse.id);
                QAction* otherRename = actionFor(otherMenu, QStringLiteral("rename"), inUse.id);
                check(disconnect && disconnect->isEnabled(), "connected radio can disconnect");
                check(remove && !remove->isEnabled(), "connected radio cannot be removed");
                check(rename && rename->isEnabled(), "rename follows the supplied capability");
                check(otherDisconnect && !otherDisconnect->isEnabled(), "another station's radio cannot be disconnected");
                check(otherRemove && otherRemove->isEnabled(), "inactive radio can be hidden");
                check(otherRename && !otherRename->isEnabled(), "unsupported nickname mutation is disabled");
                QString requestedId;
                QString requestedAction;
                const QMetaObject::Connection request = QObject::connect(tabs, &RadioTabBar::radioActionRequested,
                    [&requestedId, &requestedAction](const QString& id, const QString& action) {
                        requestedId = id;
                        requestedAction = action;
                    });
                if (otherRemove) {
                    otherRemove->trigger();
                    check(requestedId == inUse.id && requestedAction == QStringLiteral("remove"),
                          "remove requests the correct radio without changing its connection state");
                    check(!popover->isVisible(), "selecting an action dismisses the switcher");
                }
                QObject::disconnect(request);
            }
            QImage rendered(popover->size(), QImage::Format_ARGB32_Premultiplied);
            rendered.fill(Qt::transparent);
            popover->render(&rendered);
            check(paintedPixelCount(rendered) > 0,
                  "the discovered-radios popover paints an opaque themed panel");
            popover->close();
        }

        // Discovery changes while a row's Actions menu is open must not delete
        // that menu under the cursor; the popover rebuilds once it closes.
        tabs->showDiscoveryPopover();
        if (QWidget* reopened = QApplication::activePopupWidget()) {
            QPointer<QMenu> rowMenu = reopened->findChild<QMenu*>(QStringLiteral("radioSwitcherMenu_SERIAL-2"));
            check(!rowMenu.isNull(), "the reopened popover has the in-use radio's menu");
            if (rowMenu) {
                rowMenu->popup(reopened->mapToGlobal(QPoint(0, 0)));
                app.processEvents();
                tabs->setDiscoveredRadios({connected});
                app.processEvents();
                // No event loop runs here, so flush deleteLater() by hand: a
                // rebuild would delete the menu exactly as the live app does.
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                check(!rowMenu.isNull() && rowMenu->isVisible(),
                      "an open row menu survives a discovery change");
                if (rowMenu) rowMenu->close();
                app.processEvents();
                app.processEvents();
                // The old popover is still pending deleteLater(); the rebuilt
                // one is the open popup.
                QWidget* rebuilt = QApplication::activePopupWidget();
                check(rebuilt && !rebuilt->findChild<QPushButton*>(QStringLiteral("radioSwitcherRow_SERIAL-2")),
                      "the popover rebuilds from the new list once the menu closes");
                if (rebuilt) rebuilt->close();
            }
            tabs->setDiscoveredRadios({connected, inUse});
        }

        // The strip must not make the whole title bar wider for every radio.
        // All configured tabs still exist and remain keyboard-reachable inside
        // a clipped horizontal viewport; selecting an off-screen active radio
        // scrolls it into view while the + button remains outside the viewport.
        const int twoRadioMinimum = tabs->minimumSizeHint().width();

        // While the bar has room, every tab is shown whole: the strip must not
        // scroll the first tab off behind the brand with spare width left over.
        {
            const QStringList names{QStringLiteral("Hermes-Lite 2"), QStringLiteral("70CM-RXA-XVTR"),
                                    QStringLiteral("ANT1-AV640"), QStringLiteral("FLEX-6600")};
            QList<RadioTabEntry> four;
            for (int i = 0; i < names.size(); ++i) {
                RadioTabEntry entry;
                entry.id = QStringLiteral("FOUR-%1").arg(i);
                entry.name = names.at(i);
                entry.model = QStringLiteral("FLEX-6700");
                entry.detail = QStringLiteral("K6OZY");
                entry.transport = QStringLiteral("192.0.2.%1").arg(i + 40);
                entry.status = i == 2 ? RadioTabStatus::Connected : RadioTabStatus::Available;
                four.append(entry);
            }
            const QSize barSize = bar->size();
            bar->resize(1800, barSize.height());
            tabs->setRadios(four);
            tabs->setActiveRadio(four.at(2).id);
            app.processEvents();
            app.processEvents();
            QScrollArea* strip = tabs->findChild<QScrollArea*>(QStringLiteral("radioTabScroller"));
            bool allWhole = strip != nullptr;
            for (const RadioTabEntry& entry : four) {
                RadioTab* t = tabWithId(*bar, entry.id);
                if (!t || !strip) { allWhole = false; continue; }
                const QRect inView(t->mapTo(strip->viewport(), QPoint()), t->size());
                allWhole = allWhole && strip->viewport()->rect().contains(inView);
            }
            check(allWhole && strip && strip->horizontalScrollBar()->maximum() == 0,
                  "four radios fit whole in an 1800 px bar, none scrolled behind the brand");
            bar->resize(barSize);
            app.processEvents();
        }
        QList<RadioTabEntry> manyRadios;
        for (int index = 0; index < 8; ++index) {
            RadioTabEntry entry;
            entry.id = QStringLiteral("RADIO-%1").arg(index);
            entry.name = QStringLiteral("Configured Radio %1").arg(index + 1);
            entry.transport = QStringLiteral("192.0.2.%1").arg(index + 10);
            entry.status = index == 7 ? RadioTabStatus::Connected
                                      : RadioTabStatus::Available;
            manyRadios.append(entry);
        }
        tabs->setRadios(manyRadios);
        tabs->setActiveRadio(manyRadios.last().id);
        app.processEvents();
        app.processEvents();
        checkEqual(tabs->findChildren<RadioTab*>().size(), 8,
                   "overflow keeps one keyboard-reachable tab per configured radio");
        checkEqual(tabs->minimumSizeHint().width(), twoRadioMinimum,
                   "radio-strip minimum width does not grow with radio count");
        QScrollArea* scroller =
            tabs->findChild<QScrollArea*>(QStringLiteral("radioTabScroller"));
        RadioTab* lastTab = tabWithId(*bar, manyRadios.last().id);
        check(scroller != nullptr && lastTab != nullptr,
              "overflow strip exposes its viewport and final tab");
        if (scroller && lastTab) {
            const QRect lastInViewport(lastTab->mapTo(scroller->viewport(), QPoint()),
                                       lastTab->size());
            check(scroller->viewport()->rect().intersects(lastInViewport),
                  "activating an overflow tab scrolls it into view");

            // A vertical-only mouse wheel must reach overflow tabs too: the
            // strip's scroll bars are hidden, so nothing else could.
            QScrollBar* hbar = scroller->horizontalScrollBar();
            check(hbar->maximum() > 0, "eight radios overflow the strip");
            const int before = hbar->value();
            const QPointF at = scroller->viewport()->rect().center();
            QWheelEvent wheel(at, scroller->viewport()->mapToGlobal(at), QPoint(),
                              QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            QApplication::sendEvent(scroller->viewport(), &wheel);
            check(hbar->value() < before,
                  "a vertical wheel notch scrolls the overflowing strip sideways");

            // Dragging empty strip space scrolls; a still tab click activates.
            hbar->setValue(hbar->maximum() / 2);
            RadioTab* grabbed = nullptr;
            int grabX = 0;   // a point on the tab that is inside the viewport
            for (RadioTab* t : tabs->findChildren<RadioTab*>()) {
                const QRect inView(t->mapTo(scroller->viewport(), QPoint()), t->size());
                const QRect seen = inView & scroller->viewport()->rect();
                if (t->isVisible() && seen.width() > 8) {
                    grabbed = t;
                    grabX = seen.center().x() - inView.x();
                    break;
                }
            }
            check(grabbed != nullptr, "a tab is in view to drag");
            if (grabbed) {
                int activations = 0;
                const QMetaObject::Connection activation = QObject::connect(
                    tabs, &RadioTabBar::radioActivated, [&activations](const QString&) { ++activations; });
                // A real pointer's screen position does not move with the strip.
                const QPointF pressGlobal = grabbed->mapToGlobal(QPointF(grabX, grabbed->height() / 2.0));
                auto send = [surface = scroller->viewport(), pressGlobal](QEvent::Type type, int dx, Qt::MouseButtons held) {
                    const QPointF global = pressGlobal + QPointF(dx, 0);
                    QMouseEvent e(type, surface->mapFromGlobal(global), global,
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                                  held, Qt::NoModifier);
                    QApplication::sendEvent(surface, &e);
                };
                const int start = hbar->value();
                send(QEvent::MouseButtonPress, 0, Qt::LeftButton);
                send(QEvent::MouseMove, -20, Qt::LeftButton);
                send(QEvent::MouseMove, -60, Qt::LeftButton);
                send(QEvent::MouseButtonRelease, -60, Qt::NoButton);
                checkEqual(hbar->value() - start, 60, "dragging empty space 60 px left pans the strip 60 px");
                checkEqual(activations, 0, "a drag does not activate the tab it started on");
                // Click where that tab is now, after the pan.
                const QPointF here(grabbed->width() / 2.0, grabbed->height() / 2.0);
                QMouseEvent press(QEvent::MouseButtonPress, here, grabbed->mapToGlobal(here),
                                  Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(grabbed, &press);
                QMouseEvent release(QEvent::MouseButtonRelease, here, grabbed->mapToGlobal(here),
                                    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(grabbed, &release);
                checkEqual(activations, 1, "a still click still activates the tab after a drag");
                QObject::disconnect(activation);
            }
        }
        nowAvailable.visibleInTabs = false;
        tabs->setRadios({nowAvailable, inUse});
        tabs->setActiveRadio(QString());
        tabs->setCompactMode(true);
        check(tabWithId(*bar, inUse.id)->isVisible(), "compact mode selects a visible tab, not a removed radio");
        check(tabWithId(*bar, nowAvailable.id)->isHidden(), "removed radio stays hidden in compact mode");
        check(tabWithId(*bar, inUse.id)->isLinkCarrier(), "link status stays on a visible tab after removal");
        tabs->setCompactMode(false);

        // A confirmed USB connection does not need a network heartbeat to
        // dismiss discovery; real link alarms still take precedence.
        bar->setRadioTabs({nowAvailable});
        bar->setActiveRadio(nowAvailable.id);
        bar->setDiscovering(true);
        const QString warning = ThemeManager::instance().color(
            bar, QStringLiteral("color.accent.warning")).name();
        check(tabs->state().value(QStringLiteral("linkOverrideColor")).toString() == warning,
              "discovery is amber before a connection is confirmed");
        bar->setRadioTabs({connected});
        check(tabs->state().value(QStringLiteral("linkOverrideColor")).toString().isEmpty(),
              "a connected radio clears discovery without a heartbeat");
        check(tabs->state().value(QStringLiteral("linkPulse")).toDouble() == 0.0,
              "connecting does not invent a heartbeat pulse");
        bar->setRadioTabs({nowAvailable});
        bar->setDiscovering(true);
        bar->setRadioTabs({connected});
        check(tabs->state().value(QStringLiteral("linkOverrideColor")).toString().isEmpty(),
              "reconnecting clears discovery without a heartbeat");

        // Rescanning while connected must survive repeated status snapshots.
        bar->setDiscovering(true);
        bar->setRadioTabs({connected});
        check(tabs->state().value(QStringLiteral("linkOverrideColor")).toString() == warning,
              "an unchanged connected snapshot preserves a newly requested scan");
        RadioTabEntry renamed = connected;
        renamed.name = QStringLiteral("Renamed connected radio");
        bar->setRadioTabs({renamed});
        check(tabs->state().value(QStringLiteral("linkOverrideColor")).toString() == warning,
              "a connected radio metadata refresh does not end discovery");
        RadioTabEntry secondConnection = connected;
        secondConnection.id = QStringLiteral("SECOND-CONNECTION");
        bar->setRadioTabs({renamed, secondConnection});
        check(tabs->state().value(QStringLiteral("linkOverrideColor")).toString().isEmpty(),
              "a newly confirmed connection ends discovery with another radio already connected");

        // A lost link raises the alarm; an operator disconnect clears it.
        for (int miss = 0; miss < 3; ++miss) {
            bar->onHeartbeatLost();
        }
        check(tabs->state().value(QStringLiteral("linkAlarm")).toBool(),
              "three missed beats raise the link alarm");
        bar->setDiscovering(true);
        bar->setRadioTabs({connected});
        check(tabs->state().value(QStringLiteral("linkAlarm")).toBool(),
              "a connected snapshot does not suppress a real link alarm");
        bar->clearLinkAlarm();
        check(!tabs->state().value(QStringLiteral("linkAlarm")).toBool(),
              "an operator disconnect clears the link alarm");

        // Link quality colours the session's dot, and the AT chip marks an
        // armed adaptive throttle — both on that tab only, both in words.
        {
            RadioTabEntry session;
            session.id = QStringLiteral("QUALITY-SESSION");
            session.name = QStringLiteral("NW8S-Bam");
            session.status = RadioTabStatus::Connected;
            RadioTabEntry idle;
            idle.id = QStringLiteral("QUALITY-IDLE");
            idle.name = QStringLiteral("FLEX-8600");
            idle.status = RadioTabStatus::Available;
            bar->setRadioTabs({session, idle});
            bar->setActiveRadio(session.id);
            app.processEvents();
            RadioTab* sessionTab = tabWithId(*bar, session.id);
            RadioTab* idleTab = tabWithId(*bar, idle.id);
            check(sessionTab && idleTab, "quality test radios have tabs");
            if (sessionTab && idleTab) {
                // The dot is a solid-filled ellipse at kTabPadX (14) with
                // kDotDiameter 7, so its centre pixel is font-independent.
                const auto dotPixel = [](RadioTab* tab) {
                    const QImage img = tab->grab().toImage();
                    const qreal dpr = img.devicePixelRatio();
                    return img.pixelColor(int(17.5 * dpr), int(tab->height() / 2.0 * dpr)).rgb();
                };
                const QRgb fair = QColor(QStringLiteral("#cc9900")).rgb();
                const QRgb plainDot = dotPixel(sessionTab);
                const int plainWidth = sessionTab->sizeHint().width();
                tabs->setLinkQuality(QColor(QStringLiteral("#cc9900")), QStringLiteral("Fair"));
                check(tabs->state().value(QStringLiteral("linkQuality")).toString()
                          == QLatin1String("Fair"),
                      "link quality is published to the bridge");
                // Without AT the dot stays plain "connected": a colour change
                // must always come with the AT chip that explains it.
                check(!sessionTab->toolTip().contains(QLatin1String("Network")),
                      "without AT the tab does not take the quality");
                check(plainDot != fair && dotPixel(sessionTab) == plainDot,
                      "without AT the dot keeps its plain connected colour");

                tabs->setAdaptiveThrottle(true, 0, QColor());
                check(sessionTab->toolTip().contains(QLatin1String("Network Fair")),
                      "with AT the quality is shown, spelled out not colour-only");
                check(dotPixel(sessionTab) == fair, "with AT the dot takes the quality colour");
                // Link state still speaks first (dotColor()): an override such
                // as the amber discovery pulse wins over the quality colour,
                // and a lost link stops announcing the old grade.
                tabs->setLinkIndicator(QColor(QStringLiteral("#e0a020")), /*alarm=*/false);
                check(dotPixel(sessionTab) == QColor(QStringLiteral("#e0a020")).rgb(),
                      "a link override still speaks over the quality colour");
                tabs->setLinkIndicator(QColor(QStringLiteral("#cc3333")), /*alarm=*/true);
                check(!sessionTab->toolTip().contains(QLatin1String("Network Fair")),
                      "a lost link does not keep announcing the old quality");
                tabs->setLinkIndicator(QColor(), /*alarm=*/false);
                check(dotPixel(sessionTab) == fair, "the quality colour returns once the link state clears");
                check(!idleTab->toolTip().contains(QLatin1String("Network")),
                      "another radio's tab does not claim this session's quality");
                check(sessionTab->isThrottleChipShown(), "an armed throttle shows the AT chip");
                check(!idleTab->isThrottleChipShown(), "the AT chip rides the session's tab only");
                check(sessionTab->sizeHint().width() > plainWidth,
                      "the tab widens to fit the AT chip");
                check(sessionTab->toolTip().contains(QLatin1String("Adaptive throttle on")),
                      "the AT chip is spelled out");
                const QImage armedChip = sessionTab->grab().toImage();
                tabs->setAdaptiveThrottle(true, 8, QColor(QStringLiteral("#cc9900")));
                check(sessionTab->toolTip().contains(QLatin1String("8 fps cap")),
                      "an engaged cap names its frame rate");
                checkEqual(tabs->state().value(QStringLiteral("adaptiveFpsCap")).toInt(), 8,
                           "the cap is published to the bridge");

                check(sessionTab->grab().toImage() != armedChip,
                      "engaging a cap changes the painted chip");

                // With no session (disconnected), no tab may keep the chip or
                // the quality, even while the throttle is still armed.
                bar->setActiveRadio(QString());
                app.processEvents();
                check(!sessionTab->isThrottleChipShown(), "no session, no AT chip");
                check(!sessionTab->toolTip().contains(QLatin1String("Network")),
                      "no session, no quality on the tab");
                bar->setActiveRadio(session.id);
                app.processEvents();
                check(sessionTab->isThrottleChipShown(), "the chip returns with the session");

                tabs->setAdaptiveThrottle(false, 0, QColor());
                check(!sessionTab->isThrottleChipShown(), "disabling the throttle removes the chip");
                check(!sessionTab->toolTip().contains(QLatin1String("Network")),
                      "disabling the throttle returns the dot to plain connected");
                check(dotPixel(sessionTab) == plainDot,
                      "disabling the throttle repaints the plain connected dot");
                tabs->setLinkQuality(QColor(), QStringLiteral("Off"));
                checkEqual(sessionTab->sizeHint().width(), plainWidth,
                           "the tab returns to its plain width");
            }
        }

        // The scroll host has a fixed width; chip changes must resize the
        // actual widgets, not only their preferred sizes.
        {
            RadioTabBar strip;
            RadioTabEntry session;
            session.id = QStringLiteral("CHIP-GEOMETRY");
            session.name = QStringLiteral("Review radio with a deliberately long name");
            session.status = RadioTabStatus::Connected;
            strip.setRadios({session});
            strip.setActiveRadio(session.id);
            strip.resize(1000, 36);
            strip.show();
            app.processEvents();
            RadioTab* tab = strip.findChild<RadioTab*>();
            QWidget* tabHost = strip.findChild<QWidget*>(QStringLiteral("radioTabHost"));
            check(tab && tabHost, "chip geometry has a tab and scroll host");
            if (tab && tabHost) {
                const int plainWidth = tab->sizeHint().width();
                const auto checkWidth = [&](const char* message) {
                    app.processEvents();
                    checkEqual(tab->width(), tab->sizeHint().width(), message);
                    checkEqual(tabHost->width(), tab->sizeHint().width(),
                               "the scroll host fits its one tab");
                };
                strip.setAdaptiveThrottle(true, 0, QColor());
                checkWidth("arming AT expands the actual tab");
                check(tab->width() > plainWidth, "AT gets room without eliding the name");
                strip.setAdaptiveThrottle(false, 0, QColor());
                checkWidth("disabling AT shrinks the actual tab");
                checkEqual(tab->width(), plainWidth, "AT off restores the plain width");
                strip.setAdaptiveThrottle(true, 0, QColor());
                checkWidth("arming AT again expands the actual tab");
                strip.setActiveRadio(QString());
                checkWidth("disconnect removes the chip's actual width");
                strip.setActiveRadio(session.id);
                checkWidth("reconnect restores the chip's actual width");
                strip.resize(150, 36);
                checkWidth("a narrow viewport preserves the tab's full width");
                check(strip.state().value(QStringLiteral("overflowing")).toBool(),
                      "a narrow strip scrolls rather than squeezing the chip");

                strip.setAdaptiveThrottle(false, 0, QColor());
                session.name = QStringLiteral("Rig");
                session.model = QStringLiteral("AetherSDR Demo");
                strip.setRadios({session});
                checkWidth("a short name lets the status line determine width");
                strip.setLinkIndicator(ThemeManager::instance().color(
                    QStringLiteral("color.accent.danger")), true);
                checkWidth("the link-loss status resizes the actual tab");
                strip.setLinkIndicator(QColor(), false);
                checkWidth("clearing the link alarm restores the actual width");
            }
        }

        // After an unexpected drop the alarm stays on the radio that dropped,
        // not on whichever tab comes first (LAN radios are listed first, so on
        // a two-radio network the idle one used to go red).
        {
            RadioTabEntry first;
            first.id = QStringLiteral("LAN-FIRST");
            first.name = QStringLiteral("FLEX-8600");
            first.status = RadioTabStatus::Available;
            RadioTabEntry dropped;
            dropped.id = QStringLiteral("DROPPED");
            dropped.name = QStringLiteral("Simulator");
            dropped.status = RadioTabStatus::Connected;
            bar->setRadioTabs({first, dropped});
            bar->setActiveRadio(dropped.id);
            app.processEvents();
            dropped.status = RadioTabStatus::Available;
            bar->setRadioTabs({first, dropped});
            bar->setActiveRadio(QString());
            for (int miss = 0; miss < 3; ++miss) {
                bar->onHeartbeatLost();
            }
            RadioTab* firstTab = tabWithId(*bar, first.id);
            RadioTab* droppedTab = tabWithId(*bar, dropped.id);
            check(firstTab && droppedTab, "both radios have tabs");
            if (firstTab && droppedTab) {
                check(droppedTab->isLinkCarrier(), "after a drop the link stays on the radio that dropped");
                check(!firstTab->isLinkCarrier(), "the first tab does not inherit another radio's link");
                // Sentence case here too (#6280): the alarm speaks over the
                // radio's own status, so it is the same kind of prose.
                check(droppedTab->statusLine().contains(QLatin1String("Link lost")),
                      "a lost link is spelled out on the dropped radio's tab");
                check(droppedTab->accessibleName().contains(QLatin1String("Link lost")),
                      "a lost link is in the dropped radio's accessible name");
                check(!firstTab->statusLine().contains(QLatin1String("Link lost")),
                      "an idle radio's tab never claims a lost link");
                bar->clearLinkAlarm();
                check(!droppedTab->statusLine().contains(QLatin1String("Link lost")),
                      "clearing the alarm restores the radio's own status word");
                check(droppedTab->statusLine() == QLatin1String("Available"),
                      "the restored status word is sentence case as well");
            }
        }

        check(ThemeManager::instance().setActiveTheme(QStringLiteral("Default Light")), "light theme loads");
        tabs->showDiscoveryPopover();
        QWidget* lightPopover = QApplication::activePopupWidget();
        check(lightPopover != nullptr, "switcher opens in the light theme");
        if (lightPopover) {
            const QString lightPanel = ThemeManager::instance().color(lightPopover,
                QStringLiteral("color.background.1")).name(QColor::HexRgb);
            QLabel* lightHeading = lightPopover->findChild<QLabel*>(QStringLiteral("discoveredRadiosHeading"));
            check(lightHeading && lightHeading->styleSheet().contains(lightPanel, Qt::CaseInsensitive),
                  "switcher heading follows the light panel token");
            lightPopover->close();
        }
        ThemeManager::instance().setActiveTheme(QStringLiteral("Default Dark"));
    }

    // ── Hamburger application menu ──────────────────────────────────────────
    // A non-native menu bar moves into a hamburger that leads the bar; the
    // bar itself stays hidden, and its menu shortcuts must keep firing.
    {
        QWidget menuHost;
        auto* menuBar = new QMenuBar(&menuHost);
        menuBar->setNativeMenuBar(false);
        QMenu* fileMenu = menuBar->addMenu(QStringLiteral("&File"));
        QAction* shortcutAct = fileMenu->addAction(QStringLiteral("Shortcut probe"));
        shortcutAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F9")));
        int shortcutFired = 0;
        QObject::connect(shortcutAct, &QAction::triggered, [&shortcutFired]() { ++shortcutFired; });

        auto* menuBarHost = new TitleBar(&menuHost);
        menuBarHost->setMenuBar(menuBar);
        QMenu* viewMenu = menuBar->addMenu(QStringLiteral("&View"));
        viewMenu->addAction(QStringLiteral("Plain item"));
        QAction* checkItem = viewMenu->addAction(QStringLiteral("Checked item"));
        checkItem->setCheckable(true);
        checkItem->setChecked(true);
        QMenu* helpMenu = menuBar->addMenu(QStringLiteral("&Help"));   // added after the hand-off
        menuHost.resize(1400, 200);
        menuHost.show();
        menuHost.activateWindow();
        app.processEvents();

        auto* menuBtn = menuBarHost->findChild<QPushButton*>(QStringLiteral("titleBarAppMenuButton"));
        auto* appMenu = menuBarHost->findChild<QMenu*>(QStringLiteral("titleBarAppMenu"));
        QWidget* brand = menuBarHost->findChild<QWidget*>(QStringLiteral("brandMark"));
        check(menuBtn && menuBtn->isVisible(), "non-native menu bar becomes a visible hamburger");
        check(!menuBar->isVisible(), "the inline menu bar is hidden");
        if (menuBtn && brand)
            check(menuBtn->geometry().right() < brand->x(), "hamburger leads the brand");
        if (appMenu) {
            checkEqual(appMenu->actions().size(), 3,
                       "hamburger mirrors menus added before and after setMenuBar");
        }
        if (menuBtn) {
            checkEqual(menuBtn->y() + menuBtn->height() / 2, menuBarHost->height() / 2,
                       "hamburger sits on the bar's centre line");
        }

        QTest::keyClick(&menuHost, Qt::Key_F9, Qt::ControlModifier | Qt::ShiftModifier);
        checkEqual(shortcutFired, 1, "menu shortcuts still fire with the menu bar hidden");

        menuBarHost->setMinimalMode(true);
        check(menuBtn && !menuBtn->isVisible() && !menuBar->isVisible(),
              "minimal mode hides the hamburger and does not resurrect the menu bar");
        QTest::keyClick(&menuHost, Qt::Key_F, Qt::AltModifier);
        check(QApplication::activePopupWidget() == nullptr,
              "minimal mode leaves the menu mnemonics inert, as the hidden bar did");
        menuBarHost->setMinimalMode(false);
        check(menuBtn && menuBtn->isVisible() && !menuBar->isVisible(),
              "leaving minimal mode restores only the hamburger");

        // Rounded corners need a see-through, shadowless window under the
        // stylesheet radius, on every menu the hamburger reaches.
        auto rounded = [](const QMenu* m) {
            return m && m->testAttribute(Qt::WA_TranslucentBackground)
                && m->windowFlags().testFlag(Qt::NoDropShadowWindowHint);
        };
        check(rounded(appMenu) && rounded(fileMenu) && rounded(helpMenu),
              "the hamburger and its menus, including one added later, are rounded");
        check(appMenu && appMenu->styleSheet().contains(QStringLiteral("border-radius: 8px")),
              "the hamburger menu panel carries the 8 px radius");
        // Text starts at one x in every menu, with or without a check column.
        auto textLeft = [](QMenu* m, QAction* row) {
            QMetaObject::invokeMethod(m, "aboutToShow");   // as popup() would
            m->adjustSize();
            QImage img(m->size(), QImage::Format_ARGB32);
            img.fill(Qt::black);
            m->render(&img);
            const QRect r = m->actionGeometry(row);
            for (int x = 0; x < img.width(); ++x)
                for (int y = r.top(); y <= r.bottom(); ++y)
                    if (img.pixelColor(x, y).lightness() > 150)
                        return x;
            return -1;
        };
        const int plainLeft = textLeft(fileMenu, shortcutAct);
        const int checkMenuLeft = textLeft(viewMenu, viewMenu->actions().first());
        check(plainLeft > 0 && plainLeft == checkMenuLeft,
              "menu text starts at the same x with or without a check column");
        std::fprintf(stderr, "  menu text x: plain=%d with-checks=%d\n", plainLeft, checkMenuLeft);
        const QColor menuBg = ThemeManager::instance().color(appMenu, QStringLiteral("color.titlebar.menu.background"));
        const QString menuBgCss = QStringLiteral("background: rgba(%1, %2, %3, ")
            .arg(menuBg.red()).arg(menuBg.green()).arg(menuBg.blue());
        // A theme with color.menu.glass (2027) draws that gradient instead.
        const QString glass = ThemeManager::instance().cssFragment(appMenu, QStringLiteral("color.menu.glass"));
        check(appMenu && menuBg.alpha() < 255 && menuBg.alpha() > 200
                  && appMenu->styleSheet().contains(glass.isEmpty() ? menuBgCss : glass),
              "menu panels use the slightly see-through menu background");

        QMenu* lateSubmenu = fileMenu->addMenu(QStringLiteral("Recent"));
        check(!rounded(lateSubmenu), "a submenu added later is not rounded until its parent opens");

        // Qt has no menu mnemonics on macOS, so there the menu is opened directly.
        if (!QKeySequence::mnemonic(fileMenu->menuAction()->text()).isEmpty()) {
            QTest::keyClick(&menuHost, Qt::Key_F, Qt::AltModifier);
            check(QApplication::activePopupWidget() == fileMenu,
                  "Alt+F still opens the File menu with the menu bar hidden");
        } else {
            std::fprintf(stderr, "  mnemonics are off on this platform: Alt+F check skipped\n");
            fileMenu->popup(menuBtn ? menuBtn->mapToGlobal(QPoint(0, menuBtn->height())) : QPoint());
            check(QApplication::activePopupWidget() == fileMenu,
                  "the File menu opens where mnemonics are unavailable");
        }
        check(rounded(lateSubmenu), "opening a menu rounds the submenus added to it since");
        fileMenu->close();
        app.processEvents();

        // Last: offscreen does not hand activation back to this window after a
        // popup closes, so nothing keyboard-driven may follow one.
        // popup(), not exec(): an exec()'d menu would block this click until
        // something closed it, so returning here at all is half the check.
        if (menuBtn && appMenu) {
            QTest::mouseClick(menuBtn, Qt::LeftButton);
            check(QApplication::activePopupWidget() == appMenu,
                  "clicking the hamburger pops its menu without a nested loop");
            appMenu->close();
            app.processEvents();
        }
    }

    // #6455: hiding the transmit timer (or the other-client TX label) must not
    // flick PC Audio left for a frame.  Hide directly to skip the 15 s hold and
    // 800 ms fade, pump exactly one layout pass, and compare against the shown
    // position.
    {
        QWidget layoutHost;
        auto* layoutBar = new TitleBar(&layoutHost);
        layoutHost.resize(1400, 200);
        layoutHost.show();
        app.processEvents();

        auto* pcBtn = layoutBar->findChild<QPushButton*>(QStringLiteral("pcAudioBtn"));
        auto* timer = layoutBar->findChild<QLabel*>(QStringLiteral("txTimerLabel"));
        check(pcBtn && timer, "layout probe finds PC Audio and the transmit timer");
        if (pcBtn && timer) {
            auto pcX = [&]() { return pcBtn->mapTo(layoutBar, QPoint(0, 0)).x(); };
            auto onePass = []() {
                QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            };

            layoutBar->setOperatorTransmitting(true);
            app.processEvents();
            check(timer->isVisible(), "timer shows while the operator transmits");
            const int shownX = pcX();
            timer->setVisible(false);
            onePass();
            checkEqual(pcX(), shownX, "hiding the timer does not move PC Audio in the first layout pass");
            layoutBar->setOperatorTransmitting(false);

            layoutBar->setOtherClientTx(true, QStringLiteral("X"));
            app.processEvents();
            const int otherShownX = pcX();
            layoutBar->setOtherClientTx(false, QString());
            onePass();
            checkEqual(pcX(), otherShownX,
                       "clearing the other-client TX label does not move PC Audio in the first layout pass");

            for (const char* name : {"Master volume", "Headphone volume"}) {
                QSlider* slider = nullptr;
                for (auto* c : layoutBar->findChildren<QSlider*>())
                    if (c->accessibleName() == QLatin1String(name)) slider = c;
                check(slider && slider->cursor().shape() != Qt::OpenHandCursor,
                      "audio sliders do not inherit the drag-handle cursor");
            }

            layoutBar->setMinimalMode(true);
            app.processEvents();
            // Minimal mode hides the status bar, so this is the only "TX" on screen.
            auto* tx = layoutBar->findChild<QLabel*>(QStringLiteral("titleBarTxIndicator"));
            check(tx && !tx->isVisible(), "no TX light while receiving");
            layoutBar->setTransmitting(true);
            check(tx && tx->isVisible() && tx->text() == QStringLiteral("TX"),
                  "minimal mode says TX while transmitting");
            layoutBar->setTransmitting(false);
            check(tx && !tx->isVisible(), "the TX light goes out with the transmission");
            check(!timer->sizePolicy().retainSizeWhenHidden(),
                  "minimal mode does not reserve the idle timer's slot");
            layoutBar->setMinimalMode(false);
            app.processEvents();
            layoutBar->setTransmitting(true);
            check(tx && !tx->isVisible(), "the status bar says TX outside minimal mode");
            layoutBar->setTransmitting(false);
            check(timer->sizePolicy().retainSizeWhenHidden(),
                  "leaving minimal mode reserves the timer's slot again");
        }
    }

    if (g_failures == 0) {
        std::fprintf(stderr, "unified_title_bar_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
