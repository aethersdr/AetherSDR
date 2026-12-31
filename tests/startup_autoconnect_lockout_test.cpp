// Regression harness: a startup auto-connect that gives up must hand the window
// back to the operator.
//
// MainWindow suppresses its "no saved radio" connection-dialog popup whenever
// LastConnectedRadioSerial is set, and covers the window with a
// "Looking for your radio…" overlay instead. So when the saved radio cannot be
// reached, a bail that only calls setManualMessage() writes the reason onto a
// page nobody can see, behind a dialog that never opens — leaving a spinner and
// no offered route back into the connection UI.
//
// ConnectionPanel::startupConnectUnavailable is what closes that hole. These
// checks pin the contract MainWindow relies on: startup bails report upward,
// interactive ones stay silent (their operator is already reading the panel).

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/backends/icom/IcomSettings.h"
#include "core/backends/icom/IcomCredentials.h"
#include "core/backends/flex/SmartLinkClient.h"
#include "gui/ConnectionPanel.h"
#include "models/ConnectionWorkspace.h"
#include <QJsonArray>
#include <QPushButton>

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QHostAddress>
#include <QHostInfo>
#include <QLabel>
#include <QLineEdit>
#include <QSignalSpy>
#include <QSignalBlocker>
#include <QTest>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <utility>
#include <string>

namespace AetherSDR {

// Inject only completed probe outcomes/state. No discovery object, transport,
// keychain job, MainWindow, or radio backend is created by this harness.
struct ConnectionPanelStartupTestAccess {
    using Reply = std::function<void(const QHostInfo&)>;
    static void injectResolver(ConnectionPanel& panel, QString& target, Reply& reply)
    {
        panel.m_lookupIcomHost = [&](const QString& host, Reply callback) {
            target = host;
            reply = std::move(callback);
        };
    }
    static bool pending(const ConnectionPanel& panel) { return !panel.m_pendingIcomPassword.isEmpty(); }
    static bool resolving(const ConnectionPanel& panel) { return !panel.m_manualResultLabel->text().isEmpty(); }
    static bool legacyMatches(ConnectionPanel& panel)
    {
        panel.m_allowLegacyIcomCredential = true;
        panel.m_activeIcomCredentialBinding.clear();
        return panel.legacyIcomCredentialUsable();
    }
    static void arm(ConnectionPanel& panel) { panel.m_startupProbe = true; }
    static void noAnswer(ConnectionPanel& panel) {
        panel.handleHl2ProbeResult(ConnectionPanel::Hl2ProbeResult::NoAnswer,
                                   QStringLiteral("192.0.2.10"), 1024);
    }
    static bool atLocations(const ConnectionPanel& panel) { return panel.m_modeStack->currentIndex() == ConnectionPanel::WorkspaceMode; }
    static quint64 generation(const ConnectionPanel& panel) { return panel.m_connectionGeneration; }
    static void dispatch(ConnectionPanel& panel, bool routedOnly, std::optional<quint64> generation = std::nullopt) {
        RadioInfo info;
        info.family = QStringLiteral("hl2");
        info.serial = QStringLiteral("injected-probe-result");
        panel.finishManualProbe(info, routedOnly, generation);
    }
};

// A client that already holds a SmartLink session, as MainWindow hands one over
// after a remembered sign-in. Only the two fields are set: nothing logs in or
// opens the TLS socket.
struct SmartLinkAccountModelTestAccess {
    static SmartLinkClient& client(SmartLinkAccountModel& model) { return *model.m_client; }
};
struct SmartLinkClientTestAccess {
    static void signIn(SmartLinkClient& client, const QString& callsign) {
        client.m_authenticated = true;
        client.m_userCallsign = callsign;
    }
};

struct ConnectionPanelSmartLinkTestAccess {
    static QString accountLine(const ConnectionPanel& panel) {
        return panel.m_slUserLabel->text();
    }
};

} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-58s %s\n",
                ok ? "[ OK ]" : "[FAIL]",
                name,
                detail.c_str());
    if (!ok) {
        ++g_failed;
    }
}

