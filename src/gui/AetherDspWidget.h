#pragma once

#include <QWidget>
#include <QStringList>
#include <QList>
#include <array>
#include <functional>
#include <vector>

#include "core/NnrControls.h"

class QSlider;
class QLabel;
class QPushButton;
class QRadioButton;
class QCheckBox;
class QButtonGroup;
class QStackedWidget;
class QLineEdit;
class QProgressBar;
class QGridLayout;
class QFrame;

namespace AetherSDR {

class AudioEngine;
class NvidiaAfxPack;

// AetherDSP settings body — the QTabWidget + per-tab controls shared by the
// modeless AetherRxDialog (Settings menu)
// and the docked ClientRxDspApplet (PooDoo Audio RX side).
//
// Signals fire on every parameter change (after the new value lands in the
// feature-owned settings model) so MainWindow can push it into AudioEngine. Both
// the dialog and the applet expose a `widget()` accessor so callers can
// connect to these signals directly.
class NrGainStrip;
class NrView;

class AetherDspWidget : public QWidget {
    Q_OBJECT

public:
    // DSP selector index — buttons in the selector row act as exclusive
    // activators for the six client-side noise-reduction modules.  The
    // button checked-state is the engine enable state; clicking the
    // active button toggles it off (no DSP active).
    // NNR is appended rather than inserted: the ids are used as stack
    // indices and in persisted state, so renumbering the existing six would
    // silently repoint them.
    enum DspId { NR2 = 0, NR4, MNR, DFNR, RN2, BNR, NNR, NumDsps };

    explicit AetherDspWidget(AudioEngine* audio, QWidget* parent = nullptr);

    // Sync UI from current AudioEngine + AppSettings state.
    void syncFromEngine();

    // Jump to a named tab (e.g. "MNR", "NR2", "DFNR").
    void selectTab(const QString& name);

    // Tighten padding / margins / fonts for the docked-applet variant.
    // The Settings-menu dialog leaves this off and renders at full size.
    void setCompactMode(bool on);

    // Scale every child QPushButton / QLabel font to 13 px to match the
    // VFO DSP toggle row.  The applet path leaves this off; only the
    // Settings-menu AetherRxDialog calls it.
    void setDialogMode(bool on);

    // What the receive filter lets through, for the picture in AetherRX.
    void setFilterEdges(int lowHz, int highHz);

    // Disable the NR2 selector button when compressed (Opus / SmartLink)
    // audio is active — NR2 amplifies codec artifacts (#1597).
    void setNr2Available(bool available, const QString& tooltip);

protected:
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    // Explicit operator action, emitted before the engine request. Mode-based
    // auto-disable policy uses this to let the button click win.
    void dspMethodUserToggled(const QString& method, bool enabled);

    // NR2 parameter changes
    void nr2GainMaxChanged(float value);
    void nr2GainFloorChanged(float value);
    void nr2GainSmoothChanged(float value);
    void nr2QsppChanged(float value);
    void nr2GainMethodChanged(int method);
    void nr2NpeMethodChanged(int method);
    void nr2AeFilterChanged(bool on);
    // One signal for the whole post-processing group: every control writes to
    // Nr2SettingsModel first, so the listener only needs to know that
    // something changed, not which. (#5702)
    void nr2Post2RunChanged(bool on);
    void nr2Post2SettingsChanged();
    // MNR parameter changes
    void mnrStrengthChanged(float value);
    // DFNR parameter changes
    void rn2DryMixChanged(float mix);
    void dfnrAttenLimitChanged(float dB);
    void dfnrPostFilterBetaChanged(float beta);
    // NNR parameter changes
    void nnrStrengthChanged(int value);
    void nnrModelChanged(int slot);
    // NR4 parameter changes
    void nr4ReductionChanged(float dB);
    void nr4SmoothingChanged(float pct);
    void nr4WhiteningChanged(float pct);
    void nr4AdaptiveNoiseChanged(bool on);
    void nr4NoiseMethodChanged(int method);
    void nr4MaskingDepthChanged(float value);
    void nr4SuppressionChanged(float value);

    // Emitted instead of calling AudioEngine::setNr2Enabled(true) directly
    // so MainWindow can run the FFTW-wisdom prep first (PR #2275).  NR2
    // disable + every other DSP still go through the direct invokeMethod
    // path inside onDspButtonClicked.
    void nr2EnableWithWisdomRequested();

private:
    // Repaint the status strip's method reading from the current controls.
    void refreshStatusStrip();

    QWidget* buildNr2Page();
    QWidget* buildNr4Page();
    QWidget* buildMnrPage();
    QWidget* buildRn2Page();
    QWidget* buildBnrPage();
    QWidget* buildDfnrPage();
    QWidget* buildNnrPage();

    // AetherRX's layout, in AetherDspWidgetLight.cpp.
    void layOutLight();
    void fitLightPage();

    // Restore defaults for the currently-selected DSP page.  No-op for
    // RN2 / BNR which expose no adjustable parameters.
    void resetCurrentTab();

    // Click handler for the per-DSP selector buttons.  index = DspId.
    void onDspButtonClicked(int index, bool nowChecked);

    // Push current AudioEngine enable state into the buttons + page stack
    // (without re-firing engine setters).  Called once at construction
    // and on every *EnabledChanged signal.
    void syncDspSelectorFromEngine();

    // BNR = the local NVIDIA AFX denoiser (download-on-demand).
    void updateBnrStatus();
    // First-use NVIDIA license acceptance gate (returns false if declined).
    bool ensureBnrLicenseAccepted();

