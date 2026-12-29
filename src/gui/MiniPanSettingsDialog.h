#pragma once

#include "CanonWindow.h"
#include "core/MiniPanSettings.h"

#include <QPointer>

#include <functional>

class QCheckBox;
class QGridLayout;
class QPushButton;
class QRadioButton;
class QSlider;

namespace AetherSDR {

class MiniPanApplet;

// The mini-pan's settings, opened from the gear in its title bar. Non-modal;
// every change applies at once and touches neither a panadapter nor the radio.
class MiniPanSettingsDialog : public CanonWindow {
    Q_OBJECT

public:
    // Open the window for `applet`, or raise the one `owner` already has.
    static void open(MiniPanApplet* applet, QWidget* owner);

signals:
    void scaleMaxShown();
    void refreshed();   // the controls show the applet's settings again

private:
    using Display = MiniPanSettings::Display;

    MiniPanSettingsDialog(MiniPanApplet* applet, QWidget* parent);

    // A labelled slider with its value; `lead` sits between label and slider.
    QSlider* addRow(QGridLayout* grid, const QString& label, const QString& id, int lo, int hi,
                    const QString& description, const std::function<QString(int)>& text,
                    const std::function<void(Display&, int)>& edit, QWidget* lead = nullptr);
    // `field` null: the caller connects it.
    QCheckBox* makeToggle(const QString& label, const QString& id, const QString& description,
                          bool Display::*field);
    QPushButton* makeColorButton(const QString& name, const QString& id, QColor Display::*field,
                                 const QString& themeToken);

    void change(const std::function<void(Display&)>& edit);
    void refresh();
    void syncScaleMax();

    QPointer<MiniPanApplet> m_applet;
    QRadioButton* m_spanClose{nullptr};
    QRadioButton* m_spanNarrow{nullptr};
    QRadioButton* m_spanWide{nullptr};
    QCheckBox*    m_heatMap{nullptr};
    QCheckBox*    m_grid{nullptr};
    QCheckBox*    m_weighted{nullptr};
    QCheckBox*    m_floorAuto{nullptr};
    QCheckBox*    m_scaleMaxFixed{nullptr};
    QCheckBox*    m_peakHold{nullptr};
    QPushButton*  m_lineColor{nullptr};
    QPushButton*  m_fillColor{nullptr};
    QPushButton*  m_peakColor{nullptr};
    QSlider*      m_average{nullptr};
    QSlider*      m_fps{nullptr};
    QSlider*      m_smooth{nullptr};
    QSlider*      m_decomb{nullptr};
    QSlider*      m_line{nullptr};
    QSlider*      m_fill{nullptr};
    QSlider*      m_floor{nullptr};
    QSlider*      m_scaleMax{nullptr};
    QSlider*      m_peakDecay{nullptr};
};

} // namespace AetherSDR
