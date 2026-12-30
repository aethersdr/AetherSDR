#pragma once

#include <QWidget>

class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QTimer;

namespace AetherSDR {

class AudioEngine;
class CfcView;
class ClientCfcCurveWidget;
class LightKnob;

// AetherTX page for the CFC stage: the picture with the two curves in it, the
// selected band's values, Pre-comp and Post gain, the Post-EQ switch and the
// FFT size with the delay it adds and how much longer transmit is held for it.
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

private:
    void showSelectedBand();
    void editSelectedBand();
    void addBand();
    void refreshPicture();
    void updateFftLabel(int fftSize);
    void refreshHold();
    void saveGeometryToSettings();
    void restoreGeometryFromSettings();

    AudioEngine* m_audio{nullptr};
    CfcView* m_view{nullptr};
    ClientCfcCurveWidget* m_curve{nullptr};  // the picture's
    QSpinBox* m_band{nullptr};
    QPushButton* m_add{nullptr};
    QPushButton* m_remove{nullptr};
    QDoubleSpinBox* m_hz{nullptr};
    QDoubleSpinBox* m_comp{nullptr};
    QDoubleSpinBox* m_eq{nullptr};
    LightKnob* m_precomp{nullptr};
    LightKnob* m_postGain{nullptr};
    QPushButton* m_postEq{nullptr};
    QSlider* m_fft{nullptr};
    QLabel* m_fftLabel{nullptr};
    QLabel* m_holdLabel{nullptr};
    QTimer* m_stateTimer{nullptr};
    bool m_restoring{false};
    bool m_syncing{false};
};

}  // namespace AetherSDR
