#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/MqttSettings.h"
#include "gui/MqttApplet.h"

#include <qt6keychain/keychain.h>

#include <QApplication>
#include <QCoreApplication>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>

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

bool showsStatus(MqttApplet& applet, const QString& text)
{
    for (QLabel* label : applet.findChildren<QLabel*>()) {
        if (label->text() == text) {
            return true;
        }
    }
    return false;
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

    // 6. A password saved in MQTT Settings while the lazy read is in flight
    //    wins over the older keychain value, now and on the next Off/On.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(false);
    {
        MqttApplet applet;
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing in superseded-read test");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            applet.setCachedPassword(QStringLiteral("typed"));
            QKeychain::TestControl::completeRead(QStringLiteral("stale"));
            QCoreApplication::processEvents();
            check(connectSpy.count() == 1
                      && connectSpy.first().at(3).toString() == QStringLiteral("typed"),
                  "a stale keychain read overwrote a password saved during the read");

            enableBtn->click(); // Off
            enableBtn->click(); // On again: reuses the cached password
            check(QKeychain::TestControl::readStartCount == 1,
                  "re-enabling MQTT after a superseded read started another keychain read");
            check(connectSpy.count() == 2
                      && connectSpy.last().at(3).toString() == QStringLiteral("typed"),
                  "re-enabling MQTT after a superseded read lost the saved password");
        }
    }

    // 7. A keychain read that fails (not "no password stored") never connects
    //    with an empty password. MQTT stays enabled in settings for the next
    //    launch, and Enable reads the keychain again.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(false);
    {
        MqttApplet applet;
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing in failed-read test");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            QKeychain::TestControl::failRead(QKeychain::AccessDenied, QStringLiteral("denied"));
            QCoreApplication::processEvents();
            check(connectSpy.isEmpty(), "a failed keychain read still connected MQTT");
            check(enableBtn->text() == QLatin1String("Off"),
                  "a failed keychain read left the MQTT button On");
            check(showsStatus(applet, QStringLiteral("Keychain unavailable: password not loaded")),
                  "a failed keychain read did not say the password was not loaded");
            check(mqttConnectionEnabled(),
                  "a failed keychain read cleared the saved MQTT enabled setting");

            enableBtn->click();
            check(QKeychain::TestControl::readStartCount == 2,
                  "Enable after a failed keychain read did not read the keychain again");
            QKeychain::TestControl::completeRead(QStringLiteral("retry-secret"));
            QCoreApplication::processEvents();
            check(connectSpy.count() == 1
                      && connectSpy.first().at(3).toString() == QStringLiteral("retry-secret"),
                  "Enable after a failed keychain read did not connect with the second read");
        }
    }

    // 8. A read superseded by a saved password still connects with that
    //    password when the read itself fails.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(false);
    {
        MqttApplet applet;
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing in superseded-failure test");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            applet.setCachedPassword(QStringLiteral("typed"));
            QKeychain::TestControl::failRead(QKeychain::AccessDenied, QStringLiteral("denied"));
            QCoreApplication::processEvents();
            check(connectSpy.count() == 1
                      && connectSpy.first().at(3).toString() == QStringLiteral("typed"),
                  "a failed superseded read did not connect with the saved password");
            check(enableBtn->text() == QLatin1String("On"),
                  "a failed superseded read turned the MQTT button Off");
        }
    }

    if (g_failures == 0) {
        std::printf("mqtt_applet_lazy_keychain_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
