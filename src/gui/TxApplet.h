#pragma once

#include <QWidget>
#include <QTimer>
#include <QElapsedTimer>
#include <QMetaObject>
#include "models/TxController.h"

#include <QVector>
#include <memory>

class QMenu;
class QPushButton;
class QLabel;
class QSlider;
class QComboBox;
class GuardedSlider;

namespace AetherSDR {

class AtuPreTuneDialog;
class BandPlanManager;
class ControlAvailabilityRegistry;
class RadioModel;
class SliceModel;
struct RadioCapabilities;
class TransmitModel;
class TunerModel;
enum class ATUStatus;

// TX applet: transmit controls matching the SmartSDR TX panel (power/SWR
// gauges, RF and Tune power, TX profile, TUNE/MOX/ATU/MEM, APD).
class TxApplet : public QWidget {
    Q_OBJECT

public:
    explicit TxApplet(QWidget* parent = nullptr);
    ~TxApplet() override;

    void setTransmitModel(TransmitModel* model);
    void setTunerModel(TunerModel* tuner);

    // Wire the dialog dependencies for the ATU right-click menu — band plan
    // for sweep frequency derivation and the RadioModel for slice access
    // and command routing. (#2624)
    void setRadioModel(RadioModel* radio);
    void setBandPlanManager(BandPlanManager* bandPlan);

    // Building a context menu is split from showing it so the actions, their
    // enabled state and their explanatory tooltips can be asserted without
    // entering the modal QMenu::exec() loop. The show* slots build then exec.
    // (#5510)
    void buildAtuContextMenu(QMenu& menu);
    void buildTuneContextMenu(QMenu& menu);
    // Shared entry points for the ATU context menu and main Tools menu.
    void openPreTuneDialog();
    void confirmAndClearAtuMemories();

    // False while the TX slice's output is one the backend cannot meter
    // (IndependentTxAntenna::unmeteredOutputs, the HL2's RF1): both gauges are
    // then dimmed and say "not measured" with the reason (#4954).
    [[nodiscard]] bool txOutputMetered() const { return m_txOutputMetered; }
    // The TX output that is not metered; empty while txOutputMetered().
    [[nodiscard]] QString unmeteredTxOutput() const { return m_unmeteredTxOutput; }

signals:
    // txOutputMetered() or the unmetered output changed.
    void txOutputMeteringChanged(bool metered, const QString& unmeteredOutput);

public slots:
    void updateMeters(float fwdPower, float swr, bool swrValid);
    // Capture raw pre-smoothed FWDPWR for PEP peak-hold tick. (#2561)
    void updatePeakPower(float fwdPowerInstant);
    // Reset the peak-hold tick when TX ends so a held peak does not linger
    // across overs. (#2561)
    void setTransmitting(bool tx);
    void setPowerScale(int maxWatts, bool hasAmplifier);

private:
    void buildUI();
    void configureTxActions();
    TxController::Input localTxInput(TxController::Activity activity);
    void requestTune(bool on, const TxController::Input& input);
    void requestMox(bool on, const TxController::Input& input);
    void requestAtu(const TxController::Input& input);
    void syncFromModel();
    // The RF and tune power readouts while the radio holds a drive ceiling:
    // "≤N%" when it is under the setting, and the reason in tooltip and
    // accessible description (TransmitModel::driveCeilingPercent()).
    void refreshDriveCeiling();
    QString powerReadout(int setting) const;
    // Re-derive txOutputMetered() from the TX slice's output and apply it to
    // the power and SWR gauges. Takes what capabilitiesChanged carried.
    void refreshTxOutputMetering(bool connected, const RadioCapabilities& caps);
    void refreshTxOutputMeteringFromModel();
    void refreshPredistortionControl(bool connected, const RadioCapabilities& caps);
    void watchSliceTxOutput(SliceModel* slice);
    void syncAtuState();
    void syncAtuIndicators();
    // Combines tuner capabilities, TX-path availability and TGXL Operate;
    // no individual input may re-enable controls another input withdrew.
    void updateAtuAvailability();
    // Right-click menu on the ATU button — exposes Pre-tune Bands and
    // Clear ATU Memories. Pre-tune is grayed when MEM is off. (#2624)
    void showAtuContextMenu(const QPoint& pos);
    // Right-click menu on the TUNE button — picks the carrier shape for
    // the *next* tune cycle: "Mono Tone" (single_tone) or "Two Tone".
    // Nothing is persisted — selecting Two Tone is a transient one-shot
    // and the radio reverts to single_tone on its own across power cycles.
    void showTuneContextMenu(const QPoint& pos);

