#pragma once

#include "core/ClientCfc.h"

#include <QWidget>

class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;

namespace AetherSDR {

class AudioEngine;
class CfcView;
class ClientCfcCurveWidget;
class LightKnob;

// AetherTX page for the CFC stage: the picture with the two curves in it, and
// under it the Multiband page's arrangement: the band selector, which leads to
// the three knobs of the chosen band, and beside them Pre-comp, Post and the
// FFT size with the Post-EQ switch and the delay the size adds.
// Geometry persists as StripCfcPanelGeometry.
class StripCfcPanel : public QWidget {
    Q_OBJECT

public:
    explicit StripCfcPanel(AudioEngine* engine, QWidget* parent = nullptr);
    ~StripCfcPanel() override;

    // What the stage does, in one line, for its row.
    [[nodiscard]] static QString purpose();
    void showForTx();
    // Pull every control from the engine (after a profile load, or another
    // surface changing the stage).
    void syncControlsFromEngine();

signals:
    // API symmetry with the other stage pages; bypass lives on the CHAIN widget.
    void bypassToggled(bool bypassed);

protected:
    void closeEvent(QCloseEvent* ev) override;
    void moveEvent(QMoveEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;
    void showEvent(QShowEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;
    void paintEvent(QPaintEvent* ev) override;

private:
    void showSelectedBand();
    void editSelectedBand(float ClientCfc::Band::*setting, float value);
    void stepBand(int by);
    void addBand();
    void refreshPicture();
    void chooseFft(float position);
    void showFft(int fftSize);
    void showDelay();
    void saveGeometryToSettings();
    void restoreGeometryFromSettings();

    AudioEngine* m_audio{nullptr};
    CfcView* m_view{nullptr};
    ClientCfcCurveWidget* m_curve{nullptr};  // the picture's
    QSpinBox* m_band{nullptr};
    QPushButton* m_remove{nullptr};
    QPushButton* m_previous{nullptr};
    QPushButton* m_next{nullptr};
    QPushButton* m_add{nullptr};
    LightKnob* m_hz{nullptr};
    LightKnob* m_comp{nullptr};
    LightKnob* m_eq{nullptr};
    LightKnob* m_precomp{nullptr};
    LightKnob* m_postGain{nullptr};
    QPushButton* m_postEq{nullptr};
    LightKnob* m_fft{nullptr};
    QLabel* m_delay{nullptr};
    QTimer* m_stateTimer{nullptr};
    bool m_restoring{false};
    bool m_syncing{false};
};

}  // namespace AetherSDR
