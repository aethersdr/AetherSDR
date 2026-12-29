#include "ContainerTitleBar.h"
#include "gui/FramelessMoveHelper.h"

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
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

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

} // namespace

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
    p.fillRect(QRectF(0.0, 0.0, w, h), bg);

    // 2. Subtle ambient cobalt sheen behind the header text.
    QColor bloom = tm.color(this, QStringLiteral("color.appletHeader.bloom"));
    if (bloom.isValid() && bloom.alpha() > 0) {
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
    if (w > 0.0) {
        QLinearGradient topLine(0.0, 0.0, w, 0.0);
        topLine.setColorAt(0.0, tm.color(this, QStringLiteral("color.appletHeader.topLineStart")));
        topLine.setColorAt(0.50, tm.color(this, QStringLiteral("color.appletHeader.topLineMid")));
        topLine.setColorAt(1.0, tm.color(this, QStringLiteral("color.appletHeader.topLineEnd")));
        p.fillRect(QRectF(0.0, 0.0, w, 1.0), topLine);
    }

    // 4. Subtle bottom rail separator.
    p.fillRect(QRectF(0.0, h - 1.0, w, 1.0),
               tm.color(this, QStringLiteral("color.appletHeader.bottomLine")));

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
