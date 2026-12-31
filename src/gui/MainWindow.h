#pragma once

#include "RadioTabBar.h"
#include "DeferredSettingsWrites.h"
#include "TxAudioPathPolicy.h"
#include "SharedTxMeterSelection.h"

// ─────────────────────────────────────────────────────────────────────────────
// ⚠️  MainWindow is DECOMPOSED (#3351). Add member fields/declarations here ONLY
//     when genuinely cross-cutting — a feature's method bodies live in the
//     matching MainWindow_*.cpp sibling TU (still MainWindow:: members, declared
//     here only because C++ requires it). Don't grow this class for feature work.
//     Map + decision guide: docs/architecture/mainwindow-decomposition.md
// ─────────────────────────────────────────────────────────────────────────────

#include "core/backends/anan/AnanDiscovery.h"
#include "core/backends/hl2/Hl2Discovery.h"
#include "core/RtlSdrDiscovery.h"
#include "models/RadioModel.h"
#include "models/BandSettings.h"
#include "models/AntennaGeniusModel.h"
#include "models/MicrohamTrioModel.h"
#include "models/SliceLinkPolicy.h"
#include "models/SwrSweepTarget.h"
#include "core/AppSettings.h"
#include "core/FirmwareCurrency.h"
#include "models/VoiceKeyerSource.h"
#include "core/AetherDspModePolicy.h"
#include "core/KiwiSdrTxMutePolicy.h"  // optimistic-unkey Kiwi mute latch
#include "core/RadioMessageTypes.h"   // MessageSeverity for onRadioMessage slot
#include "core/RadioDiscovery.h"
#include "core/AudioEngine.h"
#include "core/ReceivePresentationSync.h"
#include "gui/BandRecallSelectionGuard.h"  // band-recall slice-selection window
#include "gui/BandRecallTypedTune.h"       // typed tune held across a band recall
#include "gui/ConnectSliceEnumerationGuard.h"
#include "gui/CenterLockRebindTracker.h"
#include "gui/DaxRestorePolicy.h"       // #4558 last-session DAX restore window
#include "gui/KiwiRebindTracker.h"      // #4158 band-recall Kiwi re-bind policy
#include "gui/RxPlaybackMuteOwners.h"    // who is holding live RX off the sink
#include "gui/SplitAudioProfile.h"       // #2242 remembered split audio arrangement
#include "gui/SplitQsyObservationPolicy.h"
#include "gui/SplitQsySettings.h"
#include "gui/SplitPairs.h"
#include "gui/ShortcutRefusalNotice.h"
#include "core/CatPort.h"
#ifdef HAVE_WEBSOCKETS
#include "core/TciServer.h"
#endif
#include "models/SmartLinkAccountModel.h"
#include "core/CwDecoder.h"
#include "models/CwRxModel.h"
#include "core/CwCallsignSpotter.h"
#include "models/RttyRxModel.h"
#include "models/DecoderAudioModel.h"
#include "models/TuningIndicatorModel.h"
#include "core/QsoRecorder.h"
#include "RxPlaybackTransmitter.h"
#include "core/ClientPuduMonitor.h"
#include "core/AudioOutputRouter.h"
#include "core/DxClusterClient.h"
#ifdef HAVE_MQTT
#include "core/MqttClient.h"
#endif
#include "core/WsjtxClient.h"
#include "core/PotaClient.h"
#include "core/EibiClient.h"
#include "core/N1MMSpotClient.h"
#include "core/PropForecastClient.h"
#ifdef HAVE_WEBSOCKETS
#include "core/FreeDvClient.h"
#include "gui/FreeDvReporterDialog.h"
#endif
#include <QThread>
#ifdef HAVE_SERIALPORT
#include "core/SerialPortController.h"
#include "core/FlexControlManager.h"
#endif
#include "models/RadioSession.h"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#ifdef HAVE_MIDI
#include "core/MidiControlManager.h"
#endif
#ifdef HAVE_HIDAPI
#include "core/HidEncoderManager.h"
#include "core/ShuttleRateIntegrator.h"
#endif
#include "core/ShortcutManager.h"
#include "ControlActionRegistry.h"
#include "core/SpectrogramBuffer.h"
#include "core/SignalClassifier.h"
#include "core/TgxlConnection.h"
#include "core/PgxlConnection.h"
#include "core/AcomConnection.h"
#include "core/LpMeterConnection.h"
#include "core/Lp500Connection.h"
#include "core/SpeConnection.h"
#include "core/VkampConnection.h"
#include "core/Kpa500Connection.h"
#include "models/Kat500Model.h"
#include "models/Kxpa100Model.h"
#include "models/PassiveAmpModel.h"
#include "core/Kpa1500Connection.h"
#include "core/RfkitConnection.h"
#include "core/DxccColorProvider.h"

#include <QMainWindow>
#include <QSplitter>
#include <QPointer>

class QDialog;
class QMessageBox;
#include <QLabel>
#include <QList>
#include <QMenu>
#include <QSet>
#include <QStatusBar>
#include <QSizeGrip>
#include <QHash>
#include <QJsonObject>
#include <QTimer>
#include <QElapsedTimer>
#include <QEvent>
#include <atomic>
#include <functional>

class QAbstractSlider;
class QMediaDevices;
class QPushButton;
class QShowEvent;
class QWindow;
class QSystemTrayIcon;

#include "gui/ClientEqApplet.h"   // ClientEqApplet::Path enum used in
                                   // onEqCutoffsDragRequested signature.
#include "gui/PersistentDialog.h" // showOrRaisePersistent template needs
                                   // PersistentDialog visible at point of use.

class QStackedWidget;

namespace AetherSDR::WindowChrome {
enum class NativeRectSource;
}

namespace AetherSDR {

enum class RadioSliceSelectionSource;

class AetherClockApplet;
class RttyTxModel;
struct RttyTxConfig;
class Ft8SpotFeed;
class RadioAgentClient;
class WsprSpotFeed;
class PathForecastLayerModel;
class AetherClockEngine;
class AetherClockModel;
class AntennaAnalyzerModel;
class AetherLabWidget;
class AutomationServer;
class ShortcutTooltips;
class CanonWindow;
class CanonStatusBar;
class ConnectionPanel;
class Ctr2ProxyModel;
class FirmwareInstallDialog;
class TitleBar;
class KiwiSdrManager;
struct KiwiSdrAntennaProfile;
class SpectrumWidget;
class SpectrumOverlayMenu;
class IRadioBackend;
class PanadapterApplet;
class MiniPanApplet;
class PanadapterStack;
class WorkspaceCanvas;
class WorkspaceController;
class WorkspaceWindow;
class AdaptiveFilterEngine;
class VoiceSignalDetector;
class AppletPanel;
class BandPlanManager;
class NetworkDiagnosticsHistory;
class MemoryHistoryRing;
class CpuHistoryRing;
class StatusBarDateTimeWidget;
class UiTickLagMeter;
class WhatsNewDialog;
class Nr2WisdomDialog;
class ProfileManagerDialog;
class RadioHealthDialog;
class RadioMessagePresenter;
class HelpDialog;
class SupportDialog;
class SettingsBrowserDialog;
class ProfileImportExportDialog;
class RadioSetupDialog;
class NetworkDiagnosticsDialog;
class SystemInfoDialog;
class AgcCalibrationDialog;
class MemoryDialog;
class NetSchedulerDialog;
class NetReminderBanner;
class NetScheduler;
class NetScheduleService;
struct NetEntry;
struct MemoryEntry;
class PropDashboardDialog;
class UpdateChecker;
class UpdateController;
class UpdatesWindow;
class TxBandDialog;
class BandscopeDialog;
class AetherRxDialog;
class MqttSettingsDialog;
class WaveformsDialog;
class DxClusterDialog;
class CallsignLookupDialog;
class LiveCwContactsDialog;
class Ax25HfPacketDecodeDialog;
class Ft8ReceiveModel;
class Ft8Window;
class PskReporterMapDialog;
class GpsLocationDialog;
class MultiFlexDialog;
#ifdef AETHER_ASR_ENABLED
class CopyAssistController;
#endif
class FlexControlDialog;
class MidiMappingDialog;
#ifdef HAVE_HIDAPI
class RC28MappingDialog;
#endif
class UlanziDialMapperDialog;
#ifdef Q_OS_LINUX
class EvdevEncoderManager;
#elif defined(Q_OS_WIN) && defined(HAVE_HIDAPI)
class UlanziDialWindowsManager;
#elif defined(Q_OS_MACOS)
class UlanziDialMacOSManager;
#else
class UlanziDialBackend;
#endif
class CwxPanel;
class DvkPanel;
class MicInputLevelController;
class VoiceKeyerController;
#ifdef HAVE_RADE_V2
class RadeApplet;
#endif
#ifdef AETHER_ENABLE_RADE_V2
class RadeV2Controller;
#endif
#if defined(Q_OS_MACOS)
class VirtualAudioBridge;
using DaxBridge = VirtualAudioBridge;
#elif defined(HAVE_PIPEWIRE)
class PipeWireAudioBridge;
using DaxBridge = PipeWireAudioBridge;
#endif
class VfoWidget;
class TuningIndicatorBar;
class WfmDemodulator;
class CquamModel;
class IqRecorderModel;
class OnAirMonitor;
class TxLinearityModel;

// Wheel mode for FlexControl: determines what the encoder knob adjusts.
//
// MasterAf was previously a separate enum value that routed identically
// to Volume (see issue #2986).  PR #2925 changed Volume to route to
// master-volume as well, making the two modes byte-identical.  MasterAf
// was removed; the "WheelMasterAf" action string is still accepted in
// flexWheelModeForAction() and mapped to Volume so saved FlexControl
// button bindings keep working.
enum class FlexWheelMode {
    Frequency,
    Volume,
    Power,
    Rit,
    Xit,
    SliceAudio,
    HeadphoneVolume,
    AgcT,
    Apf,
    CwSpeed
};

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // Active-session RadioModel. Bound to the current session's model, so it
    // tracks Multi-Flex session switches. Used by the automation bridge
    // (#3646) to read live model state via get(); keep it read-oriented.
    RadioModel& radioModel() { return m_radioModel; }
    const RadioModel& radioModel() const { return m_radioModel; }
    AudioEngine* audioEngine() const { return m_audio; }
    QsoRecorder* qsoRecorder() const { return m_qsoRecorder; }  // automation bridge
    Q_INVOKABLE void showConnectionDialog();
    Q_INVOKABLE void hideConnectionDialog();
    // fireShortcutAction result codes. Plain ints (not enum class) because the
    // value crosses QMetaObject::invokeMethod as an int return.
    static constexpr int ShortcutFireOk              = 0;
    static constexpr int ShortcutFireUnknownId       = 1;
    static constexpr int ShortcutFireNoDirectHandler = 2;  // event-filter action (ptt_hold, CW keys)
    static constexpr int ShortcutFireTxBlocked       = 3;  // keysTx action, allowTx false
    static constexpr int ShortcutFireTxOk            = 4;  // keysTx handler ran
    static constexpr int ShortcutFireTxDriveBlocked  = 5;  // setsTxDrive action, power ceiling armed
    // Fire a registered ShortcutManager action by id — the exact path a MIDI
    // controller mapping takes (see fireShortcut in MainWindow_Controllers.cpp).
    // Used by the automation bridge (#3646) to reach MIDI/shortcut-only actions
    // that carry no default key sequence and no menu entry. allowTx gates
    // actions registered keysTx (the caller decides policy; the registration
    // site declares the data). Returns a ShortcutFire* code.
    Q_INVOKABLE int fireShortcutAction(const QString& id, bool allowTx);
    int fireShortcutAction(const QString& id, bool allowTx, bool txCeilingArmed,
                            const std::shared_ptr<TxController>& controller);
    // injectKeyEventForAutomation result codes (plain ints, same reason as
    // above). Delivers a real KeyPress/KeyRelease through the application
    // event filter so the momentary family (PTT hold, CW momentary keys),
    // which registers no direct handler, can be exercised by the bridge (#5079).
    static constexpr int KeyInjectOk          = 0;  // delivered and consumed (non-TX)
    static constexpr int KeyInjectUnknownKey  = 1;  // neither an action id nor a parseable sequence
    static constexpr int KeyInjectTxBlocked   = 2;  // keysTx PRESS with allowTx false (releases are never blocked)
    static constexpr int KeyInjectNotConsumed = 3;  // delivered, no momentary handler claimed it
    static constexpr int KeyInjectTxOk        = 4;  // keysTx press delivered and consumed
    static constexpr int KeyInjectUnbound     = 5;  // known action id with no key binding
    static constexpr int KeyInjectTxDriveBlocked = 6;  // ceiling armed: setsTxDrive PRESS, or a lease key on a drive slider
    Q_INVOKABLE int injectKeyEventForAutomation(const QString& spec, bool press, bool allowTx);
    int injectKeyEventForAutomation(const QString& spec, bool press, bool allowTx,
                                    bool txCeilingArmed,
                                    const std::shared_ptr<TxController>& controller);
    // Workspace-canvas bridge hook (RFC #4887 phase 4): status / enable /
    // disable / place, driven by the `workspace` automation verb.  Returns
    // an error key instead of throwing, like the other automation hooks.
    Q_INVOKABLE QVariantMap automationWorkspace(const QString& action,
                                                const QString& args);
    // Inject one learned VFO-knob CC value through MidiControlManager for
    // automation proof. Returns 0 on acceptance, 1 if MIDI is unavailable,
    // and 2 for an out-of-range MIDI value.
    Q_INVOKABLE int injectMidiVfoCcForAutomation(int value);
    QJsonObject automationSetSliceReceiveSource(const QString& arg);
    QJsonObject automationSetCenterLock(int sliceId, bool enabled);
    QJsonObject automationSetSliceLink(int aId, int bId, bool on);  // MainWindow_Wiring.cpp
    QJsonObject automationTune(double mhz, int sliceId = -1);
    QJsonObject automationTargetTune(double mhz);
    QJsonObject automationActivateMemory(int memoryIndex,
                                         const QString& preferredPanId);
    QJsonObject automationReceiveSyncSnapshot() const;
    QJsonObject automationKiwiSdrSnapshot() const;
    // Status-bar TX-timer state for the bridge `get txtimer` verb.
    QJsonObject automationTxTimerSnapshot() const;
    QJsonObject automationSerialSnapshot() const;  // `serial` model (#6972)
    // Unified-title-bar introspection + drive-the-real-control actions for the
    // agent automation bridge (`titlebar` model / `titlebar` verb).
    QJsonObject automationAppletPanelSnapshot() const;
    // Validate synchronously; on success *activate holds the change for the
    // bridge to run on a clean main-loop turn (see AutomationServer).
    bool automationAppletPanelAction(const QString& action, const QString& value,
                                     QString* error, std::function<void()>* activate);
    QJsonObject automationTitleBarSnapshot() const;
    bool automationTitleBarAction(const QString& action, const QString& target,
                                  QString* error, std::function<void()>* activate);

    // Agent automation bridge (#3646) lifecycle. Construction + full
    // handler wiring lives in startAutomationBridge() so it can be driven
    // both at launch (AETHER_AUTOMATION env var, from main.cpp) and at
    // runtime from the Radio Setup → Network toggle. Idempotent: starting
    // while running is a no-op; stopping while stopped is a no-op.
    // sockName empty → the default PID-suffixed name. Returns true once a
    // start is initiated (or already pending/running) and false only when the
    // bind already failed synchronously; observe the result signal below for
    // the actual bind outcome.
    bool startAutomationBridge(const QString& sockName = QString());
    void stopAutomationBridge();
    // Persist a new shared-secret token and push it to the running bridge
    // (the Radio Setup → Network rotate button). Old tokens stop working
    // immediately.
    void setAutomationBridgeToken(const QString& token);
    // Persist the TX-via-MCP opt-in and push it live (Radio Setup → Network).
    // Enabling grants permission; accepted TX actions arm the watchdog lease.
    void setAutomationTxAllowed(bool allowed);
    // Persist the observe-only opt-in and push it live (Radio Setup → Network).
    // When set, the bridge refuses every mutating verb (#4188 area 6).
    void setAutomationReadOnly(bool readOnly);

signals:
    // Synchronous per-pan preflight for every radio-authoritative band-stack
    // restore. wirePanadapter() owns the pending dBm handshake state, while the
    // restore can originate in several MainWindow translation units.
    void bandStackRestoreStarting(const QString& panId);
    // Outcome of an automation-bridge start (#4181). startAutomationBridge()
    // returns as soon as the start is *initiated* — the socket only binds
    // later, inside the async token-read callback — so this is the only
    // signal that says whether the bridge is actually listening. Emitted from
    // both branches of that callback; RadioSetupDialog uses it to reconcile
    // the Network-tab toggle. MainWindow persists the result independently.
    void automationBridgeStartResult(bool ok);
    void agentActivityChanged(const QString& text, const QString& agent);

protected:
    void showEvent(QShowEvent* event) override;
#ifdef Q_OS_WIN
    // Restore WS_MINIMIZEBOX / WS_MAXIMIZEBOX on the HWND under the expanded
    // client area, where WindowChrome drops Qt's caption-button hints.
    void applyWindowsCaptionStyles();
    // The HWND's client rect in physical pixels, read and set through Windows
    // rather than Qt's frame margins, which are wrong under the expanded
    // client area (#6303).
    QRect nativeClientRect() const;
    void setNativeClientRect(const QRect& client);
    QRect nativeNormalRect() const;
    void setNativeNormalRect(const QRect& normal);
    // Per window role ("main", "fullMode", "minimalMode") through the
    // WindowChrome::kNativeGeometryKey document; only under the expanded
    // client area, the only place Qt's margins are wrong. A maximized window
    // uses its normal rect.
    WindowChrome::NativeRectSource nativeRectSource() const;
    void saveNativeClientRect(const QString& role);
    void restoreNativeClientRect(const QString& role);
    // Windows 11: colour the DWM window border to color.background.app.
    void applyWindowsFrameColor();
    // Windows 11: inset the central widget and status bar by the resize band
    // so controls stay clear of the WM_NCHITTEST resize zone, and while
    // maximized by Qt's excess over the native client (#7077). Both are
    // per-monitor device-pixel figures, so this re-runs whenever they can move.
    void applyNonClientBandInsets();
    // Qt delivers DevicePixelRatioChange to event(), never to changeEvent().
    bool event(QEvent* event) override;
    // The QWindow applyNonClientBandInsets() is connected to; setWindowFlags()
    // re-creates the handle, so the connection is re-made per show.
    QPointer<QWindow> m_bandInsetWindow;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
#endif
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    bool eventFilter(QObject* obj, QEvent* event) override;

private slots:
    // Radio/connection events
    void onConnectionStateChanged(bool connected);
    void adjustCatPortCounts(bool connected);  // called from onConnectionStateChanged
    void onConnectionError(const QString& msg);
    void showTerminalConnectionFailure(const QString& message);
    // GHSA-wfx7-w6p8-4jr2 phase 2 (#2951): show mismatch modal and
    // forward the operator's decision back to the WanConnection.
    void onWanCertFingerprintMismatch(quint64 attempt, const QString& host,
                                      const QString& expectedHex,
                                      const QString& presentedHex);
    void onRadioMessage(const QString& text, MessageSeverity severity);
    void onSliceAdded(SliceModel* slice);
    void onSliceRemoved(int id);
    // Push the transmit slice's frequency into TunerApplet's expanded port-A
    // strip. Re-derived from scratch on every call rather than cached against
    // a slice pointer: band recall DROPS and RE-CREATES the slice (keeping its
    // id), so anything bound to the old object goes quietly stale.
    void refreshTunerPortFrequency();
    // Ordinary RX close from the VFO ✕ / "Close Slice" menu (RFC #5468 P01).
    void requestSliceClose(int sliceId);

