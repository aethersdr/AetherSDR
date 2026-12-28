#include "ContainerTitleBar.h"
#include "gui/FramelessMoveHelper.h"

#include <QHBoxLayout>
#include <QGuiApplication>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRadialGradient>
#include <QSignalBlocker>
#include <QTimer>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

constexpr const char* kBarStyle =
    "QWidget { background: qlineargradient(x1:0,y1:0,x2:0,y2:1,"
    "stop:0 #5a7494, stop:0.5 #384e68, stop:1 #1e2e3e); "
    "border-bottom: 1px solid #0a1a28; }";

constexpr const char* kTitleStyle =
    "QLabel { background: transparent; color: #e0ecf4; "
    "font-size: 10px; font-weight: bold; }";

constexpr const char* kBtnStyle =
    "QPushButton { background: transparent; border: none; "
    "color: #c8d8e8; font-size: 11px; font-weight: bold; "
    "padding: 0px 4px; } "
    "QPushButton:hover { color: #ffffff; }";

// Same as kBtnStyle but with an explicit "checked" colour so an
// engaged pin reads visibly different from an idle one.
constexpr const char* kPinBtnStyle =
    "QPushButton { background: transparent; border: none; "
    "color: #c8d8e8; font-size: 11px; font-weight: bold; "
    "padding: 0px 4px; } "
    "QPushButton:hover { color: #ffffff; } "
    "QPushButton:checked { color: #ffd166; }";

// Float-toggle button gets a larger font-size than its siblings so
// the ⧉ glyph reads clearly at small sizes — at 11px the two-square
// detail blurs together. The button box is bumped to 18×18 to fit the
// taller glyph without clipping.
constexpr const char* kFloatBtnStyle =
    "QPushButton { background: transparent; border: none; "
    "color: #c8d8e8; font-size: 15px; font-weight: bold; "
    "padding: 0px 4px; } "
    "QPushButton:hover { color: #ffffff; }";

// The bar is dark in every theme, and so are these tokens' grounds. Dimmed
// while the device the gear configures is offline.
constexpr const char* kSettingsBtnStyle =
    "QPushButton { background: transparent; border: none; "
    "color: {{color.titlebar.applet.glyph}}; font-size: 13px; padding: 0px; } "
    "QPushButton:hover { color: {{color.titlebar.applet.glyph.hover}}; } "
    "QPushButton:disabled { color: {{color.titlebar.applet.glyph.disabled}}; }";

constexpr int kDragThresholdPx = 6;

// Match the active radio tab's dot (RadioTabBar). The glow is limited to the
// height of this bar.
constexpr int   kLightSizePx     = 16;
constexpr qreal kLightDotPx      = 7.0;
constexpr int   kLightDecayMs    = 850;
constexpr int   kLightTickMs     = 80;
constexpr int   kLightAlarmMs    = 500;
constexpr int   kLightMinPulseMs = 950;

} // namespace

