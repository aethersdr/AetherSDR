#include "ContainerTitleBar.h"
#include "gui/FramelessMoveHelper.h"
#include "gui/HeaderArtwork.h"

#include <QEnterEvent>
#include <QEvent>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPixmap>
#include <QPushButton>
#include <QRadialGradient>
#include <QSignalBlocker>
#include <QTimer>
#include <QtMath>
#include <cmath>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

// Dimmed while the device the gear configures is offline.
constexpr const char* kSettingsBtnStyle =
    "QPushButton { background: transparent; border: none; "
    "color: {{color.titlebar.applet.glyph}}; font-size: 13px; padding: 0px; } "
    "QPushButton:hover { color: {{color.titlebar.applet.glyph.hover}}; } "
    "QPushButton:disabled { color: {{color.titlebar.applet.glyph.disabled}}; }";

constexpr int kDragThresholdPx = 6;
constexpr int kGripReservePx = 15;   // left margin + painted 2x3 grip dots

QIcon buildActionIcon(const QColor& stroke, auto drawGlyph)
{
    QIcon icon;
    for (const qreal dpr : {1.0, 2.0, 3.0}) {
        const int sz = int(qRound(14.0 * dpr));
        QPixmap pm(sz, sz);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(stroke, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        drawGlyph(p);
        p.end();
        icon.addPixmap(pm);
    }
    return icon;
}

QIcon buildPopOutGlyph(const QColor& stroke)
{
    return buildActionIcon(stroke, [](QPainter& p) {
        p.drawRoundedRect(QRectF(2.5, 4.5, 6.2, 6.2), 1.0, 1.0);
        p.drawLine(QPointF(5.6, 2.5), QPointF(11.0, 2.5));
        p.drawLine(QPointF(11.0, 2.5), QPointF(11.0, 7.9));
    });
}

QIcon buildReturnGlyph(const QColor& stroke)
{
    return buildActionIcon(stroke, [](QPainter& p) {
        p.drawLine(QPointF(10.5, 3.5), QPointF(3.5, 10.5));
        p.drawLine(QPointF(3.5, 5.5), QPointF(3.5, 10.5));
        p.drawLine(QPointF(3.5, 10.5), QPointF(8.5, 10.5));
    });
}

QIcon buildCloseGlyph(const QColor& stroke)
{
    return buildActionIcon(stroke, [](QPainter& p) {
        p.drawLine(QPointF(3.8, 3.8), QPointF(10.2, 10.2));
        p.drawLine(QPointF(10.2, 3.8), QPointF(3.8, 10.2));
    });
}

QIcon buildSettingsGlyph(const QColor& enabledStroke, const QColor& disabledStroke)
{
    auto renderFor = [](const QColor& stroke, qreal dpr) {
        const int sz = int(qRound(14.0 * dpr));
        QPixmap pm(sz, sz);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QPointF c(7.0, 7.0);
        // Six radial teeth + outer gear ring + inner hub
        p.setPen(QPen(stroke, 1.35, Qt::SolidLine, Qt::RoundCap));
        for (int i = 0; i < 6; ++i) {
            const qreal a = i * (M_PI / 3.0);
            const QPointF p1(c.x() + std::cos(a) * 3.6, c.y() + std::sin(a) * 3.6);
            const QPointF p2(c.x() + std::cos(a) * 5.2, c.y() + std::sin(a) * 5.2);
            p.drawLine(p1, p2);
        }
        p.setPen(QPen(stroke, 1.25));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(c, 3.1, 3.1);
        p.setPen(Qt::NoPen);
        p.setBrush(stroke);
        p.drawEllipse(c, 1.05, 1.05);
        p.end();
        return pm;
    };
    QIcon icon;
    for (const qreal dpr : {1.0, 2.0, 3.0}) {
        icon.addPixmap(renderFor(enabledStroke, dpr), QIcon::Normal);
        icon.addPixmap(renderFor(disabledStroke, dpr), QIcon::Disabled);
    }
    return icon;
}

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
    auto& tm = ThemeManager::instance();
    const bool is2027 = tm.value(this, QStringLiteral("style.chrome"))
        == QLatin1String("2027");
    const QColor color = tm.color(this,
        m_source == Source::Offline ? QStringLiteral("color.titlebar.applet.link.offline")
        : m_source == Source::Radio ? QStringLiteral("color.titlebar.applet.link.relayed")
                                    : QStringLiteral("color.titlebar.applet.link.direct"));
    const QPointF center = QRectF(rect()).center();

    // On 2027, keep a soft ambient resting halo while online so the indicator
    // reads as a lit LED embedded in the Frosted Obsidian rail.
    const qreal ambientGlow = (is2027 && m_source != Source::Offline) ? 0.28 : 0.0;
    const qreal glowStrength = qMax(ambientGlow, 0.8 * m_pulseLevel * m_pulseLevel);
    if (glowStrength > 0.0) {
        const qreal radius = kLightSizePx / 2.0;
        QColor inner = color;
        inner.setAlphaF(glowStrength);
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
        if (is2027) {
            // Subtle dark housing ring + tiny top-left specular glint.
            QColor bezel = tm.color(this, QStringLiteral("color.appletHeader.bottomLine"));
            if (bezel.isValid()) {
                bezel.setAlphaF(0.65);
                p.setPen(QPen(bezel, 0.75));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(center, r + 0.15, r + 0.15);
            }
            if (m_source != Source::Offline) {
                QColor glint = tm.color(this, QStringLiteral("color.appletHeader.titleHover"));
                glint.setAlphaF(0.65);
                p.setPen(Qt::NoPen);
                p.setBrush(glint);
                p.drawEllipse(center + QPointF(-1.8, -1.8), 0.7, 0.7);
            }
        }
    }
}

