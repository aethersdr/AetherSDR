#pragma once

#include "CanonWindow.h"
#include "core/RadioDiscovery.h"
#include "models/SmartLinkAccountModel.h"
#include <QPointer>
#include "core/IConnectionAutomation.h"
#include "core/backends/aetherd/RemoteEngineCredentials.h"
#include "core/backends/aetherd/RemoteEngineDiscovery.h"

#include <QWidget>
#include <QMargins>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QListWidget>
#include <QPushButton>
#include <QLabel>
#include <QComboBox>
#include <QCheckBox>
#include <QTimer>
#include <QLineEdit>
#include <QButtonGroup>
#include <QCommandLinkButton>
#include <QStackedWidget>
#include <QToolButton>
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QSet>
#include <QAbstractSocket>
#include <functional>
#include <optional>

class QVBoxLayout;
class QScreen;
class QScrollArea;
class QSpinBox;
class QTcpSocket;
class QHostInfo;

class QVBoxLayout;

namespace AetherSDR {

struct NetworkPathCandidate;

// Novice-first dialog for local, SmartLink, and manual/VPN radio connections:
// a CanonWindow dialog (style guide, RFC #6226) that MainWindow places itself,
// above the status bar.
class ConnectionPanel : public CanonWindow, public IConnectionAutomation {
    Q_OBJECT

public:
    enum class RemoteDiscovery { Disabled, Enabled };
    explicit ConnectionPanel(QWidget* parent = nullptr,
                             RemoteDiscovery remoteDiscovery = RemoteDiscovery::Disabled);
    ~ConnectionPanel() override;

    static constexpr int kSafeMinimumWidth = 640;
    static constexpr int kSafeMinimumHeight = 360;
    static constexpr int kPreferredWidth = 760;
    static constexpr int kPreferredHeight = 660;

    bool selectRadio(const QString& serial);
    void selectManualConnection();
    bool canRenameRadio(const QString& serial) const;
    bool canRenameRadio(const RadioInfo& radio) const;
    QString radioDisplayName(const RadioInfo& radio, const QString& fallback) const;
    // Ask the owner to collect a new nickname (radioRenameRequested); the
    // owner applies it with setRadioNickname().  Empty resets to the default.
    void renameRadio(const QString& serial);
    void renameRadio(const RadioInfo& radio);
    void setRadioNickname(const RadioInfo& radio, const QString& nickname);
    void fitToScreen(QScreen* preferredScreen = nullptr);
    // Fit, then pull the frame back inside the work area without otherwise
    // moving the window. The placement-preserving counterpart to
    // MainWindow::showConnectionDialog(), for the show paths this class owns
    // (the automation bridge) and for the screen/DPI/font
    // changes that can invalidate a fit made earlier (#4515).
    void fitAndClampToScreen(QScreen* preferredScreen = nullptr);
    QMargins screenFitFrameMargins() const;
    QSize screenFitFrameSize() const;
    QPoint constrainedFrameTopLeft(const QPoint& preferredFrameTopLeft,
                                   const QRect& availableGeometry) const;
    // A successful manual Icom login can promote or consolidate a saved path.
    // Return its stable ID so the title bar adopts the same record.
    QString setConnected(bool connected, const QString& radioSerial = {});
    // Paired engine routes publish pan settings without spectrum or waterfall frames.
    [[nodiscard]] bool expectsPanadapterFrames(const QString& serial) const
    {
        return !m_remoteEngineRows.contains(serial);
    }
    void setStatusText(const QString& text);
    void probeRadio(const QString& ip, bool restoreSavedFamily = false);

