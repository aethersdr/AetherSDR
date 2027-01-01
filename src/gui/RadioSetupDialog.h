#pragma once

#include "CanonWindow.h"
#include "PeripheralConnectionSource.h"
#include "RadioSetupIpConfigPresentation.h"

#include <QHash>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>
#include <array>
#include <functional>
#include <memory>
#include <vector>

class QLabel;
class QLineEdit;
class QGroupBox;
class QProgressBar;
class QPushButton;
class QComboBox;
class QCheckBox;
class QSpinBox;
class QVBoxLayout;
class QTableWidget;
class QStackedWidget;
class QTreeWidget;
class QTreeWidgetItem;

namespace AetherSDR {

class RadioModel;
class AudioEngine;
class TgxlConnection;
class PgxlConnection;
class AntennaGeniusModel;
class KiwiSdrManager;
class AcomConnection;
class SpeConnection;
class VkampConnection;
class Kpa1500Connection;
class RfkitConnection;
class OmPowerConnection;
class Kpa500Connection;
class Kat500Model;
class Kxpa100Model;
class LpMeterConnection;
class Lp500Connection;
class MicrohamTrioModel;
class PassiveAmpModel;
struct PeripheralDeviceUi;

// Radio Setup: the searchable, category-based configuration window, a canon
// workspace window styled by one sheet (see RadioSetupDialogCommon.h).
class RadioSetupDialog : public CanonWindow {
    Q_OBJECT

public:
    explicit RadioSetupDialog(RadioModel* model, AudioEngine* audio = nullptr,
                              TgxlConnection* tgxl = nullptr,
                              PgxlConnection* pgxl = nullptr,
                              AntennaGeniusModel* ag = nullptr,
                              KiwiSdrManager* kiwiSdrManager = nullptr,
                              AcomConnection* acom = nullptr,
                              SpeConnection* spe = nullptr,
                              VkampConnection* vkamp = nullptr,
                              LpMeterConnection* lpMeter = nullptr,
                              Kpa1500Connection* kpa1500 = nullptr,
                              Kpa500Connection* kpa500 = nullptr,
                              QWidget* parent = nullptr,
                              Kat500Model* kat500 = nullptr,
                              Kxpa100Model* kxpa100 = nullptr,
                              RfkitConnection* rfkit = nullptr,
                              MicrohamTrioModel* trio = nullptr,
                              Lp500Connection* lp500 = nullptr,
                              PassiveAmpModel* passiveAmp = nullptr,
                              OmPowerConnection* omPower = nullptr);
    void selectTab(const QString& tabName);
    void done(int result) override;
    // Like selectTab("Serial & Controllers"), but also scrolls the page so
    // the FlexControl Tuning Knob group is actually in view instead of just
    // landing at the top of a long, scroll-wrapped page (#4940 follow-up —
    // PR #5157 review).
    void revealFlexControlSettings();
    void revealKpa500AdvancedSettings();
    void revealKat500AdvancedSettings();
    void revealKxpa100AdvancedSettings();
    void refreshFlexControlButtonActions();
    void setFlexControlConnectionStatus(bool connected, const QString& port = {});
    // Observed serial PTT/CW port state from SerialPortController (#6972).
    // error is the last open failure's summary, empty when there is none.
    void setSerialPortConnectionStatus(bool open, const QString& device,
                                       const QString& error);
    // Result of the automation-bridge start the Network-tab toggle kicked off
    // (#4181). The start is ASYNCHRONOUS — the token read has to land before
    // the socket can listen — so the toggle handler can't know whether the
    // bridge came up. MainWindow reports back here; on failure we revert the
    // toggle so the operator isn't told the bridge is listening when nothing
    // is. MainWindow owns persistence. No-op if the Network tab hasn't
    // been built (m_automationBridgeBtn == nullptr).
    void reportAutomationBridgeStartResult(bool ok);

