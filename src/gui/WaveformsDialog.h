#pragma once

#include "CanonWindow.h"
#include "core/backends/WaveformEnvRequest.h"

#include <QHash>

#include <functional>
#include <QPointer>
#include <QSet>

class QLabel;
class QAction;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QPushButton;
class QTimer;
class QToolButton;
class QVBoxLayout;

namespace AetherSDR {

struct RadioControlSession;
class AetherGpsTools;
class RadioModel;
class WaveformEnvironmentDialog;
class WaveformInstaller;
class AetherPDDialog;

// Non-modal WFP status and waveform management (Tools -> Waveforms), mirroring
// SmartSDR's File -> Waveforms: WFP power/ready/IP, one row per installed
// waveform with Restart and Remove, plus Environment… on Docker containers. Installs .ssdr_waveform packages and Docker
// images via WaveformInstaller; Docker install is gated by live WFP state
// (WaveformInstallGate.h). Takes RadioModel* to construct WaveformInstaller.
class WaveformsDialog : public CanonWindow {
    Q_OBJECT

public:
    explicit WaveformsDialog(RadioModel* model, QWidget* parent = nullptr);

private slots:
    void onInstallLegacyClicked();
    void onInstallDockerClicked();
    void onInstallRemoteAccessClicked();
    void onInstallAetherPDClicked();
    void onConfigureAetherPDClicked();
    void onRemoveAetherPDClicked();
    // The WSPR receiver (tools/wspr-agent), bundled in AetherSDR.
    void onInstallWsprClicked();
    void onInstallFt8Clicked();
    void onInstallAetherGpsClicked();
    // Removes an older WSPR receiver and installs the bundled one, for
    // WsprConfigureWindow's Update, which then puts its settings back.
    // `done(false)`: the removal or the install didn't start.
    void updateWspr(bool container, const std::function<void(bool)>& done);
    // Removes the installed remote-access shim (the container, or on a radio
    // without a Waveform Processor the legacy waveform) and installs the
    // pinned one again, for a computer that lacks the radio's admin token
    // (TailnetShimDialog's Reset).
    // `update`: asked for by Update, so the notices say Update, not Reset.
    void resetRemoteAccess(bool container, bool update = false);
    void onDStarStartStopClicked();
    void onDStarBrowseClicked();

private:
    void refreshStatus();
    void refreshWaveformList();
    void updateInstallButtonState();
    void refreshDStarStatus();
    void refreshDStarConfiguration();
    void updateDStarControls();
    void saveDStarSettings();
    bool saveDStarConfiguration();
    void populateDStarSerialPorts(const QString& preferredPort = {});
    QString selectedDStarSerialPort() const;
    void installWaveformFile(const QString& title,
                             const QString& filter,
                             bool docker,
                             const QString& initialPath = {});
    // Everything after the file is chosen: WFP gate, installer, progress.
    // `quiet` (the radio health tools): no progress window and no result
    // pop-up; the health bar reports the outcome instead. `finished`, when
    // set, runs as the upload ends, before the result pop-up.
    void installWaveformPath(bool docker, const QString& path, RadioModel* model,
                             const RadioControlSession& session, bool quiet = false,
                             const std::function<void(bool ok)>& finished = {});
    // Downloads, verifies and installs one remote-access package: the
    // container, or the legacy waveform for a radio without a Waveform
    // Processor.
    void installRemoteAccess(bool container);
    // Writes the bundled WSPR package and installs it; false when nothing was
    // started (the reason has been shown).
    bool installWspr(bool docker);
    bool installAetherGps(bool docker);
    // The bottom bar: "Install radio health tools" mirrors whether the radio
    // lists the agent; the readout polls it while installed.
    void updateHealthBar();
    void onHealthToggled(bool install);
    // Row feedback for Restart / Remove: a restart changes nothing visible,
    // so the row says what was asked and what the radio answered.
    void setRowNotice(const QString& name, const QString& text, const QString& tone, bool pending);
    void onWaveformCommandFinished(const QString& action, const QString& name, bool ok,
                                   const QString& message);
    void openEnvironmentEditor(const QString& name);
    void onEnvironmentApplyFinished(const QString& name, const WaveformEnvApplyResult& result);
    void onWaveformRestarted(const QString& name, bool ok);