    // Radio families the "Connect by IP" page can dial. The manual page can no
    // longer guess: a FlexRadio answers TCP/4992 and a Hermes-Lite 2 answers
    // UDP/1024 (HPSDR Protocol 1), so the operator picks the wire protocol and
    // we probe exactly that one. Values match RadioInfo::family.
    static constexpr const char* kFamilyFlex = "flex";
    static constexpr const char* kFamilyHl2  = "hl2";
    // ANAN-G2 (openHPSDR Protocol 2, UDP/1024 discovery — same port number
    // as HL2's Protocol 1, different wire format entirely). Probeable
    // anonymously like HL2, no credentials needed.
    static constexpr const char* kFamilyAnan = "anan";
    // Icom networked radios (IC-705 over WiFi, IC-7300MK2 over Ethernet, …).
    // Unlike the other two this family cannot be probed anonymously: the RS-BA1
    // handshake needs a username and password before the radio will answer with
    // anything useful, which is why the manual page grows credential fields.
    static constexpr const char* kFamilyIcom = "icom";
    // RTL-SDR dongles. A USB one is discovered and addressed by serial; a
    // network one is an rtl_tcp server reached by host and port. Receive-only.
    static constexpr const char* kFamilyRtl  = "rtl";
    // A remote aetherd engine (docs/aetherd-remote-backend.md); never a manual-IP choice.
    static constexpr const char* kFamilyAetherd = "aetherd";

    // IConnectionAutomation — engine-facing connect/disconnect/dialog hook.
    QList<RadioInfo> automationLocalRadios() const override;
    bool automationConnectLocalSerial(const QString& serial, QString* error = nullptr) override;
    QStringList automationConnectFamilies() const override;
    bool automationConnectByIp(const QString& hostOrIp,
                               const QString& family = QString(),
                               QString* error = nullptr) override;
    bool automationDisconnect(QString* error = nullptr) override;
    bool automationDialogVisible() const override { return isVisible(); }
    void automationSetDialogVisible(bool visible) override
    {
        if (visible) {
            // Same fit-and-place contract MainWindow::showConnectionDialog()
            // applies, minus the re-centring: an agent-driven show must not
            // yank a window the operator positioned, only pull it back inside
            // the work area if it no longer fits there.
            fitAndClampToScreen();
            show();
            raise();
            activateWindow();
        } else {
            hide();
        }
    }
    QObject* asQObject() override { return this; }

protected:
    bool event(QEvent* e) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

public slots:
    void onRadioDiscovered(const RadioInfo& radio);
    void onRadioUpdated(const RadioInfo& radio);
    void onRadioLost(const QString& serial);

    // Demo mode (RFC #4288): inject a synthetic "AetherSDR Demo — Simulator"
    // entry into the local radio list so a user with no radio can connect to it
    // and see the app work. Deduped by serial via onRadioDiscovered, so calling
    // it repeatedly is safe. removeDemoRadio() takes it back out (Help toggle).
    void addDemoRadio();
    void removeDemoRadio();

    // SmartLink
    void setSmartLinkAccountModel(SmartLinkAccountModel* client);
    QJsonObject workspaceSnapshot() const;
    bool applyWorkspaceOperator();
    // Operator switches re-point TX audio, so they wait while transmitting.
    void setTransmittingProbe(std::function<bool()> probe) { m_transmitting = std::move(probe); }
    bool selectWorkspaceProfile(const QString& collection, const QString& id, QString* error = nullptr);
    QJsonArray connectionTargets() const;
    QJsonObject connectionTarget(const QString& id) const;
    bool selectConnectionTarget(const QString& id, bool edit = false);
    void renameConnectionTarget(const QString& id);
    // `listed`: the caller took `target` from connectionTargets() just now,
    // so the per-call rebuild that checks it still exists can be skipped.
    bool validateConnectionTarget(const QJsonObject& target, QString* reason = nullptr, bool listed = false) const;
    void requestConnectionTarget(const QString& id);
    void rememberSuccessfulTarget(const QJsonObject& target);
    void connectTarget(const QJsonObject& target);
    void cancelConnectionAttempt();
    void showLocations();
    QJsonObject attemptTarget() const { return m_attemptTarget; }
    QJsonObject automationConnectionProfiles() const override { return workspaceSnapshot(); }
    bool automationSelectConnectionProfile(const QString& collection, const QString& id, QString* error) override
    { return selectWorkspaceProfile(collection, id, error); }

signals:
    void connectRequested(const RadioInfo& radio);
    void wanConnectRequested(const WanRadioInfo& radio);
    void wanDisconnectClientsRequested(const WanRadioInfo& radio);
    void disconnectRequested();
    void routedRadioFound(const RadioInfo& radio);
    void remoteEngineRestored(const RadioInfo& radio);
    void startupSmartLinkRadioFound(const WanRadioInfo& radio);
    void retryDiscoveryRequested();
    void radioNicknameChanged();
    void radioRenameRequested(const RadioInfo& radio, const QString& currentNickname);
    // The operator signed out of SmartLink and the WAN list was cleared.
    void smartLinkSignedOut();
    void networkDiagnosticsRequested();
    // The operator toggled "Enable adaptive frame-rate throttle".
    void adaptiveThrottleEnabledChanged(bool enabled);
    void smartLinkLoginRequested(const QString& email, const QString& password);
    // A startup auto-connect gave up before it could reach the radio. Carries
    // the operator-facing reason, which would otherwise be stranded on the
    // manual page (see reportStartupProbeFailure).
    void startupConnectUnavailable(const QString& reason);
    void operatorPreferencesRequested(const QJsonObject& preferences);
    void workspaceChanged();
    void radioAvailabilityChanged();
    void explicitConnectionRequested();
    void connectionTargetRequested(const QJsonObject& target);
    void connectionNeedsAttention(const QString& reason);
    void connectionAttemptFailed(const QString& reason);
    void tabVisibilityRequested(const QString& id, bool visible);

private slots:
    void onConnectionModeClicked(int id);
    void onListSelectionChanged();
    void onWanSelectionChanged();
    void onLocalConnectClicked();
    void onWanConnectClicked();
    void onWanDisconnectClientsClicked();
    void onManualIpChanged(const QString& ip);
    void onManualConnectClicked();
    void onManualAdvancedToggled(bool checked);

private:
    // Keep the demo entry sorted last so real radios take precedence (RFC #4288).
    void moveDemoRadioToBottom();

