#include "FramelessWindowTitleBar.h"
#include "FramelessMoveHelper.h"
#include "HeaderArtwork.h"
#include "core/ThemeManager.h"

#include <QEnterEvent>
#include <QEvent>
#include <QFont>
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
#include <QtMath>

namespace AetherSDR {

namespace {

constexpr int kBarHeightPx   = 20;
constexpr int kGripReservePx = 15;   // left margin + painted 2x3 grip dots
constexpr int kGlassHeightPx = 40;   // a CanonWindow header's
constexpr int kGlassMarginPx = 16;

QIcon buildBarActionIcon(const QColor& stroke, auto drawGlyph)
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

QIcon buildMinGlyph(const QColor& stroke)
{
    return buildBarActionIcon(stroke, [](QPainter& p) {
        p.drawLine(QPointF(3.5, 7.5), QPointF(10.5, 7.5));
    });
}

QIcon buildMaxGlyph(const QColor& stroke)
{
    return buildBarActionIcon(stroke, [](QPainter& p) {
        p.drawRoundedRect(QRectF(3.5, 3.5, 7.0, 7.0), 1.0, 1.0);
    });
}

QIcon buildCloseGlyph(const QColor& stroke)
{
    return buildBarActionIcon(stroke, [](QPainter& p) {
        p.drawLine(QPointF(3.8, 3.8), QPointF(10.2, 10.2));
        p.drawLine(QPointF(10.2, 3.8), QPointF(3.8, 10.2));
    });
}

} // namespace

FramelessWindowTitleBar::FramelessWindowTitleBar(const QString& title, QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("titlebar"));
    setFixedHeight(kBarHeightPx);
    setAttribute(Qt::WA_Hover, true);
    setAttribute(Qt::WA_OpaquePaintEvent, true);

    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(kGripReservePx, 0, 4, 0);
    row->setSpacing(3);

    m_titleLabel = new QLabel(title, this);
    QFont titleFont = ThemeManager::instance().font(this, QStringLiteral("font.family.ui"));
    titleFont.setPixelSize(12);
    titleFont.setWeight(QFont::DemiBold);
    m_titleLabel->setFont(titleFont);
    row->addWidget(m_titleLabel);
    row->addStretch();

    auto configureButton = [](QPushButton* btn, const QString& tip) {
        btn->setFixedSize(16, 16);
        btn->setIconSize(QSize(13, 13));
        btn->setCursor(Qt::PointingHandCursor);
        btn->setToolTip(tip);
        btn->setAccessibleName(tip);
        // Title-bar buttons must never become the dialog's default button, or
        // pressing Return in a text field would trigger them (on macOS this
        // minimized the window). Keep them out of the Return/Tab focus chain.
        btn->setAutoDefault(false);
        btn->setDefault(false);
        btn->setFocusPolicy(Qt::NoFocus);
    };

    m_minBtn = new QPushButton(this);
    configureButton(m_minBtn, QStringLiteral("Minimize"));
    connect(m_minBtn, &QPushButton::clicked, this, [this] {
        if (auto* w = window()) {
            w->showMinimized();
        }
    });
    row->addWidget(m_minBtn);

    m_maxBtn = new QPushButton(this);
    configureButton(m_maxBtn, QStringLiteral("Maximize"));
    connect(m_maxBtn, &QPushButton::clicked, this, [this] {
        if (auto* w = window()) {
            if (w->isMaximized()) {
                w->showNormal();
            } else {
                w->showMaximized();
            }
        }
    });
    row->addWidget(m_maxBtn);

    m_closeBtn = new QPushButton(this);
    configureButton(m_closeBtn, QStringLiteral("Close"));
    connect(m_closeBtn, &QPushButton::clicked, this, [this] {
        if (auto* w = window()) {
            w->close();
        }
    });
    row->addWidget(m_closeBtn);

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &FramelessWindowTitleBar::refreshTheme);
    refreshTheme();
}

void FramelessWindowTitleBar::setCloseOnly(bool on)
{
    m_minBtn->setVisible(!on);
    m_maxBtn->setVisible(!on);
}

void FramelessWindowTitleBar::setGlass(bool on)
{
    if (m_glass == on) {
        return;
    }
    m_glass = on;
    // Under glass the bar paints only its hairline, over the ground below it.
    setAttribute(Qt::WA_OpaquePaintEvent, !on && !m_onPanel);
    setFixedHeight(on ? kGlassHeightPx : kBarHeightPx);
    layout()->setContentsMargins(on ? kGlassMarginPx : kGripReservePx, 0, on ? kGlassMarginPx - 4 : 4, 0);
    refreshTheme();
}