// Puts the panel on the manual page with the given family selected.
bool selectManualFamily(ConnectionPanel& panel, const char* family)
{
    if (auto* manualMode =
            panel.findChild<QAbstractButton*>(QStringLiteral("connectionManualModeButton"))) {
        manualMode->click();
    }
    auto* radioType =
        panel.findChild<QComboBox*>(QStringLiteral("connectionManualRadioType"));
    const int index = radioType ? radioType->findData(QString::fromLatin1(family)) : -1;
    if (radioType && index >= 0) {
        // Family hints normally start an OS keychain read for Icom. These rows
        // exercise the credential gate with explicitly staged fields instead.
        const QSignalBlocker blocker(radioType);
        radioType->setCurrentIndex(index);
        return true;
    }
    report("manual family selector exists", false);
    return false;
}

// Icom with no credentials staged — the state a first launch after a
// credential loss is in, and a bail that needs no network at all.
bool selectIcomManualFamily(ConnectionPanel& panel)
{
    if (!selectManualFamily(panel, ConnectionPanel::kFamilyIcom)) {
        return false;
    }
    if (auto* user =
            panel.findChild<QLineEdit*>(QStringLiteral("connectionManualIcomUser"))) {
        user->clear();
    }
    if (auto* pass =
            panel.findChild<QLineEdit*>(QStringLiteral("connectionManualIcomPassword"))) {
        pass->clear();
    }
    return true;
}

// A startup probe with no credentials must not fail silently: it is the only
// probe whose failure the operator cannot read off the manual page.
void checkStartupBailIsReportedUpward()
{
    ConnectionPanel panel;
    if (!selectIcomManualFamily(panel)) {
        return; // Never fall through to a network family if the fixture changes.
    }

    QSignalSpy spy(&panel, &ConnectionPanel::startupConnectUnavailable);
    panel.probeRadio(QStringLiteral("192.0.2.10"), /*restoreSavedFamily=*/true);

    report("startup probe with no credentials reports upward",
           spy.count() == 1,
           "emitted " + std::to_string(spy.count()) + " time(s)");

    const QString reason = spy.isEmpty() ? QString()
                                         : spy.at(0).at(0).toString();
    report("reported reason is non-empty for the operator",
           !reason.trimmed().isEmpty(),
           reason.toStdString());
}

// Feed the production result handler its timeout result directly. A negative
// assertion is about our state transition, not whether a datagram goes missing.
void checkHl2NoAnswerStartupBailIsReportedUpward()
{
    ConnectionPanel panel;
    QSignalSpy failures(&panel, &ConnectionPanel::startupConnectUnavailable);
    QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
    ConnectionPanelStartupTestAccess::arm(panel);
    ConnectionPanelStartupTestAccess::noAnswer(panel);
    report("startup HL2 no-answer reports upward once", failures.count() == 1);
    const QString reason = failures.isEmpty() ? QString() : failures.at(0).at(0).toString();
    report("injected HL2 timeout identifies the attempted address",
           reason.contains(QStringLiteral("192.0.2.10")), reason.toStdString());
    report("no-answer never dispatches a connection", connects.isEmpty());
    ConnectionPanelStartupTestAccess::noAnswer(panel);
    report("HL2 failure clears startup ownership", failures.count() == 1);
}

void checkProbeDispatchEndsStartupOwnership()
{
    for (bool routedOnly : {false, true}) {
        ConnectionPanel panel;
        QSignalSpy failures(&panel, &ConnectionPanel::startupConnectUnavailable);
        QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
        QSignalSpy routed(&panel, &ConnectionPanel::routedRadioFound);
        ConnectionPanelStartupTestAccess::arm(panel);
        ConnectionPanelStartupTestAccess::dispatch(panel, routedOnly);
        report(routedOnly ? "probe dispatch emits routed discovery" : "probe dispatch emits connect",
               connects.count() == (routedOnly ? 0 : 1)
                   && routed.count() == (routedOnly ? 1 : 0));
        ConnectionPanelStartupTestAccess::noAnswer(panel);
        report(routedOnly ? "routed dispatch clears startup ownership" : "connect dispatch clears startup ownership",
               failures.isEmpty());
    }
}