ContainerStatusLight::ContainerStatusLight(QWidget* parent)
    : QLabel(parent)
{
    setObjectName(QStringLiteral("containerStatusLight"));
    // Not the bar's own ground and bottom border.
    ThemeManager::instance().applyStyleSheet(
        this, QStringLiteral("QLabel { background: transparent; border: none; }"));
    setFixedSize(kLightSizePx, kLightSizePx);
    m_pulseTimer.setInterval(kLightTickMs);
    connect(&m_pulseTimer, &QTimer::timeout, this, [this]() {
        m_pulseLevel = qMax(0.0, m_pulseLevel - qreal(kLightTickMs) / kLightDecayMs);
        if (m_pulseLevel <= 0.0) m_pulseTimer.stop();
        update();
    });
    m_alarmTimer.setInterval(kLightAlarmMs);
    connect(&m_alarmTimer, &QTimer::timeout, this, [this]() {
        m_alarmLit = !m_alarmLit;
        update();
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, qOverload<>(&QWidget::update));
}

void ContainerStatusLight::setSource(PeripheralConnectionSource::Source source,
                                     const PeripheralConnectionSource::Text& text, bool lost)
{
    // Applets call this on every device report; a screen reader hears changes only.
    if (accessibleName() != text.accessibleName) setAccessibleName(text.accessibleName);
    if (accessibleDescription() != text.description) setAccessibleDescription(text.description);
    setToolTip(text.description);
    const bool alarm = lost && source == PeripheralConnectionSource::Source::Offline;
    if (m_source == source && m_alarm == alarm) return;
    m_source = source;
    m_alarm = alarm;
    m_sincePulse.invalidate();
    m_pulseLevel = 0.0;
    m_pulseTimer.stop();
    updateAlarmTimer();
    update();
}

void ContainerStatusLight::pulse()
{
    if (!m_blinkEnabled || !m_shown || m_source == PeripheralConnectionSource::Source::Offline
        || (m_sincePulse.isValid() && m_sincePulse.elapsed() < kLightMinPulseMs)) {
        return;
    }
    m_sincePulse.start();
    m_pulseLevel = 1.0;
    m_pulseTimer.start();
    update();
}

void ContainerStatusLight::setBlinkEnabled(bool on)
{
    if (m_blinkEnabled == on) return;
    m_blinkEnabled = on;
    if (!on) {
        m_pulseTimer.stop();
        m_pulseLevel = 0.0;
    }
    updateAlarmTimer();
    update();
}

void ContainerStatusLight::updateAlarmTimer()
{
    if (m_alarm && m_blinkEnabled && m_shown) {
        if (!m_alarmTimer.isActive()) m_alarmTimer.start();
    } else {
        m_alarmTimer.stop();
        m_alarmLit = true;
    }
}

void ContainerStatusLight::showEvent(QShowEvent* ev)
{
    QLabel::showEvent(ev);
    m_shown = true;
    updateAlarmTimer();
}

void ContainerStatusLight::hideEvent(QHideEvent* ev)
{
    QLabel::hideEvent(ev);
    m_shown = false;
    m_pulseTimer.stop();
    m_pulseLevel = 0.0;
    updateAlarmTimer();
}

void ContainerStatusLight::paintEvent(QPaintEvent*)
{
    using PeripheralConnectionSource::Source;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor color = ThemeManager::instance().color(this,
        m_source == Source::Offline ? QStringLiteral("color.titlebar.applet.link.offline")
        : m_source == Source::Radio ? QStringLiteral("color.titlebar.applet.link.relayed")
                                    : QStringLiteral("color.titlebar.applet.link.direct"));
    const QPointF center = QRectF(rect()).center();

    if (m_pulseLevel > 0.0) {
        const qreal radius = kLightSizePx / 2.0;
        QColor inner = color;
        // Stronger than the radio tab's glow, which has more room to spread.
        inner.setAlphaF(0.8 * m_pulseLevel * m_pulseLevel);
        QColor outer = color;
        outer.setAlphaF(0.0);
        QRadialGradient glow(center, radius);
        glow.setColorAt(0.0, inner);
        glow.setColorAt(kLightDotPx / kLightSizePx, inner);
        glow.setColorAt(1.0, outer);
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawEllipse(center, radius, radius);
    }

    const qreal r = kLightDotPx / 2.0;
    if (m_alarm && !m_alarmLit) {
        // A hollow ring, so the light never disappears.
        p.setPen(QPen(color, 1));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(center, r - 0.5, r - 0.5);
    } else {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawEllipse(center, r, r);
    }
}

ContainerTitleBar::ContainerTitleBar(const QString& title, QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("titlebar"));
    setFixedHeight(kHeight);
    setCursor(Qt::OpenHandCursor);
    setAttribute(Qt::WA_StyledBackground, true);
    setStyleSheet(kBarStyle);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(6, 0, 2, 0);
    layout->setSpacing(4);

    // Drag grip glyph (⋮⋮) — purely decorative; actual drag events
    // come from mouseMoveEvent on the bar as a whole.
    // Addressable from the automation bridge as "<container>/containerTitleBar"
    // (#3646 pattern, same scoping as the buttons below) — the canvas
    // live-move gesture starts from THIS widget's mouse handlers, so a
    // bridge drag has to be able to land here, not on the container.
    setAccessibleName(QStringLiteral("containerTitleBar"));

    auto* grip = new QLabel(QString::fromUtf8("\xe2\x8b\xae\xe2\x8b\xae"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(grip, "QLabel { background: transparent; color: {{color.text.secondary}}; font-size: 10px; }");
    layout->addWidget(grip);

    m_titleLabel = new QLabel(title);
    m_titleLabel->setStyleSheet(kTitleStyle);
    layout->addWidget(m_titleLabel);
    layout->addStretch();

    m_pinBtn = new QPushButton(QString::fromUtf8("\xf0\x9f\x93\x8c"));  // 📌
    m_pinBtn->setStyleSheet(kPinBtnStyle);
    m_pinBtn->setFixedSize(16, 16);
    m_pinBtn->setCheckable(true);
    // Accessible names so the agent automation bridge can drive the
    // title-bar controls (scoped by the container's objectName). (#3646)
    m_pinBtn->setAccessibleName(QStringLiteral("containerPin"));
    m_pinBtn->setToolTip("Always on top");
    m_pinBtn->setCursor(Qt::ArrowCursor);
    m_pinBtn->setVisible(false);  // shown only in float mode
    connect(m_pinBtn, &QPushButton::toggled, this,
            [this](bool on) {
                m_alwaysOnTop = on;
                emit alwaysOnTopToggled(on);
            });
    layout->addWidget(m_pinBtn);

    m_floatBtn = new QPushButton(QString::fromUtf8("\xe2\xa7\x89"));  // ⧉ two joined squares (#2430 follow-up)
    m_floatBtn->setStyleSheet(kFloatBtnStyle);
    m_floatBtn->setFixedSize(18, 18);
    m_floatBtn->setAccessibleName(QStringLiteral("containerFloatToggle"));
    m_floatBtn->setToolTip("Pop out into a floating window");
    m_floatBtn->setCursor(Qt::ArrowCursor);
    connect(m_floatBtn, &QPushButton::clicked,
            this, &ContainerTitleBar::floatToggleClicked);
    layout->addWidget(m_floatBtn);

    m_closeBtn = new QPushButton(QString::fromUtf8("\xc3\x97"));  // ×
    m_closeBtn->setStyleSheet(kBtnStyle);
    m_closeBtn->setFixedSize(16, 16);
    m_closeBtn->setAccessibleName(QStringLiteral("containerClose"));
    m_closeBtn->setToolTip("Hide this container");
    m_closeBtn->setCursor(Qt::ArrowCursor);
    connect(m_closeBtn, &QPushButton::clicked,
            this, &ContainerTitleBar::closeClicked);
    layout->addWidget(m_closeBtn);
}

QPushButton* ContainerTitleBar::addSettingsButton(const QString& accessibleName)
{
    if (m_settingsBtn) return m_settingsBtn;

    m_settingsBtn = new QPushButton(QString::fromUtf8("\xe2\x9a\x99"), this);  // ⚙
    ThemeManager::instance().applyStyleSheet(m_settingsBtn, QString::fromLatin1(kSettingsBtnStyle));
    m_settingsBtn->setFixedSize(16, 16);
    m_settingsBtn->setObjectName(QStringLiteral("containerSettings"));
    m_settingsBtn->setAccessibleName(accessibleName);
    m_settingsBtn->setCursor(Qt::ArrowCursor);
    auto* bar = static_cast<QHBoxLayout*>(layout());
    bar->insertWidget(bar->indexOf(m_floatBtn), m_settingsBtn);
    setTabOrder(m_pinBtn, m_settingsBtn);
    setTabOrder(m_settingsBtn, m_floatBtn);
    return m_settingsBtn;
}

ContainerStatusLight* ContainerTitleBar::addStatusLight()
{
    if (!m_statusLight) {
        m_statusLight = new ContainerStatusLight(this);
        auto* bar = static_cast<QHBoxLayout*>(layout());
        bar->insertWidget(bar->indexOf(m_titleLabel) + 1, m_statusLight);
    }
    return m_statusLight;
}

void ContainerTitleBar::setTitle(const QString& title)
{
    if (m_titleLabel) m_titleLabel->setText(title);
}

QString ContainerTitleBar::title() const
{
    return m_titleLabel ? m_titleLabel->text() : QString();
}

void ContainerTitleBar::setFloatingState(bool isFloating)
{
    m_isFloating = isFloating;
    // "↙" when floating (to dock) / "⧉" when docked (to float).
    // Single-line "⚊" was unclear; the double-square "⧉" is the
    // canonical "open in new window" affordance and reads as pop-out
    // at a glance.
    m_floatBtn->setText(isFloating
        ? QString::fromUtf8("\xe2\x86\x99")
        : QString::fromUtf8("\xe2\xa7\x89"));
    m_floatBtn->setToolTip(isFloating
        ? "Return to panel"
        : "Pop out into a floating window");
    // ↙ already covers "close + dock" while floating, so the redundant
    // × button hides itself in float mode and reappears when docked.
    if (m_closeBtn) m_closeBtn->setVisible(m_closeAllowed && !isFloating);
    // The pin makes no sense for in-panel containers — only show it
    // when this container hosts an actual top-level window.
    if (m_pinBtn) m_pinBtn->setVisible(isFloating);
}

void ContainerTitleBar::setCanvasState(bool onCanvas)
{
    m_onCanvas = onCanvas;
    if (!onCanvas) return;   // setFloatingState() repaints the other states

    // On the canvas the one-button affordance means "back to the panel".
    // Floating from the canvas is deliberately a two-step (return, then
    // pop out) so there is exactly one reparent path per transition.
    m_floatBtn->setText(QString::fromUtf8("\xe2\x86\x99"));   // same ↙ as float-mode dock
    m_floatBtn->setToolTip(QStringLiteral("Return to panel"));
    if (m_closeBtn) m_closeBtn->setVisible(m_closeAllowed);
    if (m_pinBtn)   m_pinBtn->setVisible(false);
}

void ContainerTitleBar::setAlwaysOnTopState(bool on)
{
    m_alwaysOnTop = on;
    if (!m_pinBtn) return;
    QSignalBlocker blocker(m_pinBtn);
    m_pinBtn->setChecked(on);
}

void ContainerTitleBar::setCloseButtonVisible(bool visible)
{
    m_closeAllowed = visible;
    if (m_closeBtn) m_closeBtn->setVisible(visible && !m_isFloating);
}

void ContainerTitleBar::mousePressEvent(QMouseEvent* ev)
{
    if (ev->button() != Qt::LeftButton) { QWidget::mousePressEvent(ev); return; }
    if (m_isFloating) {
        FramelessMoveHelper::start(this, ev);
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    m_pressed = true;
    m_pressPos = ev->globalPosition().toPoint();
    setCursor(Qt::ClosedHandCursor);
    ev->accept();
}

void ContainerTitleBar::mouseMoveEvent(QMouseEvent* ev)
{
    if (m_isFloating && FramelessMoveHelper::move(this, ev)) {
        return;
    }
    if (!m_pressed || !(ev->buttons() & Qt::LeftButton)) {
        QWidget::mouseMoveEvent(ev);
        return;
    }
    const QPoint g = ev->globalPosition().toPoint();

    // Canvas: a live gesture, not a QDrag.  The item follows the cursor via
    // the canvas gesture session; the ghost-drag path below never runs.
    if (m_onCanvas) {
        if (!m_canvasDragging) {
            if ((g - m_pressPos).manhattanLength() < kDragThresholdPx) return;
            m_canvasDragging = true;
            emit canvasDragBegan(m_pressPos);
        }
        emit canvasDragMoved(g);
        return;
    }

    if ((g - m_pressPos).manhattanLength() < kDragThresholdPx) return;
    // Let the owner handle the actual QDrag — Phase 1 just signals
    // that the user moved past the drag threshold.  Phases 3 / 4
    // hook reorder into this.
    emit dragStartRequested(g);
    m_pressed = false;
    setCursor(Qt::OpenHandCursor);
}

void ContainerTitleBar::mouseReleaseEvent(QMouseEvent* ev)
{
    if (m_isFloating) {
        FramelessMoveHelper::finish(this, ev);
        setCursor(Qt::OpenHandCursor);
        return;
    }
    if (m_canvasDragging) {
        m_canvasDragging = false;
        m_pressed = false;
        setCursor(Qt::OpenHandCursor);
        emit canvasDragEnded(ev->globalPosition().toPoint());
        ev->accept();
        return;
    }
    QWidget::mouseReleaseEvent(ev);
    if (ev->button() == Qt::LeftButton) {
        QTimer::singleShot(0, this, [this]() {
            if (!m_isFloating && m_pressed
                && !(QGuiApplication::mouseButtons() & Qt::LeftButton)) {
                m_pressed = false;
                setCursor(Qt::OpenHandCursor);
            }
        });
    }
}

} // namespace AetherSDR