    // The system input level shown under PC Audio Devices. Read-only: the
    // owner of the source asks for confirmation and makes any change.
    struct InputLevelSource {
        bool supported{false};
        std::function<QString()> levelText;   // empty: the device reports none
        std::function<bool()> canRaise;
    };
    void setInputLevelSource(InputLevelSource source);
    void refreshInputLevel();

signals:
    void txBandSettingsRequested();
    void raiseInputLevelRequested();
    void soundSettingsRequested();
    void powerGeniusSetupRequested();
    void serialSettingsChanged();
    // The LP-100A poll interval the connection now uses, for the applet tooltip.
    void lpMeterPollIntervalChanged(int ms);
    // Fired when the user toggles SliceLetterDisplay mode in the Themes
    // tab so MainWindow can push a refresh through all slice-letter
    // widgets (the AppSettings value is what's actually consulted at
    // paint time — this signal is just the redraw trigger).
    void sliceLetterDisplayModeChanged();
    // Fired when the user toggles the agent automation bridge in the
    // Network tab. MainWindow starts/stops the in-app bridge that MCP
    // clients (AI coding assistants) connect to. The AppSettings value
    // AutomationBridgeEnabled is persisted by the dialog before the
    // signal fires, so it survives restart.
    void automationBridgeToggled(bool enabled);
    // Fired when the user rotates (or first-generates) the bridge access
    // token. MainWindow persists it and pushes it to the running bridge so
    // the rotation takes effect immediately.
    void automationBridgeTokenRotated(const QString& token);
    // Fired when the user changes the "Allow TX via MCP" toggle (after the
    // one-time confirmation dialog). MainWindow persists it and pushes it to
    // the running bridge; accepted TX actions arm the force-unkey watchdog.
    void automationBridgeTxAllowedChanged(bool allowed);
    // Fired when the user toggles "Observe only" in the Network tab. MainWindow
    // persists it and pushes it to the running bridge, which then refuses every
    // mutating verb (#4188 area 6) — MCP clients can read but not drive.
    void automationBridgeReadOnlyChanged(bool readOnly);
    // Fired when the user changes the VK3AMP hardware variant (600W/1000W/
    // 2000W) in the Peripherals tab. The selection is persisted to
    // PeripheralSettings before this fires; MainWindow re-reads it and
    // pushes the new scale into VkampApplet::setVariant().
    void vkampVariantChanged();
    // Emitted after a peripheral row has been removed and its settings cleared.
    void peripheralRemoved(const QString& id);

public:
    // Test seam: answers the Remove confirmation without a modal box. Receives
    // the device label and the confirmation text; return true to confirm. Pass
    // an empty function to restore the real box.
    // Test seam: a copy of what Setup currently shows for a peripheral, and a
    // way to set the typed-code bookkeeping the way a pending attempt would.
    PeripheralDeviceStatus peripheralStatusForTest(const QString& id) const;
    void editPeripheralStatusForTest(const QString& id,
                                     const std::function<void(PeripheralDeviceStatus&)>& edit);
    // Test seam: replaces a peripheral's link probes (connected directly,
    // relayed by the radio) and returns the ones it had, so the next refresh
    // derives the source as it would from a live link.
    struct PeripheralLinkProbes {
        std::function<bool()> isConnected;
        std::function<bool()> hasRadioRelay;
    };
    PeripheralLinkProbes swapPeripheralLinkForTest(const QString& id, PeripheralLinkProbes probes);
    static void setRemovalConfirmationHookForTest(
        std::function<bool(const QString& label, const QString& text)> hook);

protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    friend class RadioSetupDialogTestAccess;
    // Opens (or re-raises) the list of published releases returned by the
    // "Check for Update" button. Lazy-constructed and non-modal per
    // docs/style/dialog-patterns.md, so the operator can keep it open while
    // staging an installer.
    bool isFlexOnlyPage(const QTreeWidgetItem* item) const;
    bool isCapabilityPageAvailable(const QTreeWidgetItem* item) const;
    bool isGpsSetupAvailable() const;
    // Whether the ANAN Front End page applies: always with nothing connected,
    // and otherwise only to a radio declaring RadioCapabilities::adcFrontEnd.
    bool ananFrontEndAvailable() const;
    bool isGpsPage(const QTreeWidgetItem* item) const;
    void updateRadioCapabilityVisibility();
    void applyMicBoostAvailability();
    QWidget* buildRadioTab();
    QWidget* buildNetworkTab();
    QGroupBox* buildIpConfigGroup();
    QWidget* buildGpsTab();
    QWidget* buildTxTab();
    QWidget* buildPhoneCwTab();
    QWidget* buildRxTab();
    // Manual frequency calibration, for families where correcting the radio's
    // oscillator error is the CLIENT's job (RadioCapabilities::
    // hostFrequencyCalibration — the HL2 today). A Flex calibrates itself and
    // keeps its own Frequency Offset group on the Receive page.
    QWidget* buildCalibrationTab();
    // The RX level group of the Calibration page; returns its reseed.
    std::function<void()> buildLevelCalibrationGroup(QVBoxLayout* vbox);
    // Live DDC0 droop-correction sweep, for families with a measured DDC edge
    // droop (RadioCapabilities::hostDroopCalibration -- the ANAN-G2 today).
    // Mirrors buildCalibrationTab()'s own shape (gated on the capability, not
    // the family; a m_droopReseed lambda re-synced the same two ways).
    QWidget* buildDroopCalibrationTab();
    // Receive front-end options for the ANAN-G2: the seven connect-time
    // options, all read from AnanSettings when a session starts. VISIBLE WITH
    // NOTHING CONNECTED -- see ananFrontEndAvailable() for why that differs
    // from the two pages above it.
    QWidget* buildAnanFrontEndTab();
    // Which Hermes-Lite 2 variant is attached: codec, the dither bit's three
    // meanings, companion filter board, CL1 reference, gateware ATU. Protocol 1 exposes none of
    // it, so these are operator settings (Hl2HardwareOptions). Gated on the
    // backend's declared extension namespace; every control writes through the
    // hl2 extension, which refuses anything else.
    QWidget* buildHl2HardwareTab();
    // Whether the connected backend declares the "hl2" extension namespace —
    // i.e. whether anything will answer the hw.get / hw.set verbs this page is
    // built on. NOT a family-string check: #5554 bars new ones, and the name a
    // backend carries is a different question from the verbs it answers.
    bool declaresHl2Extension() const;
    QWidget* buildAudioTab();
    QWidget* buildFiltersTab();
    QWidget* buildXvtrTab();
    QWidget* buildClientXvtrTab();
    QWidget* buildAntennaNamesTab();
    QWidget* buildApdTab();
    void     refreshApdSamplerCombo(const QString& txAnt);
    QWidget* buildUsbCablesTab();
    QWidget* buildPeripheralsTab();
    // One builder per kind of device; each lays out its own detail page.
    // RadioSetupDialog_Peripherals.cpp.
    void buildAuthNetworkDevice(PeripheralDeviceUi& ui, QWidget* stackParent,
                                const std::function<void()>& refresh);
    void buildSerialNetworkDevice(PeripheralDeviceUi& ui, QWidget* stackParent,
                                  const std::function<void()>& refresh,
                                  const std::shared_ptr<QVector<std::function<void()>>>& pageReseeds);
    void buildVkampDevice(PeripheralDeviceUi& ui, QWidget* stackParent,
                          const std::function<void()>& refresh);
    void buildKpa500Device(PeripheralDeviceUi& ui, QWidget* stackParent,
                           const std::function<void()>& refresh,
                           const std::shared_ptr<QVector<std::function<void()>>>& pageReseeds);
    void buildKat500Device(PeripheralDeviceUi& ui, QWidget* stackParent,
                           const std::function<void()>& refresh,
                           const std::shared_ptr<QVector<std::function<void()>>>& pageReseeds);
    void buildKxpa100Device(PeripheralDeviceUi& ui, QWidget* stackParent,
                           const std::function<void()>& refresh,
                           const std::shared_ptr<QVector<std::function<void()>>>& pageReseeds);
    void buildKpa1500Device(PeripheralDeviceUi& ui, QWidget* stackParent,
                            const std::function<void()>& refresh);
    void buildOmPowerDevice(PeripheralDeviceUi& ui, QWidget* stackParent, const std::function<void()>& refresh);
    void buildPassiveAmpDevice(PeripheralDeviceUi& ui, QWidget* stackParent);
    void buildRfkitDevice(PeripheralDeviceUi& ui, QWidget* stackParent,
                          const std::function<void()>& refresh);
    void buildTrioDevice(PeripheralDeviceUi& ui, QWidget* stackParent,
                         const std::function<void()>& refresh);
    void buildLp500Device(PeripheralDeviceUi& ui, QWidget* stackParent,
                          const std::function<void()>& refresh);
    PeripheralDeviceUi* peripheralDevice(const QString& id) const;
    QWidget* buildUiEnhancementsTab();
    // Phase 2 of GHSA-wfx7-w6p8-4jr2 (#2951) — Pinned Certificates list
    // (host, sha256 fingerprint, pinned date) with per-row Forget and a
    // Forget All button. Backed by WanCertCache in WanConnection.cpp.
    QWidget* buildSmartLinkTab();
    // QRZ.com account for callsign lookups (CW decoder contact card +
    // Tools → Callsign Lookup).  Username in AppSettings, password in the
    // OS keychain, lookups cached 7 days by CallsignLookupService.
    QWidget* buildQrzTab();

public:
    // Public so MainWindow can refresh the table from outside this
    // dialog when an accept-after-mismatch flow rewrites the pin
    // cache. No-op if the SmartLink tab hasn't been built yet
    // (m_pinnedCertsTable == nullptr).
    void     refreshPinnedCertsTable();

private:
#ifdef HAVE_SERIALPORT
    QWidget* buildSerialTab();
#endif