    enum ConnectionMode {
        LocalMode = 0,
        SmartLinkMode = 1,
        ManualMode = 2,
        WorkspaceMode = 3
    };

    void setCurrentMode(ConnectionMode mode);
    void updateLocalPageState();
    void updateSmartLinkUi();
    // The SmartLink account line: a sign-in hint, the signed-in account, or a
    // sign-in error. Its tone is kept here, not read back from the label's
    // stylesheet, which holds the theme-resolved colors.
    enum class AccountTone { Hint, Info, Error };
    void setAccountLine(const QString& text, AccountTone tone);
    friend struct ConnectionPanelSmartLinkTestAccess;
    // Right-click menu on a discovered radio row: set/clear a client-side
    // nickname (non-Flex families only). pos is in m_radioList viewport coords.
    void showRadioContextMenu(const QPoint& pos);
    void updateActionState();
    void updateLowBandwidthVisibility();
    void updateManualAdvancedVisibility();
    void refreshManualSourceOptions(const RadioBindSettings* selected = nullptr);
    // `restoreFamily` lets the per-address profile move the Radio type selector.
    // False on the keystroke path: the editable combo's inline completer can
    // complete one typed character to a saved address, and the selector must
    // not jump mid-typing. True when the operator picks an address (`activated`)
    // and at startup.
    void applySavedSourceSelection(const QString& ip, bool restoreFamily = true);
    RadioBindSettings currentManualBindSettings(bool* staleSelection = nullptr) const;
    void loadRecentManualIps();
    void rememberManualIp(const QString& ip);
    // Radio-type selector on the manual page (persisted globally, and per-IP in
    // the routed profile so picking a recent address restores its family).
    QString currentManualFamily() const;
    void setManualFamily(const QString& family);
    void updateManualFamilyHints();
    // Directed (unicast) Metis discovery against one host.
    //
    // Three outcomes, not two: "nothing answered" and "we never got to ask" need
    // different messages, and collapsing them into a bool sent the operator to
    // power-cycle a radio that was never contacted. Only NoAnswer leaves the
    // error message to the caller — the other two have already reported.
    enum class Hl2ProbeResult {
        Answered,      // an HL2 replied; connect or refusal already reported
        NoAnswer,      // nothing replied within the deadline; caller owns the message
        NotAttempted,  // never got to ask — bind, resolve or send failed; reported here
    };
    Hl2ProbeResult probeHermesLite2(const QString& ip, const RadioBindSettings& bindSettings,
                                    quint16 port);
    // Tests stand in for the probe's socket here; unset in the application.
    std::function<Hl2ProbeResult(const QString&, const RadioBindSettings&, quint16)> m_hl2ProbeForTest;
    // The HL2 UDP port shown on the page: 1024 unless a relay or forward listens elsewhere.
    quint16 selectedHl2Port() const;
    // Directed (unicast) openHPSDR Protocol 2 discovery against one host.
    // Same three-outcome shape as Hl2ProbeResult and for the same reason —
    // a separate enum rather than reusing Hl2ProbeResult, since an
    // HL2-named type returned by an ANAN probe would read as a copy-paste
    // mistake even though the values are identical.
    enum class AnanProbeResult {
        Answered,      // an ANAN-G2 replied; connect or refusal already reported
        NoAnswer,      // nothing replied within the deadline; caller owns the message
        NotAttempted,  // never got to ask — bind, resolve or send failed; reported here
    };
    AnanProbeResult probeAnan(const QString& ip, const RadioBindSettings& bindSettings);
    void probeFlexRadio(const QString& ip, const RadioBindSettings& bindSettings);
    // For an explicit path and a host name with only IPv6 addresses, moves
    // `bind` to its interface's IPv6 address. False (with the message shown)
    // when that interface has none.
    bool resolveNamedSourceFamily(const QString& host, RadioBindSettings* bind);
    // Reports early startup credential/configuration or directed-probe failures.
    // Session authentication failures and broadcast discovery are separate paths.
    // Interactive/automation attempts are silent once the startup probe ends.
    void reportStartupProbeFailure(const QString& reason, bool needsInput = false);
    // An rtl_tcp server admits one client, so the connect is the probe.
    void selectRtlServerSettings(const QJsonObject& rtl);
    // `saved` with the rate last used with that server. Saved connections name
    // a server by host and port; only the per-address profile holds its rate.
    static QJsonObject withLastRtlRate(const QString& host, QJsonObject saved);
    // The rate last used with the entered server, unless the operator has
    // already chosen one for this connection.
    void recallRtlRate();
    void connectRtlServer(const QString& host, const RadioBindSettings& bindSettings);
    void handleHl2ProbeResult(Hl2ProbeResult probe, const QString& ip, quint16 port);
    void finishManualProbe(const RadioInfo& info, bool routedOnly = false,
                           std::optional<quint64> generation = std::nullopt);
    friend struct ConnectionPanelStartupTestAccess;
    friend struct ConnectionPanelWorkspaceTestAccess;
    friend struct ConnectionPanelHl2PortTestAccess;
    void resetManualConnectButton();
    // Re-activate the body layout after a page change. The overlap this used to
    // guard against — the Advanced section expanding, or the result line
    // wrapping, while the dialog could not grow — is now structurally
    // impossible: the body lives in a QScrollArea, which never hands its widget
    // less than qSmartMinSize(). Cheap and idempotent; safe to call often.
    void refitToContent();
    // Height the body would like if the screen allows it. The panel's own
    // sizeHint() cannot answer this — QScrollArea caps its hint by design, so
    // it under-reports the body it is scrolling. Taken at the client width the
    // caller is about to apply, because that width decides whether a
    // horizontal scrollbar takes its height out of the viewport.
    int preferredClientHeight(int clientWidth) const;
    QScreen* screenFitTarget(QScreen* preferredScreen) const;
    QJsonObject saveManualProfile(const QString& targetIp,
                           const RadioBindSettings& settings,
                           const QHostAddress& lastSuccessfulLocalIp,
                           quint16 icomBasePort = 0, bool rememberWorkspace = true);
    void saveLowBandwidthPreference(bool enabled);
    void setManualMessage(const QString& text, bool error = false);
    QString formatLocalRadioLabel(const RadioInfo& radio) const;
    QString formatWanRadioLabel(const WanRadioInfo& radio) const;
    void buildWorkspace(QVBoxLayout* root);
    void importAddressHistory();
    void updateOperatorWarning();
    QJsonObject savedManualPath(const QString& host, const QString& family) const;
    QString operatorSwitchBlocked() const;
    std::function<bool()> m_transmitting;
    void refreshWorkspace();
    void refreshWorkspaceDetails();
    bool persistWorkspace(const QJsonObject& document);
    void editWorkspaceProfile(const QString& collection, const QString& id = {}, bool duplicate = false, bool renameOnly = false);
    void showWorkspaceMenu(bool location, const QPoint& position);
    void moveWorkspaceRadio();
    void manageOperatorProfiles();
    void removeWorkspaceProfile(const QString& collection, const QString& id, bool confirmed = false);
    void saveWorkspaceSelection();
    void connectWorkspaceSelection();
    void rememberWorkspaceRadio(const RadioInfo& info, const QString& kind);
    void rememberWorkspaceWan(const WanRadioInfo& info);
    QJsonObject manualWorkspaceConnection(const QString& host);
    enum class WorkspaceSave { PreserveName, Edit, IcomLogin };
    QString storeWorkspaceConnection(QJsonObject connection, const QString& stationId = {},
                                  WorkspaceSave save = WorkspaceSave::PreserveName);
    bool prepareWorkspaceLogin(const QString& email);
    void refreshWorkspaceAccounts();
    bool activateWorkspaceAccount(const QString& id);
    void resumeWorkspaceSmartLink();
    void armStartupSmartLink();
    void failStartupSmartLink(const QString& reason);
    void resolveStartupSmartLink();
    void restoreWorkspaceManual(const QJsonObject& path);
    void beginExplicitConnection();
    void captureAttemptOperator();