    // Master volume — single entry point used by both the title bar slider
    // (TitleBar::masterVolumeChanged) and TCI clients (TciServer::
    // masterVolumeRequested) so the audio path, persistence, and TCI
    // broadcast all stay in lockstep regardless of which UI changed it.
    // See issue #1764.
    void applyMasterVolume(int pct);
    void syncTitleBarOutput();

    // A deliberate operator step change from the STEP buttons or the cycle
    // shortcuts. Radio-driven syncs must not come here; see the connect site.
    void applyOperatorTuningStep(int stepHz);

private:
    void refreshPanZoomControls();
    // Why a native-span B/S cannot act on this pan right now, or nullopt.
    // The B/S enable and every command path ask this one question.
    std::optional<QString> nativePanZoomBlockedReason(const PanadapterModel* pan) const;
    // The active band plan's zoom region (low, high MHz) at a frequency.
    std::optional<std::pair<double, double>> bandPlanZoomRegion(double frequencyMhz,
                                                                bool segment) const;
    enum class TuneIntent {
        IncrementalTune,
        AbsoluteJump,
        CommandedTargetCenter,
        ExplicitPan,
        RevealOffscreen,
    };

    enum class BandStackPreselectResult {
        NotNeeded,
        Selected,
        Unsupported,
    };

    struct TuneCenteringResult {
        double oldCenterMhz{0.0};
        double newCenterMhz{0.0};
        double bandwidthMhz{0.0};
        bool followRevealTriggered{false};
        bool hardCenterUsed{false};
        int animationDurationMs{0};
    };

    void buildUI();
    void buildMenuBar();
    void wireUpdateChecker();          // MainWindow_Menus.cpp
    void showUpdatesWindow(bool checkNow);  // MainWindow_Menus.cpp
    void setAutomaticUpdateCheck(bool on);  // MainWindow_Menus.cpp
    void restoreKnownUpdate();         // MainWindow_Menus.cpp
    void restartToUpdate();            // MainWindow_Menus.cpp
    void reportLastUpdate();           // MainWindow_Menus.cpp
    void minimizeActiveApplicationWindow();
    void toggleActiveApplicationWindowFullScreen();
    void applyDarkTheme();
    void updateStatusBarMinimumWidth();
    // Pin the frameless size grip to the bottom-right corner inside the
    // window's contents margins, so it clears the non-client band.
    void positionSizeGrip();

    // Audio thread helpers — invoke AudioEngine methods on the worker thread (#502)
    void audioStartRx();
    void audioStopRx();
    void audioStartTx(const QHostAddress& addr, quint16 port);
    void audioStopTx();
    bool radeV2NeedsMicCapture() const;
    void followRadeV2Mode(const SliceModel* slice);
    void showRadeV2OnVfo(VfoWidget* vfo);
    void updatePcAudioTooltip();
    void setupAudioDeviceChangeMonitor();
    void scheduleAudioDeviceChangeCheck();
    void handleAudioDeviceListChanged();
    void applyAudioDeviceSelection(const QAudioDevice& inputDevice,
                                   const QAudioDevice& outputDevice,
                                   AudioDeviceSelection inputSelection,
                                   AudioDeviceSelection outputSelection,
                                   bool reinitializePcInput);
    void resetMissingAudioDevicesToDefault(bool resetInput,
                                           bool resetOutput,
                                           bool reinitializePcInput);
    void restorePreferredAudioDevices(const QAudioDevice& inputDevice,
                                      const QAudioDevice& outputDevice,
                                      bool reinitializePcInput);
    SliceModel* activeSlice() const;
    SliceModel* controlSlice() const;
    PanadapterModel* controlPanadapter() const;
    bool splitBadgeShown() const;

    // Push the connected backend's reported tuning range into one overlay
    // menu's band panel, so bands the radio cannot reach are disabled rather
    // than tuning it somewhere it hears nothing. A backend that reports no
    // range leaves every band enabled (the Flex behaviour).
    void applyTuningRangeToOverlayMenu(SpectrumOverlayMenu* menu) const;
    void applyTuningRangeToBandApplet() const;
    // Push RadioCapabilities' notch fields into one panadapter: the +TNF
    // button's visibility, the right-click add/remove entries, the depth and
    // permanence submenus, and the width clamps on drag-resize.
    void applyNotchCapabilities(SpectrumWidget* sw) const;

    // The one place a declared RadioCapabilities flag becomes UI visibility.
    // Bound to capabilitiesChanged (every connect/disconnect edge and
    // mid-session revision); each surface gets exactly one owning call here so
    // no two callers fight over setVisible(). Every flag reads
    // `!connected || caps.x`.
    void applyCapabilitiesToUi(bool connected, const RadioCapabilities& caps);
    void applyTxAudioCapabilities(bool connected, const RadioCapabilities& caps);
    void wireStatusBarMessages();

    // Push radio-side-DSP availability into one overlay menu's WNB row. Separate
    // from applyCapabilitiesToUi() because overlay menus are also built lazily
    // as pans appear, and those sites must seed a new menu with the current
    // value — the same reason applyTuningRangeToOverlayMenu() exists.
    bool panWnbSupported() const;
    void applyRadioSideDspToPanDisplay(SpectrumWidget* sw) const;

    // AppSettings key for a pan's persisted RF gain, scoped by radio family:
    // RF gain is a hardware register with family-specific range (Flex -8..+32
    // in 8 dB steps, HL2 AD9866 LNA -12..+48 in 1 dB steps). Flex keeps the
    // unsuffixed key so existing settings survive.
    QString rfGainSettingsKey(SpectrumWidget* sw) const;
    // The Auto RF Gain switch's settings key, family-scoped the same way and
    // for the same reason: an HL2's automatic gain control is not a Flex's.
    static const char* tuneIntentName(TuneIntent intent);
    bool panFollowEnabled() const;
    BandStackPreselectResult preselectBandStackForTune(SliceModel* slice, double mhz,
                                                       const char* source);
    void applyTuneRequest(SliceModel* slice, double mhz,
                          TuneIntent intent, const char* source);
    // The typed tune a band-stack recall was asked for (#7664): sent on the
    // slice the radio re-created, or reported when there is none to send it on.
    void applyTypedTuneAfterBandRecall(const BandRecallTypedTune::Tune& tune);
    void expireTypedTuneAfterBandRecall(const QString& panId, quint64 generation);
    // One wait of the held typed tune: a precise timer, since a coarse one may
    // fire early (re-armed by expireTypedTuneAfterBandRecall if it does).
    void armTypedTuneExpiry(const QString& panId, quint64 generation, qint64 afterMs);
    // Monotonic milliseconds for m_bandRecallTypedTune; not a wall clock.
    qint64 typedTuneNowMs();
    void reportTypedTuneLost(const BandRecallTypedTune::Tune& tune, const char* why);
    bool sendMemoryRecall(int memoryIndex, int sliceId, double memoryFreqMhz);
    // Shared band selection for overlay band buttons and band_* shortcut/MIDI
    // actions (#4543). Flex: sends a band-stack recall (display pan set <panId>
    // band=<key>) and the radio restores freq/mode/filters/antenna; freqMhz/mode
    // are ignored. Non-Flex: sets mode (if non-empty) then freqMhz on the active
    // slice.
    void selectBand(const QString& panId, const QString& bandName, double freqMhz,
                    const QString& mode, const QString& stackKeyHint = QString());
    // Lock / SWR-sweep guards shared by every tune source.  Returns true if the
    // tune must be blocked (and, for a locked active slice, restores the VFO
    // readout).  Lets the edge-pan tune path — which bypasses applyTuneRequest
    // to avoid pan-follow — still honour the same lock/sweep affordances.
    bool tuneBlockedByGuards(SliceModel* slice);
    void applyPanRangeRequest(const QString& panId, double centerMhz,
                              double bandwidthMhz, const char* source);
    // leftFlagEdgeOffsetMhz / rightFlagEdgeOffsetMhz extend the trigger
    // comparison out to the VFO flag's outer edges so the flag panel never
    // clips a pan edge.  Only IncrementalTune consumes the offsets; other
    // intents (CommandedTargetCenter, RevealOffscreen) ignore them.  Default
    // 0.0 preserves the original slice-frequency comparison for non-flag
    // callers.  See #2761 + panFollowVfo() for the integration site.
    TuneCenteringResult revealFrequencyIfNeeded(SliceModel* slice, double mhz,
                                                TuneIntent intent, const char* source,
                                                double leftFlagEdgeOffsetMhz = 0.0,
                                                double rightFlagEdgeOffsetMhz = 0.0);
    // Write step for revealFrequencyIfNeeded's recenters: flex-display pans
    // write through radio+model, kiwi-display pans recenter the widget alone
    // (their radio geometry is frozen) — see PanRecenterPolicy.h.
    void applyTuneCenteringWrite(PanadapterModel* pan, SpectrumWidget* sw,
                                 double newCenterMhz);
    void logTunePolicyDecision(const char* source, TuneIntent intent,
                               double oldFreqMhz, double newFreqMhz,
                               const TuneCenteringResult& result) const;
    void pushSliceFrequencyToOverlays(SliceModel* slice, double mhz);
    static bool isSameDiversityReceivePair(const SliceModel* slice,
                                           const SliceModel* other);
    // Pan-follow-VFO (#989): if mhz is outside the visible pan window, apply
    // the new center locally (immediate repaint) and send the radio command.
    TuneCenteringResult panFollowVfo(SliceModel* s, double mhz, const char* source);
    SpectrumWidget* spectrum() const;
    void setActiveSlice(int sliceId);
    void setActiveSliceInternal(int sliceId, bool revealOffscreen);
    void selectSliceFromRadioState(
        SliceModel* slice,
        RadioSliceSelectionSource source);
    void queueActiveSliceForSpectrumTarget(int sliceId);
    void updateFilterLimitsForMode(const QString& mode);

    // Mini-pan glue. The applet is a VIEW: it creates no radio objects, it just
    // re-slices the active slice's pan down to a +/-3, +/-5 or +/-10 kHz window. The
    // applet's own visibility drives m_miniPanFeedWanted — see the
    // MiniPanApplet::feedWanted wiring in MainWindow_Session.cpp.
    MiniPanApplet* miniPanApplet() const;   // null until the applet panel is built
    void refreshMiniPanFollow();   // rebind readout/passband to the active slice
    void teardownMiniPanFeed();    // unbind + blank the trace
    // Re-slice one main-pan FFT frame into the mini-pan's window.
    void feedMiniPanFromPanFrame(const PanadapterModel* pan,
                                 const QVector<float>& bins);
    void centerActiveSliceInPanadapter(bool forceRadioCenter, double centerMhz = -1.0);
    void pushSliceOverlay(SliceModel* s);
    bool reattachSliceVisualsToPanadapter(SliceModel* s);
    void refreshPanSliceTitle(PanadapterApplet* applet);
    void syncTxWaterfallSliceToSpectrums();
    // #5750: on a radio whose span is one register for the whole board, keep
    // the -/+ span pair live on ONE pane (the TX slice's, else the first
    // docked one) and dim it with the reason on the others; otherwise every
    // pane keeps its own live pair. PanSpanControlGate.h.
    void syncPanSpanControlPlacement();
    // The connected backend declares pan display controls without span, so no
    // zoom route can change it (the Demo). Absent declarations are not fixed.
    bool panSpanFixedByBackend() const;
    // Set while syncKiwiSdrPanadapterUiStates() walks every pane, so the span
    // pair is re-derived once after the walk rather than once per pane.
    bool m_kiwiSpanSyncDeferred{false};
    void updateSplitState();
    void disableSplit();
    // SPLIT on this slice, from its badge or from the shortcut and controllers.
    // What it does is decided by SplitPairs::toggle().
    void toggleSplit(int sliceId, bool fromBadge = false);
    QList<AetherSDR::SplitPairs::Slice> splitPairSlices() const;
    QList<AetherSDR::SplitPairs::Request> liveSplitPairs() const;
    // The live split pairs: SPLIT's own, plus those rigctld, CAT and TCI clients
    // asked for (#3726). The badges, their clicks and everything below use this,
    // so none can act on a split another does not see. Rules: SplitPairs.h.
    void resolveSplitPairs(QHash<QString, SliceModel*>& txByPan,
                           QHash<QString, SliceModel*>& rxByPan) const;
    bool activeSplitPair(SliceModel*& rx, SliceModel*& tx) const;
    // The pair on sliceId's own panadapter only — no fallback to another pan,
    // so a control on one slice can never retune a split somewhere else.
    bool splitPairForSlice(int sliceId, SliceModel*& rx, SliceModel*& tx) const;
    // Split audio memory (#2242): learn the arrangement the operator left, put
    // it back next split. armSplitAudioMirror() subscribes; the mirror IS the
    // record, because by the time the TX slice is torn down its model object is
    // already gone (onSliceRemoved) and cannot be read.
    void armSplitAudioMirror(SliceModel* rx, SliceModel* tx,
                             const AetherSDR::SplitAudioApplyResult& applied);
    void applyAndArmSplitAudio(SliceModel* rx, SliceModel* tx);
    // deferRestore: the slice was removed out of band, and the radio's status
    // burst for the remaining slice is already queued behind this call. A
    // synchronous restore would be overwritten by that stale status (Flex
    // does not echo our own audio_pan back), so it runs one event-loop turn
    // later, after the burst. Verified on a FLEX-8600.
    void recordSplitAudioMirror(bool deferRestore = false);
    void disarmSplitAudioMirror();
    // End a Monitor TX hold that involves any slice on panId, or sliceId.
    // Called on the edges where a temporary hold mute would otherwise be
    // captured as real state: a band recall and a KiwiSDR takeover.
    void endSplitMonitorForPan(const QString& panId);
    void endSplitMonitorForSlice(int sliceId, bool deferWrites = false);
    AetherSDR::SplitAudioProfile loadSplitAudioProfile() const;
    void saveSplitAudioProfile(const AetherSDR::SplitAudioProfile& p);
    // Momentary Monitor TX — the Icom XFC / Kenwood TF-SET / Yaesu TXW control.
    bool handleSplitMonitorShortcut(QKeyEvent* keyEvent, QEvent::Type eventType);
    void beginSplitMonitor(bool keyHeld = false);
    void endSplitMonitor(bool deferWrites = false);
    // A release that found its slices parked for a reconnect (alive, but not
    // in the live map) waits here until RadioModel reclaims them.
    void tryCompletePendingMonitorRelease();
    // Enter split on rxSliceId: create the TX slice offsetMhz above it, or at
    // the mode default (CW 1 kHz, otherwise 5 kHz) when none is given.
    void enterSplit(int rxSliceId, std::optional<double> offsetMhz = std::nullopt);
    // Why enterSplit(rxSliceId) would refuse, or empty when it would not.
    QString splitEntryBlocker(int rxSliceId) const;
    // Split on a radio with one receiver per pan (#7669): a second receiver,
    // tuned to txFreqMhz, becomes the TX slice.
    void enterSplitOnNewReceiver(SliceModel* rxSlice, double txFreqMhz);
    // Closes the pan enterSplitOnNewReceiver() opened, when it still exists.
    void closeSplitCreatedPan();
    // Closes that pan by pointer, for a close deferred past the pan's removal.
    void closeSplitPan(const QPointer<PanadapterModel>& pan);
    // Split Up N kHz (#311): retunes the TX slice, never the RX slice; with no
    // split yet, enters one at RX + N on rxSliceId (the active slice if -1).
    void applySplitOffsetKHz(double offsetKHz, int rxSliceId = -1);
    void showSplitBadgeMenu(int sliceId, const QPoint& globalPos);
    // One status-bar notice per connect session for a control this radio
    // cannot honor. Shared by the commandDropped path and by the
    // capability gates that refuse BEFORE the send (M0, #5263).
    void showUnsupportedControlNotice(const QString& message = {});
    // An antenna button or combo refused a pick because the radio published no
    // port to choose (AntennaChoiceGate.h). Log it and say so, once a session.
    void announceAntennaChoiceRefused(bool tx);
    // Constructor wiring blocks extracted per #3351 Phase 2 — each runs once
    // from the constructor, in original order, defined in its subject TU.
    void wireModemAudioCompletion(); // MainWindow_Wiring.cpp
    void wireMeters();              // MainWindow_Wiring.cpp
    void wireSatellitePosition();   // MainWindow_Wiring.cpp
    void openPowerGeniusSetup();    // MainWindow_Wiring.cpp
    void wireSpotSubsystem();       // MainWindow_Spots.cpp
    // RadioSession precursors (#3351 Phase 2c / #3445) — MainWindow_Session.cpp
    void wireDiscovery();
    void wireRadioModel();
    void wirePanLifecycle();
    void wireCatPorts();            // MainWindow_Session.cpp
    void wireDaxIq();               // MainWindow_Session.cpp
    // Push the current radio picture (discovered LAN + SmartLink radios, which
    // one this client owns) into the title bar's radio tabs.  Coalesced onto
    // the event loop: discovery re-announces every radio every 5 s and each
    // announcement would otherwise rebuild the strip.
    void scheduleRadioTabRefresh();      // MainWindow_Session.cpp
    void refreshRadioTabs();             // MainWindow_Session.cpp
    // Re-establish the connections bound to the backend's PanadapterStream after
    // RadioModel swapped backends for a different radio family.
    void rewirePanStreamAfterBackendSwap();   // MainWindow_Session.cpp
    // PanadapterStream-bound connect groups, each shared by its buildUI-time
    // site and the post-backend-swap rebind so the two can never drift (#4448).
    // Every stream-bound sink lives in one of these; a new one added here is
    // automatically re-bound after a Flex->HL2->Flex swap.
    void wireRxDemodAudioSinks();             // MainWindow_Session.cpp
    bool m_relaySpeakerPlayback{true};
    // Who is asking; see RxPlaybackMuteOwners.h. A plain bool would let
    // whichever producer finished first unmute under the others.
    RxPlaybackMuteOwners m_rxPlaybackMuters;
    void setRxPlaybackMute(const QString& owner, bool mute);   // MainWindow.cpp
    void wirePanStreamTxSink();               // MainWindow_Session.cpp
    void wireTxAudioAuthority();              // MainWindow_Session.cpp
    void wirePanStreamTciSinks();             // MainWindow_Session.cpp
    void wirePooDooTiles();         // MainWindow_DspApplets.cpp
    void wireDspApplets();          // MainWindow_DspApplets.cpp
    using TxAudioPathBlock = AetherSDR::TxAudioPathBlock;
    TxAudioPathBlock txAudioPathBlock() const; // MainWindow_DspApplets.cpp
    QString txAudioPathBlockMessage(TxAudioPathBlock block) const;
    bool showTxAudioPathErrorIfBlocked(); // MainWindow_DspApplets.cpp
    void updateTxAudioPathNotice(); // MainWindow_DspApplets.cpp
    bool txMicChainReady() const;   // MainWindow_DspApplets.cpp
    void refreshTxMicReadyIndicators(); // MainWindow_DspApplets.cpp
    void noticeVoiceKeyWithoutInput(); // MainWindow_DspApplets.cpp
    NoInputVoiceKeyNotice m_noInputVoiceKeyNotice;
    void wireMicInputLevel();          // MainWindow_DspApplets.cpp
    bool computerMicVoiceKeyed() const; // MainWindow_DspApplets.cpp
    void showMicInputNotice(const QString& message, bool canRaise,
                            const QByteArray& deviceId); // MainWindow_DspApplets.cpp
    void openRaiseInputLevel(const QByteArray& forDevice = {}); // MainWindow_DspApplets.cpp
    void openSystemSoundSettings();    // MainWindow_DspApplets.cpp
    MicInputLevelController* m_micInputLevel{nullptr};
    // Binds the Flex-shaped voice controls — PROC and its NOR/DX/DX+ level — to
    // the client-side compressor on a backend that modulates on this host, and
    // publishes that compressor's gain reduction as the TX:COMPPEAK meter.
    // MainWindow_DspApplets.cpp.
    void wireHostModulatedVoiceChain();
    // The HL2 TX proc applet's owner view (TxProcessingOwnerView.h) pushed to
    // the surfaces that show it: P/CW's Source line, the EQ applet's owner
    // line and the AetherTX window's "In use by the radio" rows.
    void syncTxProcOwners();
    // True when the connected radio modulates on this host, so the Flex command
    // plane is not where the TX audio chain lives. Same capability pair
    // MainWindow_Session.cpp tests before opening the mic.
    bool hostModulatesTxAudio() const;
    // Push the operator's PROC state onto the shared client compressor.
    // operatorIntent gates the NOR/DX/DX+ preset write: only a PROC move the
    // operator actually made may overwrite the strip's compressor settings.
    void applySpeechProcessorToClientComp(bool operatorIntent);
    // Push the 8-band graphic EQ onto the shared ClientEq. transmit selects the
    // TX or RX instance.
    void applyGraphicEqToClientEq(bool transmit);
    void wireExternalControllers(); // MainWindow_Controllers.cpp
    void setupCtr2Proxy();          // MainWindow_Controllers.cpp
    void showCtr2Window();          // MainWindow_Controllers.cpp
    void wireKiwiSdr();             // MainWindow_KiwiSdr.cpp
    void refreshKiwiSdrAppletReceivers();
    void refreshKiwiSdrSlices();
    void refreshKiwiSdrWaterfallAvailability();
    void syncKiwiSdrAppletWaterfallState();
    SliceModel* kiwiSdrAudioTargetSlice() const;
    bool setKiwiSdrAudioRouting(bool active);
    bool applyKiwiSdrSliceMute();
    void restoreKiwiSdrSliceMute();
    bool kiwiSdrTransmitMuteRequired() const;
    void syncKiwiSdrTransmitMute();
    void refreshKiwiSdrVirtualAudioControls();
    void refreshKiwiSdrResumeHolds();
    // Everything the resume hold needs that does NOT vary per profile.
    // Resolving the sync target walks slices and the audio delay walks the
    // sync engine, so a sweep over every profile resolves them once instead
    // of once per profile — this runs on every key-down edge, which under CW
    // break-in is once per element.
    struct KiwiSdrResumeHoldContext {
        ReceivePresentationSettings sync;
        QString syncTargetProfileId;  // receiveSyncDelayKiwiProfileId()
        QString delayKiwiProfileId;   // as handed to the audio engine:
                                      // the target under AutoAssist, else empty
        int kiwiAudioDelayMs{0};      // as handed to the audio engine
    };
    KiwiSdrResumeHoldContext kiwiSdrResumeHoldContext() const;
    int kiwiSdrResumeHoldMsForProfile(
        const KiwiSdrAntennaProfile& profile) const;
    int kiwiSdrResumeHoldMsForProfile(
        const KiwiSdrAntennaProfile& profile,
        const KiwiSdrResumeHoldContext& context) const;
    void setKiwiSdrVirtualAntennaForSlice(int sliceId, const QString& profileId);
    // Worker for the above. selectSlice=false suppresses the active-slice steal
    // for automatic re-arms (band-recall finish, #4158 recreation re-bind).
    void setKiwiSdrVirtualAntennaForSliceInternal(int sliceId,
                                                  const QString& profileId,
                                                  bool selectSlice);
    void clearKiwiSdrVirtualAntennaForSlice(int sliceId);
    // The clear above, only while the slice holds anything it undoes; for a
    // caller that may repeat it often (a TCI RX-antenna set).
    void clearKiwiSdrVirtualAntennaIfHeld(int sliceId);
    void prepareKiwiSdrBandRecallForPan(const QString& panId);
    bool finishPreparedKiwiSdrBandRecallForSlice(SliceModel* slice);
    void finishPreparedKiwiSdrBandRecallForPan(const QString& panId);
    void updateKiwiSdrVirtualTrackingForSlice(SliceModel* slice);
    void updateKiwiSdrVirtualAudioControlsForSlice(SliceModel* slice,
                                                   bool includeEnable = true);
    void updateKiwiSdrVirtualReceiverControlsForSlice(SliceModel* slice);
    SliceModel* flexRxPanSourceSlice() const;
    void syncFlexRxPanToAudioEngine();
    void syncActiveSliceSquelchLineToSpectrums();
    SliceModel* squelchSliceForPan(const QString& panId) const;
    // The RX control uses the active slice's mode; each pan uses its own slice.
    std::optional<SquelchLevelScale> activeSliceSquelchScale() const;
    void syncSquelchScaleToUi();
    bool autoSquelchShouldRunOnSpectrum(const QString& panId,
                                        const SpectrumWidget* spectrum) const;
    void syncActiveSliceAutoSquelchToSpectrums();
    void initReceivePresentationSync(); // MainWindow_ReceiveSync.cpp
    void syncReceivePresentationDelaysToAudioEngine(
        bool clearVisualQueueOnAbruptDelayChange = true);
    ReceivePresentationSettings receivePresentationSettings() const;
    ReceiveDelayBreakdown receivePresentationDelayBreakdown() const;
    QString receivePresentationOverlayStatsText() const;
    void setReceivePresentationSyncEnabled(bool enabled);
    void setReceivePresentationSyncMode(ReceiveSyncMode mode);
    void adjustReceivePresentationManualOffsetMs(int deltaMs);
    void resetReceivePresentationManualOffset();
    void setReceivePresentationLatencyMs(int latencyMs);
    int receivePresentationDelayMs(
        ReceivePresentationSource source,
        ReceivePresentationSurface surface,
        const QString& sourceId = QString()) const;
    void deferReceivePresentation(ReceivePresentationSource source,
                                  ReceivePresentationSurface surface,
                                  std::function<void()> apply,
                                  const QString& sourceId = QString());
    bool receivePresentationHasUsableSyncTarget() const;
    void resetReceivePresentationAudioBuffers();
    void resetReceivePresentationAudioBuffersForKiwiSource(
        const QString& sourceId);
    void clearReceivePresentationVisualQueue();
    void clearReceivePresentationVisualQueueForSource(
        ReceivePresentationSource source,
        const QString& sourceId = QString());
    void scheduleReceivePresentationVisualQueue();
    void drainReceivePresentationVisualQueue();
    struct ReceiveSyncTarget {
        enum class State {
            None,
            Usable,
            Ambiguous,
        };
        State state{State::None};
        QString kiwiProfileId;
        int flexSliceId{-1};
        int kiwiSliceId{-1};
        qint64 frequencyHz{0};
        int audibleFlexCount{0};
        int audibleKiwiCount{0};
        int matchingPairCount{0};
        QString reason;