void checkOperatorRouteEditsEndStartupOwnership()
{
    ConnectionPanel panel;
    QSignalSpy failures(&panel, &ConnectionPanel::startupConnectUnavailable);
    auto* host = panel.findChild<QLineEdit*>(QStringLiteral("connectionManualIp"));
    auto* family = panel.findChild<QComboBox*>(QStringLiteral("connectionManualRadioType"));
    report("operator route controls exist", host && family);
    if (!host || !family) {
        return;
    }
    ConnectionPanelStartupTestAccess::arm(panel);
    // textEdited/activated are the user-only signals; startup's setText and
    // saved-family restoration must not cancel the startup probe themselves.
    emit host->textEdited(QStringLiteral("replacement-host"));
    ConnectionPanelStartupTestAccess::noAnswer(panel);
    report("operator host edit clears startup ownership", failures.isEmpty());
    ConnectionPanelStartupTestAccess::arm(panel);
    emit family->activated(0);
    ConnectionPanelStartupTestAccess::noAnswer(panel);
    report("operator family pick clears startup ownership", failures.isEmpty());
}

void checkExplicitChoiceRejectsLateStartupCompletion()
{
    ConnectionPanel panel;
    QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
    QSignalSpy routed(&panel, &ConnectionPanel::routedRadioFound);
    QSignalSpy choices(&panel, &ConnectionPanel::explicitConnectionRequested);
    ConnectionPanelStartupTestAccess::arm(panel);
    const quint64 stale = ConnectionPanelStartupTestAccess::generation(panel);
    auto* host = panel.findChild<QLineEdit*>(QStringLiteral("connectionManualIp"));
    emit host->textEdited(QStringLiteral("replacement-host"));
    ConnectionPanelStartupTestAccess::dispatch(panel, true, stale);
    ConnectionPanelStartupTestAccess::dispatch(panel, false, stale);
    report("manual choice claims startup intent once", choices.count() == 1);
    report("late startup completion cannot dispatch or save a radio", connects.isEmpty() && routed.isEmpty());
    ConnectionPanelStartupTestAccess::dispatch(panel, false, ConnectionPanelStartupTestAccess::generation(panel));
    report("the current explicit attempt can still dispatch", connects.count() == 1);
}

void checkStartupFailureRestoresSavedLocation()
{
    QJsonObject document = ConnectionWorkspace::load();
    QJsonArray locations = document.value("stations").toArray();
    QJsonObject home = locations.first().toObject();
    home["connections"] = QJsonArray{
        QJsonObject{{"id", "recovery-local"}, {"kind", "local"}, {"family", "hl2"}, {"serial", "saved-board"}, {"name", "Saved board"}},
        QJsonObject{{"id", "recovery-ip"}, {"kind", "manual"}, {"family", "hl2"}, {"serial", "saved-board"}, {"name", "Saved board"}, {"host", "192.0.2.10"}}};
    locations[0] = home;
    document["stations"] = locations;
    document["selectedStation"] = locations.last().toObject().value("id");
    ConnectionWorkspace::save(document);
    ConnectionPanel panel;
    panel.findChild<QLineEdit*>("connectionManualIp")->setText("192.0.2.10");
    ConnectionPanelStartupTestAccess::arm(panel);
    ConnectionPanelStartupTestAccess::noAnswer(panel);
    report("startup recovery restores the failed path's Location", panel.workspaceSnapshot().value("selectedStation") == home.value("id"));
    report("startup recovery retains the saved connection name", panel.findChild<QLineEdit*>("connectionManualName")->text() == "Saved board");
    auto* back = panel.findChild<QPushButton*>("connectionBackToStation");
    report("startup recovery names Back to Locations", back && back->text().contains("Back to Locations"));
    if (back) { back->click(); }
    report("Back to Locations selects the failed path within its radio", ConnectionPanelStartupTestAccess::atLocations(panel)
        && panel.findChild<QComboBox*>("connectionWorkspacePath")->currentData().toJsonObject().value("id").toString() == "recovery-ip");
}

