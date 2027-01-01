#include "TestSettingsProfile.h"
#include "models/SmartLinkAccountModel.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "models/ConnectionWorkspace.h"
#include "core/backends/flex/SmartLinkClient.h"
#include "core/backends/icom/IcomCredentials.h"
#include "core/backends/icom/IcomSettings.h"
#ifdef HAVE_WEBSOCKETS
#include "core/backends/aetherd/RemoteEngineStore.h"
#endif
#include "gui/ConnectionPanel.h"

#include <QApplication>
#include <QPointingDevice>
#include <QFocusEvent>
#include <QAbstractItemModel>
#include <QJsonDocument>
#include <QList>
#include <QListWidget>
#include <QSignalBlocker>
#include <QSignalSpy>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QDialog>
#include <QTest>
#include <QHostAddress>
#include <QMenu>
#include <QAction>
#include <QDialogButtonBox>
#include <QCheckBox>
#include <QScrollArea>
#include <QToolButton>
#include <QLabel>
#include <QImage>
#include <QPixmap>
#include <QGroupBox>
#include <QSpinBox>
#include <QNetworkReply>
#include <cstdio>
#include <cstring>
#include <memory>

namespace AetherSDR {
struct ConnectionPanelWorkspaceTestAccess {
    static QString station(const ConnectionPanel& panel) { return panel.m_pendingWorkspaceStation; }
    static QJsonObject attemptOperator(const ConnectionPanel& panel) { return panel.m_attemptOperator; }
    static void finish(ConnectionPanel& panel, const RadioInfo& info) { panel.finishManualProbe(info); }
    static void connectSelection(ConnectionPanel& panel) { panel.connectWorkspaceSelection(); }
    static void saveSelectedNearby(ConnectionPanel& panel) { panel.saveWorkspaceSelection(); }
    static void latchIcom(ConnectionPanel& panel, const QString& id, const QString& host, const QString& user)
    {
        panel.latchIcomCredential(id, false, host, user);
    }
    static void latchLegacyIcom(ConnectionPanel& panel, const QString& host, const QString& user)
    {
        panel.latchIcomCredential(QString(), true, host, user);
    }
    static QString boundIcomId(const ConnectionPanel& panel) { return panel.boundIcomCredentialId(); }
    static void markPrefilled(ConnectionPanel& panel) { panel.m_icomPasswordPrefilled = true; }
};
struct SmartLinkClientTestAccess {
    static void seed(SmartLinkClient& client)
    {
        client.m_authenticated = true;
        client.m_idToken = "test-id";
        client.m_refreshToken = "test-refresh";
        client.m_readBuffer = "stale radio list";
        client.m_sessionCredentials["legacy"] = "test-legacy";
    }
    static bool clean(const SmartLinkClient& client)
    {
        return !client.m_authenticated && client.m_idToken.isEmpty()
            && client.m_refreshToken.isEmpty() && client.m_readBuffer.isEmpty();
    }
    static quint64 generation(const SmartLinkClient& client) { return client.m_authGeneration; }
    static quint64 autoLoginAttempts(const SmartLinkClient& client) { return client.m_autoLoginAttempts; }
    static bool retained(const SmartLinkClient& client) { return client.m_sessionCredentials.value("legacy") == "test-legacy"; }
    static void finishRefresh(SmartLinkClient& client, QNetworkReply* reply, quint64 generation)
    {
        client.finishRefreshReply(reply, generation);
    }
    static QString refreshToken(const SmartLinkClient& client) { return client.m_refreshToken; }
    static void cacheSession(SmartLinkClient& client, const QString& id) { client.m_sessionCredentials[id] = "cached-" + id; }
    static bool cached(const SmartLinkClient& client, const QString& id) { return client.m_sessionCredentials.contains(id); }
    // Auto-login for the current account takes the session-credential branch
    // and stops at the in-progress refresh: no OS keychain read, no request.
    static void holdAutoLogin(SmartLinkClient& client)
    {
        client.m_sessionCredentials[client.m_accountId] = "held";
        client.m_authRequestInProgress = true;
    }
    // The same hold for the auto-login that follows a switch to `id`. The
    // switch's resetAuthentication() clears the in-progress flag and then
    // emits serverDisconnected(), so re-arm the hold there, once.
    static void holdAutoLoginAfterSwitch(SmartLinkClient& client, const QString& id)
    {
        QObject::connect(&client, &SmartLinkClient::serverDisconnected, &client, [&client, id] {
            client.m_sessionCredentials[id] = "held";
            client.m_authRequestInProgress = true;
        }, Qt::SingleShotConnection);
    }
    static bool held(const SmartLinkClient& client)
    {
        return client.m_authRequestInProgress && !client.m_authReply && client.m_refreshToken.isEmpty();
    }
};
struct SmartLinkAccountModelTestAccess {
    static SmartLinkClient& client(SmartLinkAccountModel& model) { return *model.m_client; }
};
struct ConnectionPanelSmartLinkTestAccess {
    static QString icomCredentialId(const ConnectionPanel& panel) { return panel.m_activeIcomCredentialId; }
    static bool legacyIcomCredential(const ConnectionPanel& panel) { return panel.m_allowLegacyIcomCredential; }
    static QString wanLabel(const ConnectionPanel& panel, const WanRadioInfo& radio) { return panel.formatWanRadioLabel(radio); }
    static void connectWan(ConnectionPanel& panel, const WanRadioInfo& radio)
    {
        panel.m_wanRadios = {radio};
        panel.m_wanList->clear();
        panel.m_wanList->addItem(QStringLiteral("wan"));
        panel.m_wanList->setCurrentRow(0);
        panel.onWanConnectClicked();
    }
};
}

namespace {
// An inert, already-finished reply: no socket, no network access manager.
class CannedReply final : public QNetworkReply {
public:
    CannedReply(const QByteArray& body, QNetworkReply::NetworkError error, int httpStatus)
        : m_body(body)
    {
        open(QIODevice::ReadOnly);
        if (error != QNetworkReply::NoError) { setError(error, QStringLiteral("canned failure")); }
        if (httpStatus > 0) { setAttribute(QNetworkRequest::HttpStatusCodeAttribute, httpStatus); }
        setFinished(true);
    }
    void abort() override {}
    qint64 bytesAvailable() const override { return m_body.size() - m_offset + QNetworkReply::bytesAvailable(); }
protected:
    qint64 readData(char* data, qint64 maxSize) override
    {
        const qint64 count = qMin(maxSize, qint64(m_body.size() - m_offset));
        std::memcpy(data, m_body.constData() + m_offset, size_t(count));
        m_offset += count;
        return count;
    }
private:
    QByteArray m_body;
    qint64 m_offset{0};
};
}

