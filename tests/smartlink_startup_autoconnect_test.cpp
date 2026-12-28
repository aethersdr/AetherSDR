#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/SmartLinkClient.h"
#include "gui/ConnectionPanel.h"
#include "gui/MainWindow.h"
#include "models/RadioModel.h"

#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QLabel>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace AetherSDR {

struct SmartLinkAccountModelTestAccess {
    static SmartLinkClient& client(SmartLinkAccountModel& model) { return *model.m_client; }
};

struct SmartLinkClientTestAccess {
    static void signIn(SmartLinkClient& client) { client.m_authenticated = true; }
};

class RecordingBackend final : public IRadioBackend {
public:
    QList<RadioConnectRequest> requests;
    bool up{false};

    RadioCapabilities capabilities() const override { return FlexBackend().capabilities(); }
    bool isConnected() const override { return up; }
    void connectRadio(const RadioConnectRequest& request) override { requests.append(request); }
    void disconnectRadio() override { up = false; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

}

using namespace AetherSDR;

namespace {

const QString kSerial = QStringLiteral("0000-1111-2222-3333");
const QString kOtherSerial = QStringLiteral("0000-1111-2222-4444");
int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) { ++failures; }
}

void settle(int milliseconds)
{
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}

struct Launch {
    MainWindow window;
    ConnectionPanel* panel{nullptr};
    RecordingBackend* backend{nullptr};

    Launch()
    {
        panel = window.findChild<ConnectionPanel*>();
        auto owned = std::make_unique<RecordingBackend>();
        backend = owned.get();
        window.radioModel().setBackendForTest(std::move(owned), QStringLiteral("flex"));
    }
    SmartLinkClient& client() { return SmartLinkAccountModelTestAccess::client(window.radioModel().smartLinkAccounts()); }
    void list(const QList<WanRadioInfo>& radios)
    {
        SmartLinkClientTestAccess::signIn(client());
        emit client().radioListReceived(radios);
    }
    void setLink(bool up)
    {
        backend->up = up;
        emit window.radioModel().connectionStateChanged(up);
        settle(50);
    }
    void expire(const char* name)
    {
        if (auto* timer = panel->findChild<QTimer*>(QLatin1String(name))) { timer->start(0); }
        settle(700);
    }
    bool chooserSays(const QString& text) const
    {
        if (!panel->isVisible()) { return false; }
        for (const QLabel* label : panel->findChildren<QLabel*>()) {
            if (label->text().contains(text)) { return true; }
        }
        return false;
    }
};

WanRadioInfo remoteRadio(const QString& serial)
{
    WanRadioInfo radio;
    radio.serial = serial;
    radio.model = QStringLiteral("FLEX-6600");
    radio.nickname = QStringLiteral("Remote");
    radio.status = QStringLiteral("Available");
    radio.publicIp = QStringLiteral("192.0.2.10");
    radio.publicTlsPort = 4994;
    radio.publicUdpPort = 4993;
    radio.licensedClients = 2;
    return radio;
}

RadioInfo localRadio(const QString& serial)
{
    RadioInfo radio;
    radio.family = QStringLiteral("flex");
    radio.serial = serial;
    radio.model = QStringLiteral("FLEX-6600");
    radio.address = QHostAddress(QStringLiteral("192.0.2.20"));
    radio.port = 4992;
    return radio;
}

void connectThroughSmartLink(Launch& launch)
{
    launch.list({remoteRadio(kSerial)});
    QMetaObject::invokeMethod(launch.panel, "onWanConnectClicked");
    settle(50);
    check(launch.backend->requests.size() == 1 && launch.backend->requests.first().remote.has_value(),
          "choosing the remote radio connects through SmartLink");
    launch.setLink(true);
}

QString savedSerial()
{
    return AppSettings::instance().value(QStringLiteral("LastConnectedRadioSerial")).toString();
}