        bool usable() const { return state == State::Usable; }
        bool ambiguous() const { return state == State::Ambiguous; }
    };
    ReceiveSyncTarget resolveReceiveSyncTarget() const;
    QString receiveSyncKiwiProfileId() const;
    QString receiveSyncDelayKiwiProfileId() const;
    qint64 receiveSyncTunedFrequencyHz() const;
    void holdReceivePresentationAutoAssistLock(bool clearVisualQueue = true);
    void resetReceivePresentationAutoAssistState(bool clearEstimate,
                                                 bool clearVisualQueue = true);
    void feedReceivePresentationSyncAudio(ReceivePresentationSource source,
                                          const QByteArray& pcm24kStereoFloat,
                                          const QString& sourceId = QString(),
                                          int sampleRateHz =
                                              AudioEngine::DEFAULT_SAMPLE_RATE);
    void runReceivePresentationAutoAssist();
    void applyReceivePresentationAutoAssistEstimate(
        const ReceiveAudioDelayEstimate& estimate);
    SliceModel* kiwiSdrDisplaySliceForPan(const QString& panId) const;
    QString kiwiSdrProfileForPan(const QString& panId) const;
    QString kiwiSdrOverlayProfileForPan(const QString& panId) const;
    bool kiwiSdrPanDisplaysKiwi(const QString& panId) const;
    // Apply a pan's span limits to its widget, widened to cover a KiwiSDR when
    // this pan is displaying one. Every path that reports limits to a widget must
    // go through here, or a local-backend report clamps a Kiwi zoom. (#4470)
    void applyPanBandwidthLimitsToWidget(const QString& panId,
                                        SpectrumWidget* spectrum,
                                        double minMhz,
                                        double maxMhz) const;
    void setKiwiSdrPanDisplaySource(const QString& panId, bool kiwi);
    void clearKiwiSdrPanDisplaySourceOverride(const QString& panId);
    void clearKiwiSdrPanDisplaySourceOverrides();
    void syncKiwiSdrPanadapterTxInhibit(const QString& panId,
                                        const QString& profileId);
    void syncKiwiSdrDiversityEscControls();
    void syncKiwiSdrPanadapterUiState(const QString& panId);
    // One-shot radio-geometry adoption of the widget's view when a pan stops
    // displaying a kiwi source (the radio pan stayed frozen while recenters
    // were widget-local — see PanRecenterPolicy.h).
    void reconcileFlexPanGeometryAfterKiwiDisplay(const QString& panId,
                                                  SpectrumWidget* spectrum);
    // Re-run a leave-kiwi reconcile that deferred because a gesture was live at
    // the toggle. Called when a gesture settles, so the pan doesn't stay on the
    // frozen kiwi-assignment span until an unrelated gesture happens to correct
    // it.
    void retryDeferredKiwiLeaveReconcile(const QString& panId);
    void retryAllDeferredKiwiLeaveReconcile();
    void syncKiwiSdrPanadapterUiStates();
    enum KiwiSdrUiSyncFlag {
        KiwiSdrUiSyncAppletReceivers = 0x01,
        KiwiSdrUiSyncWaterfallAvailability = 0x02,
        KiwiSdrUiSyncDiversityEsc = 0x04,
        KiwiSdrUiSyncPanadapterStates = 0x08,
    };
    void scheduleKiwiSdrUiSync(int flags);
    // (Re)wire the backend-owned seam signals (audioFrameReady/spectrumFrameReady)
    // to the audio engine / spectrum renderer, plus the demo's ANF/NB and VFO/mode
    // forwards. Re-run on RadioModel::backendRebuilt so the connect-time Flex<->Sim
    // backend swap doesn't leave them dangling on the destroyed backend (RFC #4288 —
    // the demo "no audio / stuck connecting" fix). Safe to re-run: Qt drops a
    // connection when either endpoint dies, and the old backend is destroyed before
    // the new one is built, so no duplicates. Guarded anyway - see the body.
    void wireBackendSeam(AetherSDR::IRadioBackend* backend);
    void wirePureSignalApplet(AetherSDR::IRadioBackend* backend);
    void noteBandRecallForPan(const QString& panId);
    void wirePanadapter(PanadapterApplet* applet);
    // Display panel → "Clone to all Pans": every Display setting from `source`
    // onto every other open pan, radio-side values by the live sliders' commands.
    // A pan whose band change is in flight takes its radio-side values when the
    // change settles; `held` counts those pans among the `cloned` ones.
    struct DisplayClone { int cloned{0}; int held{0}; };
    DisplayClone cloneDisplaySettingsToAllPans(PanadapterApplet* source);
    // Applies what Link Rates and Clone held for a pan, by the live controls'
    // rules, once its band change settles.
    void applyHeldPanDisplayWrites(const QString& panId);
    void syncDisplayPanel(SpectrumWidget* sw);
    AetherSDR::DeferredSettingsWrites m_pendingDisplayWrites;
    // The waterfall rate, only where the backend declares the client the owner.
    bool clientPersistsWaterfallRate() const;
    void scheduleClientWaterfallRateSave(int panIndex, int rate);
    // "Link display rates across pans" (#6799): while on, an operator move of
    // FFT FPS or the waterfall rate on one pan goes to every open pan. One flag
    // per radio in the ClientDisplay document; the cache is reloaded on each
    // connection edge and pushed to every pan's Display panel.
    bool m_linkPanDisplayRates{false};
    void reloadLinkPanDisplayRates();
    void setLinkPanDisplayRates(bool on);
    QList<PanadapterApplet*> displayRateTargets(PanadapterApplet* source) const;
    // FFT FPS and the dBm scale, which a Flex stores for a pan and a radio
    // with no display engine does not. Same store and deferral as the
    // waterfall rate, only where the backend declares the client the owner.
    bool clientPersistsFftFps() const;
    void scheduleClientFftFpsSave(int panIndex, int fps);
    // Per-pan spot marker visibility (#5711). Always client-owned.
    void scheduleClientSpotMarkersOnPanSave(int panIndex, bool on);
    bool clientOwnsPanDbmRange() const;
    void adoptClientOwnedDbmRange(const QString& panId, int panIndex,
                                  float minDbm, float maxDbm);
    void restoreClientOwnedDbmRange(PanadapterModel* pan, int panIndex);
    void scheduleClientFftAverageSave(int panIndex, int average, bool weighted);
    void wirePanDisplayStatus(PanadapterApplet* applet, PanadapterModel* pan);
    void reassertUnmutedSliceAudioForPan(const QString& panId);
    void onMuteAllSlicesToggle();
    void showPanadapterInterlockNotification(const QString& message,
                                             const QString& key = QString(),
                                             const QString& panId = QString());
    // RadioModel::autoRfGainArmSettled: reflect the outcome on every pan's copy
    // of the Auto checkbox, and explain a refusal once, on the active pan.
    void onAutoRfGainArmSettled(bool armed);
    void setActivePanApplet(PanadapterApplet* applet);
    void routeCwDecoderOutput();
    // Feeds the tuning indicator's reading to the active slice's VFO flag and
    // blanks the bar it was on before (#1494).
    void applyTuningIndicator();
    void applyZeroBeatAvailability();
    // Show a decoder panel on exactly one applet — the current decoder target —
    // and hide it on every other pan, so a moved target can't leave a stale
    // dock (#4409). `setter` is setCwPanelVisible or setRttyPanelVisible.
    void setDecoderPanelVisibleOnly(PanadapterApplet* target, bool shouldShow,
                                    void (PanadapterApplet::*setter)(bool));
    void refreshCwDecodeState();
    void refreshCwInputStatus();
    void stopCwRx();
    // QRZ callsign lookup (MainWindow_Callsign.cpp): CW-spotter → lookup
    // service → opt-in live contacts window + manual lookup dialog.
    void wireCallsignLookup();
    void onCwCallsignSpotted(const QString& call);
    void showCallsignLookupDialog(const QString& call = QString());
    void setLiveCwContactsVisible(bool visible);
    void clearLiveCwContact();
    void showGpsLocationDialog();
    void routeRttyDecoderOutput();
    void refreshRttyDecodeState();
    void refreshRttyInputStatus();
    void onRttyDecoderMarkChosen(int hz);
    void onRttyDecoderShiftChosen(int hz);
    void selectRttyRxBackend(const QString& backend);
    void onRttyOptionsChanged(const QString& backend, const QVariantMap& options);
    void refreshRttyRxStatus();
    void rttyRxModelAction();
    // The RTTY pane's ✕: persist "operator does not want this window" and
    // re-run the refresh, which stops the decoder (#5353).
    void onRttyPanelCloseRequested();
    // RTTY transmit (#7814), MainWindow_DigitalModes.cpp. The RTTY pane on
    // screen shows the one transmitter: queue, settings and state.
    void wireRttyTransmit();
    void refreshRttyTxState();
    void pushRttyTxToPane();
    // origin = a keying device's request, null for the pane's own controls.
    void startRttyTx(bool send, const TxCoordinator::Request* origin);
    void onRttyTxStartRequested(bool send, const AetherSDR::TxCoordinator::Request* origin);
    void onRttyTxStopRequested();
    void onRttyTxAbortRequested();
    void onRttyTxTyped(const QString& text);
    void onRttyTxBackspace();
    void onRttyTxTextReplaced(const QString& text);
    void onRttyTxConfigChanged(const AetherSDR::RttyTxConfig& config);
    SpectrumWidget* spectrumForSlice(SliceModel* s) const;
    SpectrumWidget* spectrumForPanIdOrTxSlice(const QString& panId) const;
    void wireVfoWidget(VfoWidget* w, SliceModel* s);
    void wireVfoTelemetry(VfoWidget* vfo, SliceModel* s);
    // Push the active RX slice's filter passband (converted from
    // protocol offsets to audio-domain low/high) to the RX EQ canvases.
    void pushRxFilterCutoffsToEq();
    void enableNr2WithWisdom();  // Wisdom-gated NR2 enable (shared by VFO + overlay)
    void updateNr2Availability(); // Disable NR2 when Opus is active (#1597)
    void registerShortcutActions();
    // Actions declared once and published to keyboard + MIDI
    // (ControlActionRegistry; MainWindow_ControlActions.cpp).
    void registerControlActions();
    void showShortcutNotice(const QString& text, int durationMs);
    // Logged and announced once while its notice is up.
    void refuseControlAction(const QString& name, bool transmitSetup = false);
    QAction* findMenuAction(const QStringList& path) const;
    void fireCwxMacro(int index, const TxController::Input& input);  // F1..F12 = 0..11
    // F<id> on the voice keyer for an outside input, started under that
    // input's request; false when the slot cannot play now.
    bool fireVoiceKeyerSlot(int id, const TxController::Input& input);
    // Band stack stepping and the band-plan strip toggle (registry actions).
    bool hasBandStackEntries() const;
    // Pan ids as the operator sees them: the workspace canvas order when it
    // is on, else the main window's layout order, then any floating pans.
    QStringList panIdsInScreenOrder() const;
    void stepBandStack(int direction);
    void toggleBandPlanStrip();
    // CW decoder RX on/off, the Radio Setup "Decode: RX" switch.
    bool cwDecodeRxEnabled() const;
    void setCwDecodeRxEnabled(bool on);
    // RTTY decoder on/off, the Radio Setup RTTY decode switch.
    bool rttyDecodeEnabled() const;
    void setRttyDecodeEnabled(bool on);
    void nudgeActiveSliceSteps(int steps);
    void cycleBandAction(int direction);
    void cycleModeAction(int direction);
    void applyUiScale(int pct);
    void stepUiScale(int direction);  // +1 = zoom in, -1 = zoom out
    void reapplyStartupGeometryAfterShow();
    void toggleMinimalModeFromAction();
    void toggleMinimalMode(bool on);
    // Toggle the Aetherial Audio Channel Strip — unified TX DSP window.
    // Stubbed in step 1 of #2301; step 4 lazy-creates the strip window
    // and persists visibility via AppSettings("AetherialStripVisible").
    void toggleAetherialStrip();
    // Shared by the status-bar affordance and Tools menu so both keep the
    // keyer panels mutually exclusive and restore the splitter identically.
    void toggleCwKeyerPanel();
    void toggleVoiceKeyerPanel();
    // Status-bar indicators are click-handled labels and containers; a mouse
    // press (eventFilter) and the keyboard (StatusIndicator) share one action.
    bool isStatusIndicator(const QObject* obj) const;
    void activateStatusIndicator(QObject* obj);
    // Shared by the status-bar +PAN affordance and Tools ▸ Add Panadapter… so
    // both route through PanLayoutDialog and the layout machinery.
    void showAddPanadapterDialog();
    // Cutoff-line drag handler shared between the floating ClientEqEditor
    // and the embedded EQ panel inside AetherialAudioStrip.  Writes TX
    // filter cutoffs to TransmitModel, or RX filter offsets to the
    // active SliceModel (with mode-aware audio→slice conversion).
    void onEqCutoffsDragRequested(ClientEqApplet::Path path,
                                  int audioLow, int audioHigh);
    // Single handler for TX chain-stage enable/bypass changes from
    // ANY widget (docked Chain applet OR channel strip).  Refreshes
    // the matching applet's enable indicator and forces a repaint on
    // both chain widgets so they stay in lock-step.
    void onTxChainStageEnabledChanged(AudioEngine::TxChainStage stage,
                                      bool enabled);
    // Toggle OS window-chrome on/off. Persists to AppSettings("FramelessWindow").
    // When on, TitleBar provides the drag surface and window-control buttons.
    void setFramelessWindow(bool on);
    void trackPersistentDialog(PersistentDialog* dialog);