// The interactive path already shows its reason in the dialog the operator is
// looking at. Reporting upward there would pop the dialog they already have
// open — and MainWindow would overwrite the specific message with a status line.
void checkInteractiveBailStaysSilent()
{
    ConnectionPanel panel;
    if (!selectIcomManualFamily(panel)) {
        return; // Never fall through to a network family if the fixture changes.
    }

    QSignalSpy spy(&panel, &ConnectionPanel::startupConnectUnavailable);
    panel.probeRadio(QStringLiteral("192.0.2.10"), /*restoreSavedFamily=*/false);

    report("interactive probe stays silent",
           spy.count() == 0,
           "emitted " + std::to_string(spy.count()) + " time(s)");
}

// The latch must not leak across attempts: one startup probe is one report,
// and a later interactive probe must not inherit the startup flag.
void checkLatchDoesNotLeakIntoInteractiveProbe()
{
    ConnectionPanel panel;
    if (!selectIcomManualFamily(panel)) {
        return; // Never fall through to a network family if the fixture changes.
    }

    QSignalSpy spy(&panel, &ConnectionPanel::startupConnectUnavailable);
    panel.probeRadio(QStringLiteral("192.0.2.10"), /*restoreSavedFamily=*/true);
    const int afterStartup = spy.count();

    panel.probeRadio(QStringLiteral("192.0.2.10"), /*restoreSavedFamily=*/false);

    report("startup latch clears after it reports",
           afterStartup == 1 && spy.count() == afterStartup,
           "startup=" + std::to_string(afterStartup)
               + " total=" + std::to_string(spy.count()));
}

// The real numeric-Icom probe stops at connectRequested: this standalone
// panel has no MainWindow/RadioModel recipient to create a radio transport.
// Explicit fields bypass the keychain and a numeric address bypasses DNS.
void checkIcomDispatchDoesNotLeakIntoLaterFailure()
{
    ConnectionPanel panel;
    if (!selectIcomManualFamily(panel)) {
        return;
    }
    auto* user = panel.findChild<QLineEdit*>(QStringLiteral("connectionManualIcomUser"));
    auto* pass = panel.findChild<QLineEdit*>(QStringLiteral("connectionManualIcomPassword"));
    report("Icom fixture fields exist", user && pass);
    if (!user || !pass) {
        return;
    }
    user->setText(QStringLiteral("fixture-user"));
    pass->setText(QStringLiteral("fixture-password"));
    QSignalSpy connects(&panel, &ConnectionPanel::connectRequested);
    QSignalSpy failures(&panel, &ConnectionPanel::startupConnectUnavailable);
    panel.probeRadio(QStringLiteral("192.0.2.10"), /*restoreSavedFamily=*/true);
    report("numeric Icom probe dispatches without a transport recipient", connects.count() == 1);
    panel.setConnected(false);
    user->clear();
    pass->clear();
    IcomSettings::setUsername(QString());
    IcomCredentials::clearSession();
    panel.probeRadio(QStringLiteral("192.0.2.10"));
    report("later Icom credential failure does not inherit startup", failures.isEmpty());
}