using namespace AetherSDR;
namespace {
int failures = 0;
void check(const char* message, bool passed)
{
    std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", message);
    if (!passed) { ++failures; }
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile sandbox("connection-workspace-test");
    QApplication app(argc, argv);
    AppSettings& settings = AppSettings::instance();
    settings.load();
    const QJsonObject fresh = ConnectionWorkspace::load();
    check("clean settings do not invent a SmartLink account", fresh.value("accounts").toArray().isEmpty()
        && fresh.value("selectedAccount").toString().isEmpty());
    settings.removeRadioFeature("local", "", "ConnectionWorkspace");
    settings.setValue("PanadapterLayout", " 2v");
    const QJsonObject oddLayout = ConnectionWorkspace::load();
    check("an unknown saved pan layout migrates as single-pan instead of failing", !oddLayout.isEmpty()
        && oddLayout.value("operators").toArray().first().toObject().value("preferences").toObject().value("layout").toString() == "1");
    settings.remove("PanadapterLayout");
    settings.removeRadioFeature("local", "", "ConnectionWorkspace");
    settings.setValue("LastConnectedRadioSerial", "saved-flex");
    settings.setValue("SmartLinkEmail", QString::fromLatin1(QByteArray("personal@example.test").toBase64()));
    settings.setValue("AudioInputDeviceId", QByteArray("missing-headset"));
    settings.setValue("RecentConnectByIpAddresses", R"(["192.0.2.249"])" );
    settings.setValue("RoutedProfilesJson", R"({"radio.example.test":{"identity":{"family":"hl2"},"bind":{"mode":"explicit","interface_id":"vpn"}}})");
    settings.save();
    QJsonObject document = ConnectionWorkspace::load();
    check("default operator has the user-facing name", document.value("operators").toArray().first().toObject().value("name").toString() == "Radio operator");
    const QJsonArray starterStations = document.value("stations").toArray();
    check("first workspace starts with Home only", starterStations.size() == 1
        && starterStations.first().toObject().value("name").toString() == "Home");
    check("address history waits for explicit import", document.value("addressHistory").toArray() == QJsonArray{"192.0.2.249"});
    QJsonObject customized = document;
    QJsonObject namedHome = starterStations.first().toObject();
    namedHome["name"] = QString::fromUtf8("Home 🏠");
    customized["stations"] = QJsonArray{namedHome};
    check("typed emoji in a location name survives save and reload", ConnectionWorkspace::save(customized)
        && ConnectionWorkspace::load() == customized);
    ConnectionWorkspace::save(document);
    const QJsonObject imported = document.value("stations").toArray().first().toObject();
    const QJsonArray connections = imported.value("connections").toArray();
    check("migration retains manual and last discovered radio", connections.size() == 2);
    check("migration retains per-address backend and VPN choice",
        connections.first().toObject().value("family").toString() == "hl2"
        && connections.first().toObject().value("route").toObject().value("bind").toObject().value("interface_id").toString() == "vpn");
    check("migration preserves existing single-account key reference",
        document.value("selectedAccount").toString() == "legacy"
        && ConnectionWorkspace::credentialKey("legacy") == "smartlink_refresh_token");
    check("legacy source is retained byte-for-byte", settings.value("RoutedProfilesJson").toString()
        == QString::fromLatin1(R"({"radio.example.test":{"identity":{"family":"hl2"},"bind":{"mode":"explicit","interface_id":"vpn"}}})"));
    check("migration is idempotent", ConnectionWorkspace::load() == document);
    const QString secondAccount = ConnectionWorkspace::accountId("club@example.test");
    QJsonArray accounts = document.value("accounts").toArray();
    accounts.append(QJsonObject{{"id", secondAccount}, {"name", "Club"}, {"email", "club@example.test"}});
    document["accounts"] = accounts;
    check("separate account metadata persists", ConnectionWorkspace::save(document));
    check("credential keys cannot collide across accounts",
        ConnectionWorkspace::credentialKey(secondAccount) != ConnectionWorkspace::credentialKey("legacy"));
    check("connection credentials preserve case-sensitive usernames",
        ConnectionWorkspace::connectionCredentialId("radio.example.test", "User")
            != ConnectionWorkspace::connectionCredentialId("radio.example.test", "user"));
    const QString scopedKey = ConnectionWorkspace::credentialKey(secondAccount);
    settings.setValue(scopedKey, "fixture-secret");
    check("scoped credential names cannot become persistent settings", !settings.contains(scopedKey));
    check("refused scoped credentials stay in the session vault", settings.takeSessionCredential(scopedKey) == "fixture-secret");
    QJsonObject bad = document;
    bad["refresh_token"] = "must-not-persist";
    check("credential-bearing configuration is refused", !ConnectionWorkspace::save(bad));
    check("failed validation retains the entire prior document", ConnectionWorkspace::load() == document);
    bad = document;
    QJsonArray profiles = bad.value("operators").toArray();
    QJsonObject duplicate = profiles.first().toObject();
    duplicate["id"] = ConnectionWorkspace::newId();
    profiles.append(duplicate);
    bad["operators"] = profiles;
    check("ambiguous operator names are refused", !ConnectionWorkspace::save(bad));
    {
        QJsonObject legacyWorkspace = document;
        legacyWorkspace.remove("starterStationsCreated");
        QJsonObject custom = starterStations.first().toObject();
        custom["name"] = "Mountain shack";
        legacyWorkspace["stations"] = QJsonArray{custom};
        ConnectionWorkspace::save(legacyWorkspace);
        const QJsonObject upgraded = ConnectionWorkspace::load();
        check("load keeps custom station names without adding unused locations", upgraded.value("stations").toArray().size() == 1
            && upgraded.value("stations").toArray().first().toObject().value("name").toString() == "Mountain shack"
            && upgraded.value("stations").toArray().first().toObject().value("connections") == imported.value("connections"));
        ConnectionWorkspace::save(document);
    }

    {
        ConnectionPanel panel;
        check("one Location uses the compact header", panel.findChild<QWidget*>("connectionLocationsColumn")->isHidden()
            && !panel.findChild<QWidget*>("connectionLocationHeader")->isHidden());
        check("one operator uses a name instead of an empty selector", panel.findChild<QComboBox*>("connectionOperatorProfile")->isHidden()
            && !panel.findChild<QLabel*>("connectionSingleOperator")->isHidden()
            && panel.findChild<QPushButton*>("connectionManageProfiles")->text() == "Operators…");
        const std::unique_ptr<QPointingDevice> touchDevice(
            QTest::createTouchDevice(QInputDevice::DeviceType::TouchScreen));
        auto* ipField = panel.findChild<QLineEdit*>("connectionManualIp");
        QFocusEvent focusEvent(QEvent::FocusIn);
        QApplication::sendEvent(ipField, &focusEvent);
        auto* keyboard = ipField->findChild<QAction*>("connectionManualIpKeyboard");
        check("touchscreen exposes the onscreen keyboard action", touchDevice && keyboard && keyboard->isVisible());
        check("host entry requests URL characters without predictions", ipField->inputMethodHints().testFlag(Qt::ImhUrlCharactersOnly)
            && ipField->inputMethodHints().testFlag(Qt::ImhNoPredictiveText));
        auto* password = panel.findChild<QLineEdit*>("connectionManualIcomPassword");
        check("password entry marks input sensitive", password && password->inputMethodHints().testFlag(Qt::ImhSensitiveData));
        panel.findChild<QPushButton*>("connectionImportHistory")->click();
        auto* historyDialog = panel.findChild<QDialog*>("connectionHistoryImport");
        auto* review = historyDialog->findChild<QPushButton*>("connectionHistoryReview");
        check("history import requires an explicit radio family", !review->isEnabled());
        historyDialog->findChild<QComboBox*>("connectionHistoryFamily")->setCurrentIndex(0);
        check("history can be reviewed without connecting", review->isEnabled());
        historyDialog->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
        QSignalSpy audioChanges(&panel, &ConnectionPanel::operatorPreferencesRequested);
        QJsonObject next = document;
        QJsonArray stations = next.value("stations").toArray();
        const QString cabin = ConnectionWorkspace::newId();
        stations.append(QJsonObject{{"id", ConnectionWorkspace::newId()}, {"name", "POTA"}, {"connections", QJsonArray()}});
        stations.append(QJsonObject{{"id", cabin}, {"name", "Cabin"}, {"connections", QJsonArray()}});
        next["stations"] = stations;
        check("additional station persists", ConnectionWorkspace::save(next));
    }
    {
        ConnectionPanel panel;
        QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
        QSignalSpy audioChanges(&panel, &ConnectionPanel::operatorPreferencesRequested);
        const QJsonArray stations = panel.workspaceSnapshot().value("stations").toArray();
        const QString cabin = stations.last().toObject().value("id").toString();
        check("station selection succeeds", panel.selectWorkspaceProfile("stations", cabin));
        check("browsing stations cannot connect or reroute audio", connects.isEmpty() && audioChanges.isEmpty());
        panel.selectWorkspaceProfile("stations", imported.value("id").toString());
        auto* radios = panel.findChild<QListWidget*>("connectionWorkspaceRadios");
        check("offline saved radios remain listed", radios && radios->count() == 2);
        auto* paths = panel.findChild<QComboBox*>("connectionWorkspacePath");
        if (radios && paths) {
            radios->setCurrentRow(0);
            check("choosing a discovered identity updates its access path", paths->currentData().toJsonObject().value("kind").toString() == "local");
            radios->setCurrentRow(1);
            check("returning to a manual radio cannot retain the previous path", paths->currentData().toJsonObject().value("kind").toString() == "manual");
        }
        auto* editStation = panel.findChild<QPushButton*>("connectionEditStation");
        editStation->click();
        auto* stationEditor = panel.findChild<QDialog*>("connectionProfileEditor");
        stationEditor->findChild<QLineEdit*>("connectionProfileName")->setText("My shack");
        QTest::keyClick(stationEditor->findChild<QLineEdit*>("connectionProfileName"), Qt::Key_Return);
        check("Enter saves the station profile", ConnectionWorkspace::find(panel.workspaceSnapshot().value("stations").toArray(),
            imported.value("id").toString()).value("name").toString() == "My shack");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        auto* profilesButton = panel.findChild<QPushButton*>("connectionManageProfiles");
        profilesButton->click();
        auto* create = panel.findChild<QPushButton*>("connectionOperatorCreate");
        create->click();
        auto* editor = panel.findChild<QDialog*>("connectionProfileEditor");
        check("profile creation uses the real editor", editor != nullptr);
        if (editor) {
            editor->findChild<QLineEdit*>("connectionProfileName")->setText("Portable operator");
            QTest::keyClick(editor->findChild<QLineEdit*>("connectionProfileName"), Qt::Key_Enter, Qt::KeypadModifier);
            check("creating a profile saves and selects an independent record",
                panel.workspaceSnapshot().value("operators").toArray().size() == 2
                && ConnectionWorkspace::find(panel.workspaceSnapshot().value("operators").toArray(),
                    panel.workspaceSnapshot().value("selectedOperator").toString()).value("name").toString() == "Portable operator");
            check("create and use explicitly recalls local preferences without connecting", connects.isEmpty() && audioChanges.count() == 1);
            audioChanges.clear();
        }
        panel.setConnected(true);
        check("live radio permits browsing another station", panel.selectWorkspaceProfile("stations", cabin));
        check("browsing does not disturb live radio", connects.isEmpty() && audioChanges.isEmpty());
    }
    {
        ConnectionPanel panel;
        check("created operator survives a fresh panel", panel.workspaceSnapshot().value("operators").toArray().size() == 2);
        QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
        QSignalSpy audioChanges(&panel, &ConnectionPanel::operatorPreferencesRequested);
        const QString importedOperator = document.value("selectedOperator").toString();
        const QString operatorBefore = panel.workspaceSnapshot().value("selectedOperator").toString();
        bool transmitting = true;
        panel.setTransmittingProbe([&transmitting] { return transmitting; });
        QString switchError;
        check("operator switching waits while transmitting", operatorBefore != importedOperator
            && !panel.selectWorkspaceProfile("operators", importedOperator, &switchError)
            && panel.workspaceSnapshot().value("selectedOperator").toString() == operatorBefore
            && audioChanges.isEmpty() && switchError.contains("Stop transmitting"));
        transmitting = false;
        panel.selectWorkspaceProfile("operators", importedOperator);
        const QJsonObject savedPreferences = ConnectionWorkspace::find(panel.workspaceSnapshot().value("operators").toArray(), importedOperator).value("preferences").toObject();
        check("an explicit operator switch recalls preferences with a visible fallback warning", audioChanges.count() == 1
            && panel.findChild<QLabel*>("connectionOperatorWarning")->text().contains("system default")
            && audioChanges.first().first().toJsonObject() == savedPreferences);
        audioChanges.clear();
        QSignalSpy availability(&panel, &ConnectionPanel::radioAvailabilityChanged);
        panel.addDemoRadio();
        check("discovery publishes availability for the radio drawer", availability.count() == 1);
        // Reconnecting keeps current preferences after the explicit switch.
        QString error;
        panel.automationConnectLocalSerial("DEMO-0001", &error);
        QCoreApplication::processEvents();
        check("connect succeeds without replaying a missing-device operator snapshot", connects.count() == 1 && audioChanges.isEmpty());
        bool demoSaved = false;
        for (const QJsonValue& station : panel.workspaceSnapshot().value("stations").toArray()) {
            for (const QJsonValue& path : station.toObject().value("connections").toArray()) {
                demoSaved = demoSaved || path.toObject().value("serial").toString() == "DEMO-0001";
            }
        }
        check("connecting to a nearby radio does not save it to the Location", !demoSaved);
        {
            WanRadioInfo sameRadio;
            sameRadio.serial = QStringLiteral("DEMO-0001");
            sameRadio.model = QStringLiteral("AetherSDR Demo");
            sameRadio.status = QStringLiteral("Available");
            WanRadioInfo remoteOnly = sameRadio;
            remoteOnly.serial = QStringLiteral("1234-5678");
            check("a SmartLink radio also on the LAN says so", ConnectionPanelSmartLinkTestAccess::wanLabel(panel, sameRadio)
                .contains("also on your local network")
                && !ConnectionPanelSmartLinkTestAccess::wanLabel(panel, remoteOnly).contains("also on your local network"));
        }
        check("temporary fallback preserves the saved operator device", ConnectionWorkspace::find(panel.workspaceSnapshot().value("operators").toArray(), importedOperator).value("preferences").toObject() == savedPreferences);
    }
    {
        SmartLinkClient client;
        SmartLinkClientTestAccess::seed(client);
        const quint64 generation = SmartLinkClientTestAccess::generation(client);
        QSignalSpy lists(&client, &SmartLinkClient::radioListReceived);
        client.setAccountId(secondAccount);
        check("switching accounts clears authenticated state and partial list", SmartLinkClientTestAccess::clean(client));
        check("switching fences pending asynchronous authentication", SmartLinkClientTestAccess::generation(client) > generation);
        check("switching clears the previously published radio list", lists.count() == 1);
        check("switching preserves the other session credential", SmartLinkClientTestAccess::retained(client));
        {
            // A reply from the account switched away from must change nothing.
            QSignalSpy failures(&client, &SmartLinkClient::authFailed);
            QSignalSpy successes(&client, &SmartLinkClient::authenticated);
            CannedReply stale(QByteArray("{}"), QNetworkReply::NoError, 200);
            SmartLinkClientTestAccess::finishRefresh(client, &stale, generation);
            check("switching fences a stale refresh reply", failures.isEmpty() && successes.isEmpty()
                && SmartLinkClientTestAccess::clean(client));
            const quint64 current = SmartLinkClientTestAccess::generation(client);
            SmartLinkClientTestAccess::seed(client);
            SmartLinkClientTestAccess::cacheSession(client, secondAccount);
            CannedReply offline(QByteArray(), QNetworkReply::HostNotFoundError, 0);
            SmartLinkClientTestAccess::finishRefresh(client, &offline, current);
            check("a transport failure keeps the refresh token for the next retry", failures.count() == 1
                && client.isAuthenticated() // MainWindow keeps its WAN retry on this
                && SmartLinkClientTestAccess::refreshToken(client) == "test-refresh"
                && SmartLinkClientTestAccess::cached(client, secondAccount));
            CannedReply rejected(QByteArray(R"({"error_description":"expired"})"), QNetworkReply::ContentAccessDenied, 403);
            SmartLinkClientTestAccess::finishRefresh(client, &rejected, SmartLinkClientTestAccess::generation(client));
            check("an Auth0 rejection discards the refresh token", failures.count() == 2
                && failures.last().first().toString() == "expired" && SmartLinkClientTestAccess::clean(client));
            check("auto-login stops offering a token Auth0 rejected", !SmartLinkClientTestAccess::cached(client, secondAccount)
                && SmartLinkClientTestAccess::retained(client));
            SmartLinkClientTestAccess::seed(client);
            SmartLinkClientTestAccess::cacheSession(client, secondAccount);
            CannedReply throttled(QByteArray(R"({"error_description":"too many requests"})"), QNetworkReply::UnknownContentError, 429);
            SmartLinkClientTestAccess::finishRefresh(client, &throttled, SmartLinkClientTestAccess::generation(client));
            check("rate limiting does not forget a valid refresh token", SmartLinkClientTestAccess::cached(client, secondAccount));
        }
        client.setAccountLocked(true);
        client.setAccountId("legacy");
        check("dependent WAN session prevents account switching", client.accountId() == secondAccount);
        client.logout();
        check("dependent WAN session prevents sign-out", client.accountId() == secondAccount);
    }
    {
        QJsonObject namedDocument = ConnectionWorkspace::load();
        QJsonArray stations = namedDocument.value("stations").toArray();
        QJsonObject home = stations.first().toObject();
        home["connections"] = QJsonArray{
            QJsonObject{{"id", "address"}, {"kind", "manual"}, {"family", "flex"}, {"serial", "same-radio"}, {"host", "192.0.2.1"}, {"name", "192.0.2.1"}},
            QJsonObject{{"id", "named"}, {"kind", "local"}, {"family", "flex"}, {"serial", "same-radio"}, {"name", "Shack radio"}},
            QJsonObject{{"id", "other-address"}, {"kind", "manual"}, {"family", "flex"}, {"host", "192.0.2.2"}, {"name", "192.0.2.2"}}};
        stations[0] = home;
        namedDocument["stations"] = stations;
        namedDocument["selectedStation"] = home.value("id");
        ConnectionWorkspace::save(namedDocument);
        ConnectionPanel panel;
        auto* radios = panel.findChild<QListWidget*>("connectionWorkspaceRadios");
        check("saved names outrank addresses, including alternate paths to one radio", radios->count() == 2
            && radios->item(0)->text().startsWith("Shack radio\n")
            && radios->item(1)->text().startsWith("Unnamed radio\n")
            && radios->item(1)->text().contains("192.0.2.2"));
        check("explicit path identity resolves that path within a grouped radio", panel.connectionTarget("address").value("path").toObject().value("id").toString() == "address"
            && panel.connectionTarget("named").value("path").toObject().value("id").toString() == "named");
        for (Qt::Key key : {Qt::Key_Return, Qt::Key_Enter}) {
            const QJsonObject beforeRename = panel.workspaceSnapshot();
            panel.findChild<QPushButton*>("connectionRadioOptions")->click();
            panel.findChild<QAction*>("connectionRadioRename")->trigger();
            panel.findChild<QMenu*>("connectionRadioMenu")->close();
            auto* editor = panel.findChild<QDialog*>("connectionProfileEditor");
            auto* name = editor->findChild<QLineEdit*>("connectionProfileName");
            name->clear();
            QTest::keyClick(name, key);
            check("Enter keeps an invalid rename open", editor->isVisible()
                && panel.workspaceSnapshot() == beforeRename);
            name->setText("Shack radio");
            QTest::keyClick(name, key);
            check("Return and keypad Enter save connection renames", !editor->isVisible()
                && radios->item(0)->text().startsWith("Shack radio\n"));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        panel.findChild<QPushButton*>("connectionRadioOptions")->click();
        panel.findChild<QAction*>("connectionRadioEdit")->trigger();
        panel.findChild<QMenu*>("connectionRadioMenu")->close();
        auto* connectionEditor = panel.findChild<QDialog*>("connectionProfileEditor");
        QTest::keyClick(connectionEditor->findChild<QLineEdit*>("connectionProfileName"), Qt::Key_Return);
        check("Enter saves the connection editor", !connectionEditor->isVisible());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        panel.findChild<QPushButton*>("connectionRadioOptions")->click();
        auto* radioMenu = panel.findChild<QMenu*>("connectionRadioMenu");
        QStringList actions;
        for (QAction* action : radioMenu->actions()) { if (!action->isSeparator()) { actions.append(action->text()); } }
        check("radio context menu shares connection and tab actions", actions == QStringList{"Connect", "Disconnect", "Show in tabs", "Edit", "Move", "Rename", "Remove"});
        panel.findChild<QAction*>("connectionRadioMove")->trigger();
        radioMenu->close();
        auto* destination = panel.findChild<QComboBox*>("connectionMoveDestination");
        destination->setCurrentText("POTA");
        QTest::keyClick(destination, Qt::Key_Return);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const QJsonObject moved = panel.workspaceSnapshot();
        const QJsonObject target = ConnectionWorkspace::find(moved.value("stations").toArray(), moved.value("selectedStation").toString());
        check("Move carries all paths to the destination location", target.value("name").toString() == "POTA"
            && target.value("connections").toArray().size() == 2
            && moved.value("stations").toArray().first().toObject().value("connections").toArray().size() == 1);
        panel.findChild<QPushButton*>("connectionRadioOptions")->click();
        radioMenu = panel.findChild<QMenu*>("connectionRadioMenu");
        panel.findChild<QAction*>("connectionRadioRemove")->trigger();
        radioMenu->close();
        check("Remove waits for explicit confirmation", panel.workspaceSnapshot() == moved);
        auto* confirmation = panel.findChild<QDialog*>("connectionRemoveConfirmation");
        auto* confirmationButtons = confirmation ? confirmation->findChild<QDialogButtonBox*>() : nullptr;
        check("Remove asks in its own confirmation", confirmationButtons != nullptr);
        if (confirmationButtons) {
            // The confirming Remove is destructive: color.canon.danger in
            // each theme, as palette and as painted text; Cancel paints none.
            ThemeManager& tm = ThemeManager::instance();
            const QString themeBefore = tm.activeTheme();
            auto* confirmRemove = panel.findChild<QPushButton*>("connectionConfirmRemove");
            auto* cancel = confirmationButtons->button(QDialogButtonBox::Cancel);
            auto dangerPixels = [](QWidget* button, const QColor& danger) {
                const QImage image = button->grab().toImage();
                int n = 0;
                for (int y = 0; y < image.height(); ++y) {
                    for (int x = 0; x < image.width(); ++x) {
                        const QColor p = image.pixelColor(x, y);
                        if (qAbs(p.red() - danger.red()) <= 2 && qAbs(p.green() - danger.green()) <= 2
                            && qAbs(p.blue() - danger.blue()) <= 2) {
                            ++n;
                        }
                    }
                }
                return n;
            };
            for (const QString theme : {QStringLiteral("Default Dark"), QStringLiteral("Default Light")}) {
                check(qPrintable(theme + QStringLiteral(" loads")), tm.setActiveTheme(theme));
                QCoreApplication::processEvents();
                const QColor danger = tm.color(confirmRemove, QStringLiteral("color.canon.danger"));
                check(qPrintable(theme + QStringLiteral(": the confirming Remove is drawn in color.canon.danger")),
                      confirmRemove && confirmRemove->palette().color(QPalette::ButtonText) == danger
                          && dangerPixels(confirmRemove, danger) > 0);
                check(qPrintable(theme + QStringLiteral(": Cancel is not drawn in color.canon.danger")),
                      cancel && dangerPixels(cancel, danger) == 0);
            }
            tm.setActiveTheme(themeBefore);
            QCoreApplication::processEvents();
        }
        confirmation->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Cancel)->click();
        check("Cancel keeps all saved radio paths", panel.workspaceSnapshot() == moved);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        panel.findChild<QPushButton*>("connectionRadioOptions")->click();
        radioMenu = panel.findChild<QMenu*>("connectionRadioMenu");
        panel.findChild<QAction*>("connectionRadioRemove")->trigger();
        radioMenu->close();
        panel.findChild<QPushButton*>("connectionConfirmRemove")->click();
        check("confirmed Remove deletes this location's paths only", ConnectionWorkspace::find(panel.workspaceSnapshot().value("stations").toArray(),
            target.value("id").toString()).value("connections").toArray().isEmpty()
            && panel.workspaceSnapshot().value("stations").toArray().first().toObject().value("connections").toArray().size() == 1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        auto* add = panel.findChild<QPushButton*>("connectionAddRadio");
        add->click();
        panel.show();
        QCoreApplication::processEvents();
        auto* name = panel.findChild<QLineEdit*>("connectionManualName");
        auto* host = panel.findChild<QLineEdit*>("connectionManualIp");
        auto* save = panel.findChild<QPushButton*>("connectionSaveManual");
        auto* connect = panel.findChild<QPushButton*>("connectionManualConnectButton");
        check("connection name precedes the host form", name->mapTo(&panel, QPoint()).y() < host->mapTo(&panel, QPoint()).y());
        check("Save connection shares the Connect by IP action row", save->parentWidget() == connect->parentWidget()
            && qAbs(save->mapTo(&panel, QPoint()).y() - connect->mapTo(&panel, QPoint()).y()) < 5);
        panel.findChild<QPushButton*>("connectionBackToStation")->click();
        auto* heading = panel.findChild<QLabel*>("connectionSelectedRadioHeading");
        auto* group = panel.findChild<QGroupBox*>("connectionSelectedRadioGroup");
        check("Selected radio heading is outside and above the card", group->title().isEmpty()
            && heading->mapTo(&panel, QPoint(0, heading->height())).y() <= group->mapTo(&panel, QPoint()).y());
        panel.findChild<QToolButton*>("connectionPreferencesToggle")->click();
        auto* preferences = panel.findChild<QWidget*>("connectionPreferencesBody");
        auto* scroll = panel.findChild<QScrollArea*>();
        const QList<QCheckBox*> boxes = preferences->findChildren<QCheckBox*>();
        const bool allVisible = QTest::qWaitFor([&] {
            for (const QCheckBox* box : boxes) {
                if (!box->isVisible()
                    || !scroll->viewport()->rect().contains(QRect(box->mapTo(scroll->viewport(), QPoint()), box->size()))) {
                    return false;
                }
            }
            return !boxes.isEmpty();
        });
        check("expanding preferences exposes every checkbox without manual scrolling", allVisible);
        auto* locations = panel.findChild<QListWidget*>("connectionStationList");
        const QJsonObject beforeReorder = panel.workspaceSnapshot();
        const QJsonArray originalOrder = beforeReorder.value("stations").toArray();
        check("Locations support internal drag reordering", locations->dragDropMode() == QAbstractItemView::InternalMove);
        check("location row can be moved down", locations->model()->moveRows(QModelIndex(), 0, 1, QModelIndex(), locations->count()));
        QCoreApplication::processEvents();
        QJsonArray expectedOrder = originalOrder;
        expectedOrder.removeAt(0);
        expectedOrder.append(originalOrder.first());
        check("drag order persists with selection and radio membership unchanged", panel.workspaceSnapshot().value("stations").toArray() == expectedOrder
            && panel.workspaceSnapshot().value("selectedStation") == beforeReorder.value("selectedStation")
            && locations->currentItem()->data(Qt::UserRole).toString() == beforeReorder.value("selectedStation").toString()
            && ConnectionWorkspace::load().value("stations").toArray() == expectedOrder);
        check("location row can be moved up", locations->model()->moveRows(QModelIndex(), locations->count() - 1, 1, QModelIndex(), 0));
        QCoreApplication::processEvents();
        check("dragging back restores the original order", panel.workspaceSnapshot() == beforeReorder);
    }
    {
        ConnectionPanel panel;
        const auto saveEntry = [&panel](const QString& name, Qt::Key key) {
            auto* editor = panel.findChild<QDialog*>("connectionProfileEditor");
            auto* field = editor->findChild<QLineEdit*>("connectionProfileName");
            field->setText(name);
            QTest::keyClick(field, key);
            const bool saved = !editor->isVisible();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            return saved;
        };
        panel.findChild<QPushButton*>("connectionAddStation")->click();
        check("Enter creates a location", saveEntry("Garden", Qt::Key_Return));
        panel.findChild<QPushButton*>("connectionLocationOptions")->click();
        panel.findChild<QAction*>("connectionLocationRename")->trigger();
        panel.findChild<QMenu*>("connectionLocationMenu")->close();
        check("keypad Enter renames a location", saveEntry("Garden shack", Qt::Key_Enter));
        panel.findChild<QPushButton*>("connectionManageProfiles")->click();
        panel.findChild<QPushButton*>("connectionOperatorEdit")->click();
        check("Enter edits an operator", saveEntry("Portable operator edited", Qt::Key_Return));
        panel.findChild<QPushButton*>("connectionOperatorDuplicate")->click();
        check("keypad Enter duplicates an operator", saveEntry("Guest operator", Qt::Key_Enter));
        panel.findChild<QDialog*>("connectionOperatorProfiles")->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        panel.findChild<QPushButton*>("connectionManageAccounts")->click();
        panel.findChild<QPushButton*>("connectionAccountAdd")->click();
        auto* accountEditor = panel.findChild<QDialog*>("connectionProfileEditor");
        accountEditor->findChild<QLineEdit*>("connectionProfileName")->setText("Portable account");
        auto* email = accountEditor->findChild<QLineEdit*>("connectionAccountEmail");
        email->setText("portable@example.test");
        QTest::keyClick(email, Qt::Key_Return);
        check("Enter in the email field creates a SmartLink account", !accountEditor->isVisible()
            && ConnectionWorkspace::find(panel.workspaceSnapshot().value("accounts").toArray(),
                ConnectionWorkspace::accountId("portable@example.test")).value("name").toString() == "Portable account");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        panel.findChild<QPushButton*>("connectionAccountRename")->click();
        check("keypad Enter renames a SmartLink account", saveEntry("Club account renamed", Qt::Key_Enter));
        panel.selectWorkspaceProfile("stations", panel.workspaceSnapshot().value("stations").toArray().first().toObject().value("id").toString());
        panel.findChild<QPushButton*>("connectionSaveToStation")->click();
        auto* copyDialog = panel.findChild<QDialog*>("connectionCopyRadio");
        auto* destination = copyDialog->findChild<QComboBox*>("connectionCopyDestination");
        destination->setCurrentText("Garden shack");
        QTest::keyClick(destination, Qt::Key_Enter);
        check("keypad Enter copies the connection to the chosen location", !copyDialog->isVisible()
            && panel.workspaceSnapshot().value("stations").toArray().last().toObject().value("connections").toArray().size() == 1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    {
        QJsonObject legacyAccountDocument = ConnectionWorkspace::load();
        QJsonArray accounts = legacyAccountDocument.value("accounts").toArray();
        for (qsizetype i = 0; i < accounts.size(); ++i) {
            QJsonObject account = accounts[i].toObject();
            if (account.value("id").toString() == "legacy") {
                account["email"] = "";
                accounts[i] = account;
            }
        }
        legacyAccountDocument["accounts"] = accounts;
        legacyAccountDocument["selectedAccount"] = "legacy";
        ConnectionWorkspace::save(legacyAccountDocument);
        ConnectionPanel panel;
        panel.findChild<QPushButton*>("connectionAccountRename")->click();
        auto* editor = panel.findChild<QDialog*>("connectionProfileEditor");
        auto* name = editor->findChild<QLineEdit*>("connectionProfileName");
        name->setText("Renamed legacy account");
        QTest::keyClick(name, Qt::Key_Return);
        const QJsonObject renamed = ConnectionWorkspace::find(panel.workspaceSnapshot().value("accounts").toArray(), "legacy");
        check("a legacy account without an email can be renamed without replacing its credential identity",
            !editor->isVisible() && renamed.value("name").toString() == "Renamed legacy account"
            && renamed.value("email").toString().isEmpty()
            && panel.workspaceSnapshot().value("selectedAccount").toString() == "legacy");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    {
        QJsonObject portsDocument = ConnectionWorkspace::load();
        QJsonArray locations = portsDocument.value("stations").toArray();
        for (int i = 0; i < 2; ++i) {
            QJsonObject location = locations[i].toObject();
            const int basePort = i == 0 ? 61001 : 50001;
            location["connections"] = QJsonArray{QJsonObject{
                {"id", QString("icom-port-%1").arg(i)}, {"name", QString("Icom %1").arg(i)},
                {"kind", "manual"}, {"family", "icom"}, {"host", QString("192.0.2.%1").arg(30 + i)},
                {"username", "portable"}, {"credentialId", "requires-relink"},
                {"route", QJsonObject{{"schema_version", 2}, {"identity", QJsonObject{{"family", "icom"}}},
                    {"icom", QJsonObject{{"base_port", basePort}}}, {"bind", QJsonObject{{"mode", "auto"}}}}}}};
            locations[i] = location;
        }
        portsDocument["stations"] = locations;
        portsDocument["selectedStation"] = locations[0].toObject().value("id");
        ConnectionWorkspace::save(portsDocument);
        ConnectionPanel panel;
        QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
        auto* port = panel.findChild<QSpinBox*>("connectionManualIcomBasePort");
        auto* mode = panel.findChild<QComboBox*>("connectionManualIcomPortMode");
        for (int locationIndex : {0, 1, 0}) {
            panel.selectWorkspaceProfile("stations", locations[locationIndex].toObject().value("id").toString());
            panel.findChild<QPushButton*>("connectionEditSaved")->click();
            const int expectedPort = locationIndex == 0 ? 61001 : 50001;
            check("each saved Icom connection restores its own port triplet", port->value() == expectedPort
                && mode->currentIndex() == (locationIndex == 0 ? 1 : 0));
            port->setValue(62001);
            panel.findChild<QPushButton*>("connectionBackToStation")->click();
        }
        check("editing saved port choices does not connect a radio", connects.isEmpty());
        ConnectionPanel startup;
        startup.probeRadio(QStringLiteral("192.0.2.30"), /*restoreSavedFamily=*/true);
        check("startup auto-connect reads the saved Icom connection's own credential key",
            ConnectionPanelSmartLinkTestAccess::icomCredentialId(startup) == "requires-relink"
            && !ConnectionPanelSmartLinkTestAccess::legacyIcomCredential(startup)
            && startup.findChild<QLineEdit*>("connectionManualIcomUser")->text() == "portable");
        QCoreApplication::processEvents();
        // Ends in the Icom password branch: no network probe is ever issued.
        bool icomBranch = false;
        for (QLabel* label : startup.findChildren<QLabel*>()) {
            icomBranch = icomBranch || label->text().contains("No saved Icom password");
        }
        check("the startup Icom probe stops at the missing scoped password without dialing", icomBranch);
    }
    {
        QJsonObject grouped = ConnectionWorkspace::load();
        const QString home = ConnectionWorkspace::newId();
        const QString pota = ConnectionWorkspace::newId();
        const QString cabin = ConnectionWorkspace::newId();
        grouped["stations"] = QJsonArray{
            QJsonObject{{"id", home}, {"name", "Home"}, {"connections", QJsonArray{
                QJsonObject{{"id", "home-flex"}, {"name", "Shack Flex"}, {"kind", "local"}, {"family", "flex"}, {"serial", "flex-identity"}},
                QJsonObject{{"id", "home-hl2"}, {"name", "Home HL2"}, {"kind", "manual"}, {"family", "hl2"}, {"serial", "shared-board"}, {"host", "192.0.2.10"}}}}},
            QJsonObject{{"id", pota}, {"name", "POTA"}, {"connections", QJsonArray{
                QJsonObject{{"id", "pota-hl2"}, {"name", "Portable HL2"}, {"kind", "manual"}, {"family", "hl2"}, {"serial", "shared-board"}, {"host", "192.0.2.20"}}}}},
            QJsonObject{{"id", cabin}, {"name", "Cabin"}, {"connections", QJsonArray{
                QJsonObject{{"id", "cabin-flex"}, {"name", "Cabin Flex"}, {"kind", "smartlink"}, {"family", "flex"}, {"serial", "remote-flex"}, {"accountId", "legacy"}}}}}};
        grouped["selectedStation"] = cabin;
        check("mixed-family Home, POTA and Cabin paths persist as independent memberships", ConnectionWorkspace::save(grouped)
            && ConnectionWorkspace::load() == grouped);
        const auto homePaths = ConnectionWorkspace::find(grouped.value("stations").toArray(), home).value("connections").toArray();
        const auto potaPaths = ConnectionWorkspace::find(grouped.value("stations").toArray(), pota).value("connections").toArray();
        check("a verified radio identity is shared while each Location retains its own route",
            homePaths[1].toObject().value("serial") == potaPaths[0].toObject().value("serial")
            && homePaths[1].toObject().value("host") != potaPaths[0].toObject().value("host"));
    }
    {
        QJsonObject state = ConnectionWorkspace::load();
        const QString home = state.value("stations").toArray().first().toObject().value("id").toString();
        const QString other = state.value("stations").toArray().last().toObject().value("id").toString();
        QJsonArray locations = state.value("stations").toArray();
        QJsonObject station = locations.first().toObject();
        QJsonObject manual{{"id", "frozen-manual"}, {"name", "Saved Icom"}, {"kind", "manual"},
            {"family", "icom"}, {"host", "192.0.2.42"}, {"username", ""}};
        station["connections"] = QJsonArray{manual};
        locations[0] = station;
        state["stations"] = locations;
        state["selectedStation"] = home;
        ConnectionWorkspace::save(state);
        ConnectionPanel panel;
        const QJsonObject initial = panel.connectionTarget("frozen-manual");
        QJsonObject target = initial;
        QJsonObject frozenOperator = state.value("operators").toArray().first().toObject();
        frozenOperator["preferences"] = ConnectionWorkspace::defaultOperatorPreferences();
        target["operator"] = frozenOperator;
        QSignalSpy choices(&panel, &ConnectionPanel::connectionTargetRequested);
        QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
        QSignalSpy preferences(&panel, &ConnectionPanel::operatorPreferencesRequested);
        panel.requestConnectionTarget(initial.value("id").toString());
        check("tab requests capture the exact saved Location, path and operator", choices.count() == 1
            && choices.first().first().toJsonObject().value("stationId").toString() == home
            && choices.first().first().toJsonObject().value("path").toObject().value("id").toString() == "frozen-manual"
            && !choices.first().first().toJsonObject().value("operator").toObject().isEmpty());
        panel.selectWorkspaceProfile("stations", other);
        check("dialog browsing cannot modify the captured target", choices.first().first().toJsonObject().value("stationId").toString() == home);
        panel.connectTarget(target); // Missing Icom username: no transport or keychain access.
        check("attempt uses the captured Location while another is browsed", ConnectionPanelWorkspaceTestAccess::station(panel) == home
            && panel.workspaceSnapshot().value("selectedStation").toString() == other);
        check("connection attempts retain operator metadata without recalling preferences", ConnectionPanelWorkspaceTestAccess::attemptOperator(panel) == target.value("operator").toObject()
            && preferences.isEmpty());
        const int audioBeforeBrowse = preferences.count();
        panel.setConnected(true);
        panel.selectWorkspaceProfile("stations", home);
        panel.selectWorkspaceProfile("stations", other);
        check("browsing during a session emits no connect or audio change", connects.isEmpty() && preferences.count() == audioBeforeBrowse);
        panel.setConnected(false);
        RadioInfo info;
        info.family = "icom"; info.serial = "resolved-icom"; info.model = "IC-705";
        ConnectionPanelWorkspaceTestAccess::finish(panel, info);
        const QJsonObject savedHome = ConnectionWorkspace::find(panel.workspaceSnapshot().value("stations").toArray(), home);
        check("late completion updates its original Location", savedHome.value("connections").toArray().first().toObject().value("serial").toString() == "resolved-icom"
            && panel.workspaceSnapshot().value("selectedStation").toString() == other);
        check("settings handoff selects the exact saved Location and radio", panel.selectConnectionTarget(initial.value("id").toString())
            && panel.workspaceSnapshot().value("selectedStation").toString() == home
            && panel.findChild<QComboBox*>("connectionWorkspacePath")->currentData().toJsonObject().value("id").toString() == "frozen-manual");
        panel.renameConnectionTarget(initial.value("id").toString());
        auto* editor = panel.findChild<QDialog*>("connectionProfileEditor");
        editor->findChild<QLineEdit*>("connectionProfileName")->setText("Cabin Icom");
        QTest::keyClick(editor->findChild<QLineEdit*>("connectionProfileName"), Qt::Key_Return);
        check("tab rename and dialog name have one saved owner", panel.connectionTarget(initial.value("id").toString()).value("name").toString() == "Cabin Icom"
            && panel.findChild<QListWidget*>("connectionWorkspaceRadios")->currentItem()->text().startsWith("Cabin Icom"));
        panel.rememberSuccessfulTarget(panel.connectionTarget("frozen-manual"));
        panel.setConnected(true);
        check("dialog disables Connect for the active saved path", !panel.findChild<QPushButton*>("connectionWorkspaceConnect")->isEnabled());
        panel.setConnected(false);
        panel.selectManualConnection();
        panel.findChild<QPushButton*>("connectionBackToStation")->click();
        check("Back to Locations retains the saved radio selection", panel.findChild<QComboBox*>("connectionWorkspacePath")->currentData().toJsonObject().value("id").toString() == "frozen-manual");

        ConnectionPanel reconnect;
        const QJsonObject savedTarget = reconnect.connectionTarget("frozen-manual");
        reconnect.connectTarget(savedTarget);
        reconnect.findChild<QLineEdit*>("connectionManualIcomUser")->setText("operator");
        reconnect.findChild<QLineEdit*>("connectionManualIcomPassword")->setText("test-password");
        QSignalSpy requests(&reconnect, &ConnectionPanel::connectRequested);
        reconnect.probeRadio("192.0.2.42");
        check("saved Icom dispatches the requested connection", requests.count() == 1);
        // MainWindow adopts the target before setConnected commits Icom authentication.
        reconnect.rememberSuccessfulTarget(reconnect.connectionTarget("frozen-manual"));
        reconnect.selectWorkspaceProfile("stations", other);
        const auto connections = [&](const QString& station) {
            return ConnectionWorkspace::find(reconnect.workspaceSnapshot().value("stations").toArray(),
                                             station).value("connections").toArray();
        };
        const QJsonArray otherBefore = connections(other);
        reconnect.setConnected(true, QStringLiteral("icom:192.0.2.42"));
        const QJsonArray saved = connections(home);
        const QJsonObject entry = ConnectionWorkspace::find(saved, "frozen-manual");
        check("saved Icom reconnect updates one path in the original Location",
              saved.size() == 1 && connections(other) == otherBefore
              && entry.value("name") == "Cabin Icom" && entry.value("serial") == "icom:192.0.2.42"
              && !entry.value("credentialId").toString().isEmpty());

        // A staged Icom attempt that never reached setConnected(false), then a
        // SmartLink connect: the WAN session must not commit the Icom path.
        ConnectionPanel wan;
        wan.connectTarget(savedTarget);
        wan.findChild<QLineEdit*>("connectionManualIcomUser")->setText("wan-operator");
        wan.findChild<QLineEdit*>("connectionManualIcomPassword")->setText("unproven-password");
        wan.probeRadio("192.0.2.42");
        const auto wanPath = [&] {
            const QJsonArray saved = ConnectionWorkspace::find(wan.workspaceSnapshot().value("stations").toArray(),
                                                               home).value("connections").toArray();
            return ConnectionWorkspace::find(saved, "frozen-manual");
        };
        const QJsonObject beforeWan = wanPath();
        WanRadioInfo smartLinkRadio;
        smartLinkRadio.serial = "1234-5678-9012-3456";
        ConnectionPanelSmartLinkTestAccess::connectWan(wan, smartLinkRadio);
        wan.setConnected(true);
        check("a SmartLink connect does not commit a staged Icom attempt's path",
              !beforeWan.isEmpty() && wanPath() == beforeWan);
        IcomCredentials::clearSession();
    }
    {
        // Connect by IP starts without a selected path. An older profile can
        // already contain the unconfirmed original and a copy from first login.
        const QJsonObject before = ConnectionWorkspace::load();
        QJsonObject state = before;
        QJsonArray stations = state.value("stations").toArray();
        QJsonObject station = stations.first().toObject();
        const QString stationId = station.value("id").toString();
        const QString host = QStringLiteral("192.0.2.42");
        const QJsonObject original{{"id", "original"}, {"name", "Cabin IC-705"}, {"kind", "manual"},
            {"family", "icom"}, {"host", host}, {"username", "operator"}};
        QJsonObject copy = original;
        copy["id"] = "copy";
        copy["name"] = host;
        copy["serial"] = "icom:" + host;
        copy["route"] = QJsonObject{{"icom", QJsonObject{{"base_port", 50001}}},
            {"bind", QJsonObject{{"mode", "auto"}, {"last_successful_ipv4", "192.0.2.99"}}}};
        auto variant = [&](const QString& id, const QString& key, const QJsonValue& value) {
            QJsonObject path = original;
            path["id"] = id;
            path[key] = value;
            return path;
        };
        const QJsonArray alternatives{
            variant("second-user", "username", "portable"),
            variant("forwarded", "route", QJsonObject{{"icom", QJsonObject{{"base_port", 52001}}}}),
            variant("wired", "route", QJsonObject{{"bind", QJsonObject{{"mode", "explicit"}, {"interface_id", "en0"}}}}),
            variant("custom-address", "civ", "__custom__"),
            variant("alias", "name", "Field profile")};
        QJsonObject unconfirmed = original;
        unconfirmed.remove("username");
        QJsonArray paths{unconfirmed, copy};
        for (const auto& path : alternatives) { paths.append(path); }
        station["connections"] = paths;
        stations[0] = station;
        state["stations"] = stations;
        state["selectedStation"] = stationId;
        const QString prefix = "saved:" + stationId + ':';
        state["lastConnection"] = QJsonObject{{"stationId", stationId}, {"pathId", "copy"}};
        state["preferredPaths"] = QJsonObject{{prefix + "copy", "copy"}};
        ConnectionWorkspace::save(state);
        ConnectionPanel panel;
        panel.selectManualConnection();
        panel.findChild<QLineEdit*>("connectionManualIcomUser")->setText("operator");
        panel.findChild<QLineEdit*>("connectionManualIcomPassword")->setText("test-password");
        panel.automationConnectByIp(host, "icom");
        const QString connectedPath = panel.setConnected(true, "icom:" + host);
        const QJsonObject saved = ConnectionWorkspace::load();
        const QJsonArray records = ConnectionWorkspace::find(saved.value("stations").toArray(), stationId)
            .value("connections").toArray();
        const QJsonObject kept = ConnectionWorkspace::find(records, "original");
        check("IP login keeps the original Icom tab and its saved name",
              connectedPath == "original" && records.size() == alternatives.size() + 1
              && kept.value("name") == "Cabin IC-705"
              && kept.value("serial") == "icom:" + host && !kept.value("credentialId").toString().isEmpty());
        check("IP login repairs references to the duplicate path",
              !ConnectionWorkspace::find(records, "copy").contains("id")
              && saved.value("lastConnection").toObject().value("pathId") == "original"
              && saved.value("preferredPaths").toObject().value(prefix + "original") == "original");
        for (const auto& alternate : alternatives) {
            check("distinct saved Icom connections survive login",
                  ConnectionWorkspace::find(records, alternate.toObject().value("id").toString()) == alternate.toObject());
        }
        panel.setConnected(false);
        panel.findChild<QPushButton*>("connectionAddRadio")->click();
        panel.findChild<QLineEdit*>("connectionManualIp")->setText(host);
        panel.findChild<QPushButton*>("connectionSaveManual")->click();
        const QJsonArray resaved = ConnectionWorkspace::find(ConnectionWorkspace::load().value("stations").toArray(),
                                                             stationId).value("connections").toArray();
        const QJsonObject offline = ConnectionWorkspace::find(resaved, "original");
        check("Save connection without signing in again keeps the authenticated path",
              resaved.size() == records.size() && offline.value("name") == kept.value("name")
              && offline.value("serial") == kept.value("serial") && offline.value("credentialId") == kept.value("credentialId"));
        ConnectionWorkspace::save(before);
        IcomCredentials::clearSession();
    }
    {
        QJsonObject state = ConnectionWorkspace::load();
        QJsonArray stations = state.value("stations").toArray();
        QJsonObject home = stations.first().toObject();
        home["connections"] = QJsonArray{QJsonObject{{"id", "legacy-discovered"}, {"name", "Last radio"},
            {"kind", "local"}, {"family", ""}, {"serial", "legacy-serial"}}};
        stations[0] = home;
        state["stations"] = stations;
        state["selectedStation"] = home.value("id");
        ConnectionWorkspace::save(state);
        ConnectionPanel panel;
        RadioInfo info;
        info.family = "flex"; info.serial = "legacy-serial"; info.model = "FLEX-6600";
        panel.onRadioDiscovered(info);
        QJsonObject target = panel.connectionTarget("legacy-discovered");
        QJsonObject profile = state.value("operators").toArray().first().toObject();
        profile["preferences"] = ConnectionWorkspace::defaultOperatorPreferences();
        target["operator"] = profile;
        check("legacy saved radios use the family reported by discovery", panel.validateConnectionTarget(target));
        QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
        panel.connectTarget(target);
        const QJsonArray saved = ConnectionWorkspace::find(panel.workspaceSnapshot().value("stations").toArray(), home.value("id").toString()).value("connections").toArray();
        check("legacy family resolution updates the same saved path", connects.count() == 1 && saved.size() == 1
            && saved.first().toObject().value("id").toString() == "legacy-discovered"
            && saved.first().toObject().value("family").toString() == "flex");
    }
    {
        // Two Locations: the demo saved at A, B empty and selected.
        QJsonObject state = ConnectionWorkspace::load();
        QJsonArray stations = state.value("stations").toArray();
        QJsonObject savedAt = stations.first().toObject();
        savedAt["id"] = "loc-a"; savedAt["name"] = "Location A";
        savedAt["connections"] = QJsonArray{QJsonObject{{"id", "demo-a"}, {"name", "Demo at A"},
            {"kind", "local"}, {"family", "sim"}, {"serial", "DEMO-0001"}, {"model", "AetherSDR Demo"}}};
        QJsonObject empty = savedAt;
        empty["id"] = "loc-b"; empty["name"] = "Location B"; empty["connections"] = QJsonArray{};
        state["stations"] = QJsonArray{savedAt, empty};
        state["selectedStation"] = "loc-b";
        state["preferredPaths"] = QJsonObject{};
        check("two-Location fixture saves", ConnectionWorkspace::save(state));
        ConnectionPanel panel;
        RadioInfo demo;
        demo.family = "sim"; demo.serial = "DEMO-0001"; demo.model = "AetherSDR Demo";
        demo.address = QHostAddress::LocalHost;
        panel.onRadioDiscovered(demo);
        RadioInfo other;
        other.family = "flex"; other.serial = "nearby-only"; other.model = "FLEX-6400";
        other.address = QHostAddress("192.0.2.77");
        panel.onRadioDiscovered(other);
        panel.selectWorkspaceProfile("stations", "loc-b");
        auto* radios = panel.findChild<QListWidget*>("connectionWorkspaceRadios");
        int demoRow = -1, otherRow = -1;
        for (int row = 0; row < radios->count(); ++row) {
            for (const QJsonValue& path : radios->item(row)->data(Qt::UserRole + 1).toJsonArray()) {
                if (path.toObject().value("serial").toString() == "DEMO-0001") { demoRow = row; }
                if (path.toObject().value("serial").toString() == "nearby-only") { otherRow = row; }
            }
        }
        check("an empty Location lists a radio saved at another Location", demoRow >= 0 && otherRow >= 0);
        QSignalSpy choices(&panel, &ConnectionPanel::connectionTargetRequested);
        radios->setCurrentRow(demoRow);
        ConnectionPanelWorkspaceTestAccess::connectSelection(panel);
        check("Connect on it connects through its saved entry", choices.count() == 1
            && choices.first().first().toJsonObject().value("path").toObject().value("id").toString() == "demo-a"
            && choices.first().first().toJsonObject().value("stationId").toString() == "loc-a");

        // A dispatched attempt must not decide where a later save lands.
        if (!choices.isEmpty()) { panel.connectTarget(choices.first().first().toJsonObject()); }
        panel.selectWorkspaceProfile("stations", "loc-b");
        radios->setCurrentRow(otherRow);
        ConnectionPanelWorkspaceTestAccess::saveSelectedNearby(panel);
        const QJsonArray atA = ConnectionWorkspace::find(panel.workspaceSnapshot().value("stations").toArray(), "loc-a").value("connections").toArray();
        const QJsonArray atB = ConnectionWorkspace::find(panel.workspaceSnapshot().value("stations").toArray(), "loc-b").value("connections").toArray();
        check("Save to location writes into the Location being viewed", atA.size() == 1 && atB.size() == 1
            && atB.first().toObject().value("serial").toString() == "nearby-only");
    }
    {
        // A migrated connection keeps the pre-workspace keychain password.
        QJsonObject state = ConnectionWorkspace::load();
        QJsonArray stations = state.value("stations").toArray();
        QJsonObject station = stations.first().toObject();
        station["connections"] = QJsonArray{QJsonObject{{"id", "legacy-icom"}, {"name", "Old Icom"}, {"kind", "manual"},
            {"family", "icom"}, {"host", "192.0.2.31"}, {"username", "portable"}, {"legacyCredentials", true}}};
        state["stations"] = QJsonArray{station};
        state["selectedStation"] = station.value("id");
        ConnectionWorkspace::save(state);
        ConnectionPanel startup;
        startup.probeRadio(QStringLiteral("192.0.2.31"), /*restoreSavedFamily=*/true);
        QCoreApplication::processEvents();
        bool keychainRead = false, refused = false;
        for (QLabel* label : startup.findChildren<QLabel*>()) {
            keychainRead = keychainRead || label->text().contains("saved Icom password");
            refused = refused || label->text().contains("Enter this radio's password");
        }
        check("a migrated Icom connection reads its legacy keychain password", keychainRead && !refused);
    }
    {
        // A latched Icom credential belongs to one host and user.
        ConnectionPanel panel;
        auto* host = panel.findChild<QLineEdit*>("connectionManualIp");
        auto* user = panel.findChild<QLineEdit*>("connectionManualIcomUser");
        auto* pass = panel.findChild<QLineEdit*>("connectionManualIcomPassword");
        check("Icom manual fields exist", host && user && pass);
        if (host && user && pass) {
            host->setText("192.0.2.50");
            user->setText("op");
            ConnectionPanelWorkspaceTestAccess::latchIcom(panel, QString(64, QLatin1Char('a')), "192.0.2.50", "op");
            check("the credential is offered for its own radio", ConnectionPanelWorkspaceTestAccess::boundIcomId(panel) == QString(64, QLatin1Char('a')));
            host->setText("192.0.2.51");   // e.g. picked from the address history: no textEdited
            check("a different host never receives it", ConnectionPanelWorkspaceTestAccess::boundIcomId(panel).isEmpty());
            host->setText("192.0.2.50");
            check("returning to the saved host offers it again", !ConnectionPanelWorkspaceTestAccess::boundIcomId(panel).isEmpty());
            pass->setText("typed");
            ConnectionPanelWorkspaceTestAccess::markPrefilled(panel);
            host->setText("192.0.2.52");
            check("a filled-in saved password is dropped when the host changes", pass->text().isEmpty());
            QTest::keyClicks(pass, "typed");
            QTest::keyClicks(user, "x");
            check("a typed password survives editing the user name", pass->text() == "typed");
        }
    }
    {
        // AETHER_ICOM_PASSWORD fills an unbound Icom probe, never pre-empts a
        // bound radio's saved keychain credential, and stays ephemeral across connect.
        struct EnvGuard {
            ~EnvGuard()
            {
                qunsetenv("AETHER_ICOM_PASSWORD");
                IcomCredentials::clearSession();
            }
        } envGuard;
        IcomCredentials::clearSession();
        IcomSettings::reset();
        qputenv("AETHER_ICOM_PASSWORD", "env-fixture-password");
        ConnectionPanel panel;
        if (!IcomCredentials::persistentStoreAvailable()) {
            QString prefill = QStringLiteral("callback pending");
            IcomCredentials::load(&panel, [&prefill](const QString& value) { prefill = value; });
            check("a session-only build never prefills a legacy password from the environment",
                  prefill.isEmpty());
        }
        auto* type = panel.findChild<QComboBox*>("connectionManualRadioType");
        const int icom = type ? type->findData(QString::fromLatin1(ConnectionPanel::kFamilyIcom)) : -1;
        check("Icom is a Connect by IP family", icom >= 0);
        if (icom >= 0) {
            {
                const QSignalBlocker blocker(type);  // no keychain prefill on the family switch
                type->setCurrentIndex(icom);
            }
            auto* userEdit = panel.findChild<QLineEdit*>("connectionManualIcomUser");
            auto* passEdit = panel.findChild<QLineEdit*>("connectionManualIcomPassword");
            if (userEdit) {
                userEdit->setText("op");
            }
            if (passEdit) {
                passEdit->clear();
            }
            QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
            IcomCredentials::setSessionPassword(QStringLiteral("another-radio"));
            panel.probeRadio(QStringLiteral("192.0.2.70"));
            check("an unbound Icom probe falls back to AETHER_ICOM_PASSWORD",
                  connects.count() == 1
                  && IcomCredentials::sessionPassword() == QStringLiteral("env-fixture-password"));
            check("an environment probe leaves no password for a legacy radio to reuse",
                  IcomCredentials::cachedSessionPassword().isEmpty());
            panel.setConnected(true, QStringLiteral("icom:192.0.2.70"));
            check("an environment-password connect does not bind a keychain credential or legacy host",
                  ConnectionPanelWorkspaceTestAccess::boundIcomId(panel).isEmpty()
                  && IcomSettings::lastHost().isEmpty());
            panel.setConnected(false);

            // Reconnecting in the same session still uses AETHER_ICOM_PASSWORD without reading keychain.
            connects.clear();
            panel.probeRadio(QStringLiteral("192.0.2.70"));
            check("reconnecting after an ephemeral env login still uses AETHER_ICOM_PASSWORD",
                  connects.count() == 1);
            panel.setConnected(false);

            // A legacy path can reuse a cached password. Change the environment
            // to distinguish a fresh lookup from reuse of the first radio's password.
            qputenv("AETHER_ICOM_PASSWORD", "second-env-password");
            ConnectionPanelWorkspaceTestAccess::latchLegacyIcom(panel, "192.0.2.72", "op");
            connects.clear();
            panel.probeRadio(QStringLiteral("192.0.2.72"));
            check("a second legacy radio never reuses the first radio's environment password",
                  connects.count() == 1
                  && IcomCredentials::sessionPassword() == QStringLiteral("second-env-password"));
            panel.setConnected(false);

            // With the env var unset, the host has no saved keychain binding and asks for a password.
            qunsetenv("AETHER_ICOM_PASSWORD");
            check("an unsuccessful reconnect retains no environment password",
                  IcomCredentials::sessionPassword().isEmpty());
            connects.clear();
            panel.probeRadio(QStringLiteral("192.0.2.70"));
            bool refusedAfterUnset = false;
            for (QLabel* label : panel.findChildren<QLabel*>()) {
                refusedAfterUnset = refusedAfterUnset
                    || label->text().contains("Enter this radio's password");
            }
            check("unsetting AETHER_ICOM_PASSWORD after an ephemeral connect does not read keychain",
                  connects.isEmpty() && refusedAfterUnset);

            // A bound radio reads its own saved keychain credential instead of AETHER_ICOM_PASSWORD.
            qputenv("AETHER_ICOM_PASSWORD", "env-fixture-password");
            ConnectionPanelWorkspaceTestAccess::latchIcom(
                panel, QString(64, QLatin1Char('e')), "192.0.2.71", "op");
            connects.clear();
            panel.probeRadio(QStringLiteral("192.0.2.71"));
            bool readingSaved = false;
            for (QLabel* label : panel.findChildren<QLabel*>()) {
                readingSaved = readingSaved || label->text().contains("saved Icom password");
            }
            check("a bound Icom radio reads its own saved password before AETHER_ICOM_PASSWORD",
                  connects.isEmpty() && readingSaved);
        }
    }
    {
        // A fresh profile with no SmartLink account must not probe the OS
        // keychain on startup; a profile with a saved account still auto-logs in.
        const QJsonObject savedState = ConnectionWorkspace::load();
        QJsonObject freshState = savedState;
        freshState["accounts"] = QJsonArray{};
        freshState["selectedAccount"] = QString();
        ConnectionWorkspace::save(freshState);

        ConnectionPanel freshPanel;
        SmartLinkAccountModel freshAccounts;
        SmartLinkClient& freshClient = SmartLinkAccountModelTestAccess::client(freshAccounts);
        freshPanel.setSmartLinkAccountModel(&freshAccounts);
        check("fresh profile without SmartLink accounts does not call tryAutoLogin",
              SmartLinkClientTestAccess::autoLoginAttempts(freshClient) == 0);
        freshPanel.setSmartLinkAccountModel(nullptr);

        const QString savedAccountId(64, QLatin1Char('c'));
        QJsonObject withAccount = freshState;
        withAccount["accounts"] = QJsonArray{
            QJsonObject{{"id", savedAccountId}, {"name", "Saved op"}, {"email", "op@example.invalid"}}
        };
        withAccount["selectedAccount"] = savedAccountId;
        ConnectionWorkspace::save(withAccount);

        ConnectionPanel savedPanel;
        SmartLinkAccountModel savedAccounts;
        SmartLinkClient& savedClient = SmartLinkAccountModelTestAccess::client(savedAccounts);
        SmartLinkClientTestAccess::holdAutoLoginAfterSwitch(savedClient, savedAccountId);
        savedPanel.setSmartLinkAccountModel(&savedAccounts);
        check("profile with a saved SmartLink account selects it and attempts auto-login",
              savedClient.accountId() == savedAccountId
              && SmartLinkClientTestAccess::autoLoginAttempts(savedClient) == 1);
        check("the held saved-account auto-login made no keychain read or refresh request",
              SmartLinkClientTestAccess::held(savedClient));
        savedPanel.setSmartLinkAccountModel(nullptr);

        ConnectionWorkspace::save(savedState);
    }
#ifdef HAVE_WEBSOCKETS
    {
        const QString engineId = QString(64, u'a');
        const QString tailnetSerial = engineId + aetherd::RemoteEngineCredentials::kTailnetSuffix;
        const QVariant lastSerial = settings.value("LastConnectedRadioSerial");
        const QVariant autoConnect = settings.value("AutoConnectToLastRadio", "True");
        settings.setValue("LastConnectedRadioSerial", tailnetSerial);
        settings.setValue("AutoConnectToLastRadio", "True");
        aetherd::RemoteEngineStore::save({engineId, "engine", "wss://192.0.2.7:8443",
                                         "ws://100.101.102.103:8443", QString(64, u'b')});
        ConnectionPanel panel;
        RadioInfo offered;
        QObject::connect(&panel, &ConnectionPanel::remoteEngineRestored, &panel,
                         [&](const RadioInfo& radio) { offered = radio; });
        QCoreApplication::processEvents();
        check("startup hands off the remembered remote engine's selected route",
              offered.serial == tailnetSerial && offered.address == QHostAddress("100.101.102.103")
                  && offered.family == "aetherd");

        check("paired LAN and tailnet connections finish without a first pan frame",
              !panel.expectsPanadapterFrames(engineId)
                  && !panel.expectsPanadapterFrames(offered.serial));
        check("direct and unknown routes still wait for the first pan frame",
              panel.expectsPanadapterFrames(QStringLiteral("direct"))
                  && panel.expectsPanadapterFrames(QString(64, u'c'))
                  && panel.expectsPanadapterFrames(QString()));

        aetherd::RemoteEngineStore::forget(engineId);
        ConnectionPanel unpaired;
        check("a forgotten route no longer skips the first frame",
              unpaired.expectsPanadapterFrames(engineId)
                  && unpaired.expectsPanadapterFrames(tailnetSerial));
        QSignalSpy unavailable(&unpaired, &ConnectionPanel::startupConnectUnavailable);
        QCoreApplication::processEvents();
        check("startup reports a saved remote engine with no credential", unavailable.size() == 1);
        settings.setValue("LastConnectedRadioSerial", lastSerial);
        settings.setValue("AutoConnectToLastRadio", autoConnect);
    }
#endif
    check("newer settings schema can be staged for guard test",
        settings.setRadioFeature("local", "", "ConnectionWorkspace", 2, document));
    check("newer schema is never loaded as an older document", ConnectionWorkspace::load().isEmpty());
    check("newer schema cannot be overwritten", !ConnectionWorkspace::save(document));
    {
        // The workspace is unavailable here (load() returns {}), so only a
        // pre-workspace SmartLinkEmail keeps legacy auto-login.
        const bool hadSmartLinkEmail = settings.contains("SmartLinkEmail");
        const QVariant smartLinkEmail = settings.value("SmartLinkEmail");
        settings.remove("SmartLinkEmail");
        ConnectionPanel noEmailPanel;
        SmartLinkAccountModel noEmailAccounts;
        SmartLinkClient& noEmailClient = SmartLinkAccountModelTestAccess::client(noEmailAccounts);
        // Held so that a regression fails the check below without a keychain read.
        SmartLinkClientTestAccess::holdAutoLogin(noEmailClient);
        noEmailPanel.setSmartLinkAccountModel(&noEmailAccounts);
        check("an unavailable workspace without SmartLinkEmail does not auto-login",
              SmartLinkClientTestAccess::autoLoginAttempts(noEmailClient) == 0);
        noEmailPanel.setSmartLinkAccountModel(nullptr);
        settings.setValue("SmartLinkEmail", QString::fromLatin1(QByteArray("op@example.invalid").toBase64()));
        ConnectionPanel legacyPanel;
        SmartLinkAccountModel legacyAccounts;
        SmartLinkClient& legacyClient = SmartLinkAccountModelTestAccess::client(legacyAccounts);
        SmartLinkClientTestAccess::holdAutoLogin(legacyClient);
        legacyPanel.setSmartLinkAccountModel(&legacyAccounts);
        check("an unavailable workspace with SmartLinkEmail keeps legacy auto-login",
              legacyClient.accountId() == "legacy"
              && SmartLinkClientTestAccess::autoLoginAttempts(legacyClient) == 1);
        check("the held legacy auto-login made no keychain read or refresh request",
              SmartLinkClientTestAccess::held(legacyClient));
        legacyPanel.setSmartLinkAccountModel(nullptr);
        if (hadSmartLinkEmail) {
            settings.setValue("SmartLinkEmail", smartLinkEmail);
        } else {
            settings.remove("SmartLinkEmail");
        }
    }
    return failures ? 1 : 0;
}