    TransmitModel* m_model{nullptr};
    RadioModel*       m_radioModel{nullptr};
    std::shared_ptr<TxController> m_txController;
    BandPlanManager*  m_bandPlanMgr{nullptr};
    AtuPreTuneDialog* m_preTuneDialog{nullptr};

    // Frequency at which the ATU last reported a successful tune.
    // Used to gate the second-click → bypass behaviour: a click on the ATU
    // button only sends "atu bypass" when status is Successful/OK *and* the
    // current TX frequency still matches the freq we tuned at.  Any freq
    // change between clicks falls back to "atu start". (#1993)
    double m_atuTunedFreqMhz{-1.0};
    ATUStatus m_lastAtuStatus{};

    // Capability inputs to updateAtuAvailability(). Matching and Flex-style
    // memory operations are separate claims; both default permissive so an
    // applet built before a model reports retains the disconnected presentation.
    bool m_radioHasTuner{true};
    bool m_radioHasTunerMemories{true};
    bool m_tgxlOperate{false};

    // Gauges (HGauge*)
    QWidget* m_fwdGauge{nullptr};
    QWidget* m_swrGauge{nullptr};

    // Sliders
    GuardedSlider* m_rfPowerSlider{nullptr};
    GuardedSlider* m_tunePowerSlider{nullptr};
    QLabel*  m_rfPowerLabel{nullptr};
    QLabel*  m_tunePowerLabel{nullptr};

    // Profile dropdown
    QComboBox* m_profileCombo{nullptr};

    // ATU status indicators
    QLabel* m_successInd{nullptr};
    QLabel* m_bypInd{nullptr};
    QLabel* m_memInd{nullptr};
    QLabel* m_activeInd{nullptr};
    QLabel* m_calInd{nullptr};
    QLabel* m_availInd{nullptr};

    // Buttons
    QPushButton* m_tuneBtn{nullptr};
    QPushButton* m_moxBtn{nullptr};
    QPushButton* m_atuBtn{nullptr};
    QPushButton* m_memBtn{nullptr};
    QPushButton* m_apdBtn{nullptr};
    std::unique_ptr<ControlAvailabilityRegistry> m_predistortionAvailability;
    QWidget*     m_apdRow{nullptr};
public:
    // The APD/DPD row has one owner combining Flex's dynamic `apdConfigurable`
    // status + `hasRadioSideDsp` with capability-declared predistortion (Icom DPD).
    void setApdVisible(bool v)
    {
        m_apdConfigurable = v;
        updateApdVisibility();
    }
    void setRadioSideDspAvailable(bool v)
    {
        m_radioHasSideDsp = v;
        updateApdVisibility();
    }
private:
    void updateApdVisibility()
    {
        if (m_apdRow) {
            m_apdRow->setVisible(m_predistortionDeclared
                                 || (m_apdConfigurable && m_radioHasSideDsp));
        }
    }
    bool m_apdConfigurable{false};
    bool m_predistortionDeclared{false};
    bool m_predistortionHasDiagnostics{true};
    // Defaults TRUE so a widget built before any backend reports keeps its
    // pre-existing state; apdConfigurable's own false default is what actually
    // holds the row closed until a Flex says otherwise.
    bool m_radioHasSideDsp{true};

    bool m_updatingFromModel{false};
    // Presentation gate for TX-only meters. Meter replies can be in flight
    // across an un-key, so stopping the poller alone cannot prevent a late
    // non-zero sample from repainting an idle gauge.
    bool m_transmitting{false};
    bool m_forwardPowerRequiresSmoothing{true};
    bool m_forwardPowerScaleFollowsBandRating{false};
    QMetaObject::Connection m_capabilitiesConnection;
    // Slice add/remove and each slice's TX flag and TX antenna, for
    // refreshTxOutputMetering(). Dropped when the RadioModel changes.
    QVector<QMetaObject::Connection> m_txOutputConnections;
    bool m_txOutputMetered{true};
    QString m_unmeteredTxOutput;

    // setPowerScale() no-ops when neither input moved (#4845) — it's called
    // on every RadioModel::infoChanged, most of which carry no scale-relevant
    // change, and gauge->setRange() forces a repaint.
    int  m_lastMaxWatts{-1};
    bool m_lastHasAmplifier{false};
    bool m_havePowerScale{false};
};

} // namespace AetherSDR