    QJsonObject m_workspace;
    QListWidget* m_stationList{nullptr};
    QWidget* m_locationColumn{nullptr};
    QWidget* m_locationHeader{nullptr};
    QLabel* m_singleLocationName{nullptr};
    QLabel* m_singleOperatorName{nullptr};
    QLabel* m_operatorWarning{nullptr};
    QPushButton* m_historyImport{nullptr};
    QListWidget* m_workspaceRadioList{nullptr};
    QLabel* m_workspaceTitle{nullptr};
    QLabel* m_workspaceModel{nullptr};
    QLabel* m_workspaceName{nullptr};
    QWidget* m_workspaceDetails{nullptr};
    QLabel* m_workspaceConnection{nullptr};
    QLabel* m_workspaceAccount{nullptr};
    QLabel* m_workspaceOperator{nullptr};
    QLabel* m_workspaceNote{nullptr};
    QLabel* m_workspacePathLabel{nullptr};
    QComboBox* m_workspacePath{nullptr};
    QPushButton* m_workspaceConnect{nullptr};
    QPushButton* m_workspaceSave{nullptr};
    QComboBox* m_operatorCombo{nullptr};
    QComboBox* m_accountCombo{nullptr};
    QString m_workspaceSelection;
    QString m_pendingWorkspaceConnection;
    QString m_pendingWorkspaceStation;
    QJsonObject m_pendingSmartLinkConnection;
    QString m_startupSmartLinkSerial;
    QString m_startupSmartLinkFailure;
    QTimer* m_startupLanWindow{nullptr};
    QJsonObject m_attemptTarget;
    QJsonObject m_connectedTarget;
    QJsonObject m_attemptOperator;
    quint64 m_connectionGeneration{0};
    QPointer<QTcpSocket> m_probeSocket;
    bool m_dispatchingTarget{false};
    QTimer* m_browseSaveTimer{nullptr};
    bool m_allowLegacyIcomCredential{true};
    QLineEdit* m_manualConnectionName{nullptr};

