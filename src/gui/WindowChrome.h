#pragma once

#include <QGuiApplication>
#include <QJsonObject>
#include <QMargins>
#include <QOperatingSystemVersion>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QWidget>
#include <QWindow>
#include <QtMath>

#ifdef Q_OS_MACOS
#include "mac/NativeWindowTitle.h"
#endif

namespace AetherSDR::WindowChrome {

inline bool supportsExpandedClientArea(const QString& platform)
{
    return platform == QStringLiteral("cocoa") || platform == QStringLiteral("windows");
}

inline bool supportsExpandedClientArea()
{
    return supportsExpandedClientArea(QGuiApplication::platformName());
}

// The flags `configure()` applies, as a pure function of the platform so the
// Windows branch can be tested on any host.
inline Qt::WindowFlags chromeFlags(Qt::WindowFlags flags, bool enabled, const QString& platform)
{
    const bool expanded = enabled && supportsExpandedClientArea(platform);
    flags.setFlag(Qt::FramelessWindowHint, enabled && !expanded);
    flags.setFlag(Qt::ExpandedClientAreaHint, expanded);
    flags.setFlag(Qt::NoTitleBarBackgroundHint, expanded);
    if (platform == QStringLiteral("windows")) {
        // Expanded, the bar draws its own caption buttons: Qt 6.12 paints its
        // Windows ones into a layered child window that does not reliably
        // show, coloured from the OS light/dark mode rather than the theme.
        // Without the button hints Qt neither draws nor hit-tests them; the
        // HWND's WS_MINIMIZEBOX/WS_MAXIMIZEBOX are restored natively
        // (MainWindow::applyWindowsCaptionStyles).
        flags.setFlag(Qt::CustomizeWindowHint, enabled);
        flags.setFlag(Qt::WindowTitleHint, !enabled);
        flags.setFlag(Qt::WindowSystemMenuHint);
        flags.setFlag(Qt::WindowMinimizeButtonHint, !enabled);
        flags.setFlag(Qt::WindowMaximizeButtonHint, !enabled);
        flags.setFlag(Qt::WindowCloseButtonHint, !enabled);
    }
    return flags;
}

inline void configure(QWidget* window, bool enabled)
{
    window->setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, !enabled);
    window->setAttribute(Qt::WA_TranslucentBackground, false);
    window->setWindowFlags(chromeFlags(window->windowFlags(), enabled,
                                       QGuiApplication::platformName()));
}

// Native caption controls exist only on macOS's expanded client area (the
// traffic lights) and under system decorations; everywhere else the bar's
// own caption buttons are shown.
inline bool usesNativeCaption(Qt::WindowFlags flags, const QString& platform)
{
    if (flags.testFlag(Qt::FramelessWindowHint)) {
        return false;
    }
    return !(flags.testFlag(Qt::ExpandedClientAreaHint) && platform == QStringLiteral("windows"));
}

inline bool usesNativeCaption(const QWidget* window)
{
    return usesNativeCaption(window->windowFlags(), QGuiApplication::platformName());
}

// The expanded Windows frame paints through the resize band to the DWM border.
inline bool claimsWholeWindowAsClient(Qt::WindowFlags flags)
{
    return flags.testFlag(Qt::ExpandedClientAreaHint);
}

// Windows 11 insets the frameless contents, by the resize band while restored
// and by Qt's excess over the native client while maximized, so edge controls
// stay clear of the WM_NCHITTEST resize zone and the screen edge (#7077).
inline bool reservesClientInsets(Qt::WindowFlags flags, const QOperatingSystemVersion& os)
{
    return flags.testFlag(Qt::ExpandedClientAreaHint) && os >= QOperatingSystemVersion::Windows11;
}