void FramelessWindowTitleBar::setOnPanel(bool on)
{
    if (m_onPanel == on) {
        return;
    }
    m_onPanel = on;
    setAttribute(Qt::WA_OpaquePaintEvent, !on && !m_glass);
    // The applets' headers lie on a panel too.
    theme::setContainer(this, on ? QStringLiteral("titlebar/applet") : QStringLiteral("titlebar"));
    refreshTheme();
}

void FramelessWindowTitleBar::refreshTheme()
{
    auto& tm = ThemeManager::instance();
    const bool is2027 = tm.value(this, QStringLiteral("style.chrome"))
        == QLatin1String("2027");
    const QString titleToken = m_hovered
        ? QStringLiteral("{{color.appletHeader.titleHover}}")
        : QStringLiteral("{{color.appletHeader.title}}");
    const int titlePx = m_glass ? 16 : is2027 ? 12 : 10;
    const int titleWeight = is2027 ? 600 : 700;
    tm.applyStyleSheet(
        m_titleLabel,
        QStringLiteral(
            "QLabel { background: transparent; color: %1; font-size: %2px; font-weight: %3; }")
            .arg(titleToken).arg(titlePx).arg(titleWeight));

    const QString iconBtnSheet = QStringLiteral(
        "QPushButton { background: transparent; border: none; border-radius: 8px; padding: 0px; }"
        "QPushButton:hover { background: {{color.appletHeader.iconHoverBg}}; }");
    tm.applyStyleSheet(m_minBtn, iconBtnSheet);
    tm.applyStyleSheet(m_maxBtn, iconBtnSheet);
    tm.applyStyleSheet(
        m_closeBtn,
        QStringLiteral(
            "QPushButton { background: transparent; border: none; border-radius: 8px; padding: 0px; }"
            "QPushButton:hover { background: {{color.accent.danger}}; }"));
    refreshActionIcons();
    update();
}

void FramelessWindowTitleBar::refreshActionIcons()
{
    auto& tm = ThemeManager::instance();
    const QColor stroke = tm.color(
        this, m_hovered ? QStringLiteral("color.appletHeader.iconHover")
                        : QStringLiteral("color.appletHeader.icon"));
    if (m_minBtn) {
        m_minBtn->setIcon(buildMinGlyph(stroke));
    }
    if (m_maxBtn) {
        m_maxBtn->setIcon(buildMaxGlyph(stroke));
    }
    if (m_closeBtn) {
        m_closeBtn->setIcon(buildCloseGlyph(stroke));
    }
}

void FramelessWindowTitleBar::setTitleText(const QString& title)
{
    if (m_titleLabel) {
        m_titleLabel->setText(title);
    }
}

void FramelessWindowTitleBar::enterEvent(QEnterEvent* event)
{
    m_hovered = true;
    refreshTheme();
    QWidget::enterEvent(event);
}

void FramelessWindowTitleBar::leaveEvent(QEvent* event)
{
    m_hovered = false;
    refreshTheme();
    QWidget::leaveEvent(event);
}

void FramelessWindowTitleBar::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    auto& tm = ThemeManager::instance();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const qreal w = width();
    const qreal h = height();

    if (m_glass) {
        p.fillRect(QRectF(kGlassMarginPx, h - 1.0, w - 2.0 * kGlassMarginPx, 1.0),
                   tm.color(parentWidget(), QStringLiteral("color.canon.line")));
        return;
    }

    // A Plasma Style draws the strip. Below it, on a panel, only the hover shows.
    const bool onPanel = !testAttribute(Qt::WA_OpaquePaintEvent);
    const bool artwork = HeaderArtwork::paint(p, this, onPanel);

    // 1. Frosted Obsidian sapphire-glass 3-stop sheen (matches ContainerTitleBar).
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
    if (!artwork || onPanel) {
        p.fillRect(QRectF(0.0, 0.0, w, h), bg);   // on a panel: clear but for the hover
    }

    // 2. Subtle ambient cobalt sheen behind the title text.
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

void FramelessWindowTitleBar::mousePressEvent(QMouseEvent* event)
{
    if (FramelessMoveHelper::start(this, event)) {
        return;
    }
    QWidget::mousePressEvent(event);
}

void FramelessWindowTitleBar::mouseMoveEvent(QMouseEvent* event)
{
    if (FramelessMoveHelper::move(this, event)) {
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void FramelessWindowTitleBar::mouseReleaseEvent(QMouseEvent* event)
{
    if (FramelessMoveHelper::finish(this, event)) {
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void FramelessWindowTitleBar::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        if (!m_maxBtn->isHidden()) {
            FramelessMoveHelper::toggleMaximized(this);
        }
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

} // namespace AetherSDR
