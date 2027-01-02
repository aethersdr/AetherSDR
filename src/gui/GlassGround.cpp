#include "GlassGround.h"

#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "CanonWindow.h"
#include "ComboStyle.h"
#include "FramelessWindowTitleBar.h"

#include <QEvent>
#include <QPainter>

namespace AetherSDR {

// A Plasma Style that draws the ground: what lies on it must let it show.
static bool seeThrough(const QWidget* scope)
{
    const QString clear = ThemeManager::instance().value(scope, QStringLiteral("color.tile.clear"));
    return !clear.isEmpty() && QColor(clear).alpha() == 0;
}

bool GlassGround::showsArtwork() const
{
    return !m_inApplet && CanonGround::instance().hasArtwork() && seeThrough(parentWidget());
}

QString GlassGround::bodyRules(const QWidget* scope)
{
    if (!active(scope)) {
        return seeThrough(scope)
            ? QStringLiteral("QWidget { background: {{color.tile.clear}}; }") : QString();
    }
    return QStringLiteral(
        "QWidget { background: transparent; color: {{color.canon.inkSoft}}; }"
        // A right-click menu inherits this sheet but has no ground below it.
        "QMenu { background: {{color.canon.raised}}; color: {{color.canon.ink}};"
        " border: 1px solid {{color.canon.lineHi}}; }"
        "QMenu::item { background: transparent; padding: 3px 17px; border: 1px solid transparent; }"
        "QMenu::item:selected { background: {{color.canon.tabOn|color.canon.control}};"
        " color: {{color.canon.aqua}}; border-color: {{color.canon.cyan}}; }"
        "QMenu::item:disabled { color: {{color.control.unavailable}}; }"
        "QMenu::separator { height: 1px; margin: 4px 8px; background: {{color.canon.line}}; }"
        "QGroupBox { border: 1px solid {{color.canon.line}}; border-radius: 8px; }"
        "QGroupBox::title { color: {{color.canon.cyan}}; }"
        "QPushButton, QToolButton { background: {{color.canon.key|color.canon.control}}; color: {{color.canon.keyInk|color.canon.ink}};"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; padding: 4px 10px; font-weight: 600; }"
        "QPushButton:hover, QToolButton:hover { color: {{color.canon.aqua}}; border-color: {{color.canon.cyan}}; }"
        "QPushButton:pressed, QPushButton:checked, QToolButton:checked { background: {{color.canon.keyOn|color.canon.control}};"
        " color: {{color.canon.keyOnInk|color.canon.ink}}; border-color: {{color.canon.cyan}}; }"
        "QPushButton:disabled, QToolButton:disabled { background: transparent;"
        " color: {{color.control.unavailable}}; border-color: {{color.canon.line}}; }"
        "QPushButton:focus { border: 1px solid {{color.canon.ink}}; }"
        "QLineEdit, QAbstractSpinBox, QComboBox, QPlainTextEdit, QTextEdit, QTextBrowser, QAbstractItemView {"
        " background: {{color.canon.nested}}; color: {{color.canon.ink}};"
        " border: 1px solid {{color.canon.line}}; border-radius: 6px; }"
        "QAbstractItemView::item:selected { background: {{color.canon.tabOn|color.canon.control}};"
        " color: {{color.canon.aqua}}; }"
        // These paint the desktop's highlight under that translucent fill.
        "QTableView, QTreeView { selection-background-color: transparent; }"
        "QLineEdit, QAbstractSpinBox, QPlainTextEdit, QTextEdit, QTextBrowser {"
        " selection-background-color: {{color.canon.cyan}}; selection-color: {{color.canon.onAccent}}; }"
        "QLineEdit:focus, QAbstractSpinBox:focus, QComboBox:focus { border-color: {{color.canon.cyan}}; }"
        "QComboBox::drop-down { border: none; width: 20px; }"
        // A list, not a menu: a menu's frame takes no colors. Its rows look like the menus'.
        "QComboBox { combobox-popup: 0; }"
        "QComboBoxPrivateContainer { background: {{color.canon.nested}}; border: none; }"
        "QComboBox QAbstractItemView { outline: none; }"
        "QComboBox QAbstractItemView::item { min-height: 22px; padding: 0 5px; }"
        "QComboBox QAbstractItemView::item:selected { background: {{color.canon.tabOn|color.canon.control}};"
        " color: {{color.canon.aqua}}; }"
        "QTabWidget::pane { border: 1px solid {{color.canon.line}}; border-radius: 6px; }"
        "QTabBar::tab { background: transparent; color: {{color.canon.muted}}; padding: 6px 14px;"
        " border: 1px solid transparent; border-radius: 6px; }"
        "QTabBar::tab:selected { background: {{color.canon.tabOn|color.canon.control}}; color: {{color.canon.aqua}};"
        " border-color: {{color.canon.cyan}}; }"
        "QHeaderView::section { background: {{color.canon.raised}}; color: {{color.canon.cyan}};"
        " border: none; border-bottom: 1px solid {{color.canon.line}}; padding: 3px 6px; }")
        + comboArrowRule() + canonScrollBarRules() + canonSpinArrowRules() + canonIndicatorRules(scope);
}