// Windows expanded client area: the part of the window a point is on, for the
// main window's own WM_NCHITTEST. Qt 6.12's answer for these flags turns the
// live mouse-button state into synthetic presses, doubling real clicks (#6272).
// Physical pixels; `borderX` / `borderY` are the resize bands on the left/right
// and top/bottom edges (0 while maximized).
//
// `Caption` is the title bar's own draggable background: the answer Windows
// needs before it will offer drag-to-edge Snap (#6825). Only the caller knows
// which points are the bar's empty background rather than its tabs, menus and
// buttons, so this reports Caption for the whole `captionHeight` strip and
// MainWindow::nativeEvent narrows it with TitleBar::isCaptionMoveAreaAt() —
// answering HTCAPTION over an interactive widget is what made menus close as
// they opened (#6272). A `captionHeight` of 0 disables it, which is how every
// non-main window keeps the old behaviour.
enum class FrameHit { Client, Caption, Left, Right, Top, Bottom, TopLeft, TopRight, BottomLeft, BottomRight };

// WM_NCHITTEST carries the screen point being asked about in physical pixels,
// while Qt's widget geometry — and so TitleBar::isSystemMoveAreaAt() — is in
// logical ones.
//
// Anchor on the client origin, not GetWindowRect: the maximized
// WM_NCCALCSIZE answer insets the client from the window rect, while Qt's
// widget geometry describes the client area. Pairing the two client
// origins preserves control alignment.
//
// `physical` is the WM_NCHITTEST point; `clientOriginPhysical` is the client
// area's top-left in screen pixels (GetClientRect + ClientToScreen);
// `widgetOriginLogical` is that same corner as Qt places it
// (QWidget::mapToGlobal({0, 0})). `dpr` is devicePixelRatioF().
inline QPoint logicalScreenPoint(const QPoint& physical, const QPoint& clientOriginPhysical,
                                 const QPoint& widgetOriginLogical, qreal dpr)
{
    if (!(dpr > 0)) {
        return physical;
    }
    return QPoint(widgetOriginLogical.x() + qRound((physical.x() - clientOriginPhysical.x()) / dpr),
                  widgetOriginLogical.y() + qRound((physical.y() - clientOriginPhysical.y()) / dpr));
}

// Ask the move-area gate about the message's point in logical coordinates.
// Measure from the client top, including the maximized frame inset. A missing
// bar or rejected point gives no caption.
//
// `windowTop` is GetWindowRect's top; `clientOriginPhysical` the client's
// top-left in screen pixels; `widgetOriginLogical` the same corner per Qt;
// `barHeightLogical` the title bar's height; `dpr` devicePixelRatioF().
template <typename MoveAreaTest>
inline int captionHeightForHitTest(const QPoint& physical, int windowTop,
                                   const QPoint& clientOriginPhysical,
                                   const QPoint& widgetOriginLogical,
                                   int barHeightLogical, qreal dpr,
                                   MoveAreaTest&& isMoveArea)
{
    if (barHeightLogical <= 0) {
        return 0;
    }
    if (!isMoveArea(logicalScreenPoint(physical, clientOriginPhysical,
                                       widgetOriginLogical, dpr))) {
        return 0;
    }
    return clientOriginPhysical.y() - windowTop + int(barHeightLogical * dpr);
}

inline FrameHit expandedFrameHit(const QPoint& point, const QRect& window, int borderX, int borderY,
                                 int captionHeight = 0)
{
    if (!window.contains(point)) {
        return FrameHit::Client;
    }
    // Maximized and fullscreen have no resize band, but the caption still has
    // to answer or the window cannot be dragged back off the top of the screen.
    if (borderX > 0 && borderY > 0) {
        const bool left = point.x() < window.left() + borderX;
        const bool right = point.x() > window.right() - borderX;
        const bool top = point.y() < window.top() + borderY;
        const bool bottom = point.y() > window.bottom() - borderY;
        if (left) {
            return top ? FrameHit::TopLeft : bottom ? FrameHit::BottomLeft : FrameHit::Left;
        }
        if (right) {
            return top ? FrameHit::TopRight : bottom ? FrameHit::BottomRight : FrameHit::Right;
        }
        if (top) {
            return FrameHit::Top;
        }
        if (bottom) {
            return FrameHit::Bottom;
        }
    }
    if (captionHeight > 0 && point.y() < window.top() + captionHeight) {
        return FrameHit::Caption;
    }
    return FrameHit::Client;
}