    // Per-component download/installed list. One row per BNR component; while a
    // component downloads the row shows a progress bar, then swaps to its
    // version + sha + size once installed (same rows for the steady state).
    void rebuildBnrRows(const QStringList& names);               // one row per component
    void setBnrRowProgress(int i, int percent, qint64 bytes, const QString& rateEta);
    void setBnrRowDetail(int i, const QString& version, const QString& sha256, qint64 bytes,
                         const QString& newVersion = QString());
    void clearBnrRows();
    void updateNr2ControlAvailability();
    void syncNr2Settings();

    AudioEngine*    m_audio;
    QStackedWidget* m_dspStack{nullptr};
    NrView*         m_view{nullptr};  // in AetherRX only
    std::array<QPushButton*, NumDsps> m_dspBtns{};

    // NNR controls. The six advanced ones are uniform -- a slider, its value
    // label and the spec that says where its default marker goes -- so they
    // live in one table rather than eighteen members.
    struct NnrAdvancedControl {
        const Nnr::ControlSpec* spec;
        const char* title;
        int decimals;
        double scale;                  // slider int <-> control double
        QSlider* slider;
        QLabel* value;
        std::function<void(double)> apply;
    };
    std::vector<NnrAdvancedControl> m_nnrAdvanced;
    QSlider*      m_nnrStrengthSlider{nullptr};
    // Status strip (shared by every tab, below the page stack).
    QFrame*       m_statusFrame{nullptr};
    QLabel*       m_statusDot{nullptr};
    QLabel*       m_statusValue{nullptr};
    QLabel*       m_gainLabel{nullptr};
    NrGainStrip*  m_gainStrip{nullptr};
    // Which method the strip is currently describing, so a change can clear
    // the trace instead of splicing two methods' histories together.
    int           m_lastActiveDsp{-1};

    QLabel*       m_nnrStrengthLabel{nullptr};
    QButtonGroup* m_nnrModelGroup{nullptr};

    // NR2 controls
    QButtonGroup* m_nr2GainGroup{nullptr};
    QButtonGroup* m_nr2NpeGroup{nullptr};
    QCheckBox*    m_nr2AeCheck{nullptr};
    QCheckBox*    m_nr2Post2Check{nullptr};
    QSlider*      m_nr2Post2NlevelSlider{nullptr};
    QLabel*       m_nr2Post2NlevelLabel{nullptr};
    QSlider*      m_nr2Post2FactorSlider{nullptr};
    QLabel*       m_nr2Post2FactorLabel{nullptr};
    QSlider*      m_nr2Post2TaperSlider{nullptr};
    QLabel*       m_nr2Post2TaperLabel{nullptr};
    QSlider*      m_nr2GainMaxSlider{nullptr};
    QLabel*       m_nr2GainMaxLabel{nullptr};
    QSlider*      m_nr2GainFloorSlider{nullptr};
    QLabel*       m_nr2GainFloorLabel{nullptr};
    QSlider*      m_nr2SmoothSlider{nullptr};
    QLabel*       m_nr2SmoothLabel{nullptr};
    QSlider*      m_nr2QsppSlider{nullptr};
    QLabel*       m_nr2QsppTitleLabel{nullptr};
    QLabel*       m_nr2QsppLabel{nullptr};

    // MNR controls
    QSlider*      m_mnrStrengthSlider{nullptr};
    QLabel*       m_mnrStrengthLabel{nullptr};

    // NR4 controls
    QSlider*      m_nr4ReductionSlider{nullptr};
    QLabel*       m_nr4ReductionLabel{nullptr};
    QSlider*      m_nr4SmoothingSlider{nullptr};
    QLabel*       m_nr4SmoothingLabel{nullptr};
    QSlider*      m_nr4WhiteningSlider{nullptr};
    QLabel*       m_nr4WhiteningLabel{nullptr};
    QCheckBox*    m_nr4AdaptiveCheck{nullptr};
    QButtonGroup* m_nr4MethodGroup{nullptr};
    QSlider*      m_nr4MaskingSlider{nullptr};
    QLabel*       m_nr4MaskingLabel{nullptr};
    QSlider*      m_nr4SuppressionSlider{nullptr};
    QLabel*       m_nr4SuppressionLabel{nullptr};

    // DFNR controls
    QSlider*      m_rn2DryMixSlider{nullptr};
    QLabel*       m_rn2DryMixLabel{nullptr};
    QSlider*      m_dfnrAttenSlider{nullptr};
    QLabel*       m_dfnrAttenLabel{nullptr};
    QSlider*      m_dfnrBetaSlider{nullptr};
    QLabel*       m_dfnrBetaLabel{nullptr};

    // BNR controls — local NVIDIA AFX GPU denoiser
    QLabel*         m_bnrAfxStatus{nullptr};
    QPushButton*    m_bnrAfxDownloadBtn{nullptr};
    NvidiaAfxPack*  m_bnrAfxPack{nullptr};
    QSlider*        m_bnrAfxIntensitySlider{nullptr};
    QLabel*         m_bnrAfxIntensityLabel{nullptr};

    // Per-component list laid out on a shared grid so every row's bar starts at
    // the same column and is the same width (download bars ⇄ installed details).
    QWidget*        m_bnrAfxList{nullptr};
    QGridLayout*    m_bnrAfxListLayout{nullptr};
    struct BnrCompRow {
        QLabel*       name{nullptr};
        QLabel*       size{nullptr};
        QProgressBar* bar{nullptr};
        QLabel*       barText{nullptr};  // overlay on the bar (10px-padded text)
        QLabel*       detail{nullptr};
    };
    QList<BnrCompRow> m_bnrAfxRows;
};

} // namespace AetherSDR