    RadioModel*        m_radioModel{nullptr};
    QLabel*            m_wfpSupportPill{nullptr};
    QLabel*            m_wfpPowerPill{nullptr};
    QLabel*            m_wfpReadyPill{nullptr};
    QLabel*            m_wfpIpPill{nullptr};
    QLabel*            m_connectedRadioNameLabel{nullptr};
    QLabel*            m_connectedRadioSerialLabel{nullptr};
    QToolButton*       m_installBtn{nullptr};
    QPointer<AetherPDDialog> m_aetherPDDialog;
    QPointer<AetherPDDialog> m_aetherPDInstallDialog;
    QAction*           m_installDockerAction{nullptr};
    QAction*           m_installRemoteAccessAction{nullptr};
    QAction*           m_installWsprAction{nullptr};
    QAction*           m_installAetherPDAction{nullptr};
    QAction*           m_installFt8Action{nullptr};
    QAction*           m_installAetherGpsAction{nullptr};
    // AetherGPS's install state, shared with the AetherGPS window.
    AetherGpsTools*    m_gpsTools{nullptr};
    bool               m_gpsAwaitingShown{false};   // as the AetherGPS row last drew it
    struct RowNotice {
        QString text;
        QString tone;      // "pending", "ok" or "error"
        bool    pending{false};
        quint64 serial{0};
    };
    QHash<QString, RowNotice> m_rowNotices;
    QHash<QString, QPointer<WaveformEnvironmentDialog>> m_environmentDialogs;
    QSet<QString> m_environmentApplies;
    quint64 m_rowNoticeSerial{0};
    class TailnetShimDownloader* m_shimDownloader{nullptr};
    class RadioHealthClient* m_healthClient{nullptr};
    QCheckBox*         m_healthCheck{nullptr};
    QLabel*            m_healthLabel{nullptr};           // storage, or a hint/status
    QLabel*            m_healthResourceLabel{nullptr};   // memory and CPU
    QTimer*            m_healthTimer{nullptr};
    bool               m_healthBusy{false};   // an uninstall in flight
    QWidget*           m_listContainer{nullptr};
    QVBoxLayout*       m_listLayout{nullptr};
    WaveformInstaller* m_installer{nullptr};
    // The model m_installer was built for. The guards in installWaveformFile()
    // establish that a model swap across a file picker is reachable, so a
    // cached installer must not keep uploading to the previous radio (#5568
    // review).
    QPointer<RadioModel> m_installerModel;

    QLabel*      m_dstarStatusLabel{nullptr};
    QLabel*      m_dstarDetailLabel{nullptr};
    QCheckBox*   m_dstarAutoStartCheck{nullptr};
    QLineEdit*   m_dstarExecutableEdit{nullptr};
    QLineEdit*   m_dstarMyCallEdit{nullptr};
    QLineEdit*   m_dstarMyCallSuffixEdit{nullptr};
    QLineEdit*   m_dstarUrCallEdit{nullptr};
    QLineEdit*   m_dstarRpt1Edit{nullptr};
    QLineEdit*   m_dstarRpt2Edit{nullptr};
    QLineEdit*   m_dstarMessageEdit{nullptr};
    QPushButton* m_dstarBrowseBtn{nullptr};
    QToolButton* m_dstarAdvancedBtn{nullptr};
    QWidget*     m_dstarAdvancedPanel{nullptr};
    QLabel*      m_dstarSerialLabel{nullptr};
    QWidget*     m_dstarSerialRow{nullptr};
    QComboBox*   m_dstarSerialCombo{nullptr};
    QToolButton* m_dstarSerialMenuBtn{nullptr};
    QPushButton* m_dstarSerialRefreshBtn{nullptr};
    QPushButton* m_dstarStartStopBtn{nullptr};
    bool m_updatingDStarConfiguration{false};
};

} // namespace AetherSDR