GlassGround::GlassGround(QWidget* window, QWidget* body, FramelessWindowTitleBar* titleBar)
    : QWidget(window), m_body(body), m_titleBar(titleBar)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    window->installEventFilter(this);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &GlassGround::refresh);
    connect(&CanonGround::instance(), &CanonGround::changed, this, [this] {
        m_ground = QPixmap();
        update();
    });
    refresh();
}

void GlassGround::prepareWindow(QWidget* window, bool frameless)
{
    // Set the surface type before the window flags replace the native handle.
    // A repeated request for the current frame must leave a live handle alone.
    if (!window->testAttribute(Qt::WA_WState_Created)
        || frameless != window->windowFlags().testFlag(Qt::FramelessWindowHint)) {
        const bool wasClear = window->testAttribute(Qt::WA_TranslucentBackground);
        const bool clear = frameless && active(window);
        window->setAttribute(Qt::WA_TranslucentBackground, clear);
        if (wasClear && !clear) {
            window->setAttribute(Qt::WA_NoSystemBackground, false);   // turning the one above on set it too
        }
    }
}

void GlassGround::dropWindow(QWidget* window)
{
    // QWidget::destroy() is protected.
    struct NativeWindow : QWidget {
        static void drop(QWidget* w) { (w->*(&NativeWindow::destroy))(true, true); }
    };
    NativeWindow::drop(window);
}

void GlassGround::recreateWindow(QWidget* window)
{
    // QWidget::create() is protected.
    struct NativeWindow : QWidget {
        static void make(QWidget* w) { (w->*(&NativeWindow::create))(0, true, true); }
    };
    dropWindow(window);
    NativeWindow::make(window);
}

void GlassGround::remakeWindow(QWidget* window)
{
    const bool clear = window->windowFlags().testFlag(Qt::FramelessWindowHint) && active(window);
    if (clear == window->testAttribute(Qt::WA_TranslucentBackground)) {
        return;
    }
    window->setAttribute(Qt::WA_TranslucentBackground, clear);
    if (!clear) {
        window->setAttribute(Qt::WA_NoSystemBackground, false);   // the line above set it too
    }
    if (window->testAttribute(Qt::WA_WState_Created)) {
        dropWindow(window);
    }
    for (GlassGround* ground : window->findChildren<GlassGround*>(Qt::FindDirectChildrenOnly)) {
        ground->refresh();
    }
}

void GlassGround::refresh()
{
    const bool on = active(parentWidget());
    m_ground = QPixmap();
    setGeometry(parentWidget()->rect());
    setVisible(on || showsArtwork() || parentWidget()->testAttribute(Qt::WA_TranslucentBackground));
    lower();
    if (m_titleBar) {
        m_titleBar->setGlass(on);
        m_titleBar->setOnPanel(showsArtwork());
    }
    auto& tm = ThemeManager::instance();
    // ThemeManager has already resolved the previous template in the new palette.
    if (m_body && m_body->styleSheet() == tm.resolveFor(m_body, m_bodyTemplate)) {
        m_bodyTemplate = bodyRules(m_body);
        tm.applyStyleSheet(m_body, m_bodyTemplate);
    }
    if (m_body && parentWidget()->isWindow()) {
        m_icons.sync(parentWidget(), on);
    }
    update();
}

bool GlassGround::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
        setGeometry(parentWidget()->rect());
    }
    // The dialog's own constructor adds the buttons, after this was made.
    if (m_body && watched == parentWidget() && event->type() == QEvent::Show && parentWidget()->isWindow()) {
        m_icons.sync(parentWidget(), active(parentWidget()));
    }
    return QWidget::eventFilter(watched, event);
}

void GlassGround::paintEvent(QPaintEvent*)
{
    const QWidget* top = parentWidget();
    if (!active(top) && !showsArtwork()) {
        // Opened on glass, now on a theme without it: nothing else paints the
        // ground of a translucent window.
        QPainter(this).fillRect(rect(), m_plain.isValid()
            ? m_plain : ThemeManager::instance().color(top, QStringLiteral("color.background.0")));
        return;
    }
    const bool rounded = top->testAttribute(Qt::WA_TranslucentBackground)
        && top->windowFlags().testFlag(Qt::FramelessWindowHint);
    const qreal radius = rounded ? CanonWindow::kRadius : 0.0;
    const qreal dpr = devicePixelRatioF();
    if (m_ground.size() != size() * dpr || !qFuzzyCompare(m_radius + 1.0, radius + 1.0)) {
        m_radius = radius;
        m_ground = QPixmap(size() * dpr);
        m_ground.setDevicePixelRatio(dpr);
        m_ground.fill(Qt::transparent);
        QPainter p(&m_ground);
        paintCanonGround(p, top, size(), radius);
    }
    QPainter(this).drawPixmap(0, 0, m_ground);
}

}  // namespace AetherSDR