ContainerTitleBar::ContainerTitleBar(const QString& title, QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("titlebar"));
    setFixedHeight(kHeight);
    setCursor(Qt::OpenHandCursor);
    setAttribute(Qt::WA_Hover, true);
    setAttribute(Qt::WA_OpaquePaintEvent, true);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(kGripReservePx, 0, 4, 0);
    layout->setSpacing(3);

    // Addressable from the automation bridge as "<container>/containerTitleBar"
    // (#3646 pattern, same scoping as the buttons below) — the canvas
    // live-move gesture starts from THIS widget's mouse handlers, so a
    // bridge drag has to be able to land here, not on the container.
    setAccessibleName(QStringLiteral("containerTitleBar"));

    m_titleLabel = new QLabel(title);
    QFont titleFont = ThemeManager::instance().font(this, QStringLiteral("font.family.ui"));
    titleFont.setPixelSize(12);
    titleFont.setWeight(QFont::DemiBold);
    m_titleLabel->setFont(titleFont);
    layout->addWidget(m_titleLabel);
    layout->addStretch();

    m_pinBtn = new QPushButton(QString::fromUtf8("\xf0\x9f\x93\x8c"));  // 📌
    m_pinBtn->setFixedSize(16, 16);
    m_pinBtn->setCheckable(true);
    // Accessible names so the agent automation bridge can drive the
    // title-bar controls (scoped by the container's objectName). (#3646)
    m_pinBtn->setAccessibleName(QStringLiteral("containerPin"));
    m_pinBtn->setToolTip("Always on top");
    m_pinBtn->setCursor(Qt::PointingHandCursor);
    m_pinBtn->setVisible(false);  // shown only in float mode
    connect(m_pinBtn, &QPushButton::toggled, this,
            [this](bool on) {
                m_alwaysOnTop = on;
                emit alwaysOnTopToggled(on);
            });
    layout->addWidget(m_pinBtn);

    m_floatBtn = new QPushButton(this);
    m_floatBtn->setFixedSize(16, 16);
    m_floatBtn->setIconSize(QSize(13, 13));
    m_floatBtn->setAccessibleName(QStringLiteral("containerFloatToggle"));
    m_floatBtn->setToolTip("Pop out into a floating window");
    m_floatBtn->setCursor(Qt::PointingHandCursor);
    connect(m_floatBtn, &QPushButton::clicked,
            this, &ContainerTitleBar::floatToggleClicked);
    layout->addWidget(m_floatBtn);

    m_closeBtn = new QPushButton(this);
    m_closeBtn->setFixedSize(16, 16);
    m_closeBtn->setIconSize(QSize(13, 13));
    m_closeBtn->setAccessibleName(QStringLiteral("containerClose"));
    m_closeBtn->setToolTip("Hide this container");
    m_closeBtn->setCursor(Qt::PointingHandCursor);
    connect(m_closeBtn, &QPushButton::clicked,
            this, &ContainerTitleBar::closeClicked);
    layout->addWidget(m_closeBtn);

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &ContainerTitleBar::refreshTheme);
    refreshTheme();
}