    // Lazy-construct + show + raise + activate for a PersistentDialog
    // subclass.  Collapses the ~10-line "if slot raise else new+setAttribute+
    // setFramelessMode+assign+show" boilerplate at every menu callback into
    // a one-liner.  Auto-registers the dialog so setFramelessWindow() can
    // propagate the frameless toggle without an explicit qobject_cast branch.
    //
    // Slot must be typed QPointer<ConcreteDialog> so the ctor args match.
    // Example: showOrRaisePersistent(m_bandscopeDialog, &m_radioModel);
    template <class T, class... Args>
    void showOrRaisePersistent(QPointer<T>& slot, Args&&... ctorArgs);

    // Lazy-construct + show + raise + activate for a CanonWindow, which is
    // always frameless and so is not tracked for View → Frameless Window.
    // `create` builds the window with this as its parent; it is deleted on
    // close. Returns true when this call created it, so the caller can wire
    // its signals once.
    // Example: if (showOrRaiseCanon(m_fooDialog, [this] { return new FooDialog(this); })) …
    template <class T, class Create>
    bool showOrRaiseCanon(QPointer<T>& slot, Create&& create);

    // Create-or-raise helper for the AetherDSP Settings dialog.  Centralizes
    // the ~17 audio-parameter signal connections that every call site was
    // duplicating; on first construction wires them once, on subsequent calls
    // just raises the existing instance.  Returns nullptr only if construction
    // failed (e.g. allocation failure).
    AetherRxDialog* ensureAetherRxDialog();
    // Push the record/play state the AetherRX window should show: the QSO
    // recorder's in client-side mode, the active slice's in radio-side mode.
    void syncAetherRxRecordButtons();
    // AetherRX's "TX Playback": transmit the last Client-Side recording over
    // the active slice under `input`, the operator's request captured at the
    // click; a second choice while one is transmitting stops it.
    void toggleRxPlaybackTransmit(const TxCoordinator::Request& input);

    // Toggle helper for the AetherDSP Settings dialog: open it when hidden,
    // close it when visible.  Gives the per-slice DSP-tab ADSP button the same
    // press-to-open / press-again-to-close semantics as its sibling AetherTX
    // button (#3877).  close() deletes the WA_DeleteOnClose dialog and clears
    // the QPointer, so the next press re-creates and re-wires via
    // ensureAetherRxDialog()'s wasFresh path.  Only the DSP-tab button toggles;
    // the menu action and chain/strip launchers keep pure open semantics.
    void toggleAetherRxDialog();

    // Wire the txBandSettingsRequested, serialSettingsChanged (HAVE_SERIALPORT),
    // sliceLetterDisplayModeChanged, and QDialog::finished handlers on a freshly-
    // constructed RadioSetupDialog.  Called from every entry point (Settings →
    // Radio Setup, FlexControl, USB Cables, XVTR overlay) so all four sites share
    // identical wiring once they converge on the single PersistentDialog instance
    // (#2781).  prevComp is the audio-compression value captured at open time so
    // the finished handler can detect a change and recreate the RX audio stream.
    void wireRadioSetupDialogSignals(RadioSetupDialog* dlg, const QString& prevComp);

    // Open (or raise) the persistent RadioSetupDialog and, if given a
    // non-empty page name, select that page. Collapses the prevComp/wasFresh/
    // wireRadioSetupDialogSignals dance that used to be copy-pasted at every
    // call site (Settings → Radio Setup, USB Cables, XVTR overlay,
    // FlexControl "Settings…") into one place (#4940 follow-up — PR #5157
    // review). Returns the dialog so a caller needing a page-specific reveal
    // (e.g. revealFlexControlSettings()) can act on it further.
    RadioSetupDialog* openRadioSetupPage(const QString& page = {});
    // Explicit operator disconnect: suppress reconnect, clear remembered
    // routing, and tear down the current radio session.
    void disconnectFromRadioByUser();

    // Reorder the main splitter so the applet panel sits on the left or
    // right of the panadapter stack.  Wired from the dock-side icons in
    // the title bar and persisted via "AppletPanelDockedLeft".
    void setAppletPanelDockedLeft(bool left);

    // Workspace canvas (RFC #4887 phase 3) — MainWindow_Workspace.cpp.
    void wireWorkspaceCanvas();
    void toggleWorkspaceCanvas(bool on, bool preserveEnabledPreference = false);
    QWidget* centralPanWidget() const;
    // One router for band-stack visibility: canvas mode hosts the panel as
    // a canvas item, classic mode shows it inside the stack (#4887 ph 4).
    void setBandStackPanelVisible(bool show);
    // Rebuilds the View-menu workspace switcher on every open (phase 6) —
    // a dynamic menu is never stale and needs no change bookkeeping.
    void rebuildWorkspaceSwitcherMenu(QMenu* menu);
    void rebuildCanvasWindowsMenu(QMenu* menu);

    // Show/hide the applet panel — single source of truth that updates the
    // title-bar dock icons and the persisted "AppletPanelVisible" setting.
    void setAppletPanelVisible(bool visible);

    // Toggle the applet panel between docked-in-splitter and floating in
    // its own Qt::Window.  Persists "AppletPanelFloating" and updates the
    // title-bar pop-out icon highlight.
    void toggleAppletPanelFloating(bool floating);

    // The one entry point for applet-panel layout changes.  Floating, dock
    // side and visibility are three fields of ONE state; the three title-bar
    // controls, Ctrl+Shift+S and the bridge all express a complete desired
    // state here rather than each toggling a field of their own.  Routing
    // them separately is what let the fields disagree — a dock-side click
    // while floating used to dock the panel and then immediately hide it,
    // stranding an invisible panel that took two more clicks to recover.
    void applyAppletPanelState(bool floating, bool dockedLeft, bool visible);

    // Current applet-panel state, read off the real widgets rather than the
    // settings store so a caller sees what is actually on screen.
    void appletPanelState(bool* floating, bool* dockedLeft, bool* visible) const;

    void showMemoryDialog();
    void showQuickAddMemoryDialog(const QString& preferredPanId = {});

    // Net Reminder Scheduler (MainWindow_Nets.cpp).
    void initNetScheduler();
    void showNetSchedulerDialog();
    QJsonObject handleNetReminder(const QString& action, const QJsonObject& params);
    void tuneToNet(const NetEntry& entry);
    void onNetReminderDue(const NetEntry& entry, const QDateTime& occurrenceUtc);
    MemoryEntry captureCurrentNetPreset() const;
    QString netScheduleFilePath() const;
#ifdef HAVE_WEBSOCKETS
    void showFreeDvReporter();
#endif
    void updateKeyerAvailability();
    // Client-side voice keyer (MainWindow_DigitalModes.cpp).
    void wireLocalVoiceKeyer();
    VoiceKeyerSource voiceKeyerSource() const;
    void applyVoiceKeyerSource();
    // The keyer-source chooser behind the DVK panel's settings button.
    void showVoiceKeyerSourceMenu(const QPoint& globalPos);
    void showNr2ParamPopup(const QPoint& globalPos);
    void showNr4ParamPopup(const QPoint& globalPos);
    void showDfnrParamPopup(const QPoint& globalPos);
    void showMnrSettings();
#ifdef HAVE_MQTT
    void showMqttSettingsDialog();
    void publishCwDecodeMqtt(const QString& text, float cost, bool rx);
    void publishRadioStateMqtt();
    void refreshRadioStateDriveAuthority();
#endif
    // Returns the layout in effect afterwards: previousLayout when nothing
    // changed, a smaller one when a refused close stopped a shrink.
    QString applyPanLayout(const QString& layoutId, const QString& previousLayout);
    void startCanvasPanLayoutSettle(const QString& layoutId, int expectedPanCount);
    void settleCanvasPanLayout(const QString& layoutId, int expectedPanCount,
                               int attemptsRemaining, quint64 generation);
    void createPansSequentially(const QString& layoutId, int total,
                                std::shared_ptr<QStringList> panIds, int created);
    void showPanadapterSliceCapacityMessage();
    void updatePaTempLabel();
    void showNetworkDiagnosticsDialog();
    void showSystemInfoDialog();
    void showHelpGuide(const QString& title, const QString& resourcePath);
    void showAgcCalibrationDialog(int sliceId);
    void showAx25HfPacketDecodeDialog();
    void showFt8Window(); // Tools -> FT8/FT4
    void tuneFt8Slice(double mhz, const QString& mode); // the FT8/FT4 window's band selector
    // Construct the AetherModem window hidden if it does not exist yet, and
    // return it. The window hosts the KISS TNC, the mailbox, and the terminal,
    // so the automation bridge has to be able to reach it on a headless box
    // where nobody ever opened it.
    Ax25HfPacketDecodeDialog* ensureAx25HfPacketDecodeDialog();
    // Agent automation bridge entry point for the `modem` and `link` verbs.
    QJsonObject automationModemCommand(const QString& verb, const QString& action,
                                       const QString& value,
                                       const std::shared_ptr<TxController>& controller,
                                       const TxController::Input& input);
#ifdef AETHER_ASR_ENABLED
    void showCopyAssist();
#endif
    void scheduleDigitalVoiceAutoStart();
    void stopDigitalVoiceService(bool waitForExit);
    void showPskReporterMapDialog();
    void startKissTncOnStartupIfConfigured();
    AntennaAnalyzerModel* antennaAnalyzerModel();
    void showAetherLab();
    void returnFromAetherLab();
    void showFlexControlDialog();
    void handleFlexControlTuneSteps(int steps);
    void handleFlexControlButton(int button, int action);
    void handleFlexControlButton(int button, int action, const std::shared_ptr<TxController>& controller);
    void handleVirtualFlexControlWheel(const QString& actionId, int steps);
    void applyFlexControlWheelAction(const QString& actionId, int steps);
    void syncFlexControlDialog();
    void syncFlexControlIndicatorForSettings();
    // Start or stop the Ulanzi Dial backend to match its enable setting.
    void applyUlanziDialEnabled();
    bool ulanziDialEnabled() const;
    void setFlexControlHardwareIndicator(int button);
    QJsonObject buildControlDevicesSnapshot() const;
    void showPropDashboard();
    void showMultiFlexDialog();
    void handleMultiFlexClientDisconnect(quint32 handle, const QString& displayName);
    bool confirmClientSlotAvailability(const RadioInfo& info, QList<quint32>* disconnectHandles);
    // Startup/reconnect autoconnect: called for every discovered radio, from EVERY
    // discovery source (Flex RadioDiscovery *and* hl2::Hl2Discovery). Connects when
    // the radio is the saved LastConnectedRadioSerial and the operator has left
    // "AutoConnectToLastRadio" on. Family-agnostic on purpose — wiring it to one
    // discovery object only is what left HL2 owners hand-picking their radio at
    // every launch.
    void maybeAutoConnectToDiscoveredRadio(const RadioInfo& info);
    // Settle the bookkeeping for an auto-connect that has reached a terminal
    // state. A no-op when the connect in question was a manual one.
    void noteAutoConnectFinished(bool ok);
    void updateExperimentalRadioSupport(bool connected, bool identityWaitExpired = false);
    bool confirmClientSlotAvailability(const WanRadioInfo& info, QList<quint32>* disconnectHandles);
    bool sendWanRadioClientDisconnects(const QString& serial, const QList<quint32>& handles);
    void disconnectWanRadioClients(const WanRadioInfo& info);
    // Lift the adaptive cap on one pan (or every pan) by sending its
    // pre-cap FPS and waterfall rate. Used on throttle lift, and before a
    // disconnect, app close, band change or pan close while capped.
    void restorePreCapPanRates(const QString& onlyPanId = {});
    // Push the throttle's enabled flag and current cap to the radio tab's AT chip.
    void refreshAdaptiveThrottleChip();
    void refreshNetworkQualityIndicators();
    void startWanRadioConnect(const WanRadioInfo& info, bool promptForClientSlots = true);
    void requestWanReconnect();
    void endWanReconnect(const QString& reason);
    void showForcedDisconnectDialog(bool wasWan, const RadioInfo& radioInfo, const WanRadioInfo& wanInfo);
    void setPaTempDisplayUnit(bool useFahrenheit);
    void setPanadapterConnectionAnimation(bool visible, const QString& label = {});
    void finishPanadapterConnectionAnimation();

    // HL2 first-connect WDSP setup dialog (#5052). arm() is called from every
    // dspSetupProgress and only starts a delay; show() builds the window if the
    // build is still running when that delay expires; dismiss() is called from
    // dspSetupFinished AND from setPanadapterConnectionAnimation(false), which
    // is the net that catches a backend destroyed mid-build.
    void armWdspSetupDialog();
    void showWdspSetupDialog();
    void dismissWdspSetupDialog();
    void syncMemorySpot(int memoryIndex);
    void removeMemorySpot(int memoryIndex);
    void clearMemorySpotFeed();
    void rebuildMemorySpotFeed();
    void refreshMemoryBrowsePanel();
    void updateBandStackIndicator();
    SliceModel* preferredMemorySlice(const QString& preferredPanId) const;
    bool activateMemorySpot(int memoryIndex, const QString& preferredPanId = {});
    // The lease holder is usually a QAbstractSlider, but MeterSlider (the
    // TCI/DAX combined meter+gain fader) is a plain QWidget that handles its
    // own keys, so the lease is typed as QWidget* and frees the arrow keys
    // for whichever control is focused.
    void beginSliderShortcutLease(QWidget* slider);
    void renewSliderShortcutLease();
    void releaseSliderShortcutLease(bool clearFocus);
    // Arm the operating QShortcuts only when keyboard shortcuts are on and no
    // slider holds the lease; otherwise their keys fall through (#5483).
    void syncOperatingShortcutsEnabled();

    BandSnapshot captureCurrentBandState() const;
    void restoreBandState(const BandSnapshot& snap);
    void startSwrSweep(int requestedSliceId = -1, int sweepPowerWatts = 1,
                       double customLowMhz = 0.0, double customHighMhz = 0.0);
    void clearSwrSweepPlot();
    void saveSwrSweepCsv();
    void advanceSwrSweep();
    void finishSwrSweep(bool aborted, const QString& reason = {});
    bool swrSweepTargetReady(const SwrSweepTarget& target, const QString& pan,
                             std::optional<double> frequency) const;
    void beginSwrSweepRf();
    void finishSwrSweepAfterTuneStopped();
    void completeSwrSweepFinish();
    void commandSwrSweepFrequency(double freqMhz, int settleMs);
    void updateSwrSweepOverlay(double currentFreqMhz = -1.0);
    void setSwrSweepInputsLocked(bool locked);
    void clearSwrSweepForBandChange(int sliceId, const QString& panId,
                                    const QString& newBandName);
    SliceModel* swrSweepTargetSlice(int requestedSliceId = -1) const;
    void setCwStraightKeyState(bool down, const QString& source = {},
                               quint64 traceId = 0, quint64 sourceMs = 0);
    void setCwLeftPaddleState(bool down, const QString& source = {},
                              quint64 traceId = 0, quint64 sourceMs = 0);
    void setCwRightPaddleState(bool down, const QString& source = {},
                               quint64 traceId = 0, quint64 sourceMs = 0);
    void pushCwPaddleState(const QString& source = {},
                           quint64 traceId = 0, quint64 sourceMs = 0);
    bool handleCwMomentaryShortcut(QKeyEvent* keyEvent, QEvent::Type eventType);
    // The CW, PTT-hold and Monitor-hold handlers, in that order.
    bool dispatchMomentaryKey(QKeyEvent* keyEvent, QEvent::Type eventType);
    // A sided Ctrl/Shift/Alt event as per-side edges through
    // dispatchMomentaryKey(); nullopt when the side is unknown (#7354).
    std::optional<bool> handleSidedModifierEvent(QKeyEvent* keyEvent, QEvent::Type eventType);
    bool handleScopedCwMomentaryShortcut(const QString& action, bool press,
                                         const std::shared_ptr<TxController>& controller,
                                         bool keyboard = true);
    std::shared_ptr<TxController> m_scopedPaddleController;
    TxCoordinator::Request m_scopedPaddleInput;
    bool m_scopedDit{false};
    bool m_scopedDah{false};
    // PTT (Hold) shortcut: resolve the bound key via ShortcutManager (not a
    // hardcoded Qt::Key_Space) so a reassigned PTT-hold key actually keys the
    // radio. Returns true when the bound key was consumed (#3879).
    bool handlePttHoldShortcut(QKeyEvent* keyEvent, QEvent::Type eventType);
    // Says once per session that a bound key was refused because keyboard
    // shortcuts are off. Never consumes the key.
    void noticeRefusedShortcut(QKeyEvent* keyEvent);
    // Fail-safe-to-RX for the momentary-keying family (PTT-hold, CW straight
    // key / paddles). Called when the window/app is deactivated while a
    // momentary key is "held" in our state — the KeyRelease that would un-key
    // goes to whatever now has focus and never reaches our filter, so without
    // this the transmitter stays keyed. Clears every momentary flag and issues
    // the matching un-key. No-ops when nothing is active (#3888, Principle VI).
    void failSafeMomentaryKeyingToRx(const char* reason);
    // True when ev's physical key equals the base key (modifiers stripped) of
    // the action's current binding. Lets a held momentary key un-key on its
    // KeyRelease even when a modifier of a combo binding was released first
    // (#3888, Principle VI).
    bool keyEventMatchesActionBaseKey(const char* actionId,
                                      const QKeyEvent* ev);

