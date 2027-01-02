#include "EditorFramelessTitleBar.h"
#include "FramelessMoveHelper.h"
#include "HeaderArtwork.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include "core/ThemeManager.h"

namespace AetherSDR {

EditorFramelessTitleBar::EditorFramelessTitleBar(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("titlebar"));
    setObjectName(QStringLiteral("editorFramelessTitleBar"));
    setFixedHeight(20);

    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(8, 0, 4, 0);
    row->setSpacing(2);

    m_titleLbl = new QLabel(this);
    m_titleLbl->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    row->addWidget(m_titleLbl);
    row->addStretch();

    m_minLbl = new QLabel(QString::fromUtf8("\xe2\x80\x94"), this);  // —
    m_minLbl->setFixedHeight(20);
    m_minLbl->setAlignment(Qt::AlignCenter);
    m_minLbl->setCursor(Qt::PointingHandCursor);
    m_minLbl->setToolTip("Minimize");
    m_minLbl->setAccessibleName(tr("Minimize window"));
    m_minLbl->installEventFilter(this);
    row->addWidget(m_minLbl);

    m_maxLbl = new QLabel(QString::fromUtf8("\xe2\x96\xa1"), this);  // □
    m_maxLbl->setFixedHeight(20);
    m_maxLbl->setAlignment(Qt::AlignCenter);
    m_maxLbl->setCursor(Qt::PointingHandCursor);
    m_maxLbl->setToolTip("Maximize");
    m_maxLbl->setAccessibleName(tr("Maximize window"));
    m_maxLbl->installEventFilter(this);
    row->addWidget(m_maxLbl);

    m_closeLbl = new QLabel(QString::fromUtf8("\xe2\x9c\x95"), this); // ✕
    m_closeLbl->setFixedHeight(20);
    m_closeLbl->setAlignment(Qt::AlignCenter);
    m_closeLbl->setCursor(Qt::PointingHandCursor);
    m_closeLbl->setToolTip("Close");
    m_closeLbl->setAccessibleName(tr("Close window"));
    m_closeLbl->installEventFilter(this);
    row->addWidget(m_closeLbl);
    applyStyles();
}

void EditorFramelessTitleBar::setGlass(bool on)
{
    if (m_glass == on) {
        return;
    }
    m_glass = on;
    theme::setContainer(this, on ? QStringLiteral("applet/titlebar") : QStringLiteral("titlebar"));
    setFixedHeight(on ? 32 : 20);
    layout()->setContentsMargins(8, 0, 4, 0);
    applyStyles();
}

void EditorFramelessTitleBar::setOnPanel(bool on)
{
    if (m_onPanel == on) {
        return;
    }
    m_onPanel = on;
    applyStyles();
}

void EditorFramelessTitleBar::applyStyles()
{
    auto& tm = ThemeManager::instance();
    tm.applyStyleSheet(this, QStringLiteral("background: %1;")
        .arg(m_glass || m_onPanel ? QStringLiteral("transparent") : QStringLiteral("{{color.background.0}}")));
    tm.applyStyleSheet(m_titleLbl, QStringLiteral(
        "QLabel { color: {{color.text.primary}}; font-size: %1px; font-weight: bold; background: transparent; }")
        .arg(m_glass ? 14 : 11));
    const QString control = QStringLiteral(
        "QLabel { color: {{color.tile.inkSoft|#8aa8c0}}; font-size: 14px; padding: 0 8px; border-radius: 3px; }"
        "QLabel:hover { color: {{%2|#ffffff}}; background: %1; }");
    const QString ink = QStringLiteral("color.key.ink");
    tm.applyStyleSheet(m_minLbl, control.arg(QStringLiteral("{{color.tile.keyHover|#203040}}"), ink));
    tm.applyStyleSheet(m_maxLbl, control.arg(QStringLiteral("{{color.tile.keyHover|#203040}}"), ink));
    tm.applyStyleSheet(m_closeLbl, control.arg(QStringLiteral("{{color.tile.danger|#cc2030}}"),
                                               QStringLiteral("color.tile.dangerInk")));
}

void EditorFramelessTitleBar::paintEvent(QPaintEvent* ev)
{
    QWidget::paintEvent(ev);
    if (m_onPanel) {
        QPainter p(this);
        HeaderArtwork::paint(p, this, true);
        return;
    }
    if (m_glass) {
        QPainter(this).fillRect(8, height() - 1, width() - 16, 1,
                                ThemeManager::instance().color(this, QStringLiteral("color.tile.line")));
    }
}

void EditorFramelessTitleBar::setTitleText(const QString& text)
{
    if (m_titleLbl) m_titleLbl->setText(text);
}

void EditorFramelessTitleBar::setControlsVisible(bool on)
{
    if (m_minLbl)   m_minLbl->setVisible(on);
    if (m_maxLbl)   m_maxLbl->setVisible(on);
    if (m_closeLbl) m_closeLbl->setVisible(on);
}

void EditorFramelessTitleBar::mousePressEvent(QMouseEvent* ev)
{
    if (FramelessMoveHelper::start(this, ev)) {
        return;
    }
    QWidget::mousePressEvent(ev);
}

void EditorFramelessTitleBar::mouseMoveEvent(QMouseEvent* ev)
{
    if (FramelessMoveHelper::move(this, ev)) {
        return;
    }
    QWidget::mouseMoveEvent(ev);
}

void EditorFramelessTitleBar::mouseReleaseEvent(QMouseEvent* ev)
{
    if (FramelessMoveHelper::finish(this, ev)) {
        return;
    }
    QWidget::mouseReleaseEvent(ev);
}

void EditorFramelessTitleBar::mouseDoubleClickEvent(QMouseEvent* ev)
{
    if (ev->button() == Qt::LeftButton) {
        FramelessMoveHelper::toggleMaximized(this);
        ev->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(ev);
}

bool EditorFramelessTitleBar::eventFilter(QObject* obj, QEvent* ev)
{
    if (ev->type() == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(ev);
        if (me->button() == Qt::LeftButton) {
            if (obj == m_minLbl) {
                if (auto* w = window()) w->showMinimized();
                return true;
            }
            if (obj == m_maxLbl) {
                if (auto* w = window()) {
                    if (w->isMaximized()) w->showNormal();
                    else                  w->showMaximized();
                }
                return true;
            }
            if (obj == m_closeLbl) {
                if (auto* w = window()) w->close();
                return true;
            }
        }
    }
    return QWidget::eventFilter(obj, ev);
}

} // namespace AetherSDR