// Windows: the native window rect that gives `client`, keeping the frame the
// window has now (`windowNow` around `clientNow`). All in physical pixels, as
// GetWindowRect / GetClientRect report them. (#6303)
inline QRect windowRectForClient(const QRect& client, const QRect& windowNow, const QRect& clientNow)
{
    const int left = clientNow.x() - windowNow.x();
    const int top = clientNow.y() - windowNow.y();
    const int right = (windowNow.x() + windowNow.width()) - (clientNow.x() + clientNow.width());
    const int bottom = (windowNow.y() + windowNow.height()) - (clientNow.y() + clientNow.height());
    return QRect(client.x() - left, client.y() - top,
                 client.width() + left + right, client.height() + top + bottom);
}

// Windows: the main window's native rects, one per window role
// ("main", "fullMode", "minimalMode"), each with the device pixel ratio it
// was measured at. A rect is the client area unless marked includesFrame. Persisted as one object under kNativeGeometryKey
// (Principle V). Reading gives an invalid rect when the role is missing or
// malformed, out of range, or measured at another ratio (UI or display scale
// changed), so the caller falls back to Qt's own restore. (#6303)
inline const QString kNativeGeometryKey = QStringLiteral("MainWindowNativeGeometry");
inline constexpr int kNativeGeometrySchemaVersion = 1;
// Win32 window coordinates are 16-bit signed (GDI); beyond that the saved
// value is corrupt, not a real window.
inline constexpr int kMaxNativeCoordinate = 32767;

inline QJsonObject withNativeClientRect(QJsonObject doc, const QString& role,
                                        const QRect& client, qreal dpr,
                                        bool includesFrame = false)
{
    doc.insert(QStringLiteral("schemaVersion"), kNativeGeometrySchemaVersion);
    QJsonObject entry{
        {QStringLiteral("x"), client.x()},
        {QStringLiteral("y"), client.y()},
        {QStringLiteral("width"), client.width()},
        {QStringLiteral("height"), client.height()},
        {QStringLiteral("dpr"), dpr},
    };
    if (includesFrame) {
        entry.insert(QStringLiteral("includesFrame"), true);
    }
    doc.insert(role, entry);
    return doc;
}

inline bool savedNativeRectIncludesFrame(const QJsonObject& doc, const QString& role)
{
    return doc.value(role).toObject().value(QStringLiteral("includesFrame")).toBool();
}

inline QRect savedNativeClientRect(const QJsonObject& doc, const QString& role, qreal dpr)
{
    if (doc.value(QStringLiteral("schemaVersion")).toInt() != kNativeGeometrySchemaVersion) {
        return {};
    }
    const QJsonObject r = doc.value(role).toObject();
    const QJsonValue savedDpr = r.value(QStringLiteral("dpr"));
    if (!savedDpr.isDouble() || !qFuzzyCompare(savedDpr.toDouble(), dpr)) {
        return {};
    }
    int n[4] = {};
    const char* const fields[4] = {"x", "y", "width", "height"};
    for (int i = 0; i < 4; ++i) {
        const QJsonValue v = r.value(QLatin1String(fields[i]));
        const double d = v.toDouble();
        if (!v.isDouble() || d != qFloor(d)
            || d < -kMaxNativeCoordinate || d > kMaxNativeCoordinate) {
            return {};
        }
        n[i] = int(d);
    }
    return QRect(n[0], n[1], n[2], n[3]);  // invalid when empty
}

enum class NativeRectSource { None, Client, NormalPlacement };

