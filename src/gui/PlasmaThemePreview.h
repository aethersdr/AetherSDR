#pragma once

#include <QPixmap>
#include <QWidget>

#include <memory>

class GuardedSlider;
class QLabel;
class QPushButton;
class QTimer;

namespace AetherSDR {

class PlasmaArtwork;
class PlasmaStyle;

// Phase 1 prototype of KDE theme support (RFC #8394): opens a theme downloaded
// from store.kde.org and shows it on sample controls. Nothing in it is
// connected to the radio, and it changes nothing else in the app.
//
// For developers and testers. AETHER_THEME_PREVIEW opens it at startup; the
// value may be a theme file. It goes when the View menu can install themes.
//
// A plain window with no parent, so no AetherSDR stylesheet covers the artwork:
// GlassPopups dresses every QDialog, and a child window inherits the main
// window's sheet.
class PlasmaThemePreview final : public QWidget {
    Q_OBJECT

public:
    PlasmaThemePreview();
    ~PlasmaThemePreview() override;

    bool openTheme(const QString& path);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void buildControls();
    void chooseTheme();
    void updateStatus();
    void buildBackground();
    void resetTransparency();

    std::shared_ptr<PlasmaArtwork> m_artwork;
    std::unique_ptr<PlasmaStyle> m_style;
    QLabel* m_title{nullptr};
    QLabel* m_status{nullptr};
    QTimer* m_motion{nullptr};
    GuardedSlider* m_transparency{nullptr};
    QLabel* m_transparencyValue{nullptr};
    QPushButton* m_transparencyReset{nullptr};
    QPixmap m_sample;          // the made-up spectrum behind the panel
    QPixmap m_background;      // empty when it must be redrawn
    qint64 m_backgroundNs{0};
};

} // namespace AetherSDR
