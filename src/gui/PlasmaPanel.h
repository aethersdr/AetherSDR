#pragma once

#include <QColor>
#include <QList>
#include <QPixmap>
#include <QWidget>

namespace AetherSDR {

// The ground of an applet, or of the rail the applets sit in, in a Plasma Style
// (RFC #8394). An applet gets the style's own panel artwork. The rail gets a
// backdrop in the style's colors, which shows through where the panels are
// see-through. Lies under everything else in `host`, and is hidden in every
// other theme.
class PlasmaPanel : public QWidget {
    Q_OBJECT

public:
    enum class Kind { Rail, Applet };

    PlasmaPanel(QWidget* host, Kind kind);

    // Whether the theme in use has panel artwork.
    static bool active();
    // The colors that show through the panels.
    static QList<QColor> backdropColors();
    // The ground of a whole window or a panel that is no applet: backdrop and
    // artwork together. `radius` above 0: a window with see-through corners.
    static void paintGround(QPainter& p, const QWidget* scope, const QSize& size, qreal radius);
    // The ground of the main window's title bar (top edge) or status bar (bottom
    // edge). Returns false, drawing nothing, when the theme has no artwork for it.
    static bool paintBar(QPainter& p, const QWidget* scope, const QSize& size, Qt::Edge edge);
    // The strip behind a window's or an applet's title (HeaderArtwork).
    static bool paintHeading(QPainter& p, const QWidget* bar, bool onPanel);
    // The theme changed: drops the headings kept from the last one.
    static void forgetHeadings();
    // Room between two applets, so each reads as a panel of its own.
    static constexpr int kGap = 4;

    // How much of the backdrop the panels let through, in percent. Kept for each
    // style; the style's own value until the operator picks one.
    static int transparency();
    static int defaultTransparency();
    // Shows at once. It is saved for the style it was picked in by the next
    // savePendingTransparency(), or when the theme changes.
    static void previewTransparency(int percent);
    static void savePendingTransparency();
    // Back to the style's own.
    static void resetTransparency();

protected:
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    static void showTransparency(int percent);
    void refresh();
    bool isInsideApplet() const;
    bool isInRail() const;

    Kind    m_kind;
    QPixmap m_ground;
};

} // namespace AetherSDR