int runScenario(const QString& scenario)
{
    auto& settings = AppSettings::instance();
    settings.load();
    if (scenario == QLatin1String("preference-off")) {
        settings.setValue("AutoConnectToLastRadio", "False");
    } else if (scenario == QLatin1String("lan-session")) {
        settings.setValue("LastConnectedRadioSerial", kOtherSerial);
        settings.setValue("LastRoutedRadioIp", "192.0.2.30");
        settings.setValue("AutoConnectToLastRadio", "False");
    } else if (scenario == QLatin1String("lan-relaunch")) {
        settings.setValue("AutoConnectToLastRadio", "True");
    }

    auto* launch = new Launch;
    check(launch->panel != nullptr, "the window has a connection panel");
    if (!launch->panel) { return 1; }
    auto& requests = launch->backend->requests;

    if (scenario == QLatin1String("session")) {
        connectThroughSmartLink(*launch);
        check(savedSerial() == kSerial, "a SmartLink session is saved as the last radio");
    } else if (scenario == QLatin1String("lan-session")) {
        connectThroughSmartLink(*launch);
        check(savedSerial() == kSerial, "a SmartLink session replaces the earlier last radio");
        check(!settings.contains("LastRoutedRadioIp"), "a SmartLink session clears the earlier routed address");
        launch->setLink(false);
        launch->panel->onRadioDiscovered(localRadio(kOtherSerial));
        QMetaObject::invokeMethod(launch->panel, "onLocalConnectClicked");
        settle(50);
        launch->setLink(true);
        check(savedSerial() == kOtherSerial, "a LAN session replaces the SmartLink radio");
    } else if (scenario == QLatin1String("lan-relaunch")) {
        launch->list({remoteRadio(kOtherSerial)});
        launch->expire("startupLanWindow");
        check(requests.isEmpty(), "a radio last used on the LAN is not opened through SmartLink");
    } else if (scenario == QLatin1String("deliberate-disconnect")) {
        connectThroughSmartLink(*launch);
        emit launch->panel->disconnectRequested();
        settle(50);
        check(savedSerial().isEmpty(), "a deliberate disconnect forgets the SmartLink radio");
    } else if (scenario == QLatin1String("relaunch")) {
        launch->list({remoteRadio(kOtherSerial), remoteRadio(kSerial)});
        check(requests.isEmpty(), "SmartLink waits for LAN discovery");
        launch->expire("startupLanWindow");
        check(requests.size() == 1 && requests.first().serial == kSerial && requests.first().remote.has_value(),
              "startup connects to the last radio through SmartLink");
        check(!launch->panel->isVisible(), "the chooser stays closed while startup connects");
        launch->setLink(true);
        launch->setLink(false);
        launch->list({remoteRadio(kSerial)});
        settle(50);
        check(requests.size() == 1, "a later radio list does not start another connection");
    } else if (scenario == QLatin1String("lan-wins")) {
        launch->panel->onRadioDiscovered(localRadio(kSerial));
        launch->list({remoteRadio(kSerial)});
        launch->expire("startupLanWindow");
        check(requests.isEmpty(), "a radio on the LAN is not opened through SmartLink");
        emit launch->panel->remoteEngineRestored(localRadio(kSerial));
        settle(50);
        check(requests.size() == 1 && !requests.first().remote.has_value(), "the LAN connection is used instead");
    } else if (scenario == QLatin1String("preference-off")) {
        launch->list({remoteRadio(kSerial)});
        launch->expire("startupLanWindow");
        check(requests.isEmpty(), "the startup preference is honoured");
    } else if (scenario == QLatin1String("operator-choice")) {
        launch->list({remoteRadio(kSerial)});
        QMetaObject::invokeMethod(launch->panel, "onWanConnectClicked");
        launch->expire("startupLanWindow");
        check(requests.size() == 1, "an operator's own choice replaces the startup connection");
    } else if (scenario == QLatin1String("in-use")) {
        WanRadioInfo busy = remoteRadio(kSerial);
        busy.licensedClients = 1;
        busy.guiClientHandles = QStringLiteral("0x1234");
        busy.guiClientPrograms = QStringLiteral("SmartSDR");
        busy.guiClientStations = QStringLiteral("Shack");
        launch->list({busy});
        bool prompted = false;
        QTimer reject;
        QObject::connect(&reject, &QTimer::timeout, &reject, [&prompted] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                prompted = true;
                dialog->reject();
            }
        });
        reject.start(20);
        launch->expire("startupLanWindow");
        check(prompted, "a radio in use prompts before anyone is disconnected");
        check(requests.isEmpty(), "declining the prompt connects nothing");
        check(launch->chooserSays(QStringLiteral("Connection canceled")), "declining the prompt opens the chooser");
    } else if (scenario == QLatin1String("not-signed-in")) {
        launch->expire("startupLanWindow");
        check(requests.isEmpty() && launch->chooserSays(QStringLiteral("Sign in to SmartLink")),
              "no stored sign-in opens the chooser with a reason");
    } else if (scenario == QLatin1String("sign-in-failed")) {
        emit launch->client().authFailed(QStringLiteral("fixture refusal"));
        launch->expire("startupLanWindow");
        check(requests.isEmpty() && launch->chooserSays(QStringLiteral("SmartLink sign-in failed: fixture refusal")),
              "a failed sign-in opens the chooser with a reason");
    } else if (scenario == QLatin1String("not-listed")) {
        launch->list({remoteRadio(kOtherSerial)});
        launch->expire("startupLanWindow");
        check(requests.isEmpty() && launch->chooserSays(QStringLiteral("offline or unavailable")),
              "a list without the radio opens the chooser with a reason");
    } else if (scenario == QLatin1String("no-list")) {
        launch->expire("startupSmartLinkDeadline");
        launch->expire("startupLanWindow");
        check(requests.isEmpty() && launch->chooserSays(QStringLiteral("did not return your radio list")),
              "no radio list opens the chooser with a reason");
    } else {
        check(false, "known scenario");
    }
    settings.save();
    return failures == 0 ? 0 : 1;
}