    // SmartLink Pinned Certs UI handle (#2951). Forward-declared at
    // file scope above; full type comes from <QTableWidget> in the cpp.
    QTableWidget* m_pinnedCertsTable{nullptr};

    bool m_peripheralRemovalPending{false};
    bool confirmPeripheralRemoval(const QString& label, const QString& toggleLabel = {});
    RadioModel*  m_model;
    AudioEngine* m_audio{nullptr};
    TgxlConnection*    m_tgxl{nullptr};
    PgxlConnection*    m_pgxl{nullptr};
    AntennaGeniusModel* m_ag{nullptr};
    KiwiSdrManager* m_kiwiSdrManager{nullptr};
    AcomConnection* m_acom{nullptr};
    SpeConnection* m_spe{nullptr};
    VkampConnection* m_vkamp{nullptr};
    LpMeterConnection* m_lpMeter{nullptr};
    Lp500Connection* m_lp500{nullptr};
    Kpa1500Connection* m_kpa1500{nullptr};
    RfkitConnection* m_rfkit{nullptr};
    OmPowerConnection* m_omPower{nullptr};
    Kpa500Connection* m_kpa500{nullptr};
    Kat500Model* m_kat500{nullptr};
    Kxpa100Model* m_kxpa100{nullptr};
    MicrohamTrioModel* m_trio{nullptr};
    PassiveAmpModel* m_passiveAmp{nullptr};
    QTreeWidget* m_navigation{nullptr};
    QStackedWidget* m_pages{nullptr};
    QLabel* m_pageTitle{nullptr};
    QHash<QString, int> m_pageIndexes;
    QHash<int, QTreeWidgetItem*> m_pageItems;
    // First visible navigation match for the current search text (#4183).
    // Stashed by the search filter and committed on Enter, so typing highlights
    // the match without eagerly building deferred, hardware-probing pages.
    QTreeWidgetItem* m_searchFirstMatch{nullptr};
    int m_filtersPageIndex{-1};
    int m_smartLinkPageIndex{-1};
    int m_gpsPageIndex{-1};
    QWidget* m_flexControlInfoField{nullptr};
    QWidget* m_multiFlexInfoField{nullptr};
    QWidget* m_remoteOnInfoField{nullptr};
    QWidget* m_rebootInfoField{nullptr};
    QPushButton* m_micBoostButton{nullptr};
    QGroupBox* m_licenseInfoGroup{nullptr};
    QGroupBox* m_networkIdentityGroup{nullptr};
    QWidget* m_vitaReceiveBufferLabel{nullptr};
    QWidget* m_vitaReceiveBufferControls{nullptr};
    QWidget* m_vitaReceiveBufferStatus{nullptr};
    QWidget* m_networkMtuLabel{nullptr};
    QWidget* m_networkMtuControl{nullptr};
    QWidget* m_privateIpPolicyLabel{nullptr};
    QWidget* m_privateIpPolicyControl{nullptr};
    QPushButton* m_ipDhcpButton{nullptr};
    QPushButton* m_ipStaticButton{nullptr};
    QLineEdit* m_staticIpEdit{nullptr};
    QLineEdit* m_staticMaskEdit{nullptr};
    QLineEdit* m_staticGatewayEdit{nullptr};
    QPushButton* m_ipApplyButton{nullptr};
    IpConfigPresentationState m_ipConfigPresentation;
    std::function<void(bool)> m_validateIpConfig;
    QGroupBox* m_audioCompressionGroup{nullptr};
    QHash<QString, QComboBox*> m_flexControlActionCombos;
    QHash<QString, QString> m_flexControlActionDefaults;
    QLabel* m_flexControlStatusLabel{nullptr};
    QLabel* m_serialStatusLabel{nullptr};
    QPushButton* m_serialOpenButton{nullptr};
    QPushButton* m_serialCloseButton{nullptr};
    // Last pushed state; the Serial page is built lazily and applies it then.
    bool m_serialPortOpen{false};
    QString m_serialPortDevice;
    QString m_serialPortError;
    QGroupBox* m_flexControlGroup{nullptr};
    QPushButton* m_flexControlDetectButton{nullptr};
    QPushButton* m_flexControlCloseButton{nullptr};
    QCheckBox* m_flexControlInvertCheck{nullptr};
#ifdef HAVE_HIDAPI
    std::array<QComboBox*, 4> m_hidEncoderActionCombos{};
    std::array<QComboBox*, 4> m_hidEncoderPushActionCombos{};
    std::array<QComboBox*, 8> m_hidKeyActionCombos{};
    std::array<QComboBox*, 3> m_tmate2EncoderActionCombos{};
    std::array<QComboBox*, 3> m_tmate2EncoderPushActionCombos{};
    std::array<QComboBox*, 6> m_tmate2KeyActionCombos{};
    // TMate 2 backlight spinboxes (RX RGB, TX RGB) and timing controls.
    std::array<QSpinBox*, 6>  m_tmate2BacklightSpins{};
    QSpinBox* m_tmate2OverlayDurationSpin{nullptr};
    QSpinBox* m_tmate2UserInteractionTimeoutSpin{nullptr};
#endif