void ContainerTitleBar::refreshTheme()
{
    auto& tm = ThemeManager::instance();
    const bool is2027 = tm.value(this, QStringLiteral("style.chrome"))
        == QLatin1String("2027");
    const QString titleToken = m_hovered
        ? QStringLiteral("{{color.appletHeader.titleHover}}")
        : QStringLiteral("{{color.appletHeader.title}}");
    const int titlePx = is2027 ? 12 : 10;
    const int titleWeight = is2027 ? 600 : 700;
    tm.applyStyleSheet(
        m_titleLabel,
        QStringLiteral(
            "QLabel { background: transparent; color: %1; font-size: %2px; font-weight: %3; }")
            .arg(titleToken).arg(titlePx).arg(titleWeight));

    const QString iconBtnSheet = QStringLiteral(
        "QPushButton { background: transparent; border: none; border-radius: 8px; padding: 0px; }"
        "QPushButton:hover { background: {{color.appletHeader.iconHoverBg}}; }");
    tm.applyStyleSheet(m_floatBtn, iconBtnSheet);
    tm.applyStyleSheet(m_closeBtn, iconBtnSheet);
    if (m_settingsBtn) {
        tm.applyStyleSheet(m_settingsBtn, is2027 ? iconBtnSheet
                                                 : QString::fromLatin1(kSettingsBtnStyle));
    }
    tm.applyStyleSheet(
        m_pinBtn,
        QStringLiteral(
            "QPushButton { background: transparent; border: none; border-radius: 8px;"
            " color: {{color.appletHeader.icon}}; font-size: 10px; padding: 0px; }"
            "QPushButton:hover { background: {{color.appletHeader.iconHoverBg}};"
            " color: {{color.appletHeader.iconHover}}; }"
            "QPushButton:checked { color: {{color.appletHeader.pinChecked}}; }"));
    refreshActionIcons();
    update();
}

void ContainerTitleBar::refreshActionIcons()
{
    auto& tm = ThemeManager::instance();
    const QColor stroke = tm.color(
        this, m_hovered ? QStringLiteral("color.appletHeader.iconHover")
                        : QStringLiteral("color.appletHeader.icon"));
    if (m_floatBtn) {
        m_floatBtn->setIcon((m_isFloating || m_onCanvas)
            ? buildReturnGlyph(stroke)
            : buildPopOutGlyph(stroke));
    }
    if (m_closeBtn) {
        m_closeBtn->setIcon(buildCloseGlyph(stroke));
    }
    if (m_settingsBtn) {
        const bool is2027 = tm.value(this, QStringLiteral("style.chrome"))
            == QLatin1String("2027");
        if (is2027) {
            const QColor disabledStroke = tm.color(
                this, QStringLiteral("color.titlebar.applet.glyph.disabled"));
            m_settingsBtn->setText(QString());
            m_settingsBtn->setIcon(buildSettingsGlyph(stroke, disabledStroke));
            m_settingsBtn->setIconSize(QSize(13, 13));
        } else {
            m_settingsBtn->setIcon(QIcon());
            m_settingsBtn->setText(QString::fromUtf8("\xe2\x9a\x99"));  // ⚙
        }
    }
}

QPushButton* ContainerTitleBar::addSettingsButton(const QString& accessibleName)
{
    if (m_settingsBtn) return m_settingsBtn;

    m_settingsBtn = new QPushButton(this);
    m_settingsBtn->setFixedSize(16, 16);
    m_settingsBtn->setObjectName(QStringLiteral("containerSettings"));
    m_settingsBtn->setAccessibleName(accessibleName);
    m_settingsBtn->setCursor(Qt::PointingHandCursor);
    auto* bar = static_cast<QHBoxLayout*>(layout());
    bar->insertWidget(bar->indexOf(m_floatBtn), m_settingsBtn);
    setTabOrder(m_pinBtn, m_settingsBtn);
    setTabOrder(m_settingsBtn, m_floatBtn);
    refreshTheme();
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
    m_floatBtn->setToolTip(isFloating
        ? "Return to panel"
        : "Pop out into a floating window");
    // Return already covers "close + dock" while floating, so the redundant
    // × button hides itself in float mode and reappears when docked.
    if (m_closeBtn) m_closeBtn->setVisible(m_closeAllowed && !isFloating);
    // The pin makes no sense for in-panel containers — only show it
    // when this container hosts an actual top-level window.
    if (m_pinBtn) m_pinBtn->setVisible(isFloating);
    refreshActionIcons();
}

