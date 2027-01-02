#pragma once

#include "ClientEqApplet.h"   // ClientEqApplet::Path enum
#include "core/AudioEngine.h" // AudioEngine::TxChainStage in signal sig

#include "CanonWindow.h"

class QPushButton;
class QComboBox;
class QLabel;
class QStackedWidget;
class QTimer;

namespace AetherSDR {


class AudioEngine;
class StageTabBar;
class StripTubePanel;
class StripEqPanel;
class StripCompPanel;
class StripPuduPanel;
class StripReverbPanel;
class StripAetherVoicePanel;
class StripCfcPanel;
class StripMultibandPanel;
class StripWaveformPanel;
class StripFinalOutputPanel;

// AetherTX — the transmit chain in one window (#2301): a CanonWindow tool
// window (style guide, RFC #6226) embedding the client-side TX DSP stage
// panels, one per page, selected from a tab column on the left. Position
// persists in "AetherialStripGeometry2" and visibility in
// "AetherialStripVisible", so it reopens where it was.
class AetherialAudioStrip : public CanonWindow {
    Q_OBJECT

public:
    // The tabs, in the order they appear and in the order the signal meets
    // them. Used as a stack index; the rows that are not in the chain come
    // last, which keeps the chain rows above them in any order.
    // No Gate (RN2 on the Tube page replaces it) and no De-esser: both retired.
    enum Stage { Tube = 0, Eq, Multiband, Cfc, Comp, Enh, Reverb, AetherVoice, Output,
                 StageCount };

    explicit AetherialAudioStrip(AudioEngine* engine, QWidget* parent = nullptr);
    ~AetherialAudioStrip() override;

    void setAudioPathNotice(const QString& text, bool warning);

    // A stage whose function the radio's own modulator runs (Hermes-Lite 2,
    // TxProcessingOwnerView.h): its row stays in the column, dimmed, with the
    // second line "In use by the radio", and `reason` shows above its page.
    // Its enable box stays usable: switching it on hands the function to
    // AetherTX from the next over. Empty `reason` clears it.
    void setStageInUseByRadio(Stage stage, const QString& reason);
    [[nodiscard]] QString stageOwnerNotice() const;
    void closeSettingsIfOpen();

    // Forward radio TX filter cutoffs to the embedded EQ canvas so the
    // dashed yellow filter-edge guide lines render here too.  MainWindow
    // calls this from its txFilterCutoffChanged subscription, the same
    // way it does for the floating ClientEqEditor.
    void setTxFilterCutoffs(int lowHz, int highHz);
    // Voice stages that are on in the radio itself, after AetherTX, and the
    // applet that switches them, for the AetherVoice page's warning; see
    // StripAetherVoicePanel::setRadioVoiceStages(). Empty for none.
    void setRadioVoiceStages(const QString& stages, const QString& applet,
                             const QString& processor = {});

    // Mirrored from ClientChainApplet so the strip's own record / play
    // buttons share the PUDU monitor in MainWindow.
    void setMonitorRecording(bool on);
    void setMonitorPlaying(bool on);
    void setMonitorHasRecording(bool has);
    // ON AIR: REC waits for the operator's transmission and records what the
    // radio puts out; PLAY plays that version. `waiting` for it now, `ready`
    // when they may key. `input` is what is listened to: the transmit antenna
    // is the radio alone, a coupler behind the amplifier is both.
    // SEND puts AetherTX's recording on the air. `can`: there is one. While it
    // transmits, REC and PLAY wait and SEND is the stop button.
    void setMonitorSend(bool can, bool sending);
    void setMonitorOnAir(bool available, bool on, bool waiting, bool ready,
                         const QString& input = {});

    // MIC goes green when the PC mic is selected and DAX is off (i.e. this
    // chain is actually in the TX signal path).  TX lights while the user is
    // transmitting on their own slice.  Both drive the indicators at the foot
    // of the stage column.
    void setMicInputReady(bool ready);
    void setTxActive(bool active);

    // Pull the stage column back from engine state — used by MainWindow when
    // the docked Chain applet toggles a stage, so the two surfaces agree.
    // Engine state is the source of truth; this just re-reads it.
    void refreshChainPaint();

