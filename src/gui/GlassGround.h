#pragma once

#include "GlassDialogIcons.h"
#include "core/ThemeManager.h"

#include <QPixmap>
#include <QString>
#include <QWidget>

namespace AetherSDR {

class FramelessWindowTitleBar;

// Clear Obsidian for a dialog that keeps a FramelessWindowTitleBar, so it
// matches the CanonWindows: the same glass ground (paintCanonGround), a canon
// header in place of the bar's strip, and glass defaults for the controls its
// body does not style itself. Active only where the theme's scope for the
// window defines color.canon.glass.*; otherwise it styles nothing, and the
// dialog looks as it always did.
//
// Create it in the dialog's constructor, before the first show: the rounded
// corners need a translucent window. A dialog that is open when the theme
// changes takes the glass at once and keeps square corners until it reopens;
// one that loses the glass gets the plain ground painted here.
// The dialog's own sheet must name its ground
// {{color.canon.glass.clear|color.background.0}}, or it fills those corners.
class GlassGround : public QWidget {
    Q_OBJECT

public:
    GlassGround(QWidget* window, QWidget* body, FramelessWindowTitleBar* titleBar);

    // Whether `scope`'s theme scope is glass.
    static bool active(const QWidget* scope)
    {
        return !ThemeManager::instance().value(scope, QStringLiteral("color.canon.glass.top")).isEmpty();
    }

    // Call before setting the window flags, including on a live frame change.
    static void prepareWindow(QWidget* window, bool frameless);

    // For a hidden window that is kept and shown again: if the theme now wants
    // the other kind of surface, drop the native window so the next show makes it.
    static void remakeWindow(QWidget* window);
    static void dropWindow(QWidget* window);
    // For one that is being shown: drops it and makes it again at once.
    static void recreateWindow(QWidget* window);

    // For a window whose own plain ground is not color.background.0.
    void setPlainGround(const QColor& color) { m_plain = color; }

    // The glass defaults for a dialog body, empty where the theme is not
    // glass. For a body that sets a sheet of its own: put these before it.
    static QString bodyRules(const QWidget* scope);

    // Whether a Plasma Style draws this ground.
    bool showsArtwork() const;

    // For a ground inside an applet, which a Plasma Style draws (PlasmaPanel).
    void leaveArtworkToApplet() { m_inApplet = true; }

protected:
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void refresh();

    QWidget*                 m_body;
    FramelessWindowTitleBar* m_titleBar;
    GlassDialogIcons         m_icons;
    QString                  m_bodyTemplate;   // what this set, to leave a dialog's own sheet alone
    QPixmap                  m_ground;
    QColor                   m_plain;
    bool                     m_inApplet{false};
    qreal                    m_radius{0.0};
};

}  // namespace AetherSDR
