#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/MqttClient.h"
#include "core/MqttSettings.h"
#include "gui/MqttApplet.h"

#include <qt6keychain/keychain.h>

#include <QApplication>
#include <QCoreApplication>
#include <QPushButton>
#include <QSignalSpy>

#include <QLabel>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

QPushButton* findEnableButton(MqttApplet& applet)
{
    for (QPushButton* button : applet.findChildren<QPushButton*>()) {
        if (button->text() == QLatin1String("Off") || button->text() == QLatin1String("On")) {
            return button;
        }
    }
    return nullptr;
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-mqtt-lazy-keychain-test"));
    if (!profile.isValid()) {
        return 1;
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();

    // 1. Fresh/disabled profile: constructing MqttApplet and restoring state
    //    must not touch the OS keychain.
    QKeychain::TestControl::reset();
    {
        MqttApplet applet;
        check(QKeychain::TestControl::readStartCount == 0,
              "constructing MqttApplet on a fresh profile started a keychain read");
        check(QKeychain::TestControl::writeStartCount == 0,
              "constructing MqttApplet on a fresh profile started a keychain write");

        applet.restoreConnectionState();
        check(QKeychain::TestControl::readStartCount == 0,
              "restoreConnectionState with MQTT disabled started a keychain read");

        // 2. Enabling MQTT lazily loads the password from keychain and connects
        //    once the read completes.
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            check(QKeychain::TestControl::readStartCount == 1,
                  "enabling MQTT did not start a lazy keychain read");
            check(QKeychain::TestControl::pendingRead != nullptr
                      && QKeychain::TestControl::pendingRead->key() == mqttKeychainKey(),
                  "lazy keychain read targeted wrong key");
            check(connectSpy.isEmpty(),
                  "MQTT connected before keychain read finished");

            // A duplicate restore while a read is already in flight must not
            // open a second keychain job.
            applet.restoreConnectionState();
            check(QKeychain::TestControl::readStartCount == 1,
                  "in-flight MQTT keychain read started a second job");

            QKeychain::TestControl::completeRead(QStringLiteral("broker-secret"));
            QCoreApplication::processEvents();
            check(connectSpy.count() == 1
                      && connectSpy.first().at(3).toString() == QStringLiteral("broker-secret"),
                  "MQTT did not connect with the loaded keychain password");
        }
    }

    // 3. Enabled-on-startup profile: constructor stays keychain-free, and
    //    restoreConnectionState() performs the single lazy read and connects.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(true);
    {
        MqttApplet applet;
        check(QKeychain::TestControl::readStartCount == 0,
              "constructor started a keychain read before restoreConnectionState");

        QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
        applet.restoreConnectionState();
        check(QKeychain::TestControl::readStartCount == 1,
              "restoreConnectionState with MQTT enabled did not read keychain");
        QKeychain::TestControl::completeRead(QStringLiteral("restored-secret"));
        QCoreApplication::processEvents();
        check(connectSpy.count() == 1
                  && connectSpy.first().at(3).toString() == QStringLiteral("restored-secret"),
              "restored MQTT session did not receive loaded keychain password");
    }

    // 4. Disabling MQTT while the lazy read is in flight cancels the pending
    //    connect even when the read eventually completes.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(false);
    {
        MqttApplet applet;
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing in cancel test");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            check(QKeychain::TestControl::readStartCount == 1,
                  "enable click did not start keychain read");
            enableBtn->click(); // turn back Off while read is in flight
            QKeychain::TestControl::completeRead(QStringLiteral("late-secret"));
            QCoreApplication::processEvents();
            check(connectSpy.isEmpty(),
                  "turning MQTT off during keychain load still emitted connectRequested");
        }
    }

    const MqttConnectionConfig originalConfig = loadMqttConnectionConfig();
    saveMqttConnectionConfig({QStringLiteral("station.example"), 1883,
                              QStringLiteral("test-user"), false, {}});
    saveMqttConnectionEnabled(false);
    {
        MqttClient client;
        MqttApplet applet;
        applet.setMqttClient(&client);
        applet.setCachedPassword(QStringLiteral("test-password"));
        auto* enable = findEnableButton(applet);
        auto* status = applet.findChild<QLabel*>(QStringLiteral("mqttConnectionStatus"));
        auto* warning = applet.findChild<QLabel*>(QStringLiteral("mqttAppletPlaintextWarning"));
        check(enable && status && warning, "MQTT reports broker status and security warning");
        if (enable && status && warning) {
            QObject::connect(&applet, &MqttApplet::connectRequested, &client, [&client] {
                emit client.connectionError(QStringLiteral("test broker error"));
            });
            enable->click();
            check(!warning->isHidden() && !warning->text().isEmpty()
                      && enable->accessibleDescription() == warning->text(),
                  "initiating remote plaintext with a password shows the applet warning");
            QCoreApplication::sendPostedEvents(&applet);
            check(status->text() == QStringLiteral("test broker error"),
                  "synchronous broker errors stay visible alongside the warning");
            enable->click();
            check(warning->isHidden() && enable->accessibleDescription().isEmpty(),
                  "turning MQTT off clears the applet warning");
        }
    }

    saveMqttConnectionConfig(originalConfig);

    // 5. A password cached from MQTT Settings skips the keychain read entirely.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(false);
    {
        MqttApplet applet;
        applet.setCachedPassword(QStringLiteral("typed-secret"));
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing in cached-password test");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            check(QKeychain::TestControl::readStartCount == 0,
                  "cached MQTT password still triggered a keychain read");
            check(connectSpy.count() == 1
                      && connectSpy.first().at(3).toString() == QStringLiteral("typed-secret"),
                  "cached MQTT password was not passed to connectRequested");
        }
    }

    if (g_failures == 0) {
        std::printf("mqtt_applet_lazy_keychain_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