    // Radio tab fields
    QLabel* m_serialLabel{nullptr};
    QLabel* m_hwVersionLabel{nullptr};
    QLabel* m_regionLabel{nullptr};
    QLabel* m_optionsLabel{nullptr};
    QLabel* m_remoteOnLabel{nullptr};
    QLabel* m_modelLabel{nullptr};
    QLineEdit* m_nicknameEdit{nullptr};
    bool m_nicknamePending{false};
    quint64 m_nicknameEditGeneration{0};
    QLineEdit* m_callsignEdit{nullptr};
    QPushButton* m_remoteOnBtn{nullptr};
    // Network tab → Agent Automation (MCP) toggle. Held so the async start
    // result can reconcile it (#4181); null until buildNetworkTab() runs.
    QPushButton* m_automationBridgeBtn{nullptr};

    // License Info
    QLabel* m_licSubscriptionLabel{nullptr};
    QLabel* m_licExpirationLabel{nullptr};
    QLabel* m_licRadioIdLabel{nullptr};
    QLabel* m_licMaxVersionLabel{nullptr};

    // Lazy page construction — deferred builders keyed by page index (#1776)
    QHash<int, std::function<QWidget*()>> m_deferredBuilders;
    void buildDeferredTab(int index);

    // External APD page (visible only when the radio reports apd configurable=1)
    int                       m_apdPageIndex{-1};
    int                       m_calibrationPageIndex{-1};
    int                       m_rtlReceiverPageIndex{-1};
    // Re-seeds the Calibration page from the LIVE backend value. The page is
    // built once per process (buildDeferredTab erases the builder) and the
    // dialog is a showOrRaisePersistent singleton, so without this the spinbox
    // keeps whatever it read at first build — and the next Trim press would
    // commit that stale number to whichever radio is connected now.
    std::function<void()>     m_calibrationReseed;
    int                       m_droopCalibrationPageIndex{-1};
    int                       m_ananFrontEndPageIndex{-1};
    int                       m_hl2HardwarePageIndex{-1};
    // Same reason as m_calibrationReseed: the page is built once per process
    // and the dialog is a persistent singleton, so a different HL2 connected
    // later would otherwise be shown — and written — with the first one's
    // hardware options.
    std::function<void()>     m_hl2HardwareReseed;
    // Whether the connected HL2 is locked to an external 10 MHz reference at
    // CL1. Cached from the HL2 Hardware page's hw.get reply because the control
    // it gates — the manual ppb spin box — lives on the CALIBRATION page, which
    // reads its own value straight out of the settings scope and has no reason
    // to issue an hl2 extension call of its own. The control must be disabled
    // under a locked reference; the backend refuses the verb too,
    // so a stale cache dims the wrong thing at worst and never writes one.
    bool                      m_hl2ExternalRefLocked = false;
    // Same reason as m_calibrationReseed above, for the Droop Correction page.
    std::function<void()>     m_droopReseed;
    // Same reason again, for the ANAN Front End page: its controls mirror
    // AnanSettings, which another surface can have moved while this dialog was
    // hidden.
    std::function<void()>     m_ananFrontEndReseed;
    // Re-fills the Audio page's PC Input/Output combos from a LIVE device
    // enumeration. Same cause as m_calibrationReseed — page built once, dialog
    // a persistent singleton — but the stale thing here is the LIST, not one
    // value: without it a headset connected after first build never appears,
    // with or without closing the dialog. A QMediaDevices watcher on the page
    // drives the same lambda so the pane also updates while it is open.
    std::function<void()>     m_audioDeviceReseed;
    InputLevelSource          m_inputLevelSource;
    std::function<void()>     m_inputLevelRefresh;   // set once the Audio page is built
    QMetaObject::Connection   m_droopStatusConnection;
    // The HL2 Hardware page's reseed on extensionStatus("hl2", "hw").
    QMetaObject::Connection   m_hl2HwStatusConnection;
    QPointer<QObject>         m_hl2HwStatusBackend;   // the backend it is bound to
    QHash<QString, QComboBox*> m_apdSamplerCombos;

    // Peripherals tab — savers run on dialog close to persist field edits
    // that the user did not commit via the row's Connect/Disconnect button.
    // Currently only used to honour "user cleared IP and closed dialog"
    // → wipe the saved manual IP/port. New-IP edits still require an
    // explicit Connect click so an unfinished value cannot leak in.
    QVector<std::function<void()>> m_peripheralRowSavers;
    std::vector<std::shared_ptr<PeripheralDeviceUi>> m_peripheralDevices;

    // Refresh already-built serial pages without rebuilding their controls.
    // Each page is built once per dialog instance; normal close deletes the
    // dialog. Used by showEvent and Refresh buttons, and empty until the
    // owning page is built so enumeration remains deferred (#1776).
    QVector<std::function<void()>> m_serialPortReseeds;
};

} // namespace AetherSDR