    // Core objects
    RadioDiscovery    m_discovery;
    // HPSDR/Metis discovery for Hermes-Lite 2 radios. Feeds the same
    // ConnectionPanel slots as m_discovery, tagged family="hl2".
    hl2::Hl2Discovery m_hl2Discovery;
    // openHPSDR Protocol 2 discovery for the ANAN-G2. Feeds the same
    // ConnectionPanel slots as m_discovery, tagged family="anan".
    anan::AnanDiscovery m_ananDiscovery;
    // Local USB discovery for RTL-SDR devices, tagged family="rtl".
    RtlSdrDiscovery m_rtlDiscovery;
    // Radio sessions (#3445 Camp B / #3351). Each session owns the full
    // per-radio aggregate; today there is exactly one. The vector sits at
    // the old `RadioModel m_radioModel` member position so destruction
    // order relative to the surrounding members is unchanged.
    std::vector<std::unique_ptr<RadioSession>> m_sessions;
    RadioSession*     m_session{nullptr};  // active session (m_sessions.front())
    // Alias into the active session's model. Keeps the ~900 m_radioModel
    // call sites across the MainWindow TUs source-compatible; new code
    // should prefer m_session->radioModel().
    RadioModel&       m_radioModel;
    DxccColorProvider m_dxccProvider;
    AudioEngine*      m_audio{nullptr};
    AetherDspModePolicy m_aetherDspModePolicy;
    bool m_nr2DisabledForCompression{false};
    QThread*          m_audioThread{nullptr};
    QMediaDevices*    m_audioDeviceMonitor{nullptr};
    QTimer            m_audioDeviceChangeTimer;
    QList<QByteArray> m_knownAudioInputIds;
    QList<QByteArray> m_knownAudioOutputIds;
    QByteArray        m_knownDefaultAudioInputId;
    QByteArray        m_knownDefaultAudioOutputId;
    bool              m_audioDeviceDialogOpen{false};
    NetworkDiagnosticsHistory* m_networkDiagnosticsHistory{nullptr};
    // The Runtime Monitor's memory history (#2554), owned here for the same
    // reason the network history is: the dialog is WA_DeleteOnClose and a
    // trend chart that forgot everything on Close would not be a trend.
    // Filled only while the dialog is open (sampling follows visibility).
    std::unique_ptr<MemoryHistoryRing> m_memoryHistory;
    // The Overview tab's CPU history, owned here for the same reason.
    std::unique_ptr<CpuHistoryRing> m_cpuHistory;
    // GUI event-loop tick lag, fed by the perf-heartbeat timer's slot and read
    // by the Runtime Monitor's Overview tab. Lives for the whole window because
    // the heartbeat does; the dialog resets it when it starts reading.
    std::unique_ptr<UiTickLagMeter> m_uiTickLagMeter;
    QsoRecorder*      m_qsoRecorder{nullptr};
    std::unique_ptr<RxPlaybackTransmitter> m_rxPlaybackTx;  // AetherRX "TX Playback"
    // The one live QSO-recorder notice, if any (#4629 review). Held so a
    // repeating condition raises the existing dialog instead of stacking a new
    // one on top — QMessageBox::warning() spins a nested event loop, so a
    // stacked run is both unclosable-feeling and re-entrant. QPointer because
    // the box is WA_DeleteOnClose and may vanish without telling us.
    QPointer<QMessageBox> m_recorderNotice;
    QString               m_recorderNoticeKey;
    // Only one radio session can own a live notice. Per-family suppression is
    // separate and lives under the Icom/HL2 keys in ExperimentalRadioSupport.
    QPointer<QMessageBox> m_experimentalRadioNotice;
    RadioMessagePresenter* m_radioMessagePresenter{nullptr};
    QString m_experimentalRadioSupportIdentityKey;
    quint64 m_experimentalRadioSupportGeneration{0};
    // Show a non-blocking recorder notice, deduped on `key`. Non-blocking is
    // the load-bearing part: the blocking form stalls the caller, which for
    // this signal is either the automation bridge's reply path or the MOX
    // handler mid-transmission.
    void showRecorderNotice(const QString& key,
                            const QString& title,
                            const QString& text);
    std::unique_ptr<AutomationServer> m_automation;  // agent bridge (#3646); nullptr when off
    ClientPuduMonitor* m_finalMonitor{nullptr};
    AudioOutputRouter* m_outputRouter{nullptr};   // registry for output-following sinks (#3306)
    BandSettings      m_bandSettings;
    // CAT ports: up to 8 unified ports (rigctld / TS-2000 / FlexCAT), one per slice.
    // CAT ports are owned by the active RadioSession (#3351 session v2).
    static constexpr int kCatPorts = RadioSession::kCatPorts;
    CatPort* catPort(int i) const { return m_session->catPort(i); }

    // Returns how many CAT ports should be visible in the UI given radio state.
    // 1 when no radio; the backend-aware receiver count when connected.
    int catPortTargetCount() const;
    // Start/stop ports to match CatEnabled master + per-port Enabled flags.
    void applyCatPortCount();
    // One-time settings migration from the old dual-server key schema.
    void migrateCatSettings();
#ifdef HAVE_WEBSOCKETS
    // TciServer is owned by the active RadioSession (#3351 session v2).
    TciServer* tciServer() const { return m_session->tciServer(); }
    FreeDvReporterDialog*  m_freedvReporterDialog{nullptr};
#endif
    SmartLinkAccountModel& m_smartLink{m_radioModel.smartLinkAccounts()};
    AntennaGeniusModel m_antennaGenius;
    TgxlConnection    m_tgxlConn;        // direct TCP 9010 to TGXL for manual relay control
    class TgxlTxController* m_tgxlTxController{nullptr};
    PgxlConnection    m_pgxlConn;        // direct TCP 9008 to PGXL for telemetry
    AcomConnection    m_acomConn;        // ACOM S-series amplifier, serial or ser2net
    LpMeterConnection m_lpMeterConn;    // TelePost LP-100A wattmeter, serial or ser2net
    Lp500Connection m_lp500Conn;        // TelePost LP-500 / LP-700 station monitor, USB HID
    SpeConnection     m_speConn;         // SPE Expert amplifier, serial or ser2net
    VkampConnection   m_vkampConn;       // VK3AMP amplifier, TCP control/status + UDP telemetry
    Kat500Model      m_kat500Model;
    Kxpa100Model      m_kxpa100Model;
    PassiveAmpModel   m_passiveAmpModel;   // external amplifier with no data link
    class Kxpa100RadioAssociation* m_kxpa100Association = nullptr;
    QPointer<class AtuPreTuneDialog> m_kat500PreTuneDialog;
    Kpa500Connection  m_kpa500Conn;      // Elecraft KPA500 amplifier, serial or raw TCP
    RfkitConnection   m_rfkitConn;       // RF-KIT amplifier, REST/JSON over HTTP (default port 8080)
    MicrohamTrioModel m_trioModel;       // microHAM Trio antenna switch (web socket, port 80)
    class MicrohamTrioRadioLink* m_trioLink = nullptr;   // its ports in the antenna menus
    Kpa1500Connection m_kpa1500Conn;     // Elecraft KPA1500 amplifier, TCP or UDP on port 1500 (#4097)
    BandPlanManager*  m_bandPlanMgr{nullptr};
#ifdef HAVE_CW_RX_BACKENDS
    void selectCwRxBackend(const QString& backend);
    void cwRxModelAction();
    void refreshCwRxStatus();
    void appendUnscoredCwText(const QString& text);
    void appendColoredCwText(const QString& text, float cost);
    void refreshCwRxBackend();
#endif
    CwRxModel         m_cwDecoder;
    std::unique_ptr<DecoderAudioModel> m_cwAudio;
    std::unique_ptr<TuningIndicatorModel> m_tuningIndicator; // #1494
    std::unique_ptr<Ft8ReceiveModel> m_ft8Receive; // created on first Tools -> FT8/FT4
    QPointer<TuningIndicatorBar> m_tuningBarShown;
    QPointer<VfoWidget> m_zeroBeatFlag; // the active slice's flag, told why Zero Beat is dimmed
    float             m_cwLastPitchHz{0.0f};
    float             m_cwLastSpeedWpm{0.0f};
    CwDecoder         m_cwDecoderTx;
    CwCallsignSpotter m_cwCallsignSpotter;
    RttyRxModel       m_rttyDecoder;
    std::unique_ptr<DecoderAudioModel> m_rttyAudio;
    RttyTxModel*      m_rttyTx{nullptr};   // the RTTY pane's transmitter
    DxClusterClient*   m_dxCluster{nullptr};
    DxClusterClient*   m_rbnClient{nullptr};
#ifdef HAVE_MQTT
    MqttClient*        m_mqttClient{nullptr};
    QMetaObject::Connection m_radioStateFreqConn;
    QMetaObject::Connection m_radioStateModeConn;
    QTimer                  m_radioStateCoalesceTimer;
    // Cached RadioCapabilities::transmitDriveControl authority == Radio, refreshed
    // on the connect and backend-rebuild edges. publishRadioStateMqtt() runs on
    // every PTT transition and backendCapabilities() builds the whole struct by
    // value, so reading it per publish allocated a band table per CW element.
    bool                    m_radioStateDriveIsReadback = false;
    QMetaObject::Connection m_cwStatsConn;
    QMetaObject::Connection m_cwxSpeedRestoreConn;
    int               m_cwxSavedWpm{0};
    int               m_cwxSavedHz{0};
    int               m_cwxSentWpm{0};
    int               m_cwxSentHz{0};
    bool              m_cwxTransmitting{false};
    bool              m_cwxPublishedTxTrue{false};
    QTimer            m_cwxTxEndTimer;
#endif
    WsjtxClient*       m_wsjtxClient{nullptr};
    PotaClient*          m_potaClient{nullptr};
    EibiClient*          m_eibiClient{nullptr};
    QHash<QString, int>  m_eibiSpotKeyToId;
    N1MMSpotClient*      m_n1mmSpotClient{nullptr};
    // The WSPR receiver on the radio (tools/wspr-agent): its spots for
    // SpotHub and the panadapter. Main thread; it only polls HTTP.
    WsprSpotFeed*        m_wsprFeed{nullptr};
    PathForecastLayerModel* m_pathForecast{nullptr};
    Ft8SpotFeed*         m_ft8Feed{nullptr};
    // Reserves the WSPR receiver's slice in RadioModel when the receiver
    // at `radio` names one, then calls `done`. Waits at most
    // kWsprSliceReadMs: a radio without the receiver refuses at once.
    // Asks one receiver on the radio which slice is its own and reserves it
    // under `label`. Takes ownership of `client`.
    void readReceiverSlice(RadioAgentClient* client, const QString& label,
                           const QHostAddress& radio, std::function<void()> done);
    static constexpr int kWsprSliceReadMs = 1000;
    static constexpr int kWsprSliceRecheckMs = 500;
    PropForecastClient*  m_propForecast{nullptr};
#ifdef HAVE_WEBSOCKETS
    FreeDvClient*      m_freedvClient{nullptr};
#endif
    QThread*           m_spotThread{nullptr};

    // Spot deduplication: callsign → {freqMhz, timestamp ms}
    struct SpotDedup {
        double freqMhz;
        qint64 addedMs;
    };
    QHash<QString, SpotDedup> m_spotDedup;

    // S History Markers — auto-detected voice signals per panadapter
    struct SHistoryEntry {
        double          freqMhz;
        float           peakDbm;
        QString         mode;
        qint64          firstDetectedMs{0};
        qint64          lastSeenMs{0};
        double          widthHz{0.0};
        bool            suspectQrm{false};
        // Hit timestamps for the last 10 seconds. Used to detect both
        // qualification streaks and QRM persistence (>90% occupancy).
        QVector<qint64> hitTimestamps;
        bool            visible{false};
        bool            confirmedVoice{false}; // true once shown as a gold voice marker
        qint64          lastGapMs{0};          // last time a ≥1 s gap was detected (epoch ms)
        // CNN classifier: exponential moving average of carrier probability.
        // 0.0 = strongly voice, 1.0 = strongly carrier. 0.5 = unknown (ONNX absent).
        float           carrierScore{0.5f};
        // Last time a voice-width (1.8–8 kHz) signal was detected while this
        // entry was already QRM-classified.  Drives the "voice over QRM"
        // double-marker — shows both a red QRM marker and a gold voice marker.
        qint64          voiceOverQrmLastMs{0};
    };
    struct SHistoryPanState {
        double centerMhz{0.0};
        double bandwidthMhz{0.0};
        qint64 suppressUntilMs{0};
        qint64 lastFrameMs{0};
        float  fpsEwma{25.0f};  // EWMA of observed frames/sec; starts at 25 fps
        std::shared_ptr<VoiceSignalDetector> detector;
    };
    QHash<QString, QVector<SHistoryEntry>> m_sHistoryData;  // panId → entries
    QHash<QString, SHistoryPanState> m_sHistoryPanState;
    QTimer* m_sHistoryExpireTimer{nullptr};
    bool    m_sHistoryEnabled{false};
    bool    m_sHistoryQrmEnabled{false};
    bool    m_smartSpotFilterEnabled{false};
    qint64  m_smartSpotFilterEnabledMs{0};
    // Single apply path used by the SpotHub Display tab toggles (no
    // View-menu duplicate).  Updates the member flag, persists via
    // AppSettings, pushes to all spectrum widgets, and clears the data
    // hashes when both markers go off.
    void applySHistoryEnabled(bool on);
    void applySHistoryQrmEnabled(bool on);
    void rebuildSHistoryForPan(const QString& panId);
    void expireSHistoryMarkers();
    void onSpectrumReadyForSHistory(quint32 streamId, const QVector<float>& bins, qint64 emittedNs);
    // Adaptive RX filter — drive the fit engine off the same FFT frames (RFC #3878).
    void onSpectrumReadyForAdaptiveFilter(quint32 streamId, const QVector<float>& bins, qint64 emittedNs);
    AdaptiveFilterEngine* m_adaptiveFilterEngine{nullptr};  // parented to this
    // Per-pan spectrogram ring buffer for CNN classification.
    // shared_ptr so QHash COW can copy the pointer on detach without deep-copying
    // the 32-frame ring buffer (unique_ptr is non-copyable, which breaks QHash::operator[]).
    QHash<QString, std::shared_ptr<AetherSDR::SpectrogramBuffer>> m_spectrogramBuffers;
    AetherSDR::SignalClassifier m_signalClassifier;

    // Passive spot identity and expiry.
    int m_nextPassiveSpotId{-2000000};
    QHash<int, qint64> m_passiveSpotExpiryMs;
    // N1MM spot identity: N1MMSpotParser::spotKey(dxcall, freq) -> passive
    // spot id, so an "add" for a callsign already on this band updates the
    // existing spot instead of minting a duplicate (#2906).
    QHash<QString, int> m_n1mmSpotIdByKey;

    // WSJT-X Rx/Tx frequency overlay (#4526). One live entry per WSJT-X
    // instance id — a second instance on another slice/band gets its own
    // marker, same per-instance keying #3595 established for spot placement.
    // Swept by the existing passiveSpotExpiryTimer (MainWindow_Spots.cpp):
    // an instance that stops reporting Status (exited without a clean Close,
    // network dropped) has its marker cleared rather than sitting on a stale
    // frequency forever.
    QHash<QString, WsjtxStatus> m_wsjtxInstances;
    QHash<QString, qint64> m_wsjtxInstanceLastSeenMs;
    void rebuildWsjtxMarkers();
    // External controllers run on a dedicated worker thread (#502)
    QThread*             m_extCtrlThread{nullptr};
#ifdef HAVE_SERIALPORT
    SerialPortController* m_serialPort{nullptr};
    FlexControlManager*   m_flexControl{nullptr};
    bool                  m_flexControlConnected{false};
    // Observed serial PTT/CW port state, as last reported by the controller
    // (#6972). Radio Setup and the `serial` bridge model read this, never the
    // SerialPortOpen request setting.
    bool                  m_serialPortOpen{false};
    QString               m_serialPortDevice;
    QString               m_serialPortError;      // empty unless the last open failed or the device was lost
    int                   m_serialPortErrorCode{0};
    int                   m_serialPortFailureKind{0};  // SerialOpenFailureKind
    QString               m_serialPortGroup;
    QPointer<QMessageBox> m_serialOpenErrorBox;   // one at a time, never stacked
    quint64               m_serialSettingsRevision{0};
    void queueSerialPortSettings(SerialOpenOrigin origin = SerialOpenOrigin::Requested);
    void handleSerialConnectionState(bool open, const QString& device,
                                     const QString& error, int nativeCode,
                                     int failureKind, const QString& group, SerialOpenOrigin origin);
    void showSerialOpenError(const SerialOpenFailure& failure, const QString& title,
                             const QString& summary);
#endif
    QTimer               m_flexCoalesceTimer;
    double               m_flexTargetMhz{-1.0};
    FlexWheelMode        m_flexWheelMode{FlexWheelMode::Frequency};
    int                  m_flexActiveLedButton{0};
    // (No client-side band/segment zoom bools: the toggles read the pan's
    // radio-authoritative model state — togglePanZoomModeForPan, #4057.)
    void togglePanZoomMode(bool segmentZoom);
    void togglePanZoomModeForPan(const QString& panId, bool segmentZoom);
    void setPanZoomMode(bool segmentZoom, bool enable);
    void zoomActivePanadapter(double factor);
    // Absolute span centered on the active slice, clamped to the pan's limits.
    bool setActivePanSpan(double bandwidthMhz);
#ifdef HAVE_HIDAPI
    HidEncoderManager*   m_hidEncoder{nullptr};
    static QString hidEncoderDefaultAction(int encoderIndex);
    static QString hidEncoderDefaultPushAction(int encoderIndex);
    void refreshStreamDeckLabels();
    void updateRC28Leds();
    bool rc28HoldActionActive(const QString& action) const;
    void dispatchHidAction(const QString& actionName, const QString& gestureLabel,
                           const std::shared_ptr<TxController>& controller);
    QMetaObject::Connection m_sdRitConn;
    QMetaObject::Connection m_sdXitConn;
    // RC-28 F-key LED refresh, rewired to the active slice on each slice change
    QMetaObject::Connection m_rc28RitConn;
    QMetaObject::Connection m_rc28XitConn;
    QMetaObject::Connection m_rc28LockConn;
    // Hold-detection state for RC-28 F1/F2 — one slot per key so the two can be
    // held independently without clobbering each other. Index 0 = F1, 1 = F2. (#3323)
    QTimer* m_rc28HoldTimer[2]{nullptr, nullptr};
    bool    m_rc28HoldConsumed[2]{false, false};
    std::shared_ptr<TxController> m_rc28Inputs[2];
    // RC-28 stateful action flags
    bool    m_rc28PttLatched{false};
    uint8_t m_lastRC28LedByte{0xFF};  // last byte sent; 0xFF forces first write
    bool    m_hidFastTune{false};
    bool    m_hidFineTune{false};
    int     m_hidPulseAccum{0};     // accumulated RC-28 encoder pulses for sensitivity divider
    int     m_hidSensitivity{1};    // RC-28 pulses required per frequency step (1 = off)
    bool    m_hidAutoSnap{false};   // snap to nearest 1 kHz after rotation stops
    QTimer* m_hidSnapTimer{nullptr};
    // Contour shuttle ring (#5928): the ring only reports when it moves, so
    // this timer integrates the held position into steps while deflected.
    QTimer*               m_shuttleTimer{nullptr};
    QElapsedTimer         m_shuttleClock;
    ShuttleRateIntegrator m_shuttleRate;
    QString               m_shuttleAction;          // cached per deflection
    double                m_shuttleSpeed{1.0};      // cached per deflection
    bool                  m_shuttleLockNotified{false};
    void onShuttleChanged(int position);
    void onShuttleTick();
    void stopShuttle();
    enum class TMate2Overlay { None, Volume, Power, Speed, Wpm, Rit, Xit, Shift, Agc, Apf, Text };
    TMate2Overlay m_tmate2Overlay{TMate2Overlay::None};
    int     m_tmate2OverlayValue{0};
    QString m_tmate2OverlayText;
    qint64  m_tmate2OverlayUntilMs{0};
    qint64  m_tmate2LastUserInteractionMs{0};
    bool    m_tmate2DisplayBlanked{false};
    QTimer  m_tmate2OverlayTimer;
    QTimer  m_tmate2IdleTimer;
    // Last S-meter reading (dBm) and TX power (watts) from the active slice;
    // cached so updateTMate2Display/Indicators() can re-send without signal args.
    float   m_tmate2SmeterDbm{-140.0f};
    float   m_tmate2TxWatts{0.0f};
    bool tmate2OverlayActive() const;
    QString tmate2OverlayName() const;
    int tmate2IdleTimeoutMs() const;
    void restartTMate2IdleTimer();
    void noteTMate2Interaction();
    void blankTMate2Display();
    void triggerTMate2Overlay(TMate2Overlay overlay, int value);
    void triggerTMate2TextOverlay(const QString& text);
    void updateTMate2Display();
    void updateTMate2Status();
    void updateTMate2Indicators();
    // Per-slice connections rewired in setActiveSlice() so TMate 2 indicators
    // track mode, RIT, XIT, and lock changes on the active slice.
    QMetaObject::Connection m_tmate2LockConn;
    QMetaObject::Connection m_tmate2ModeConn;
    QMetaObject::Connection m_tmate2RitConn;
    QMetaObject::Connection m_tmate2XitConn;
#endif

