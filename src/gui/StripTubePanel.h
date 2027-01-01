#pragma once

#include "StageControls.h"

#include <QWidget>

#include <vector>

class QLabel;
class QPushButton;
class QButtonGroup;
class QSlider;
class QTimer;

namespace AetherSDR {

class AudioEngine;
class ClientCompKnob;         // reused — generic rotary knob
class ClientLevelMeter;
class ClientTubeCurveWidget;
class TubeView;

// Floating editor for the client-side dynamic tube saturator. Same layout as
// the gate/compressor editors: switches (Model A/B/C, Dry/Wet) on top, transfer
// curve + OUT meter filling the middle, all knobs in one row at the foot.
class StripTubePanel : public QWidget {
    Q_OBJECT

public:
    enum class Side { Tx, Rx };

    // AetherRX keeps the Classic look; AetherTX passes Light, which puts a
    // TubeView in the curve's place and changes no control.
    explicit StripTubePanel(AudioEngine* engine, QWidget* parent = nullptr,
                            StageLook look = StageLook::Classic);
    ~StripTubePanel() override;

    void showForTx();
    void showForRx();

    // Pull every knob / button / label state from the bound engine.
    // Called after preset load when the engine is mutated externally.
    void syncControlsFromEngine();

signals:
    void bypassToggled(Side side, bool bypassed);

protected:
    void closeEvent(QCloseEvent* ev) override;
    void moveEvent(QMoveEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;
    void showEvent(QShowEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;

private:
    void saveGeometryToSettings();
    void restoreGeometryFromSettings();

    void applyModel(int idx);   // 0=A, 1=B, 2=C
    void applyDrive(float db);
    void applyBias(float v);
    void applyTone(float v);
    void applyOutput(float db);
    void applyDryWet(float v);
    void applyEnvelope(float v);
    void applyRelease(float ms);

    // Drive the toolbar's dry/wet slider + its reading from a 0..1 mix.
    void setDryWetMix(float mix);

    void bindPicture();
    void refreshPicture();
    // Whether the stage processed audio in the last moment.
    bool isLive();

    AudioEngine*           m_audio{nullptr};
    StageLook              m_look{StageLook::Classic};
    Side                   m_side{Side::Tx};
    QWidget*               m_titleBar{nullptr};   // EditorFramelessTitleBar*
    class ClientTube*      tube() const;
    void                   saveTubeSettings() const;
    ClientTubeCurveWidget* m_curve{nullptr};  // Classic
    TubeView*              m_view{nullptr};   // Light
    std::vector<LightKnob*> m_lightKnobs;
    quint32                m_lastUpdates{0};
    int                    m_quietTicks{0};
    QSlider*               m_dryWet{nullptr};
    QLabel*                m_dryWetValue{nullptr};
    ClientCompKnob*        m_output{nullptr};
    ClientCompKnob*        m_drive{nullptr};
    ClientCompKnob*        m_tone{nullptr};
    ClientCompKnob*        m_bias{nullptr};
    ClientCompKnob*        m_envelope{nullptr};
    ClientCompKnob*        m_release{nullptr};
    ClientLevelMeter*      m_outMeter{nullptr};
    QPushButton*           m_modelA{nullptr};
    QPushButton*           m_modelB{nullptr};
    QPushButton*           m_modelC{nullptr};
    QButtonGroup*          m_modelGroup{nullptr};
    QPushButton*           m_bypass{nullptr};
    QPushButton*           m_rn2Btn{nullptr};   // TX only
    QTimer*                m_syncTimer{nullptr};   // mirror engine → knobs
    bool                   m_restoring{false};
};

} // namespace AetherSDR