    QVBoxLayout* m_rootLayout{nullptr};
    QScrollArea* m_bodyScroll{nullptr};
    QWidget*     m_bodyContent{nullptr};
    // Last height fitToScreen() chose, so it can tell its own sizing from a
    // height the operator dragged to. It grows the dialog back toward the
    // body's preferred height only from the former — a size the operator
    // picked is theirs to keep, even if that means the body scrolls.
    int          m_autoFitHeight{kPreferredHeight};

    QButtonGroup* m_modeButtons{nullptr};
    QStackedWidget* m_modeStack{nullptr};
    QCommandLinkButton* m_localModeBtn{nullptr};
    QCommandLinkButton* m_smartLinkModeBtn{nullptr};
    QCommandLinkButton* m_manualModeBtn{nullptr};

    QLabel*      m_statusLabel;
    QPushButton* m_disconnectBtn{nullptr};

    QListWidget* m_radioList{nullptr};
    QStackedWidget* m_localStateStack{nullptr};
    QWidget* m_localEmptyState{nullptr};
    QPushButton* m_localConnectBtn{nullptr};

    QList<RadioInfo> m_radios;   // LAN radios only

    // Remote engines (family "aetherd", docs/aetherd-remote-backend.md §3):
    // pairing with an advertised or typed engine, and its radio-list entry.
    void buildRemoteEngineSection(QWidget* parent, QVBoxLayout* layout,
                                  const QString& editStyle, const QString& comboStyle);
    void onRemoteEngineAdvert(const AetherSDR::aetherd::RemoteEngineDiscovery::Advert& advert);
    void startRemoteEnginePairing();
    void offerStartupRemoteEngine();
    void publishRemoteEngine(const AetherSDR::aetherd::RemoteEngineRecord& record);
    void forgetRemoteEngine(const QString& engineId);
    void removeRemoteEngineEntry(const QString& serial);
    void editRemoteEngineTailnet(const QString& engineId);
    [[nodiscard]] RadioInfo remoteEngineRadioInfo(const AetherSDR::aetherd::RemoteEngineRecord& record) const;
    QComboBox* m_remoteEngineAddress{nullptr};
    QLineEdit* m_remoteEngineCode{nullptr};
    QPushButton* m_remoteEnginePairBtn{nullptr};
    QLabel* m_remoteEngineStatus{nullptr};
    AetherSDR::aetherd::RemoteEngineDiscovery* m_remoteEngineDiscovery{nullptr};
    QObject* m_remoteEnginePairing{nullptr};   // RemoteEnginePairing; QObject so no-WebSockets builds link
    QTimer* m_remoteEngineProbeTimer{nullptr};
    RemoteDiscovery m_remoteDiscovery;
    QSet<QString> m_remoteEngineRows;
    quint64 m_remotePairingGeneration{0};
    QHash<QString, AetherSDR::aetherd::RemoteEngineDiscovery::Advert> m_remoteEngineAdverts;  // by fingerprint
    bool m_connected{false};