    // Touch tap-and-hold -> synthesized right-click / context menu. On a
    // touchscreen Qt synthesizes a LEFT click from a tap; a press held in place
    // long enough is turned into a right-click here, so press-and-hold acts like
    // the right mouse button (context menus) with no physical mouse. Driven from
    // the qApp eventFilter watching Qt's synthesized mouse events. Kept outside
    // HAVE_HIDAPI: a touchscreen gesture, not a USB encoder one (#6782).
    QTimer*           m_touchHoldTimer{nullptr};
    QPoint            m_touchHoldGlobalPos;
    QPointer<QWidget> m_touchHoldWidget;
    bool              m_touchHoldSwallowRelease{false};  // a fired hold owns the click

    // The amplifier's forward power and SWR reach the S-Meter, the cross-needle
    // and the TMate2 from TWO sources — the radio-relayed AMP meters and the
    // amplifier's own port-9008 status. They are the same measurement, so the
    // choice is rate, not truth, and the rule has to be the same one the
    // applet gauges use or the shared meters go back to last-writer-wins.
    // See applyAmpTxMeters() and kRelayMeterFreshnessMs.
    QElapsedTimer m_ampRelayTxStamp;
    void applyAmpTxMeters(float watts, float swr, bool fromRelay, bool swrMeasured = true);
    SharedTxMeterSelection sharedTxMeterSelection();
    // Marks the shared TX meters as an estimated or measured passive-amplifier
    // output, or clears the mark.
    void updatePassiveAmpMeterQualifier();
    SharedTxMeterSource m_sharedTxMeterSource{SharedTxMeterSource::Radio};
#ifdef Q_OS_LINUX
    EvdevEncoderManager*       m_dialBackend{nullptr};
#elif defined(Q_OS_WIN) && defined(HAVE_HIDAPI)
    UlanziDialWindowsManager*  m_dialBackend{nullptr};
#elif defined(Q_OS_MACOS)
    UlanziDialMacOSManager*    m_dialBackend{nullptr};
#else
    UlanziDialBackend*         m_dialBackend{nullptr};
#endif
    std::optional<bool>        m_ulanziDialEnabledLogged;  // last enable state logged
    QSet<QString>              m_dialActiveMidiGates;
    // True while the DIAL is holding PTT.  Distinct from m_pttHoldActive so a
    // dial release cannot un-key a PTT the keyboard is still holding.
    bool                       m_dialPttHoldActive{false};
#ifdef HAVE_MIDI
    MidiControlManager*  m_midiControl{nullptr};
    QTimer               m_midiTuneIdleTimer;
    double               m_midiTuneTargetMhz{-1.0};
    void registerMidiParams();
    bool dispatchScopedMidiTx(const QString& id, float value,
                               const std::shared_ptr<TxController>& controller);
    struct MidiActionTrace {
        QString paramId;
        quint64 traceId{0};
        quint64 callbackMs{0};
        quint64 dispatchMs{0};
    };
    MidiActionTrace m_currentMidiTrace;
    // MIDI param setters indexed by ID — called on main thread from
    // paramActionTrace signal (worker thread cannot call them directly). (#502)
    QHash<QString, std::function<void(float)>> m_midiSetters;
    QHash<QString, std::function<float()>>     m_midiGetters;
    QSet<QString>                              m_midiToggleIds;
#endif
    std::optional<QPointer<SliceModel>>        m_midiToggleSlice;

    // GUI — left sidebar
    AntennaAnalyzerModel* m_antennaAnalyzer{nullptr};
    AetherLabWidget* m_aetherLabWidget{nullptr};
    QStackedWidget* m_labWorkspaceStack{nullptr};
    bool m_aetherLabActive{false};
    ConnectionPanel* m_connPanel{nullptr};

    // GUI — main area
    TitleBar*         m_titleBar{nullptr};
    CanonStatusBar*   m_canonStatusBar{nullptr};
    ::QSizeGrip*      m_sizeGrip{nullptr};
    QSplitter*        m_splitter{nullptr};
    PanadapterStack*  m_panStack{nullptr};
    // Workspace canvas (RFC #4887 phase 3) — created in wireWorkspaceCanvas()
    // (MainWindow_Workspace.cpp).  When canvas mode is on, m_workspaceCanvas
    // sits in the splitter slot m_panStack normally occupies and hosts it as
    // a canvas item; centralPanWidget() is what splitter size/stretch code
    // compares against so both arrangements share one code path.
    WorkspaceCanvas*     m_workspaceCanvas{nullptr};
    WorkspaceController* m_workspaceController{nullptr};
    QAction*             m_workspaceCanvasAction{nullptr};
    quint64              m_canvasPanLayoutGeneration{0};
    quint64              m_panLayoutRequestGeneration{0};
    QString              m_pendingCanvasPanLayoutId;
    int                  m_pendingCanvasPanLayoutTarget{-1};
    // Additional canvas windows (phase 7), keyed by surface id.  A hidden
    // window stays in the map (hide-and-keep reuses its canvas object);
    // only remove/shutdown deletes.
    QHash<QString, WorkspaceWindow*> m_workspaceWindows;
    QAction*             m_workspaceEditAction{nullptr};
    bool                 m_statusMessageMirrorWired{false};
    QMetaObject::Connection m_miniPanFreqConn;    // active-slice freq → mini-pan centre
    QMetaObject::Connection m_miniPanFiltConn;    // active-slice filter → mini-pan passband
    bool m_miniPanFeedWanted{false};              // applet visible → consume frames
    QPointer<PanadapterApplet> m_panApplet;  // backward compat alias to active applet
    QPointer<PanadapterApplet> m_cwDecoderApplet;
    QPointer<PanadapterApplet> m_rttyDecoderApplet;

    // GUI — right applet panel
    AppletPanel*     m_appletPanel{nullptr};
    KiwiSdrManager*  m_kiwiSdrManager{nullptr};
    int              m_kiwiSdrUiSyncFlags{0};
    bool             m_kiwiSdrUiSyncPending{false};
    int              m_kiwiSdrTrackedSliceId{-1};
    int              m_kiwiSdrAudioSliceId{-1};
    bool             m_kiwiSdrAudioPreviousMute{false};
    bool             m_kiwiSdrAudioMuteApplied{false};
    bool             m_kiwiSdrAudioMuteChanging{false};
    bool             m_kiwiSdrAudioTransmitMuted{false};
    AetherSDR::KiwiSdrTxMuteLatch m_kiwiSdrTxMuteLatch;
    AetherSDR::KiwiSdrTxMaskWatchdog m_kiwiSdrTxMaskWatchdog;
    QMetaObject::Connection m_kiwiSdrAudioMuteConnection;
    QHash<int, bool> m_kiwiSdrVirtualPreviousMute;
    struct KiwiSdrBandRecallPreparation {
        QString panId;
        QString profileId;
    };
    QHash<int, KiwiSdrBandRecallPreparation> m_kiwiSdrBandRecallPreparations;
    // Per-pan epoch so a stale prepare() grace timer can't finish/clear a newer
    // band recall that superseded it within the grace window.
    QHash<QString, quint64> m_kiwiSdrBandRecallGenerations;
    QSet<QString>    m_kiwiSdrFlexDisplayPans;
    // Retain client-side receiver state across the slice teardown/rebuild a
    // FLEX band-stack recall performs. The trackers are pure lifecycle policy;
    // MainWindow owns their side effects and shared grace window.
    KiwiRebindTracker    m_kiwiRebind;
    CenterLockRebindTracker m_centerLockRebind;
    // Per-pan band-recall generation: makes the shared grace timer's Kiwi
    // marker clear generation-safe against overlapping recalls, the same way
    // the Center Lock tracker guards its own resolution.
    QHash<QString, quint64> m_bandRecallGenerationByPan;
    quint64              m_bandRecallGeneration{0};
    static constexpr int kBandRecallRecreateGraceMs = 1500;
    // Upper bound on the extended slice-selection window. The base window is
    // the grace period above; reconstruction evidence pushes it out, but never
    // past this, so a chatty session can't hold selection suppressed.
    static constexpr int kBandRecallSelectionGuardMaxMs = 4000;
    // When radio-driven active-slice selection is synchronization-only. Not
    // m_bandRecallGenerationByPan: this window must not open when the band
    // write is dropped, and must outlast a slow rebuild. See the header.
    BandRecallSelectionGuard m_bandRecallSelection{
        kBandRecallRecreateGraceMs, kBandRecallSelectionGuardMaxMs};
    // How long a typed tune waits for a band recall's slice rebuild: for the
    // slice to be removed, and then for it to come back. On a FLEX-6300 on a
    // LAN the removal came 46 ms to 2.4 s after the band write and the slice
    // was back up to 3.1 s after it (#7664). One limit for both waits: a
    // shorter one for the removal tuned the old slice 1.5 s in, and the radio
    // then rebuilt it on the band's saved frequency.
    static constexpr int kBandRecallTypedTuneMaxMs = 8000;
    // The typed frequency a band recall was asked for, held until the radio
    // has re-created the slice. See the header.
    BandRecallTypedTune m_bandRecallTypedTune{
        kBandRecallTypedTuneMaxMs, kBandRecallTypedTuneMaxMs};
    QElapsedTimer m_bandRecallTypedTuneClock;
    static constexpr int kConnectSliceEnumerationGraceMs = 3000;
    ConnectSliceEnumerationGuard m_connectSliceEnumeration{
        kConnectSliceEnumerationGraceMs};
    ReceivePresentationSync m_receivePresentationSync;
    ReceiveAudioDelayEstimator m_receiveAudioDelayEstimator;
    ReceivePresentationQueue<std::function<void()>> m_receivePresentationVisualQueue;
    QHash<QString, qint64> m_receivePresentationVisualLastDueMs;
    QTimer* m_receivePresentationVisualTimer{nullptr};
    quint64 m_receivePresentationVisualSequence{0};
    int m_receivePresentationLastFlexAudioDelayMs{-1};
    int m_receivePresentationLastKiwiAudioDelayMs{-1};
    QVector<float> m_receiveSyncFlexAudio;
    QVector<float> m_receiveSyncKiwiAudio;
    QString m_receiveSyncKiwiProfileId;
    QElapsedTimer m_receiveSyncEstimateTimer;
    QElapsedTimer m_receiveSyncDriftTimer;
    quint64 m_receiveSyncEstimateGeneration{0};
    bool m_receiveSyncEstimateInFlight{false};
    int m_receiveSyncLastEstimateOffsetMs{0};
    int m_receiveSyncStableEstimateCount{0};
    ReceiveAudioDelayEstimate m_receiveSyncLastCandidate;
    int m_receiveSyncLastCandidateAbsoluteOffsetMs{0};
    bool m_receiveSyncLastCandidateAvailable{false};
    bool m_receiveSyncLastAcceptedLock{false};
    bool m_receiveSyncLastNearAppliedLock{false};
    bool m_receiveSyncLastFarRelockEligible{false};
    qint64 m_receiveSyncLastFrequencyHz{0};
    bool m_receiveSyncHaveLastEstimate{false};
    bool m_receiveSyncTargetUnavailable{false};

    // Modeless dialogs
    QPointer<DxClusterDialog> m_spotHubDialog;
    QPointer<CallsignLookupDialog> m_callsignLookupDialog;
    QPointer<LiveCwContactsDialog> m_liveCwContactsDialog;
    QAction* m_liveCwContactsAction{nullptr};
    QString m_lastCwContactCall;
    QPointer<RadioSetupDialog> m_radioSetupDialog;
    QPointer<NetworkDiagnosticsDialog> m_networkDiagnosticsDialog;
    QPointer<SystemInfoDialog> m_systemInfoDialog;
    QPointer<AgcCalibrationDialog> m_agcCalibrationDialog;
    QPointer<PropDashboardDialog> m_propDashboardDialog;
    QPointer<TxBandDialog> m_txBandDialog;
    // The wideband converter view (View menu). Gated on a CAPABILITY, never on
    // a family: the window asks RadioCapabilities::widebandConverterView and
    // invokes the verb that record names.
    QPointer<BandscopeDialog> m_bandscopeDialog;
    QPointer<MemoryDialog> m_memoryDialog;
    QPointer<RadioHealthDialog> m_radioHealthDialog;
    QPointer<NetSchedulerDialog> m_netSchedulerDialog;
    NetScheduler* m_netScheduler{nullptr};
    NetScheduleService* m_netService{nullptr};
    NetReminderBanner* m_netReminderBanner{nullptr};
    QSystemTrayIcon* m_trayIcon{nullptr};
    QPointer<Ax25HfPacketDecodeDialog> m_ax25HfPacketDecodeDialog;
    QPointer<Ft8Window> m_ft8Window;
#ifdef AETHER_ASR_ENABLED
    QPointer<CopyAssistController> m_copyAssistController;
    QPointer<PanadapterApplet> m_copyAssistApplet;
    QMetaObject::Connection m_copyAssistFreqConn; // active-slice retune → clear decode
#endif
    QPointer<PskReporterMapDialog> m_pskReporterMapDialog;
    QPointer<GpsLocationDialog> m_gpsLocationDialog;
    QPointer<MultiFlexDialog> m_multiFlexDialog;
    QPointer<FlexControlDialog> m_flexControlDialog;
    QPointer<WhatsNewDialog> m_whatsNewDialog;
    QHash<QString, QPointer<HelpDialog>> m_helpDialogs;   // by resource path
    QPointer<SupportDialog> m_supportDialog;
    QPointer<CanonWindow> m_aboutWindow;
    QPointer<AetherRxDialog> m_rxDialog;
    QPointer<Nr2WisdomDialog> m_nr2WisdomDialog;
    // The running NR2 wisdom worker and its cancel flag, so shutdown can stop
    // it before AudioEngine teardown needs the FFTW planner lock (#6287).
    QPointer<QThread> m_nr2WisdomThread;
    std::shared_ptr<std::atomic_bool> m_nr2WisdomCancel;
#ifdef HAVE_MQTT
    QPointer<MqttSettingsDialog> m_mqttSettingsDialog;
#endif
    QPointer<WaveformsDialog> m_waveformsDialog;
    QPointer<ProfileManagerDialog> m_profileManagerDialog;
    QPointer<SettingsBrowserDialog> m_settingsBrowserDialog;
    QPointer<ProfileImportExportDialog> m_profileImportExportDialog;
#ifdef HAVE_MIDI
    QPointer<MidiMappingDialog> m_midiDialog;
#endif
#ifdef HAVE_HIDAPI
    QPointer<RC28MappingDialog> m_rc28MappingDialog;
#endif
    QPointer<UlanziDialMapperDialog> m_ulanziMapperDialog;

    // Tracks PersistentDialogs so setFramelessWindow() can propagate the
    // frameless toggle without explicit per-dialog branches. Registration
    // prunes null and duplicate QPointers so repeated close/reopen cycles do
    // not grow the list when the frameless setting is never toggled.
    QList<QPointer<PersistentDialog>> m_persistentDialogs;

    // Menus
    QMenu*           m_profilesMenu{nullptr};
    QAction*         m_txBandAction{nullptr};
    QMenu*           m_tuneInhibitMenu{nullptr};  // Flex rear-panel TX outputs — dimmed off-Flex (#5263)
    // Settings ▸ "Autostart DAX with AetherSDR". Held so
    // applyCapabilitiesToUi() can hide it on a radio with no DAX streams.
    // Null on platforms without a DAX bridge, where the entry is never created.
    QAction*         m_autoDaxAction{nullptr};
    // Tools ▸ Waveforms... and Settings ▸ multiFLEX... — held so
    // applyCapabilitiesToUi() can hide them on a radio with no installable
    // waveforms / no multi-client sessions.
    QAction*         m_waveformsAction{nullptr};
    QAction*         m_multiFlexAction{nullptr};
    QAction*         m_swrScanAction{nullptr};
    QAction*         m_preTuneAction{nullptr};
    QAction*         m_clearAtuAction{nullptr};
    QAction*         m_addPanAction{nullptr};
    QAction*         m_aetherialAction{nullptr};
    QAction*         m_cwKeyerAction{nullptr};
    QAction*         m_copyAssistAction{nullptr};
    QAction*         m_voiceKeyerAction{nullptr};
    QAction*         m_gpsDashboardAction{nullptr};
    QAction*         m_agcTCalibrationMenuAction{nullptr};
    // Single owner of every Tools ▸ enable/visible/tooltip decision. Called from
    // applyCapabilitiesToUi() *and* the menu's aboutToShow, because the
    // automation bridge reaches menu-bar actions without popping the menu
    // (AutomationServer.cpp doInvoke) and would otherwise only ever see the
    // construction-time state. One function so the two passes cannot drift.
    void updateToolsMenuState();
    QAction*         m_aetherControlAction{nullptr};
    QAction*         m_flexControlKnobAction{nullptr};