void ContainerTitleBar::setCanvasState(bool onCanvas)
{
    m_onCanvas = onCanvas;
    if (!onCanvas) {
        refreshActionIcons();
        return;   // setFloatingState() repaints the other states
    }

    // On the canvas the one-button affordance means "back to the panel".
    // Floating from the canvas is deliberately a two-step (return, then
    // pop out) so there is exactly one reparent path per transition.
    m_floatBtn->setToolTip(QStringLiteral("Return to panel"));
    if (m_closeBtn) m_closeBtn->setVisible(m_closeAllowed);
    if (m_pinBtn)   m_pinBtn->setVisible(false);
    refreshActionIcons();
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

void ContainerTitleBar::enterEvent(QEnterEvent* ev)
{
    m_hovered = true;
    refreshTheme();
    QWidget::enterEvent(ev);
}

void ContainerTitleBar::leaveEvent(QEvent* ev)
{
    m_hovered = false;
    refreshTheme();
    QWidget::leaveEvent(ev);
}

void ContainerTitleBar::paintEvent(QPaintEvent* ev)
{
    Q_UNUSED(ev);
    auto& tm = ThemeManager::instance();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const qreal w = width();
    const qreal h = height();

    // A Plasma Style draws the strip of an applet, which lies on its panel.
    const bool artwork = !testAttribute(Qt::WA_OpaquePaintEvent)
        && HeaderArtwork::paint(p, this, true);

    // 1. Frosted Obsidian sapphire-glass 3-stop sheen.
    QLinearGradient bg(0.0, 0.0, 0.0, h);
    bg.setColorAt(0.0, tm.color(this, m_hovered
        ? QStringLiteral("color.appletHeader.hoverTop")
        : QStringLiteral("color.appletHeader.gradientTop")));
    bg.setColorAt(0.55, tm.color(this, m_hovered
        ? QStringLiteral("color.appletHeader.hoverMid")
        : QStringLiteral("color.appletHeader.gradientMid")));
    bg.setColorAt(1.0, tm.color(this, m_hovered
        ? QStringLiteral("color.appletHeader.hoverBottom")
        : QStringLiteral("color.appletHeader.gradientBottom")));
    p.fillRect(QRectF(0.0, 0.0, w, h), bg);   // on a panel: clear but for the hover

    // 2. Subtle ambient cobalt sheen behind the header text.
    QColor bloom = tm.color(this, QStringLiteral("color.appletHeader.bloom"));
    if (!artwork && bloom.isValid() && bloom.alpha() > 0) {
        if (m_hovered) {
            bloom.setAlphaF(qMin(1.0, bloom.alphaF() * 1.5));
        }
        QColor clear = bloom;
        clear.setAlpha(0);
        QRadialGradient glow(QPointF(w * 0.35, h * 0.4), qMax<qreal>(w * 0.45, 72.0));
        glow.setColorAt(0.0, bloom);
        glow.setColorAt(1.0, clear);
        p.fillRect(QRectF(0.0, 0.0, w, h), glow);
    }

    // 3. 1 px frosted top specular rim peaking softly in the middle.
    if (!artwork && w > 0.0) {
        QLinearGradient topLine(0.0, 0.0, w, 0.0);
        topLine.setColorAt(0.0, tm.color(this, QStringLiteral("color.appletHeader.topLineStart")));
        topLine.setColorAt(0.50, tm.color(this, QStringLiteral("color.appletHeader.topLineMid")));
        topLine.setColorAt(1.0, tm.color(this, QStringLiteral("color.appletHeader.topLineEnd")));
        p.fillRect(QRectF(0.0, 0.0, w, 1.0), topLine);
    }

    // 4. Subtle bottom rail separator.
    if (!artwork) {
        p.fillRect(QRectF(0.0, h - 1.0, w, 1.0),
                   tm.color(this, QStringLiteral("color.appletHeader.bottomLine")));
    }

    // 5. Crisp painted 2x3 grip dots.
    const QColor gripColor = tm.color(
        this, m_hovered ? QStringLiteral("color.appletHeader.gripHover")
                        : QStringLiteral("color.appletHeader.grip"));
    p.setPen(Qt::NoPen);
    p.setBrush(gripColor);
    const qreal topY = (h - 6.8) * 0.5;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 2; ++col) {
            p.drawEllipse(QPointF(6.5 + col * 3.2, topY + row * 3.4), 0.9, 0.9);
        }
    }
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