    // SmartLink UI
    SmartLinkAccountModel* m_smartLink{nullptr};
    QWidget*     m_loginForm{nullptr};
    QLineEdit*   m_emailEdit{nullptr};
    QLineEdit*   m_passwordEdit{nullptr};
    QPushButton* m_loginBtn{nullptr};
    QPushButton* m_logoutBtn{nullptr};
    QLabel*      m_slUserLabel{nullptr};
    AccountTone  m_slUserTone{AccountTone::Hint};
    QListWidget* m_wanList{nullptr};
    QLabel*      m_smartLinkEmptyLabel{nullptr};
    QPushButton* m_wanDisconnectClientsBtn{nullptr};
    QPushButton* m_wanConnectBtn{nullptr};
    QList<WanRadioInfo> m_wanRadios;

    // Manual (VPN / routed) connection
    QComboBox*   m_manualRadioTypeCombo{nullptr};
    QLabel*      m_manualHintLabel{nullptr};
    QComboBox*   m_manualIpCombo{nullptr};
    // Icom credentials. The row CONTAINERS are held so the pair can be hidden
    // as a unit for every other family — hiding only the field would leave two
    // orphan labels behind.
    QWidget*     m_manualIcomUserRow{nullptr};
    QWidget*     m_manualIcomPassRow{nullptr};
    QWidget*     m_manualIcomPortRow{nullptr};
    QWidget*     m_manualIcomPortCustomRow{nullptr};
    QComboBox*   m_ic7110Market{nullptr};
    QWidget*     m_ic7110MarketRow{nullptr};
    QWidget*     m_manualIcomCivRow{nullptr};
    // The rtl_tcp server's TCP port. Shown only for family "rtl".
    QWidget*     m_manualRtlPortRow{nullptr};
    QSpinBox*    m_manualRtlPortSpin{nullptr};
    QWidget*     m_manualRtlRateRow{nullptr};
    // The HL2's UDP port. Shown only for family "hl2".
    QWidget*     m_manualHl2PortRow{nullptr};
    QSpinBox*    m_manualHl2PortSpin{nullptr};
    QComboBox*   m_manualRtlRateCombo{nullptr};
    bool         m_manualRtlRateChosen{false};
    // The hex entry's own row, shown only for "Custom...". Separate from the
    // combo's row so the two can be hidden independently — the label column is
    // measured across hidden rows too, so revealing this one does not move the
    // Radio type and Radio IP fields sideways.
    QWidget*     m_manualIcomCivCustomRow{nullptr};
    QLineEdit*   m_manualIcomUserEdit{nullptr};
    QLineEdit*   m_manualIcomPassEdit{nullptr};
    QComboBox*   m_manualIcomPortCombo{nullptr};
    QSpinBox*    m_manualIcomBasePortSpin{nullptr};
    // The model chooser. Non-editable: it enumerates a known set with an escape
    // hatch, which is populateSerialPortCombo's job, not m_manualIpCombo's
    // recent-values history.
    QComboBox*   m_manualIcomCivCombo{nullptr};
    QLineEdit*   m_manualIcomCivEdit{nullptr};
    void         populateIcomCivCombo();
    bool         ic7110RegionApplies() const;
    void         syncIcomModelRows();
    void         syncIcomPortCustomRow();
    quint16      selectedIcomBasePort() const;
    // Points at Radio Setup's "ANAN Front End" page, where this family's
    // front-end options are set. Shown only for family "anan", like the Icom
    // rows above, and held as a row container for the same reason -- it hides
    // as a unit.
    QWidget*     m_manualAnanHintRow{nullptr};
    // Staged by probeRadio(), committed by setConnected(true), discarded on
    // failure. A password is only worth persisting once the radio has said it
    // is the right one.
    // Drop a staged Icom credential that did not belong to the connect that
    // actually happened. See setConnected().
    void clearPendingIcomCredentials();
    void flushBrowsedRadio();
    QString currentIcomBinding() const;
    static QString icomBinding(const QString& host, const QString& username);
    void latchIcomCredential(const QString& id, bool legacy, const QString& host, const QString& username);
    QString boundIcomCredentialId() const;
    bool legacyIcomCredentialUsable() const;