    // Audio stream re-creation flag (after profile load)
    bool             m_needAudioStream{false};
    qint64           m_profileLoadRadioStateWriteHoldUntilMs{0};
    QSet<QString>    m_pendingProfileLoadPanDimensions;
    QHash<QString, int> m_profileLoadPendingFftYpixels;
    QHash<QString, qint64> m_profileLoadPanDimensionsSettlingUntilMs;

    // Selected WAN radio retained for explicit UI reconnect policy.
    WanRadioInfo     m_pendingWanRadio;
    QString          m_pendingWanAccount; // account the pending radio belongs to
    QTimer           m_wanReconnectTimer;
    bool             m_wanReconnectAttemptInProgress{false};

    // Status bar labels (SmartSDR-style)
    QLabel* m_connStatusLabel{nullptr};   // hidden, used for connection state logic
    QLabel* m_addPanLabel{nullptr};
    QLabel* m_tnfIndicator{nullptr};
    QLabel* m_cwxIndicator{nullptr};
#ifdef AETHER_ASR_ENABLED
    QLabel* m_asrIndicator{nullptr};  // status-bar ASR (Copy Assist) toggle
#endif
    CwxPanel* m_cwxPanel{nullptr};
    DvkPanel* m_dvkPanel{nullptr};
    // RFC #4214 client-side voice keyer: recordings on this computer, driven
    // through the same DVK panel as the radio DVK. The controller owns the
    // keyer, its transmit route and the preview player; this window only
    // follows the keyer it resolves. See wireLocalVoiceKeyer().
    VoiceKeyerController* m_voiceKeyer{nullptr};
    QLabel* m_dvkIndicator{nullptr};
    QLabel* m_fdxIndicator{nullptr};
    QMetaObject::Connection m_tnfIndicatorConnection;
    QMetaObject::Connection m_fdxIndicatorConnection;
    // Manufacturer row above the model. Hidden unless the connected radio
    // reports a make its own model string does not already carry — see
    // refreshRadioIdentityLabels().
    QLabel* m_radioMakeLabel{nullptr};
    QLabel* m_radioInfoLabel{nullptr};
    QLabel* m_radioVersionLabel{nullptr};
    // Last manufacturer the backend reported. Cached because it arrives on
    // capabilitiesChanged while the model and version arrive on infoChanged,
    // and every one of those edges has to repaint the same three labels.
    QString m_radioManufacturer;
    // Verdict last painted onto m_radioVersionLabel. Cached so the click
    // handler does not have to re-derive it: the label is only a link to the
    // release notes while it is actually showing an out-of-date firmware, and
    // the handler must agree with what the operator can see.
    AetherSDR::FirmwareCurrency::Status m_radioFirmwareCurrency{
        AetherSDR::FirmwareCurrency::Status::Unknown};
    void refreshRadioIdentityLabels();
    // Recomputes m_radioFirmwareCurrency and repaints the version row from it.
    // Called only by refreshRadioIdentityLabels(), which owns the whole
    // identity stack. Lives in MainWindow_Session.cpp.
    void applyFirmwareCurrencyToVersionLabel();
    // The version row's StatusIndicator action: opens the release notes of the
    // radio's own line while the firmware is out of date, otherwise nothing.
    void openFirmwareUpdate();
    QLabel* m_stationLabel{nullptr};
    QLabel* m_stationNickLabel{nullptr};
    QLabel* m_gpsLabel{nullptr};
    QLabel* m_gpsStatusLabel{nullptr};
    QLabel* m_bandStackIndicator{nullptr};
    QLabel* m_cpuLabel{nullptr};
    QLabel* m_memLabel{nullptr};
    QTimer* m_cpuTimer{nullptr};
    QLabel* m_paTempLabel{nullptr};
    QLabel* m_supplyVoltLabel{nullptr};
    // The container holding the two labels above. Held so the whole stack can
    // come down when BOTH its rows are withdrawn: reserveTelemetryStack() pins
    // its minimum width, so hiding only the children would leave a reserved
    // empty gap between two separators. The separator after it hides with it,
    // or the two would sit back to back.
    QWidget* m_paStack{nullptr};
    QLabel*  m_paSeparator{nullptr};
    QLabel* m_networkLabel{nullptr};
    QWidget* m_networkStatusBlock{nullptr};
    QTimer m_networkTooltipRefreshTimer;
    QTimer m_perfHeartbeatTimer;
    // GPS/station-location status-bar button and the separator that follows it.
    // Both are held so applyCapabilitiesToUi() can hide them together on a radio
    // with no position source — hiding the button alone would leave its " · "
    // divider stranded between the neighbours (same reason m_tgxlSeparator is
    // held below).
    QPushButton* m_gpsStatusButton{nullptr};
    QLabel*  m_gpsSeparator{nullptr};
    QLabel*  m_tgxlSeparator{nullptr};
    QWidget* m_tgxlContainer{nullptr};
    QLabel*  m_tgxlIndicator{nullptr};   // top row: "TUN"
    QLabel*  m_tgxlStateLabel{nullptr};  // bottom row: OPERATE / BYPASS / STANDBY
    QLabel*  m_pgxlSeparator{nullptr};
    QWidget* m_pgxlContainer{nullptr};
    QLabel*  m_pgxlIndicator{nullptr};   // top row: "AMP"
    QLabel*  m_pgxlStateLabel{nullptr};  // bottom row: OPERATE / STANDBY
    QLabel*  m_kpa500Separator{nullptr};
    QWidget* m_kpa500Container{nullptr};
    QLabel*  m_kpa500Indicator{nullptr};   // top row: "KPA"
    QLabel*  m_kpa500StateLabel{nullptr};  // bottom row: FAULT / TX / OPERATE / STANDBY / OFF / –
    QLabel* m_txIndicator{nullptr};
    StatusBarDateTimeWidget* m_statusClock{nullptr};
    QWidget* m_statusBarContainer{nullptr};

    // Active slice tracking for multi-slice support
    int m_activeSliceId{-1};
    bool m_splitActive{false};
    quint64 m_splitCreateTicket{0};
    quint64 m_splitCreateRevision{0};
    CreatedSliceReceipt m_splitCreatedSlice;
    // The pan split opened for its TX receiver (one receiver per pan, #7669).
    QPointer<PanadapterModel> m_splitCreatedPan;
    QPointer<SliceModel> m_splitRxIdentity;
    int  m_splitRxSliceId{-1};
    int  m_splitTxSliceId{-1};
    double m_splitRxFrequencyMhz{0.0};
    AetherSDR::PendingSliceFrequencyEchoes m_pendingSliceFrequencyEchoes;
    // Split audio memory (#2242). The recorder holds what the operator did to
    // the two slices during this split and outlives the TX slice model, which
    // onSliceRemoved has already destroyed by the time it runs. It is fed ONLY
    // from the *CommandIssued signals — those do not fire for radio status
    // echoes, so a pan moved by another client never becomes a preference
    // (Principle II). See gui/SplitAudioProfile.h.
    AetherSDR::SplitAudioRecorder m_splitAudioRecorder;
    AetherSDR::SplitQsySettings m_splitQsySettings;
    QVector<QMetaObject::Connection> m_splitAudioConns;
    int m_splitAudioRxSliceId{-1};
    // The RX slice OBJECT the recorder was armed on. The RX-pan restore only
    // goes to that object: a reconnect reclaims the same object, while a new
    // slice that reuses the id (a later session, a recreated slice) is not
    // the split's RX and must not have its pan moved.
    QPointer<SliceModel> m_splitAudioRxSlice;
    // True while WE are moving slice audio (applying a profile, or a Monitor TX
    // hold). Suppresses mirror recording so the app's own writes are never
    // mistaken for the operator's choices.
    bool m_splitAudioApplying{false};
    bool m_splitAudioNoticeShown{false};
    // Momentary Monitor TX. Records which native mute it actually changed, so
    // a release restores exactly that and never a replacement-owned one.
    AetherSDR::SplitMonitorHold<SliceModel> m_splitMonitor;
    // True when the hold came from the keyboard. Only a held key can lose its
    // release to another window, so only it is ended on deactivation; a
    // FlexControl/HID toggle stays in step with the operator's last press.
    bool m_splitMonitorKeyHeld{false};
    // A released hold whose slices were parked (disconnected) at release time.
    // Completed on slotOccupancyChanged when the same objects are reclaimed.
    AetherSDR::SplitMonitorHold<SliceModel> m_splitMonitorPendingRelease;
    int  m_pendingMemoryRevealSliceId{-1};
    double m_pendingMemoryRevealTargetMhz{0.0};
    int  m_pendingSpectrumTargetSliceId{-1};

    // Guard: set true while updating controls from the model so shared tune
    // helpers do not echo model-driven changes back to the radio.
    bool m_updatingFromModel{false};
    // The slice whose optimistic activeChanged(true) edge we are inside of.
    // SliceModel::setActive() emits that edge synchronously, before the wire
    // write (#3854), so the activeChanged handler re-enters on our own local
    // selection. Identifying it by slice id — rather than by "the id already
    // equals m_activeSliceId" — keeps a genuinely radio-originated
    // re-activation of the already-selected slice a real selection event.
    int  m_optimisticActiveEdgeSliceId{-1};
    bool m_shuttingDown{false};
    bool m_panadapterUiPreparedForShutdown{false};
    void preparePanadapterUiForShutdown();
    void toggleConnectionDialog();
    bool m_paTempUseFahrenheit{true};
    bool m_hasPaTempTelemetry{false};
    bool m_paCurrentStatusPreferred{false};
    float m_lastPaTempC{0.0f};
    bool m_userDisconnected{false};  // true after explicit disconnect, blocks auto-connect
    bool m_startupConnectSuperseded{false};
    quint64 m_radioChoiceGeneration{0};
    bool m_radioDisconnectPending{false};
    quint64 m_radioTeardownToken{0};
    std::function<void()> m_afterRadioDisconnect;
    void connectSelectedRadio(const RadioInfo& info);
    void armRadioSwitchTimeout();
    QJsonObject m_activeRadioTarget;
    QJsonObject m_pendingRadioTarget;
    QJsonObject m_previousRadioTarget;
    QJsonObject m_failedRadioTarget;
    QString m_radioSwitchPhase;
    QPointer<QDialog> m_radioSwitchPrompt;
    QPointer<QDialog> m_radioSwitchFailurePrompt;
    void beginExplicitRadioChoice();
    void requestRadioTarget(const QJsonObject& target);
    void performRadioSwitch(const QJsonObject& target);
    void continueRadioSwitch(quint64 generation);
    void awaitRadioTeardown();
    void failRadioSwitch(const QString& reason);
    void handleRadioTabAction(const QString& id, const QString& action);
    bool m_commandDroppedNoticeShown{false};  // one status-bar notice per connect session (M0, #5263)
    // Slice lifecycle refusals already shown this connect session, keyed
    // "<operation>\n<reason>": one notice per distinct refusal, so a control
    // that re-requests (rigctl split on every set_split_vfo) cannot spam the bar.
    QSet<QString> m_sliceLifecycleNoticesShown;
    // Auto-reconnect bookkeeping — see maybeAutoConnectToDiscoveredRadio().
    //
    // The slot is driven by radioUpdated as well as radioDiscovered, and
    // radioUpdated repeats. Neither of these is bookkeeping for its own sake:
    // without the in-flight serial the slot re-enters its own handshake, and
    // without the attempt count a radio that never completes one re-triggers it
    // forever.
    QString m_autoConnectSerial;                 // an auto-connect is in flight for this serial
    QHash<QString, int> m_autoConnectAttempts;   // consecutive failed auto-connects, per serial
    // Title-bar radio tabs.  The refresh is coalesced through this flag rather
    // than a timer object so the pending state is visible to the automation
    // bridge's own state dump.
    bool m_radioTabRefreshPending{false};
    // Last SmartLink radio list, cached because the title bar has to redraw the
    // tabs on LAN discovery events too and SmartLink only pushes on change.
    QList<WanRadioInfo> m_smartLinkRadios;
    static constexpr int kMaxAutoConnectAttempts = 3;
    QDialog* m_reconnectDlg{nullptr}; // shown on unexpected disconnect, dismissed on reconnect
    QString m_terminalConnectionError; // preserved until the next explicit connect
    QPointer<class ThemeEditorDialog> m_themeEditorDialog; // Phase 5 — lazy, modeless
    void cancelTransmitFromIndicator();
    void beginProfileLoadRadioStateWriteHold(const QString& profileType, const QString& profileName);
    bool profileLoadRadioStateWritesHeld() const;
    bool profileLoadPanDisplaySettling(const QString& panId) const;
    void holdNoiseFloorAutoAdjustForProfileLoad(qint64 untilMs);
    void reacquireNoiseFloorLocksAfterProfileLoad();
    void releaseProfileLoadPanDisplayHold(const QString& panId, SpectrumWidget* sw);
    void markProfileLoadPanDimensionsReady(const QString& panId, int yPixels);
    bool profileLoadPanDimensionsMatchExpected(const QString& panId,
                                               SpectrumWidget* sw) const;
    void retryProfileLoadPanDimensions(const QString& panId, SpectrumWidget* sw);
    void scheduleProfileLoadRecovery(const QString& profileType, const QString& profileName);
    void recoverUnconfirmedProfileLoad(const QString& profileType, const QString& profileName,
                                       bool sameSession);
    void finishProfileLoadRecovery();
    void runProfileLoadRecoveryPass(const QString& profileType, const QString& profileName,
                                    bool rearmDaxIq, bool resetDaxRxStreams);
    void requestPanDimensionsForRadio(const QString& panId,
                                      SpectrumWidget* sw,
                                      bool updateLocalDecoderImmediately = false);
    void sendPanDimensionsToRadio(const QString& panId,
                                  SpectrumWidget* sw,
                                  bool updateLocalDecoderImmediately);
    void flushPendingProfileLoadPanDimensions();
    class ClientEqEditor* m_clientEqEditor{nullptr}; // lazy — created on first Edit… click
    // Lazy-construct the floating EQ editor on first access, with all
    // bypass-toggled wiring set up once.  Used from every site that
    // wants to open the editor (CEQ-TX applet, CEQ-RX applet, TX
    // chain widget Eq stage, RX chain widget Eq stage).
    class ClientEqEditor* ensureClientEqEditor();
    class ClientGateEditor* ensureClientGateEditor();
    class ClientCompEditor* ensureClientCompEditor();
    class ClientTubeEditor* ensureClientTubeEditor();
    class ClientPuduEditor* ensureClientPuduEditor();

    // Wire AetherDspWidget parameter signals to AudioEngine setters.  Used
    // by both the modeless AetherRxDialog and the docked ClientRxDspApplet
    // so they push every change into the engine identically.
    void wireAetherDspWidget(class AetherDspWidget* widget);
    void updateAetherDspModePolicy();
    void persistAetherDspSelection();
    QString activeAetherDspMethod() const;
    void setAetherDspMethodEnabled(const QString& method, bool enabled);
    class ClientCompEditor* m_clientCompEditor{nullptr}; // lazy — created on first Edit… click
    class ClientGateEditor* m_clientGateEditor{nullptr}; // lazy — created on first Edit… click
    class ClientTubeEditor* m_clientTubeEditor{nullptr}; // lazy — created on first Edit… click
    class ClientPuduEditor* m_clientPuduEditor{nullptr}; // lazy — created on first Edit… click
    class AetherialAudioStrip* m_aetherialStrip{nullptr};    // lazy — created on first egg-nub click (#2301)
    bool m_restoreAetherialStripOnShow{false};   // reopen AetherTX on first show