void checkIcomHostnameStartup()
{
    using Access = ConnectionPanelStartupTestAccess;
    QString target;
    Access::Reply reply;
    ConnectionPanel panel;
    if (!selectIcomManualFamily(panel)) { return; }
    Access::injectResolver(panel, target, reply);
    panel.findChild<QLineEdit*>("connectionManualIcomUser")->setText("fixture");
    panel.findChild<QLineEdit*>("connectionManualIcomPassword")->setText("fixture-password");
    IcomCredentials::clearSession();
    IcomSettings::setLastHost("ic-705.local");
    int requests = 0;
    RadioInfo selected;
    QObject::connect(&panel, &ConnectionPanel::connectRequested, &panel, [&](const RadioInfo& info) {
        ++requests;
        selected = info;
    });
    QHostInfo result;
    result.setAddresses({QHostAddress("2001:db8::1"), QHostAddress("192.0.2.50")});
    panel.probeRadio("IC-705.local");
    report("a mixed-case legacy Icom host keeps its credential binding", Access::legacyMatches(panel));
    report("the normalized lookup owns no unproven credential",
           reply && target == "ic-705.local" && !Access::pending(panel)
               && IcomCredentials::cachedSessionPassword().isEmpty());
    if (!reply) { return; }
    panel.cancelConnectionAttempt();
    reply(result);
    report("cancel rejects late DNS and clears the status message",
           requests == 0 && !Access::pending(panel) && !Access::resolving(panel));
    IcomSettings::setLastHost("other.local");
    panel.setConnected(true, "different-radio");
    report("another connection cannot commit the canceled hostname", IcomSettings::lastHost() == "other.local");
    panel.setConnected(false);

    reply = {};
    panel.probeRadio("IC-705.local.");
    report("a new attempt starts a fresh lookup", bool(reply));
    if (!reply) { return; }
    reply(result);
    report("dual-stack lookup dispatches IPv4 with a normalized name and serial",
           requests == 1 && selected.address == QHostAddress("192.0.2.50")
               && selected.serial == "icom:ic-705.local" && selected.connectHost() == "ic-705.local"
               && selected.isRouted && Access::pending(panel) && !Access::resolving(panel));
    panel.setConnected(true, "different-radio");
    report("a mismatched serial cannot commit a dispatched Icom password",
           IcomSettings::lastHost() == "other.local" && !Access::pending(panel));
    const QString route = selected.connectHost();
    if (route != "ic-705.local") { return; }

    Access::Reply startupReply;
    ConnectionPanel startup;
    if (!selectIcomManualFamily(startup)) { return; }
    Access::injectResolver(startup, target, startupReply);
    startup.findChild<QLineEdit*>("connectionManualIcomUser")->setText("fixture");
    startup.findChild<QLineEdit*>("connectionManualIcomPassword")->setText("fixture-password");
    QObject::connect(&startup, &ConnectionPanel::connectRequested, &startup, [&](const RadioInfo& info) {
        ++requests;
        selected = info;
    });
    startup.probeRadio(route, true);
    report("the retained route starts a new lookup at startup", startupReply && target == route);
    if (!startupReply) { return; }
    result.setAddresses({QHostAddress("192.0.2.99")});
    startupReply(result);
    report("startup follows a changed address and keeps the serial",
           requests == 2 && selected.serial == "icom:ic-705.local"
               && selected.address == QHostAddress("192.0.2.99"));
    startup.setConnected(false);
    QSignalSpy failures(&startup, &ConnectionPanel::startupConnectUnavailable);
    startupReply = {};
    startup.probeRadio(route, true);
    if (!startupReply) { report("IPv6-only lookup starts", false); return; }
    result.setAddresses({QHostAddress("2001:db8::1")});
    startupReply(result);
    report("IPv6-only startup fails without dispatch or staged credentials",
           failures.size() == 1 && requests == 2 && !Access::pending(startup));
    IcomCredentials::clearSession();
    IcomSettings::reset();
}

// Attaching an already-signed-in client must replace the sign-in hint with the
// account. The panel tells a hint from an account line by its own record of
// the tone, never by the label's stylesheet, which holds resolved theme colors.
void checkSignedInClientReplacesHint()
{
    ConnectionPanel panel;
    const QString before = ConnectionPanelSmartLinkTestAccess::accountLine(panel);
    SmartLinkAccountModel client;
    SmartLinkClientTestAccess::signIn(SmartLinkAccountModelTestAccess::client(client), QStringLiteral("TEST"));
    panel.setSmartLinkAccountModel(&client);
    const QString after = ConnectionPanelSmartLinkTestAccess::accountLine(panel);
    report("signed-in SmartLink client replaces the sign-in hint",
           after != before && after.contains(QStringLiteral("TEST")),
           after.toStdString());
    panel.setSmartLinkAccountModel(nullptr);
}