    QString      m_pendingIcomPassword;
    bool         m_pendingIcomPasswordFromEnv{false};
    QString      m_activeIcomCredentialId;
    // The host|user the latched credential belongs to. A latch is honored only
    // while the manual fields still name that radio, however they changed.
    QString      m_activeIcomCredentialBinding;
    // The password field holds a saved password we filled in, not typed text.
    bool         m_icomPasswordPrefilled{false};
    QString      m_pendingIcomUsername;
    QString      m_pendingIcomHost;
    QString      m_pendingIcomStation;
    QJsonObject  m_pendingIcomConnection;
    using HostReply = std::function<void(const QHostInfo&)>;
    std::function<void(const QString&, HostReply)> m_lookupIcomHost;
    bool         m_resolvingIcomHost{false};
    QString      m_pendingIcomSerial;
    quint16      m_pendingIcomBasePort{0};
    RadioBindSettings m_pendingIcomBindSettings;
    QHostAddress m_pendingIcomSessionBindAddress;
    QLineEdit*   m_manualIpEdit{nullptr};
    QLabel*      m_manualResultLabel{nullptr};
    QToolButton* m_manualAdvancedToggle{nullptr};
    QWidget*     m_manualAdvancedWidget{nullptr};
    QComboBox*   m_manualSourceCombo{nullptr};
    QLabel*      m_manualSourceWarningLabel{nullptr};
    QPushButton* m_manualConnectBtn{nullptr};
    QString      m_manualProfileIp;
    // The source path the operator last chose themselves. Editing the address
    // can flip the list's family on the way; the pick survives so the exact
    // address comes back when the family does.
    RadioBindSettings m_manualSourcePick;
    std::function<QList<NetworkPathCandidate>(QAbstractSocket::NetworkLayerProtocol)> m_manualSourceCandidates;
    bool         m_manualConnectPending{false};
    // Set for the duration of a startup probe (probeRadio's restoreSavedFamily
    // call), which is the one probe with no operator watching the manual page.
    // Ends on failure, dispatch to the session layer, a proven connection,
    // or an operator route edit/manual connect; an async credential re-entry
    // alone is still part of the same probe.
    bool         m_startupProbe{false};
    QCheckBox*   m_autoConnectCheck{nullptr};
    QCheckBox*   m_showDemoCheck{nullptr};    // RFC #4288: offer the demo entry

    QWidget*     m_linkOptionsWidget{nullptr};
    QLabel*      m_lowBwHintLabel{nullptr};
    QCheckBox*   m_lowBwCheck{nullptr};
    QCheckBox*   m_adaptiveThrottleCheck{nullptr};
};

} // namespace AetherSDR
