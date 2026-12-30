#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/MqttClient.h"
#include "core/MqttSettings.h"
#include "gui/MqttApplet.h"
#include "gui/MqttSettingsDialog.h"

#include <qt6keychain/keychain.h>

#include <QEvent>
#include <QApplication>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>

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

void verifySessionPasswordSurvivesKeychainFailure()
{
    QKeychain::TestControl::reset();
    auto& settings = AppSettings::instance();
    const QString password = QStringLiteral("synthetic-imported-credential");
    settings.setSessionCredential(mqttKeychainKey(), password);
    saveMqttConnectionEnabled(true);
    MqttApplet applet;
    QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
    applet.restoreConnectionState();
    check(connectSpy.count() == 1 && connectSpy.first().at(3).toString() == password,
          "the imported session password is available to the broker connection");
    auto* pendingWrite = QKeychain::TestControl::pendingWrite;
    check(pendingWrite && !pendingWrite->insecureFallback(),
          "a keychain retry must forbid plaintext fallback");
    if (pendingWrite) {
        QKeychain::TestControl::pendingWrite = nullptr;
        pendingWrite->finish(QKeychain::NoBackendAvailable);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    check(settings.takeSessionCredential(mqttKeychainKey()) == password
              && !settings.contains(QStringLiteral("MqttPass")),
          "MQTT Settings can still obtain the imported password from the session vault");
    saveMqttConnectionEnabled(false);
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

// The fake's completion helpers dereference the pending job, so a change that
// starts no read fails its checks here instead of crashing the test.
void completePendingRead(const QString& value)
{
    if (QKeychain::TestControl::pendingRead != nullptr) {
        QKeychain::TestControl::completeRead(value);
    }
}

void failPendingRead(QKeychain::Error error)
{
    if (QKeychain::TestControl::pendingRead != nullptr) {
        QKeychain::TestControl::failRead(error, QStringLiteral("denied"));
    }
}

bool clickApply(MqttSettingsDialog& dialog)
{
    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    QPushButton* apply = buttons ? buttons->button(QDialogButtonBox::Apply) : nullptr;
    if (apply == nullptr) {
        return false;
    }
    apply->click();
    return true;
}

bool storedPasswordUntouched()
{
    return QKeychain::TestControl::writeStartCount == 0
        && QKeychain::TestControl::pendingDelete == nullptr;
}

bool wroteStoredPassword(const QString& password)
{
    return QKeychain::TestControl::writeStartCount == 1
        && QKeychain::TestControl::pendingWrite != nullptr
        && QKeychain::TestControl::pendingWrite->textData() == password;
}

// The fake job deletes itself only when it completes, so a write a case
// leaves pending leaks under LeakSanitizer.
void finishPendingWrite()
{
    QKeychain::WritePasswordJob* job = QKeychain::TestControl::pendingWrite;
    QKeychain::TestControl::pendingWrite = nullptr;
    if (job != nullptr) {
        job->finish();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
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
    verifySessionPasswordSurvivesKeychainFailure();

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

            completePendingRead(QStringLiteral("broker-secret"));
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
        completePendingRead(QStringLiteral("restored-secret"));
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
            completePendingRead(QStringLiteral("late-secret"));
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
            completePendingRead(QStringLiteral("stale"));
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

    // 7. With a User configured, a keychain read that fails (not "no password
    //    stored") never connects with an empty password. MQTT stays enabled in
    //    settings for the next launch, and Enable reads the keychain again.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(false);
    const MqttConnectionConfig defaultConfig = loadMqttConnectionConfig();
    {
        MqttConnectionConfig withUser = defaultConfig;
        withUser.username = QStringLiteral("operator");
        saveMqttConnectionConfig(withUser);
        MqttApplet applet;
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing in failed-read test");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            failPendingRead(QKeychain::AccessDenied);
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
            completePendingRead(QStringLiteral("retry-secret"));
            QCoreApplication::processEvents();
            check(connectSpy.count() == 1
                      && connectSpy.first().at(3).toString() == QStringLiteral("retry-secret"),
                  "Enable after a failed keychain read did not connect with the second read");
        }
    }
    saveMqttConnectionConfig(defaultConfig);

    // 7b. Without a User the password is never sent, so a failed keychain read
    //     still connects an unauthenticated broker, as before.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(true);
    {
        MqttApplet applet;
        QPushButton* enableBtn = findEnableButton(applet);
        QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
        applet.restoreConnectionState();
        check(QKeychain::TestControl::readStartCount == 1,
              "restoring MQTT without a User did not read the keychain");
        failPendingRead(QKeychain::NoBackendAvailable);
        QCoreApplication::processEvents();
        check(connectSpy.count() == 1 && connectSpy.first().at(2).toString().isEmpty(),
              "a failed keychain read kept MQTT without a User from connecting");
        check(enableBtn != nullptr && enableBtn->text() == QLatin1String("On"),
              "a failed keychain read turned MQTT without a User Off");
        check(!showsStatus(applet, QStringLiteral("Keychain unavailable: password not loaded")),
              "a failed keychain read said the password was not loaded for MQTT without a User");
        if (enableBtn) {
            enableBtn->click();
            MqttConnectionConfig withUser = defaultConfig;
            withUser.username = QStringLiteral("operator");
            saveMqttConnectionConfig(withUser);
            enableBtn->click();
            check(connectSpy.count() == 1 && QKeychain::TestControl::readStartCount == 2,
                  "a later authenticated connection must retry the failed anonymous read");
            if (QKeychain::TestControl::pendingRead) {
                completePendingRead(QStringLiteral("stored"));
                QCoreApplication::processEvents();
                check(connectSpy.count() == 2 && connectSpy.last().at(3).toString() == QStringLiteral("stored"),
                      "retry must use the recovered password");
            }
            saveMqttConnectionConfig(defaultConfig);
        }
    }
    saveMqttConnectionEnabled(false);

    // 8. With a User configured, a read superseded by a saved password still
    //    connects with that password when the read itself fails.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(false);
    {
        MqttConnectionConfig withUser = defaultConfig;
        withUser.username = QStringLiteral("operator");
        saveMqttConnectionConfig(withUser);
        MqttApplet applet;
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing in superseded-failure test");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            applet.setCachedPassword(QStringLiteral("typed"));
            failPendingRead(QKeychain::AccessDenied);
            QCoreApplication::processEvents();
            check(connectSpy.count() == 1
                      && connectSpy.first().at(3).toString() == QStringLiteral("typed"),
                  "a failed superseded read did not connect with the saved password");
            check(enableBtn->text() == QLatin1String("On"),
                  "a failed superseded read turned the MQTT button Off");
        }
    }
    saveMqttConnectionConfig(defaultConfig);

    // 9. MQTT Settings saved before its own keychain read lands leaves the
    //    stored password alone and hands the applet no password; once the
    //    read lands, Save writes the loaded password as before.
    QKeychain::TestControl::reset();
    {
        MqttSettingsDialog dialog;
        QSignalSpy passwordSpy(&dialog, &MqttSettingsDialog::passwordSaved);
        QSignalSpy savedSpy(&dialog, &MqttSettingsDialog::settingsSaved);
        auto* passEdit = dialog.findChild<QLineEdit*>(QStringLiteral("mqttPassword"));
        check(passEdit != nullptr, "MQTT Settings password field missing");
        check(QKeychain::TestControl::pendingRead != nullptr,
              "MQTT Settings did not read the stored password");
        check(clickApply(dialog), "MQTT Settings Apply button missing");
        check(storedPasswordUntouched(),
              "saving MQTT Settings before its keychain read landed changed the stored password");
        check(passwordSpy.isEmpty() && savedSpy.count() == 1,
              "saving MQTT Settings before its keychain read landed handed on a password");
        if (passEdit != nullptr && QKeychain::TestControl::pendingRead != nullptr) {
            completePendingRead(QStringLiteral("stored"));
            QCoreApplication::processEvents();
            check(passEdit->text() == QStringLiteral("stored"),
                  "the keychain read did not fill the MQTT Settings password field");
            clickApply(dialog);
            check(wroteStoredPassword(QStringLiteral("stored")) && passwordSpy.count() == 1
                      && passwordSpy.first().at(0).toString() == QStringLiteral("stored"),
                  "MQTT Settings did not save the password its keychain read loaded");
            finishPendingWrite();
            check(AppSettings::instance().takeSessionCredential(mqttKeychainKey()) == QStringLiteral("stored"),
                  "Apply must retain the current password for this session");
        }
    }

    // 10. A late keychain read never replaces a password the operator typed.
    QKeychain::TestControl::reset();
    {
        MqttSettingsDialog dialog;
        QSignalSpy passwordSpy(&dialog, &MqttSettingsDialog::passwordSaved);
        auto* passEdit = dialog.findChild<QLineEdit*>(QStringLiteral("mqttPassword"));
        check(passEdit != nullptr, "MQTT Settings password field missing in typed-password test");
        if (passEdit != nullptr && QKeychain::TestControl::pendingRead != nullptr) {
            QTest::keyClicks(passEdit, QStringLiteral("typed"));
            completePendingRead(QStringLiteral("stored"));
            QCoreApplication::processEvents();
            check(passEdit->text() == QStringLiteral("typed"),
                  "a late keychain read replaced the MQTT password the operator typed");
            clickApply(dialog);
            check(wroteStoredPassword(QStringLiteral("typed")) && passwordSpy.count() == 1
                      && passwordSpy.first().at(0).toString() == QStringLiteral("typed"),
                  "MQTT Settings did not save the password the operator typed");
            finishPendingWrite();
            check(AppSettings::instance().takeSessionCredential(mqttKeychainKey()) == QStringLiteral("typed"),
                  "Apply must retain the current password for this session");
        }
    }

    QKeychain::TestControl::reset();
    {
        MqttSettingsDialog dialog;
        auto* field = dialog.findChild<QLineEdit*>(QStringLiteral("mqttPassword"));
        if (field && QKeychain::TestControl::pendingRead) {
            field->setText(QStringLiteral("replacement"));
            completePendingRead(QStringLiteral("old"));
            QCoreApplication::processEvents();
            clickApply(dialog);
            check(wroteStoredPassword(QStringLiteral("replacement")),
                  "a late read replaced a password set without a key event");
            finishPendingWrite();
            check(AppSettings::instance().takeSessionCredential(mqttKeychainKey()) == QStringLiteral("replacement"),
                  "Apply must retain the current password for this session");
        } else {
            check(false, "expected a pending dialog read");
        }
    }

    QKeychain::TestControl::reset();
    {
        MqttSettingsDialog dialog;
        failPendingRead(QKeychain::EntryNotFound);
        QCoreApplication::processEvents();
        clickApply(dialog);
        check(storedPasswordUntouched(), "an untouched missing entry must not cause a delete");
    }

    // 11. After a failed keychain read the field says nothing about the
    //     stored password, so an untouched Save leaves it alone.
    QKeychain::TestControl::reset();
    {
        MqttSettingsDialog dialog;
        QSignalSpy passwordSpy(&dialog, &MqttSettingsDialog::passwordSaved);
        if (QKeychain::TestControl::pendingRead != nullptr) {
            failPendingRead(QKeychain::AccessDenied);
            QCoreApplication::processEvents();
        }
        check(clickApply(dialog), "MQTT Settings Apply button missing in failed-read test");
        check(storedPasswordUntouched() && passwordSpy.isEmpty(),
              "saving MQTT Settings after a failed keychain read changed the stored password");
    }

    // 12. The applet's read is in flight when MQTT Settings saves an untouched
    //     field with passwordSaved connected to the applet: MQTT connects with the
    //     stored password, and the keychain entry stays.
    QKeychain::TestControl::reset();
    saveMqttConnectionEnabled(false);
    {
        MqttApplet applet;
        QPushButton* enableBtn = findEnableButton(applet);
        check(enableBtn != nullptr, "MQTT Enable button missing in Settings-during-read test");
        if (enableBtn != nullptr) {
            QSignalSpy connectSpy(&applet, &MqttApplet::connectRequested);
            enableBtn->click();
            QKeychain::ReadPasswordJob* appletRead = QKeychain::TestControl::pendingRead;
            MqttSettingsDialog dialog;
            QObject::connect(&dialog, &MqttSettingsDialog::passwordSaved,
                             &applet, &MqttApplet::setCachedPassword);
            QKeychain::ReadPasswordJob* dialogRead = QKeychain::TestControl::pendingRead;
            check(appletRead != nullptr && dialogRead != nullptr && appletRead != dialogRead,
                  "the applet and MQTT Settings did not each read the keychain");
            check(clickApply(dialog), "MQTT Settings Apply button missing in Settings-during-read test");
            if (appletRead != nullptr) {
                appletRead->completeRead(QStringLiteral("real"));
                QCoreApplication::processEvents();
            }
            check(connectSpy.count() == 1
                      && connectSpy.first().at(3).toString() == QStringLiteral("real"),
                  "an untouched MQTT Settings save during the applet's read lost the stored password");
            check(storedPasswordUntouched(),
                  "an untouched MQTT Settings save during the applet's read changed the stored password");
            if (dialogRead != nullptr && dialogRead != appletRead) {
                dialogRead->completeRead(QStringLiteral("real"));
                QCoreApplication::processEvents();
            }
        }
    }

    if (g_failures == 0) {
        std::printf("mqtt_applet_lazy_keychain_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
