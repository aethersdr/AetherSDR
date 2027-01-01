#pragma once

#include <QPixmap>
#include <QPointer>
#include <QStatusBar>

class QPaintEvent;
class QResizeEvent;
class QWidget;

namespace AetherSDR {

// Canon Light painted footer status bar: obsidian vertical gradient, soft
// horizon radial glow anchored on the station label, and a 1 px caustic top
// hairline that shifts subtly on transmit.
class CanonStatusBar : public QStatusBar {
    Q_OBJECT

public:
    explicit CanonStatusBar(QWidget* parent = nullptr);

    void setSpotlightAnchor(QWidget* anchor);
    void setTransmitting(bool active);
    bool isTransmitting() const { return m_transmitting; }

protected:
    void paintEvent(QPaintEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    qreal spotlightCenterX() const;
    void rebuildBackdrop();

    QPixmap           m_backdropCache;
    QPointer<QWidget> m_spotlightAnchor;
    qreal             m_backdropSpotlightX{-1.0};
    bool              m_transmitting{false};
};

} // namespace AetherSDR
