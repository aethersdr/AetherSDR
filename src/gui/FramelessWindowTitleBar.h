#pragma once

#include <QWidget>

class QEnterEvent;
class QEvent;
class QLabel;
class QPaintEvent;
class QPushButton;

namespace AetherSDR {

class FramelessWindowTitleBar : public QWidget {
    Q_OBJECT

public:
    explicit FramelessWindowTitleBar(const QString& title, QWidget* parent = nullptr);

    void setTitleText(const QString& title);

    // Clear Obsidian: no strip of its own, the canon title over a hairline
    // (GlassGround paints the ground behind it).
    void setGlass(bool on);

    // On a Plasma Style's window panel, which GlassGround paints: no strip but
    // the one the style draws.
    void setOnPanel(bool on);

    // For a pop-up that is answered and gone: no Minimize or Maximize.
    void setCloseOnly(bool on);

protected:
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    void refreshTheme();
    void refreshActionIcons();

    QLabel*      m_titleLabel{nullptr};
    QPushButton* m_minBtn{nullptr};
    QPushButton* m_maxBtn{nullptr};
    QPushButton* m_closeBtn{nullptr};
    bool         m_hovered{false};
    bool         m_glass{false};
    bool         m_onPanel{false};
};

} // namespace AetherSDR
