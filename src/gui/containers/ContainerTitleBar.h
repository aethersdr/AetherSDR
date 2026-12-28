#pragma once

#include <QPoint>
#include <QString>
#include <QTimer>
#include <QWidget>

class QLabel;
class QPushButton;

namespace AetherSDR {

// Connection light for an applet's title bar, animated like the active radio
// tab's dot: pulse() swells a glow that fades, and an alarm blinks.
class ContainerStatusLight : public QWidget {
    Q_OBJECT

public:
    explicit ContainerStatusLight(QWidget* parent = nullptr);

    void setState(const QString& colorToken, bool alarm);
    void pulse();
    // Off: the light keeps its colour but holds still.
    void setBlinkEnabled(bool on);

protected:
    void paintEvent(QPaintEvent* ev) override;
    void showEvent(QShowEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;

private:
    void updateAlarmTimer();

    QString m_colorToken;
    QTimer  m_pulseTimer;
    QTimer  m_alarmTimer;
    qreal   m_pulseLevel{0.0};
    bool    m_alarm{false};
    bool    m_alarmLit{true};
    bool    m_blinkEnabled{true};
};

// Header strip that sits at the top of every ContainerWidget.  Owns
// the title text, float/dock toggle button, close (hide) button,
// and acts as a drag handle for reorder-by-drag.  18 px tall, dark
// gradient, 10 px bold title.
class ContainerTitleBar : public QWidget {
    Q_OBJECT

public:
    static constexpr int kHeight = 18;

    explicit ContainerTitleBar(const QString& title, QWidget* parent = nullptr);

    void setTitle(const QString& title);
    QString title() const;

    // Swap the float-toggle button's icon between "float" and "dock"
    // glyphs.  Called by the owning ContainerWidget whenever its dock
    // mode changes.
    void setFloatingState(bool isFloating);

    // Show/hide the close (hide) button.  Root containers typically
    // don't want a close button (hiding the whole sidebar is done
    // through the menu bar instead).
    void setCloseButtonVisible(bool visible);

    // Add a gear directly left of the float button, for an applet that has a
    // settings window. The caller connects clicked() and owns its enabled state.
    QPushButton* addSettingsButton(const QString& accessibleName);

    // Add a connection light directly right of the title.
    ContainerStatusLight* addStatusLight();

    // Sync the pin button's pressed state.  The pin button is only
    // visible while the container is in floating mode (mirrors the
    // float-button visibility in setFloatingState()).
    void setAlwaysOnTopState(bool on);
    bool alwaysOnTopState() const { return m_alwaysOnTop; }

    // Canvas placement (RFC #4887 phase 3).  Visually a variant of the
    // docked state — the float/dock button reads "return to panel", the
    // close button stays, the pin stays hidden — and the mouse handlers
    // keep the DOCKED behaviour on purpose: title-bar drags still go
    // through the owner's QDrag, which is what lets a canvas item be
    // dragged to a new spot or back onto the panel with the exact
    // mechanism the panel already uses for reordering.
    void setCanvasState(bool onCanvas);

signals:
    void floatToggleClicked();
    void closeClicked();
    void alwaysOnTopToggled(bool on);
    void dragStartRequested(const QPoint& globalPos);

    // Live canvas move (RFC #4887 phase 5).  On a canvas the title bar
    // streams the gesture instead of starting a QDrag: began carries the
    // PRESS position (the gesture origin — using the threshold-crossing
    // point would make the item jump by the threshold), moved streams every
    // motion, ended fires on release.  A press that never crosses the
    // threshold emits none of these, so a plain click still just raises.
    void canvasDragBegan(const QPoint& globalPos);
    void canvasDragMoved(const QPoint& globalPos);
    void canvasDragEnded(const QPoint& globalPos);

protected:
    void mousePressEvent(QMouseEvent* ev) override;
    void mouseMoveEvent(QMouseEvent* ev) override;
    void mouseReleaseEvent(QMouseEvent* ev) override;

private:
    QLabel*      m_titleLabel{nullptr};
    QPushButton* m_pinBtn{nullptr};
    QPushButton* m_floatBtn{nullptr};
    QPushButton* m_settingsBtn{nullptr};
    ContainerStatusLight* m_statusLight{nullptr};
    QPushButton* m_closeBtn{nullptr};
    QPoint       m_pressPos;
    bool         m_pressed{false};
    bool         m_closeAllowed{true};   // false = explicitly disabled (sidebar)
    bool         m_isFloating{false};
    bool         m_onCanvas{false};
    bool         m_canvasDragging{false};
    bool         m_alwaysOnTop{false};
};

} // namespace AetherSDR