void checkSmartLinkStartup()
{
    auto& settings = AppSettings::instance();
    settings.setValue("LastConnectedRadioSerial", "fixture-remote");
    settings.setValue("RadioSwitcher", R"({"version":1,"lastSmartLinkSerial":"fixture-remote"})");
    WanRadioInfo saved;
    saved.serial = QStringLiteral("fixture-remote");
    WanRadioInfo other;
    other.serial = QStringLiteral("fixture-other");
    const auto run = [](const std::function<void(ConnectionPanel&, SmartLinkClient&)>& arrange) {
        ConnectionPanel panel;
        SmartLinkAccountModel account;
        SmartLinkClient& client = SmartLinkAccountModelTestAccess::client(account);
        QSignalSpy found(&panel, SIGNAL(startupSmartLinkRadioFound(WanRadioInfo)));
        QSignalSpy failures(&panel, &ConnectionPanel::startupConnectUnavailable);
        panel.setSmartLinkAccountModel(&account);
        arrange(panel, client);
        const bool waited = found.isEmpty() && failures.isEmpty();
        if (auto* window = panel.findChild<QTimer*>("startupLanWindow")) { window->start(0); }
        QTest::qWait(20);
        arrange(panel, client);
        QTest::qWait(20);
        const std::pair<int, int> counts(int(found.count()), int(failures.count()));
        panel.setSmartLinkAccountModel(nullptr);
        return waited ? counts : std::pair<int, int>(-1, -1);
    };
    const auto list = [](SmartLinkClient& client, const QList<WanRadioInfo>& radios) {
        SmartLinkClientTestAccess::signIn(client, QStringLiteral("TEST"));
        emit client.radioListReceived(radios);
    };
    report("the last SmartLink radio is offered once at startup",
           run([&](ConnectionPanel&, SmartLinkClient& client) { list(client, {other, saved}); }) == std::pair(1, 0));
    report("a list without the last SmartLink radio reports upward",
           run([&](ConnectionPanel&, SmartLinkClient& client) { list(client, {other}); }) == std::pair(0, 1));
    report("a missing SmartLink sign-in reports upward",
           run([](ConnectionPanel&, SmartLinkClient&) {}) == std::pair(0, 1));
    report("a radio on the LAN is left to LAN startup",
           run([&](ConnectionPanel& panel, SmartLinkClient& client) {
               RadioInfo local;
               local.serial = saved.serial;
               panel.onRadioDiscovered(local);
               list(client, {saved});
           }) == std::pair(0, 0));
    settings.setValue("RadioSwitcher", R"({"version":1})");
    report("a last radio used on the LAN is not offered through SmartLink",
           run([&](ConnectionPanel&, SmartLinkClient& client) { list(client, {saved}); }) == std::pair(0, 0));
    settings.remove("RadioSwitcher");
    settings.remove("LastConnectedRadioSerial");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("aether-startup-autoconnect-lockout-test"));
    if (!settingsProfile.isValid()) {
        return 1;
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    // A saved username would satisfy the credential gate this harness drives.
    IcomSettings::setUsername(QString());
    AppSettings::instance().setValue("ConnectByIpRadioFamily", "flex");
    std::printf("Startup auto-connect lockout harness\n\n");

    checkStartupBailIsReportedUpward();
    checkHl2NoAnswerStartupBailIsReportedUpward();
    checkProbeDispatchEndsStartupOwnership();
    checkOperatorRouteEditsEndStartupOwnership();
    checkExplicitChoiceRejectsLateStartupCompletion();
    checkInteractiveBailStaysSilent();
    checkLatchDoesNotLeakIntoInteractiveProbe();
    checkIcomDispatchDoesNotLeakIntoLaterFailure();
    checkSignedInClientReplacesHint();
    checkSmartLinkStartup();
    checkStartupFailureRestoresSavedLocation();
    checkIcomHostnameStartup();

    std::printf("\n%s\n", g_failed == 0 ? "All checks passed." : "FAILURES PRESENT.");
    return g_failed == 0 ? 0 : 1;
}