    // Applet-panel pop-out support (#1713 Phase 6).  When floating,
    // the panel lives inside m_appletPanelFloatWindow and its splitter
    // slot is removed; re-dock appends a fresh slot and re-applies the
    // canonical {0, 0, width-260, 260} sizing.
    QWidget*    m_appletPanelFloatWindow{nullptr};
    void floatAppletPanel();
    void dockAppletPanel();
    bool m_displaySettingsPushed{false};  // one-shot: push client-rendered settings after pan creation
    bool m_applyingLayout{false};        // true during layout tear-down/recreate — suppresses panadapterAdded handler
    // Live radio status drives the four profile-owned processing controls.
    // Keeping the connections per pan lets reconnect/reclaim replace them
    // atomically without accumulating duplicate status handlers.
    QHash<QString, QVector<QMetaObject::Connection>> m_panDisplayStatusConnections;
    bool m_adaptiveThrottleActive{false}; // fps/wf status held as restore targets while true
    int  m_adaptiveFpsCap{0};             // current cap (> 0 when throttle active); shown in network label
    // Every cap (fps, and its waterfall rate) sent since the throttle engaged.
    // A status echo of any of them is ours, not the operator's setting.
    QSet<int> m_adaptiveFpsCapsSent;
    QSet<int> m_adaptiveWfRatesSent;
    QTimer* m_layoutRestoreTimer{nullptr}; // debounced layout rearrange after pans added on connect
    qint64 m_layoutRestoreUntilMs{0};
    // WheelApf-while-off hint: wall-clock until which the notice is already
    // on screen, so a spinning knob does not re-upsert the card per detent (#4658).
    qint64 m_apfOffHintUntilMs{0};
    // User layout choices should suppress startup rearrange, but still allow
    // the pending timer to restore saved floating pan windows.
    bool m_suppressStartupPanLayoutRearrange{false};
    // #4558: the last-session DAX restore (#1221) may only apply during the
    // slice enumeration that follows a connect — a slice recreated mid-session
    // has current state that last-session keys must never override. The window
    // and the quit-time key prune are pure logic in DaxRestorePolicy.h (which
    // carries the full reasoning and is covered by dax_restore_policy_test);
    // this member is just the live instance.
    DaxRestorePolicy m_daxRestore;
    QTimer* m_heartbeatMissTimer{nullptr}; // fires every 1.5s to detect missed discovery beats
    QTimer* m_bsExpiryTimer{nullptr};    // band-stack bookmark auto-expiry, started on connect only (#1471)
    QTimer* m_bsAutoSaveTimer{nullptr};  // band-stack dwell auto-save (single-shot per dwell window)
    QTimer* m_agManualConnectTimer{nullptr}; // deferred AG manual connect — cancelled on disconnect
    std::unique_ptr<class CwxLocalKeyer> m_cwxLocalKeyer;  // local Morse keyer for CWX sidetone (own worker thread)
    std::unique_ptr<class IambicKeyer> m_iambicKeyer;  // local iambic state machine for paddle sidetone
    std::atomic<quint64> m_lastCwPaddleTraceId{0};
    std::atomic<quint64> m_lastCwPaddleSourceMs{0};
    qint64 m_bsConnectGraceUntilMs{0};   // suppress auto-save right after connect
    bool m_keyboardShortcutsEnabled{false}; // global enable for keyboard shortcuts (Settings menu)
    bool m_pttHoldActive{false};           // true while the PTT-hold key is held (#3879)
    ShortcutRefusalNotice m_shortcutRefusalNotice; // once per session (#5483)
    TxController::Input m_pttHoldInput;
    bool m_cwStraightKeyActive{false};
    TxController::Input m_cwStraightKeyInput;
    bool m_cwLeftPaddleActive{false};
    std::shared_ptr<TxController> m_cwPaddleController;
    TxCoordinator::Request m_cwPaddleInput;
    bool m_cwPaddleInputHeld{false};
    TxCoordinator::Request m_serialCwPaddleInput;
    bool m_serialCwPaddleHeld{false};
    void captureLocalCwPaddleInput(bool held);
    bool m_cwRightPaddleActive{false};
    ShortcutSidedModifierTracker m_sidedModifiers;
    QPointer<QWidget> m_sliderShortcutLease;
    QTimer m_sliderShortcutLeaseTimer;
    struct SwrSweepSample {
        double freqMhz{0.0};
        float swr{1.0f};
    };
    enum class SwrSweepPhase {
        Idle,
        WaitingForTgxlBypass,
        TgxlBypassSettle,
        Sweeping,
        StoppingTune,
        RestoringTgxl,
    };
    enum class SwrSweepMeterSource {
        Radio,
        Tgxl,
    };
    struct SwrSweepState {
        bool running{false};
        SwrSweepPhase phase{SwrSweepPhase::Idle};
        SwrSweepMeterSource meterSource{SwrSweepMeterSource::Radio};
        int sliceId{-1};
        QString panId;
        double originalFreqMhz{0.0};
        double originalPanCenterMhz{0.0};
        double originalPanBandwidthMhz{0.0};
        QVector<double> frequencies;
        QVector<SwrSweepSample> samples;
        int currentIndex{-1};
        qint64 commandIssuedAtMs{0};
        qint64 sampleNotBeforeMs{0};
        qint64 phaseStartedAtMs{0};
        float minimumForwardPowerW{0.0f};
        int originalTunePower{0};
        int sweepTunePower{1};
        bool tuneStarted{false};
        bool viewMoved{false};   // the sweep has moved the slice and pan
        bool finalAborted{false};
        bool clearPlotOnFinish{false};
        SwrSweepTarget target;
        quint64 stopReceipt{0};
        bool tgxlOriginalBypass{false};
        bool tgxlBypassRequested{false};
        bool tgxlRestoreNeeded{false};
        bool tgxlRestoreTimedOut{false};
        QString finalReason;
        QString sourceLabel;
        QString originalBandName;
        bool preserveBandSwitchOnFinish{false};
        bool appletPanelWasEnabled{true};
        bool panStackWasEnabled{true};
    };
    SwrSweepState m_swrSweep;
    QTimer m_swrSweepTimer;
    // Polls the shared client compressor for the TX:COMPPEAK meter and mirrors
    // its enable state back onto PROC, and the shared ClientEq enables back onto
    // the graphic EQ. Neither has a change notification.
    QTimer m_hostVoiceChainTimer;
    // The PROC level that compressor is taken to hold, so a NOR/DX/DX+ preset
    // is only written over the Aetherial strip's settings when the operator's
    // level differs from it (procCompressorStep). -1: unset, seeded on the next
    // host-modulating connect (procOnConnect, procAppliedLevelOnOtherConnect).
    int  m_procAppliedLevel{-1};
    // An operator PROC move made with no radio connected; the next
    // host-modulating connect re-pushes it (procOnConnect). A connect to a
    // radio that runs PROC itself clears it.
    bool m_procMovedWhileAway{false};
    // True once a Flex-shaped voice control has written into the shared
    // ClientEq/ClientComp in this process, so they hold OUR layout. Gates the
    // connect-time re-push and the family-swap unwind
    // (core/HostVoiceChainPolicy.h), so neither touches an untouched strip.
    bool m_hostVoiceChainOwned{false};
    // True while a graphic EQ restored from settings waits for its first
    // host-modulating connect. It licenses the re-push only; a Flex connect
    // clears it, because the radio then writes the model.
    bool m_restoredGraphicEqPending{false};
    // True from a Flex connect until the saved graphic EQ is loaded back into
    // the model on a host-modulating connect; nothing is saved meanwhile.
    bool m_graphicEqFromRadio{false};
    // Set while that reload runs, so it writes nothing into ClientEq itself.
    bool m_graphicEqReloading{false};
    bool m_minimalMode{false};            // true when spectrum is hidden (#208)
    bool m_canvasWasOnBeforeMinimal{false}; // minimal exit restores canvas mode
    bool m_exitingMinimalMode{false};      // re-entry guard for changeEvent → toggleMinimalMode(false)
    bool m_enteringMinimalMode{false};     // suppress changeEvent during enter (macOS deferred WindowStateChange, #2365)
    bool m_startupGeometryReapplied{false};
    QByteArray m_startupGeometryForFirstShow;
    QAction* m_minimalModeAction{nullptr};
    QDialog* m_wdspSetupDialog{nullptr};     // HL2 first-connect setup (#5052)
    QTimer* m_wdspSetupDelayTimer{nullptr};  // delay-arm, so warm connects show nothing
    bool m_panadapterConnectionAnimationVisible{false};
    bool m_waitingForFirstPanadapterFrame{false};
    QString m_panadapterConnectionAnimationLabel;
    ShortcutManager m_shortcutManager;
    ControlActionRegistry m_controlActions;
    ShortcutTooltips* m_shortcutTooltips{nullptr};  // child; names bound keys on buttons
    int m_lastRecalledMemoryPosition{-1};  // memory_next/prev cursor
    QString m_lastRefusedAction;           // refusal notice de-duplication
    int m_lastBandPlanFontSize{6};         // band_plan_toggle restores this
    UpdateChecker* m_updateChecker{nullptr};
    // Install update in place (RFC #5304): outlives the Updates window, so
    // a staged release installs on quit (closeEvent).
    UpdateController* m_updateController{nullptr};
    // applyUiScale() starts a new instance before quitting: the swap would
    // find the install in use, so a staged update waits for the next quit.
    bool m_relaunchingApp{false};
    QPointer<UpdatesWindow> m_updatesWindow;
    QAction* m_autoUpdateAction{nullptr};

// CTR2 TCP proxy prototype (MainWindow_Controllers.cpp); never persisted, off at launch
    Ctr2ProxyModel* m_ctr2ProxyModel{nullptr};
    QPointer<FirmwareInstallDialog> m_ctr2Window;

// AetherClock (MainWindow_AetherClock.cpp)
    AetherClockEngine* m_clockEngine{nullptr};
    AetherClockModel* m_clockModel{nullptr};
    QMetaObject::Connection m_clockDaxConn;  // DAX feed — live only while the engine runs
    QMetaObject::Connection m_clockSliceAudioConn;  // seam per-slice audio feed — same lifetime
    void setupAetherClock();

    TxCoordinator::Producer m_microphoneTxProducer;

#ifdef AETHER_ENABLE_RADE_V2
    // FreeDV Reporter station reporting for the RAD2 slice. One slice reports
    // at a time; stop is a no-op for any other.
    void startFreeDvReporting(int sliceId);
    void stopFreeDvReporting(int sliceId);
    int m_freedvReportSliceId{-1};
    QVector<QMetaObject::Connection> m_freedvReportConns;

    // RADE V2 (docs/architecture/rade-v2-waveform-design.md). The controller
    // owns registration, the codec and the transmit sequence; MainWindow
    // connects it to the telemetry widgets and starts and stops mic capture.
    // Declared after m_sessions so it is destroyed before the RadioModel it
    // holds a reference to.
    std::unique_ptr<RadeV2Controller> m_radeV2;
    void onRadeV2Engaged(int sliceId);
    void onRadeV2Disengaged(int sliceId);
    // Keeps "RAD2 isn't receiving" in the status bar while that is so.
    void onRadeV2ReceivingData(bool receiving);
    QString m_radeV2NoDataMessage;  // the one shown, to clear no other
    // Puts the slice in RAD2, for controls that mean "RADE" rather than name a
    // mode. False, changing nothing, when this radio does not offer RAD2.
    bool selectRad2(SliceModel* slice);
#endif

#ifdef HAVE_RADE_V2
    // Sync/SNR display for the FreeDV waveform running on the radio (FDVU/FDVL).
    // Shares the VFO and applet widgets with RAD2.
    int  m_fdvDisplaySliceId{-1};
    int  m_fdvSnrMeterIndex{-1};
    bool m_fdvSynced{false};
    void activateFdvDisplay(int sliceId);
    void deactivateFdvDisplay();
    void onFdvMeterUpdated(int index, float value);
    void onFdvMetersChanged();
    // The applet, or null while a RAD2 slice has it: there is only one.
    RadeApplet* fdvApplet() const;
#endif

    // Center Lock — per-pan mode that keeps a selected slice centered while
    // tuning, so the pan/waterfall scrolls underneath it.
    QHash<QString, int> m_centerLockSliceByPan;  // panId -> sliceId
    // Persist the client-side intent by radio + display slot + slice letter.
    // Radio pan/slice IDs remain radio-authoritative and are never saved.
    QHash<QString, QHash<int, QString>> m_centerLockSliceLetterByRadioPanIndex;
    struct CenterLockTuneHold {
        double targetMhz{0.0};
        qint64 untilMs{0};
    };
    QHash<int, CenterLockTuneHold> m_centerLockTuneHoldBySlice;
    // Pans whose live Center Lock was set by a TCI client (`rx_ctun_ex`), not
    // the operator. The saved letter map is neither written nor cleared on
    // their behalf; any other set or clear of the pan's lock drops the mark.
    QSet<QString> m_centerLockSessionOnlyPans;
    // While a slice is being dragged (in-window tune OR edge auto-pan) Center Lock
    // stands down so it doesn't fight the drag with per-tick recenters. The
    // drag-end handler recenters once so the locked pan re-asserts.
    bool m_sliceDragInProgress{false};
    int m_sliceDragTargetSliceId{-1};
    double m_sliceDragTargetMhz{0.0};
    // Pans whose leave-kiwi geometry reconcile deferred behind a live gesture
    // and must be retried when the gesture settles (see
    // reconcileFlexPanGeometryAfterKiwiDisplay / retryDeferredKiwiLeaveReconcile).
    QSet<QString> m_kiwiLeaveReconcilePending;
    qint64 m_sliceDragEchoHoldUntilMs{0};
    int centerLockSliceForPan(const QString& panId) const;
    bool centerLockActiveForSlice(const SliceModel* slice) const;
    void loadCenterLockSettings();
    void saveCenterLockSettings() const;
    void persistCenterLockForSlice(const SliceModel* slice);
    void restoreCenterLockForPan(const QString& panId);
    void showCenterLockReleaseNotification(const QString& panId,
                                           const QString& detail);
    void setCenterLockForSlice(SliceModel* slice, bool on);
    void setCenterLockForPan(const QString& panId, int sliceId, bool on,
                             bool persist = true);
    void setSessionCenterLockForSlice(int sliceId, bool on);
    void clearCenterLockForPan(const QString& panId, bool clearPersistedIntent = false);
    // Operator close: forgets the pan's Center Lock and Lock view setting only
    // if the model accepts it.
    bool closePanForgettingCenterLock(const QString& panId);
    void clearCenterLockForSlice(int sliceId, bool clearPersistedIntent = false);
    // serial + "/" + station: per-client persistence identity so co-located
    // MultiFlex instances don't inherit or clobber each other's lock intent.
    QString centerLockRadioKey() const;
    void syncCenterLockUi(const QString& panId);
    bool snapCenterLockForSlice(SliceModel* slice, double mhz, bool sendCommand);
    void resyncPanGeometryToView(const QString& panId);
    void snapCenterLocksForTuningSlice(SliceModel* slice, double mhz,
                                       bool sendCommand);
    void holdCenterLockTuneTarget(SliceModel* slice, double mhz);

    // Lock view — per-pan mode that holds the visible range while tuning, so
    // the slice moves inside a fixed view (PanViewLockPolicy.h). Mutually
    // exclusive with Center Lock on the same pan. The SpectrumWidget owns the
    // live flag; this is the persisted intent by radio/station + pan index
    // (ViewLockSettings.h). The locked range itself is radio-owned, never saved.
    QHash<QString, QSet<int>> m_viewLockedPanIndicesByRadio;
    // Lock (true) or unlock (false) chosen per pan index while disconnected.
    // restoreViewLockForPan() applies and saves each on the next radio: an
    // unlock at once, a lock once that radio can hold. A connection that ends
    // first (ANAN, an Icom left in Center) drops what is left.
    QHash<int, bool> m_pendingViewLockByPanIndex;
    bool m_viewLockPendingSawConnection{false};
    bool panViewLocked(const QString& panId) const;
    // True when panId's view is locked and already shows mhz: a jump there
    // tunes in place, so nothing may recenter or recall a band stack for it.
    bool lockedViewShows(const QString& panId, double mhz) const;
    // A locked view's range is frozen: refuse an operator pan/zoom command for
    // panId and say why on the status bar. Returns true when refused.
    bool refuseViewLockedRangeChange(const QString& panId);
    // False when Lock view forbids the tune-driven recenter `intent` would do.
    bool viewLockAllowsRecenter(const SliceModel* slice, double mhz,
                                TuneIntent intent) const;
    void loadViewLockSettings();
    void saveViewLockSettings() const;
    void setViewLockForPan(const QString& panId, bool locked, bool persist = true);
    // Records panIndex's lock under the connected radio; writes on a change.
    void storeViewLockIntent(int panIndex, bool locked);
    // An accepted operator close forgets the pan's lock. panIndex is read
    // before the close: a native close destroys the widget that carries it.
    void forgetViewLockForClosedPan(const QString& panId, int panIndex);
    void restoreViewLockForPan(const QString& panId);
    // The span fraction panId can hold: 1.0 when disconnected (permissive),
    // 0.0 when the radio declares no PanViewHold or this pan is not holding.
    double viewLockHoldFraction(const QString& panId) const;
    void syncViewLockAvailability(const QString& panId);
    // Every capability publication, including each connect and disconnect.
    void onViewLockCapabilitiesChanged(bool connected);
    double centerLockDisplayFrequency(const SliceModel* slice, double mhz) const;
    void recenterCenterLockForPan(const QString& panId);
    void recenterCenterLocks();

    // Slice Link — independent cross-panadapter bidirectional VFO pairs. Each
    // owned slice may belong to at most one pair. Frequency changes propagate
    // through applyTuneRequest ("slice-link" source), so lock/SWR guards,
    // reveal/pan-follow, and Kiwi tracking all apply for free.
    // Decision logic is pure (src/models/SliceLinkPolicy.h). Session-only
    // state — slice ids are radio-assigned and ephemeral, never persisted.
    struct SliceLinkState {
        int aId{-1};
        int bId{-1};
        QPointer<SliceModel> a;
        QPointer<SliceModel> b;
        int originId{-1};  // last genuine mover; the settle check re-asserts it
        AetherSDR::SliceLinkPolicy::PendingWrites pendingA;  // echo expectations for A
        AetherSDR::SliceLinkPolicy::PendingWrites pendingB;  // echo expectations for B
        bool suspendedByLock{false};
        QVector<QMetaObject::Connection> connections;
        quint64 settleGeneration{0};
        bool active() const { return aId >= 0 && bId >= 0; }
    };
    QVector<SliceLinkState> m_sliceLinks;
    bool m_applyingSliceLink{false};
    // Monotonic across every pair lifecycle so a pending settle timer from a
    // dissolved pair can never act on a newly-created pair with the same ids.
    quint64 m_sliceLinkGeneration{0};
    SliceLinkState* sliceLinkFor(int sliceId);                    // MainWindow_Wiring.cpp
    const SliceLinkState* sliceLinkFor(int sliceId) const;        // MainWindow_Wiring.cpp
    void engageSliceLink(int aId, int bId);                       // MainWindow_Wiring.cpp
    void dissolveSliceLink(int aId, int bId, const char* reason); // MainWindow_Wiring.cpp
    void dissolveAllSliceLinks(const char* reason);               // MainWindow_Wiring.cpp
    void onSliceLinkFrequencyChanged(SliceModel* s, double mhz);  // MainWindow_Wiring.cpp
    void onSliceLinkFrequencyCommandIssued(SliceModel* s, double mhz);  // MainWindow_Wiring.cpp
    void onSliceLinkLockedChanged(SliceModel* s, bool locked);    // MainWindow_Wiring.cpp
    void scheduleSliceLinkSettleCheck(int sliceId);               // MainWindow_Wiring.cpp
    int sliceLinkPeerOf(int sliceId) const;                       // MainWindow_Wiring.cpp
    void refreshSliceLinkUi();                                    // MainWindow_Wiring.cpp

    WfmDemodulator* m_wfmDemod{nullptr};
    int             m_wfmSliceId{-1};
    bool            m_wfmCooldown{false};
    int             m_wfmPrevFilterLo{0};
    int             m_wfmPrevFilterHi{0};
    QMetaObject::Connection m_wfmFreqConn;
    void activateWFM(int sliceId);
    void deactivateWFM();
    // Push the real WFM demod state onto both UI surfaces (the slice's
    // VfoWidget WFM button and the RxApplet WFM button) so they never lie
    // about whether the demod is running, regardless of which surface (or a
    // mode change) toggled it.
    void reflectWfmButtons(bool on, int sliceId);

    std::unique_ptr<TxLinearityModel> m_txLinearity;
    std::unique_ptr<OnAirMonitor> m_onAirMonitor;   // before the model it listens to
    void refreshMonitorButtons();
    QString m_onAirNotice;
    void wireTxLinearity();
    void wireTxLinearityPower();
    std::unique_ptr<CquamModel> m_cquam;   // C-QUAM AM stereo (#176)
    void wireCquam();
    std::unique_ptr<IqRecorderModel> m_iqRecorder;   // DAX IQ to a file (#7707)
    void wireIqRecorder();
    void setKiwiCquamEnabled(int sliceId, bool on);
    bool kiwiServesSlice(int sliceId) const;

#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
    DaxBridge* m_daxBridge{nullptr};
    QMetaObject::Connection m_daxBridgeAudio;
    QString m_savedMicSelection;  // restore on stopDax
    RadioControlSession m_daxMicOverrideSession{};
    quint64 m_daxMicOverrideRevision{0};
    bool startDax();
    void stopDax();
    // #2895: react to per-slice DAX channel (re)assignment while the bridge is
    // up so the radio registers a DAX client for slices 1-3, not just slice 0.
    void wireDaxSlice(SliceModel* slice);
    void onDaxChannelChanged(SliceModel* slice, int newCh);
    QList<QMetaObject::Connection> m_daxSliceConns;
    QHash<int, int> m_daxSliceLastCh;  // sliceId -> last-known DAX channel
#endif
};

template <class T, class... Args>
void MainWindow::showOrRaisePersistent(QPointer<T>& slot, Args&&... ctorArgs)
{
    if (!slot) {
        auto* dlg = new T(std::forward<Args>(ctorArgs)..., this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setFramelessMode(
            AppSettings::instance().value("FramelessWindow", "True").toString() == "True");
        slot = dlg;
        trackPersistentDialog(dlg);
    }
    slot->show();
    slot->raise();
    slot->activateWindow();
}

template <class T, class Create>
bool MainWindow::showOrRaiseCanon(QPointer<T>& slot, Create&& create)
{
    const bool created = !slot;
    if (created) {
        T* window = create();
        window->setAttribute(Qt::WA_DeleteOnClose);
        slot = window;
    }
    slot->showAndActivate();
    return created;
}

} // namespace AetherSDR
