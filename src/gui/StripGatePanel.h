#pragma once

#include "StageControls.h"

#include <QWidget>

#include <vector>

class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QStackedWidget;
class QTimer;

namespace AetherSDR {

class AudioEngine;
class ClientCompKnob;    // reused — generic rotary knob
class ClientGateLevelView;
class ClientGateCurveWidget;

// The AetherRX gate / expander page (Ableton Gate-style layout: THR/RET/Flip/
// Look column beside the level view, ATK/HLD/REL/FLR knobs below), bound to
// AudioEngine::clientGateRx(). AetherTX has no gate: RN2 replaces it. Geometry
// persists in `StripGatePanelGeometry`.
class GateView;

class StripGatePanel : public QWidget {
    Q_OBJECT

public:
    explicit StripGatePanel(AudioEngine* engine, QWidget* parent = nullptr,
                            StageLook look = StageLook::Classic);
    ~StripGatePanel() override;

    void showForRx();

    // Pull every knob / button / label state from the bound engine.
    // Called after preset load when the engine is mutated externally.
    void syncControlsFromEngine();

signals:
    // Fired when bypass toggles.  Docked applet subscribes to keep
    // its Enable button in sync.
    void bypassToggled(bool bypassed);

protected:
    void closeEvent(QCloseEvent* ev) override;
    void moveEvent(QMoveEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;
    void showEvent(QShowEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;

private:
    void saveGeometryToSettings();
    void restoreGeometryFromSettings();

    // Parameter commit — all control signals land here; each writes
    // the engine + persists via AppSettings.
    void applyThreshold(float db);
    void applyReturn(float db);
    void applyRatio(float ratio);
    void applyHold(float ms);
    void applyRelease(float ms);
    void applyFloor(float db);
    void applyLookahead(float ms);
    void applyMode(int modeIdx);   // 0=Expander, 1=Gate

    AudioEngine*          m_audio{nullptr};
    // The RX gate this page edits.
    class ClientGate* gate() const;
    void              saveGateSettings() const;
    QWidget*              m_titleBar{nullptr};   // EditorFramelessTitleBar*
    void                  refreshPicture();
    GateView*               m_view{nullptr};       // the Light look's picture
    std::vector<LightKnob*> m_lightKnobs;
    ClientGateLevelView*    m_levelView{nullptr};
    ClientGateCurveWidget*  m_curveView{nullptr};
    QStackedWidget*         m_viewStack{nullptr};
    // Level / Curve, and Gate / Expander: four buttons, both pairs always on
    // screen. A single button that renamed itself said what you would get if
    // you pressed it, which is the opposite of what a control's label should
    // say, and left the other state invisible until you did.
    QPushButton*            m_viewLevelBtn{nullptr};
    QPushButton*            m_viewCurveBtn{nullptr};
    ClientCompKnob*       m_threshold{nullptr};
    ClientCompKnob*       m_returnKnob{nullptr};
    ClientCompKnob*       m_ratio{nullptr};
    ClientCompKnob*       m_hold{nullptr};
    ClientCompKnob*       m_release{nullptr};
    ClientCompKnob*       m_floor{nullptr};
    QPushButton*          m_gateBtn{nullptr};
    QPushButton*          m_expanderBtn{nullptr};
    QSlider*              m_lookahead{nullptr};
    QLabel*               m_lookaheadValue{nullptr};
    QPushButton*          m_bypass{nullptr};
    QTimer*               m_syncTimer{nullptr};   // mirror engine → knobs
    bool                  m_restoring{false};
};

} // namespace AetherSDR