inline NativeRectSource nativeRectSource(Qt::WindowFlags flags, Qt::WindowStates state,
                                         bool hasResizeFrame)
{
    if (!flags.testFlag(Qt::ExpandedClientAreaHint) || state.testFlag(Qt::WindowMinimized)
        || (state.testFlag(Qt::WindowFullScreen) && !hasResizeFrame)) {
        return NativeRectSource::None;
    }
    return state.testFlag(Qt::WindowMaximized) ? NativeRectSource::NormalPlacement
                                               : NativeRectSource::Client;
}

enum class NativeRectRestore { None, ClientRect, WindowRect, NormalPlacement };

inline NativeRectRestore nativeRectRestore(NativeRectSource current, bool savedIncludesFrame)
{
    switch (current) {
    case NativeRectSource::Client:
        return savedIncludesFrame ? NativeRectRestore::WindowRect : NativeRectRestore::ClientRect;
    case NativeRectSource::NormalPlacement:
        return savedIncludesFrame ? NativeRectRestore::NormalPlacement : NativeRectRestore::None;
    case NativeRectSource::None:
        break;
    }
    return NativeRectRestore::None;
}

inline QRect screenRectFromPlacement(const QRect& placement, const QRect& monitor,
                                     const QRect& workArea)
{
    return placement.translated(workArea.topLeft() - monitor.topLeft());
}

inline QRect placementFromScreenRect(const QRect& screenRect, const QRect& monitor,
                                     const QRect& workArea)
{
    return screenRect.translated(monitor.topLeft() - workArea.topLeft());
}

// Windows 11's native resize band is in device pixels. Round up when
// reserving logical space for controls so a fractional scale cannot clip
// the last pixel (#7077). The caption occupies the top edge.
// `bandDevicePx` is SM_CXSIZEFRAME + SM_CXPADDEDBORDER at the window's DPI;
// `dpr` is the window's devicePixelRatioF().
inline QMargins nonClientBandInsets(int bandDevicePx, qreal dpr)
{
    if (bandDevicePx <= 0 || dpr <= 0.0) {
        return {};
    }
    const int band = qCeil(bandDevicePx / dpr);
    return QMargins(band, 0, band, band);
}

// Qt's expanded-frame widget can be larger than the maximized HWND client.
// Both paint from the client origin. Keep the layout's far edges inside
// the native client, including when a logical pixel spans fractional pixels.
inline QMargins maximizedClientInsets(QSize widget, QSize clientPixels, qreal dpr)
{
    if (clientPixels.isEmpty() || dpr <= 0) {
        return {};
    }
    return QMargins(0, 0, qMax(0, widget.width() - qFloor(clientPixels.width() / dpr)),
                    qMax(0, widget.height() - qFloor(clientPixels.height() / dpr)));
}

// The frameless size grip is pinned to the bottom-right corner, which under
// the band inset (nonClientBandInsets()) is the corner of the contents rect,
// not of the window. Pure in its inputs for the same reason: the Windows-only
// path is the only one where the margins are non-zero, and this way a host
// without that chrome can still prove the arithmetic. The 1 px keeps the
// grip's own edge off the boundary, as it was before the inset existed.
inline QPoint sizeGripOrigin(const QSize& windowSize, int gripSize, const QMargins& margins)
{
    return QPoint(windowSize.width() - margins.right() - gripSize - 1,
                  windowSize.height() - margins.bottom() - gripSize - 1);
}

inline QMargins contentInsets(const QWidget* window)
{
    const QWindow* handle = window->windowHandle();
    const QMargins safe = handle ? handle->safeAreaMargins() : QMargins();
    if (!window->windowFlags().testFlag(Qt::ExpandedClientAreaHint)) {
        return {};
    }
    if (window->isFullScreen()) {
        return safe;
    }
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        const QRectF controls = mac::nativeCaptionBounds(window);
        return QMargins(qMax(safe.left(), qCeil(controls.right())), 0, safe.right(), safe.bottom());
    }
#endif
    // Windows: the caption buttons are the bar's own, so only the safe area
    // is reserved.
    return QMargins(safe.left(), 0, safe.right(), safe.bottom());
}

}
