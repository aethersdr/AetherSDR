#include "NetReminderBanner.h"
#include "GlassGround.h"
#include "RoundedMenu.h"
#include "core/ThemeManager.h"

#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPaintEvent>
#include <QPushButton>
#include <QVBoxLayout>

namespace AetherSDR {

NetReminderBanner::NetReminderBanner(QWidget* parent)
    : QFrame(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
{
    setObjectName("NetReminderBanner");
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAccessibleName("Net reminder");
    setMinimumWidth(320);

    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(14, 12, 12, 12);
    root->setSpacing(12);

    auto* glyph = new QLabel(this);
    glyph->setObjectName(QStringLiteral("netReminderGlyph"));
    glyph->setStyleSheet("font-size: 22px;");
    glyph->ensurePolished();
    glyph->setText(glyph->fontMetrics().inFontUcs4(U'📻') ? QStringLiteral("📻") : tr("Net"));
    root->addWidget(glyph, 0, Qt::AlignTop);

    auto* textCol = new QVBoxLayout();
    textCol->setSpacing(2);
    auto& theme = ThemeManager::instance();
    const auto followTheme = [this] {
        const bool glass = glassMenus();
        theme::setContainer(this, glass ? QStringLiteral("applet/netReminder") : QString());   // where the glass keys are
        ThemeManager::instance().applyStyleSheet(this, glass ? QStringLiteral(
            "#NetReminderBanner > QLabel { background: transparent; }"
            "#NetReminderBanner > QPushButton { background: {{color.tile.key|color.background.1}}; color: {{color.tile.keyInk|color.text.primary}};"
            " border: 1px solid {{color.tile.keyEdge|color.border.strong}}; border-radius: {{sizing.key.radius|4}}px; font-weight: {{style.keyWeight|400}}; padding: 3px 10px; }"
            "#NetReminderBanner > QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }"
            "#NetReminderBanner > QPushButton:default { border-color: {{color.tile.accent|color.border.accent}}; }"
            "#NetReminderBanner > QPushButton:focus { border: 2px solid {{color.canon.ink|color.text.primary}}; padding: 2px 9px; }"
            "#NetReminderBanner > QPushButton:disabled { color: {{color.tile.off|color.text.disabled}}; border-color: {{color.tile.line|color.border.subtle}}; }")
                                                         : QString());
        // Again, now in this theme's scope.
        ThemeManager::instance().applyStyleSheet(m_headline, QStringLiteral(
            "QLabel { font-weight: 600; font-size: 13px; color: {{color.menu.ink|color.text.primary}}; }"));
        ThemeManager::instance().applyStyleSheet(m_detail, QStringLiteral(
            "QLabel { color: {{color.text.secondary}}; font-size: 11px; }"));
        update();
    };
    m_headline = new QLabel(this);
    m_headline->setTextFormat(Qt::PlainText);
    m_headline->setWordWrap(true);
    m_detail = new QLabel(this);
    connect(&theme, &ThemeManager::themeChanged, this, followTheme);
    followTheme();
    textCol->addWidget(m_headline);
    textCol->addWidget(m_detail);
    root->addLayout(textCol, 1);

    auto* btnCol = new QVBoxLayout();
    btnCol->setSpacing(6);
    auto* tuneBtn = new QPushButton(QStringLiteral("Tune Now"), this);
    tuneBtn->setObjectName("NetReminderTune");
    tuneBtn->setAccessibleName("Tune to this net");
    tuneBtn->setCursor(Qt::PointingHandCursor);
    tuneBtn->setDefault(true);
    auto* dismissBtn = new QPushButton(QStringLiteral("Dismiss"), this);
    dismissBtn->setAccessibleName("Dismiss reminder");
    dismissBtn->setCursor(Qt::PointingHandCursor);
    btnCol->addWidget(tuneBtn);
    btnCol->addWidget(dismissBtn);
    root->addLayout(btnCol, 0);

    connect(tuneBtn, &QPushButton::clicked, this, [this, tuneBtn] {
        // Disabled when no radio is connected; guard anyway.
        if (!tuneBtn->isEnabled())
            return;
        Q_EMIT tuneRequested(m_netId);
        close();
    });
    connect(dismissBtn, &QPushButton::clicked, this, &QWidget::close);

    // Keep a handle so showReminder can flip the enabled state.
    m_tuneButton = tuneBtn;
}

void NetReminderBanner::showReminder(const QString& netId, const QString& headline,
                                     const QString& detail, bool canTune)
{
    m_netId = netId;
    m_headline->setText(headline);
    m_detail->setText(detail);
    if (m_tuneButton) {
        m_tuneButton->setEnabled(canTune);
        const QString reason = canTune ? QString() : tr("Connect a radio to tune to this net");
        m_tuneButton->setToolTip(reason);
        m_tuneButton->setAccessibleDescription(reason);
    }
    adjustSize();
    anchorToParent();
    // Clear corners on glass. Only while hidden: the surface type needs a new window.
    if (const bool glass = glassMenus(); !isVisible() && glass != testAttribute(Qt::WA_TranslucentBackground)) {
        setAttribute(Qt::WA_TranslucentBackground, glass);
        if (!glass) {
            setAttribute(Qt::WA_NoSystemBackground, false);   // the line above set it too
        }
        if (testAttribute(Qt::WA_WState_Created)) {
            GlassGround::dropWindow(this);
        }
    }
    show();
    raise();
}

void NetReminderBanner::anchorToParent()
{
    QWidget* anchor = parentWidget();
    if (!anchor)
        return;
    const QRect pg = anchor->frameGeometry();
    const int margin = 24;
    move(pg.right() - width() - margin, pg.bottom() - height() - margin);
}

void NetReminderBanner::paintEvent(QPaintEvent* event)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const auto& theme = ThemeManager::instance();
    if (glassMenus()) {
        // The menus' glass: dark enough to read over a signal.
        p.setBrush(theme.brush(this, QStringLiteral("color.menu.glass"), rect()));
        p.setPen(QPen(theme.color(this, QStringLiteral("color.menu.edge")), 1));
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    } else {
        QColor bg = theme.color(this, QStringLiteral("color.background.app"));
        bg.setAlpha(248);
        p.setBrush(bg);
        p.setPen(QPen(theme.color(this, QStringLiteral("color.border.strong")), 1));
        p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 10, 10);
    }
    QFrame::paintEvent(event);
}

} // namespace AetherSDR