int runAll(const QString& program)
{
    std::vector<std::unique_ptr<QTemporaryDir>> stores;
    const auto start = [&](const QStringList& steps, const QString& from) {
        stores.push_back(std::make_unique<QTemporaryDir>());
        const QString store = stores.back()->path() + QStringLiteral("/AetherSDR");
        QDir().mkpath(store);
        for (const QFileInfo& file : QDir(from).entryInfoList(QDir::Files)) {
            QFile::copy(file.filePath(), store + '/' + file.fileName());
        }
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("SMARTLINK_TEST_STORE"), store);
        for (const QString& step : steps) {
            QProcess child;
            child.setProcessEnvironment(environment);
            child.setProcessChannelMode(QProcess::ForwardedChannels);
            std::printf("--- %s\n", qPrintable(step));
            child.start(program, {step});
            if (!child.waitForFinished(60000) || child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0) {
                child.kill();
                child.waitForFinished();
                ++failures;
            }
        }
        return store;
    };
    const QString session = start({QStringLiteral("session")}, QStringLiteral(":/none"));
    for (const char* scenario : {"relaunch", "lan-wins", "preference-off", "operator-choice", "in-use",
                                 "not-signed-in", "sign-in-failed", "not-listed", "no-list"}) {
        start({QString::fromLatin1(scenario)}, session);
    }
    start({QStringLiteral("deliberate-disconnect")}, QStringLiteral(":/none"));
    start({QStringLiteral("lan-session"), QStringLiteral("lan-relaunch")}, QStringLiteral(":/none"));
    std::printf(failures == 0 ? "PASSED\n" : "FAILED (%d scenarios)\n", failures);
    return failures == 0 ? 0 : 1;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    TestSettingsProfile profile(QStringLiteral("smartlink-startup-autoconnect"));
    if (!profile.isValid()) { return 1; }
    if (argc < 2) {
        QCoreApplication app(argc, argv);
        return runAll(QCoreApplication::applicationFilePath());
    }
    qputenv("AETHER_SETTINGS_DIR", qgetenv("SMARTLINK_TEST_STORE"));
    QApplication app(argc, argv);
    const int result = runScenario(QString::fromLocal8Bit(argv[1]));
    std::fflush(stdout);
    std::quick_exit(result);
}