    // Accessor for the embedded Final Output panel — MainWindow wires
    // this to TransmitModel::quindarActiveChanged so the QUIN chip
    // flashes via signal hop instead of a poll.
    StripFinalOutputPanel* finalOutputPanel() const { return m_finalOutput; }

signals:
    // The AetherVoice page's "Turn PROC off" was pressed. MainWindow sends the
    // command the Phone/CW applet's button sends.
    void radioProcessorOffRequested();
    // Re-emitted from the embedded StripEqPanel when the user drags one
    // of the dashed cutoff lines.  MainWindow connects this to the same
    // handler as ClientEqEditor::cutoffsDragRequested so dragging in the
    // strip writes the same TX filter command to the radio.
    void cutoffsDragRequested(ClientEqApplet::Path path,
                              int audioLowHz, int audioHighHz);

    // Record / playback button clicks — same semantics as
    // ClientChainApplet::monitorRecordClicked / monitorPlayClicked.
    void monitorRecordClicked();
    void monitorPlayClicked();
    void monitorOnAirClicked(bool on);
    void monitorSendClicked();
    void monitorSendRequested(const TxCoordinator::Request& origin);   // by automation
    void stripHidden();


    // Raised from setStageEnabled(), which the stage column's per-row
    // checkbox drives through its host callback.  MainWindow routes this to
    // the same handler as ClientChainApplet's signal so the docked Chain
    // applet repaints in lock-step.  (It used to come from an embedded
    // StripChainWidget; this window has no chain widget in it any more,
    // though the docked applet still uses that class.)
    void stageEnabledChanged(AudioEngine::TxChainStage stage, bool enabled);

protected:
    void showEvent(QShowEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;

private:
    void refreshIndicators();

    // REC and PLAY on one row, SEND and ON AIR under them, at the foot of the stage column, above
    // BYPASS. Owned by the StageTabBar; lit by MainWindow through the
    // setMonitor* setters.
    QPushButton* m_monRecBtn{nullptr};
    QPushButton* m_monPlayBtn{nullptr};
    QPushButton* m_monOnAirBtn{nullptr};
    QPushButton* m_monSendBtn{nullptr};

    QLabel* m_micDot{nullptr};
    QLabel* m_pcAudioNotice{nullptr};
    // The reason strip above the page for a stage the radio runs.
    QLabel* m_stageOwnerNotice{nullptr};
    QString m_radioReasons[StageCount];
    void refreshStageOwnerNotice();
    void refreshAetherVoiceRow();
    QLabel* m_micLabel{nullptr};
    QLabel* m_txDot{nullptr};
    QLabel* m_txLabel{nullptr};
    bool    m_micReady{false};
    bool    m_txActive{false};

    // Master bypass — snapshot all enabled TX stages, then disable
    // them.  Restores the snapshot on uncheck.  Mirrors the docked
    // ClientChainApplet's BYPASS button.
    void onBypassToggled(bool checked);
    // The BYPASS toggle at the foot of the stage column, beside the Settings
    // gear. Owned by the StageTabBar; follows AudioEngine::txBypassChanged.
    QPushButton* m_bypassBtn{nullptr};

    void addStage(Stage stage, const QString& label, QWidget* page);

    // Commit a checkbox to the engine, and read the engine back into one.
    void setStageEnabled(Stage stage, bool on);
    bool stageEnabled(Stage stage) const;

    // The profile library.
    void showSettings();

    // After a profile has been applied to the engine, push fresh values
    // into every embedded panel's UI so labels / knobs / combos stop
    // showing the previous preset's data.
    void refreshAllPanelsFromEngine();

    AudioEngine*         m_audio{nullptr};
    StageTabBar*         m_tabs{nullptr};
    QStackedWidget*      m_stack{nullptr};
    // Polls the engine so the enable boxes follow changes made elsewhere —
    // the docked chain applet toggles the same flags.
    QTimer*              m_checkTimer{nullptr};
    bool                 m_buildingCombo{false};
    StripTubePanel*    m_tube{nullptr};
    StripEqPanel*      m_eq{nullptr};
    StripCompPanel*    m_comp{nullptr};
    StripPuduPanel*    m_pudu{nullptr};
    StripReverbPanel*  m_reverb{nullptr};
    StripAetherVoicePanel* m_aetherVoice{nullptr};
    StripCfcPanel*     m_cfc{nullptr};
    StripMultibandPanel* m_multiband{nullptr};
    StripWaveformPanel*    m_waveform{nullptr};
    StripFinalOutputPanel* m_finalOutput{nullptr};
};

} // namespace AetherSDR
