#include "TestSettingsProfile.h"
#include "AutomationSensitiveLineEdit.h"
#include "core/TgxlConnection.h"
#include "core/PgxlConnection.h"
#include "core/VkampConnection.h"
#include "core/AcomConnection.h"
#include "core/SpeConnection.h"
#include "core/LpMeterConnection.h"
#include "core/Kpa500Connection.h"
#include "core/AppSettings.h"
#include "core/PeripheralSettings.h"
#include "core/ThemeManager.h"
#include "gui/PeripheralConnectionSource.h"
#include "gui/RadioSetupDialog.h"
#include "gui/AntennaGeniusApplet.h"
#include "gui/ShackSwitchApplet.h"
#include "gui/PeripheralAuthStore.h"
#include "core/PeripheralRemovalGuard.h"
#include "gui/PeripheralAuthConnectFlow.h"
#include "models/AntennaGeniusModel.h"
#include "models/RadioModel.h"
#include "core/backends/TunerDelta.h"
#include "core/backends/AmpDelta.h"
#include "PeripheralAuthStoreFake.h"

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QPointer>
#include <QByteArray>
#include <QComboBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QHash>
#include <QScrollArea>
#include <QScrollBar>
#include <QLineEdit>
#include <QListWidget>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QMenu>
#include <QMetaObject>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStringList>
#include <QTimer>
#include <QTreeWidget>
#include <cstdio>
#include <cstring>
#include <utility>
#include <memory>

namespace AetherSDR {
struct PeripheralConnectionTestAccess {
    template<typename Connection>
    static void injectConnect(Connection& connection, int& calls)
    {
        connection.m_connectTransport = [&calls](const QString&, quint16) { ++calls; };
    }
};
struct AntennaGeniusModelTestAccess {
    static void markConnected(AntennaGeniusModel& model)
    {
        model.m_connected = true;
    }
    static void setAuthWriter(AntennaGeniusModel& model)
    {
        model.m_authCommandWriter = [](const QByteArray&) {};
    }
    static void setPortAntennaStatus(AntennaGeniusModel& model, int rxAntenna, int txAntenna,
                                     int band = 5)
    {
        const quint16 bandMask = quint16(1U << 5);
        model.m_antennas = {
            {1, QStringLiteral("Beam"), bandMask, bandMask, 0},
            {2, QStringLiteral("Vertical"), bandMask, bandMask, 0},
        };
        model.m_bands = {{5, QStringLiteral("40m"), 7.0, 7.3},
                         {6, QStringLiteral("20m"), 14.0, 14.35}};
        model.m_portA = {1, true, QStringLiteral("MANUAL"), band,
                         rxAntenna, txAntenna, false, false};
        emit model.portStatusChanged(1);
    }
    static void prepareSelectionMode(AntennaGeniusModel& model, QStringList& commands)
    {
        const quint16 bandMask = quint16(1U << 5);
        model.m_commandWriter = [&commands](const QByteArray& bytes) {
            commands.append(QString::fromUtf8(bytes));
        };
        model.m_connected = true;
        model.m_device.name = QStringLiteral("Antenna Genius");
        model.m_device.radioPorts = 2;
        model.m_antennas = {
            {1, QStringLiteral("Current"), bandMask, bandMask, 0},
            {2, QStringLiteral("Both"), bandMask, bandMask, 0},
            {3, QStringLiteral("Receive-only"), 0, bandMask, 0},
        };
        model.m_bands = {{5, QStringLiteral("40m"), 7.0, 7.3}};
        model.m_portA = {1, true, QStringLiteral("MANUAL"), 5, 1, 1, false, false};
        model.m_portB = {2, true, QStringLiteral("MANUAL"), 5, 0, 0, false, false};
    }
    static void setAntennas(AntennaGeniusModel& model, const QList<AgAntennaInfo>& antennas)
    {
        model.m_antennas = antennas;
        emit model.antennasChanged();
    }
    static void setPortAReportsNoBand(AntennaGeniusModel& model, int radioBand)
    {
        model.m_portA.band = 0;
        model.m_lastRadioBand = radioBand;
    }
    static void discover(AntennaGeniusModel& model, const AgDeviceInfo& info)
    {
        model.m_discoveredDevices.append(info);
        emit model.deviceDiscovered(info);
    }
    static void setConnectTransport(AntennaGeniusModel& model,
                                    std::function<void(const QString&, quint16)> transport)
    {
        model.m_connectTransport = std::move(transport);
    }
    static void processStatus(AntennaGeniusModel& model, const QString& status)
    {
        model.processStatus(status);
    }
    static void setDeviceName(AntennaGeniusModel& model, const QString& name)
    {
        model.m_device.name = name;
    }
};
}

using namespace AetherSDR;
using Attention = PeripheralDeviceStatus::Attention;

namespace {
// Presentation refreshes on the signals that change it. Tests poke it with a
// real one: the radio model's connection-state change.
void pokeRefresh(RadioModel& model)
{
    emit model.connectionStateChanged(model.isConnected());
}

// Remove stores no suppression of its own: no device is left switched off.
bool storesDismissal()
{
    return AppSettings::instance().value(QStringLiteral("Peripherals")).toString()
        .contains(QStringLiteral("\"AutoConnect\":\"False\""));
}

bool checkDiscoveredAuthRecovery(bool savedEmptyList, bool blockedBeforeOpening)
{
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    if (savedEmptyList) {
        PeripheralSettings::setVisibleDeviceIds({});
    }
    RadioModel model;
    TunerDelta tuner;
    tuner.ip = QStringLiteral("192.0.2.30");
    model.tunerModel().applyChanges(tuner);
    AmpDelta amplifier;
    amplifier.ip = QStringLiteral("192.0.2.31");
    amplifier.detectedModel = QStringLiteral("PowerGeniusXL");
    amplifier.handle = QStringLiteral("1");
    model.amplifier().applyChanges(amplifier);
    TgxlConnection tgxl;
    PgxlConnection pgxl;
    AntennaGeniusModel ag;
    QObject::connect(&tgxl, &TgxlConnection::authCodeRequired, &tgxl, [&tgxl](quint64 attempt) {
        tgxl.setAuthCodeForAttempt(attempt, {}, false);
    });
    QObject::connect(&pgxl, &PgxlConnection::authCodeRequired, &pgxl, [&pgxl](quint64 attempt) {
        pgxl.setAuthCodeForAttempt(attempt, {});
    });
    auto blockDevices = [&]() {
        // Inject the production handshake without opening a socket or vault.
        return QMetaObject::invokeMethod(&tgxl, "beginAttemptAt", Qt::DirectConnection,
                   Q_ARG(QString, QStringLiteral("192.0.2.30")), Q_ARG(quint16, 9010))
            && QMetaObject::invokeMethod(&tgxl, "processLine", Qt::DirectConnection,
                   Q_ARG(QString, QStringLiteral("V1.2.17 AUTH")))
            && QMetaObject::invokeMethod(&pgxl, "beginAttemptAt", Qt::DirectConnection,
                   Q_ARG(QString, QStringLiteral("192.0.2.31")), Q_ARG(quint16, 9008))
            && QMetaObject::invokeMethod(&pgxl, "processLine", Qt::DirectConnection,
                   Q_ARG(QString, QStringLiteral("V3.9.1 AUTH")))
            && tgxl.isAuthBlocked() && pgxl.isAuthBlocked();
    };
    if (blockedBeforeOpening && !blockDevices()) {
        return false;
    }
    RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl, &ag);
    dialog.selectTab(QStringLiteral("Peripherals"));
    auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
    if (!list) {
        return false;
    }
    if (!blockedBeforeOpening && (list->count() != 0 || !blockDevices())) {
        return false;
    }
    pokeRefresh(model);
    if (list->count() != 2 || list->currentRow() < 0) {
        return false;
    }
    for (int row = 0; row < 2; ++row) {
        const QString id = row == 0 ? QStringLiteral("tgxl") : QStringLiteral("pgxl");
        list->setCurrentRow(row);
        auto* ip = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_%1").arg(id));
        auto* port = dialog.findChild<QSpinBox*>(QStringLiteral("peripheralPort_%1").arg(id));
        auto* button = dialog.findChild<QPushButton*>(QStringLiteral("peripheralConnect_%1").arg(id));
        auto* clear = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAuth_%1_6").arg(id));
        auto* details = dialog.findChild<QStackedWidget*>(QStringLiteral("peripheralDetailStack"));
        if (!ip || !port || !button || !clear || !details
            || ip->text() != (row == 0 ? QStringLiteral("192.0.2.30") : QStringLiteral("192.0.2.31"))
            || port->value() != (row == 0 ? 9010 : 9008)
            || !list->item(row)->text().contains(QStringLiteral("Needs attention"))
            || list->item(row)->data(Qt::AccessibleDescriptionRole).toString().isEmpty()
            || details->currentWidget()->objectName() != QStringLiteral("peripheralDetail_%1").arg(id)
            || !button->isEnabled() || button->text() != QStringLiteral("Connect")) {
            return false;
        }
        // Invalid input exercises the real button/persistence path without
        // opening a socket; retrying the discovered endpoint must stay automatic.
        auto* code = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAuth_%1_4").arg(id));
        if (!code) {
            return false;
        }
        code->setText(QStringLiteral("invalid code"));
        button->click();
        const QString ipKey = row == 0 ? QStringLiteral("TGXL_ManualIp") : QStringLiteral("PGXL_ManualIp");
        const QString portKey = row == 0 ? QStringLiteral("TGXL_ManualPort") : QStringLiteral("PGXL_ManualPort");
        if (AppSettings::instance().contains(ipKey) || AppSettings::instance().contains(portKey)) {
            return false;
        }
        bool attempted = false;
        connectPeripheralTarget(ip, ipKey, portKey, static_cast<quint16>(port->value()),
            [&](const QString& host, quint16 targetPort) {
                attempted = host == ip->text() && targetPort == port->value();
            });
        if (!attempted || AppSettings::instance().contains(ipKey)) {
            return false;
        }
        // Editing just the port is manual intent and must still persist.
        connectPeripheralTarget(ip, ipKey, portKey, static_cast<quint16>(port->value() + 1),
            [](const QString&, quint16) {});
        if (AppSettings::instance().value(ipKey).toString() != ip->text()
            || AppSettings::instance().value(portKey).toInt() != port->value() + 1) {
            return false;
        }
        AppSettings::instance().remove(ipKey);
        AppSettings::instance().remove(portKey);
        clear->click();
        QCoreApplication::processEvents();
    }
    const auto ids = PeripheralSettings::visibleDeviceIds();
    const bool recoveryOk = !tgxl.isAuthBlocked() && !pgxl.isAuthBlocked()
        && ids.has_value() == savedEmptyList && (!ids || ids->isEmpty())
        && !AppSettings::instance().contains(QStringLiteral("TGXL_ManualIp"))
        && !AppSettings::instance().contains(QStringLiteral("PGXL_ManualIp"));
    if (!recoveryOk) {
        return false;
    }
    auto* add = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAddButton"));
    auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
    if (!add || !add->menu() || !remove) {
        return false;
    }
    // An unrelated Add/Remove must not persist either temporary recovery row.
    for (QAction* action : add->menu()->actions()) {
        if (action->data().toString() == QStringLiteral("ag")) {
            action->trigger();
        }
    }
    if (PeripheralSettings::visibleDeviceIds().value_or(QStringList{}) != QStringList{QStringLiteral("ag")}) {
        return false;
    }
    remove->click();
    QCoreApplication::processEvents();
    if (!PeripheralSettings::visibleDeviceIds().value_or(QStringList{}).isEmpty()) {
        return false;
    }
    // Explicit Add can promote a recovery row without duplicating it.
    for (QAction* action : add->menu()->actions()) {
        if (action->data().toString() == QStringLiteral("tgxl")) {
            if (!action->isEnabled()) {
                return false;
            }
            action->trigger();
        }
    }
    return list->count() == 2
        && PeripheralSettings::visibleDeviceIds().value_or(QStringList{}) == QStringList{QStringLiteral("tgxl")};
}

// Remove clears the row and its configuration and stores no suppression of its
// own; discovery that reports the device again brings the recovery row back.
// The recovery row shows the endpoint that refused the code, even when the field
// already holds the radio-reported address.
bool checkRecoveryShowsRefusingEndpoint()
{
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    RadioModel model;
    TunerDelta tuner;
    tuner.ip = QStringLiteral("192.0.2.40");
    model.tunerModel().applyChanges(tuner);
    TgxlConnection tgxl;
    PgxlConnection pgxl;
    AntennaGeniusModel ag;
    QObject::connect(&tgxl, &TgxlConnection::authCodeRequired, &tgxl, [&tgxl](quint64 attempt) {
        tgxl.setAuthCodeForAttempt(attempt, {}, false);
    });
    RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl, &ag);
    dialog.selectTab(QStringLiteral("Peripherals"));
    auto* ip = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_tgxl"));
    if (!ip || !QMetaObject::invokeMethod(&tgxl, "beginAttemptAt", Qt::DirectConnection,
                   Q_ARG(QString, QStringLiteral("192.0.2.41")), Q_ARG(quint16, 9010))
        || !QMetaObject::invokeMethod(&tgxl, "processLine", Qt::DirectConnection,
                   Q_ARG(QString, QStringLiteral("V1.2.17 AUTH")))
        || !tgxl.isAuthBlocked()) {
        return false;
    }
    pokeRefresh(model);
    const bool shown = ip->text() == QStringLiteral("192.0.2.41");
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    if (!shown) {
        std::fprintf(stderr, "Recovery row showed %s, not the refusing endpoint\n",
                     qPrintable(ip->text()));
    }
    return shown;
}

bool checkRemovedDiscovery()
{
    for (const QString& id : {QStringLiteral("tgxl"), QStringLiteral("pgxl")}) {
        AppSettings::instance().remove(QStringLiteral("Peripherals"));
        PeripheralSettings::setVisibleDeviceIds({id});
        RadioModel model;
        TgxlConnection tgxl;
        PgxlConnection pgxl;
        RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl);
        dialog.selectTab(QStringLiteral("Peripherals"));
        auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
        auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        auto* add = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAddButton"));
        if (!remove || !list || !add) {
            return false;
        }
        const QString host = QStringLiteral("192.0.2.55");
        const auto device = id == QStringLiteral("tgxl")
            ? PeripheralAuthStore::Device::Tgxl : PeripheralAuthStore::Device::Pgxl;
        const quint16 port = id == QStringLiteral("tgxl") ? 9010 : 9008;
        const QString endpoint = PeripheralAuthStore::configuredEndpoint(host, port);
        AppSettings::instance().setValue(
            id == QStringLiteral("tgxl") ? "TGXL_ManualIp" : "PGXL_ManualIp", host);
        PeripheralAuthStore::save(device, endpoint, QStringLiteral("saved-code"), &dialog);
        QCoreApplication::processEvents();
        FakePeripheralAuthStore::setNextClearResult(false);
        remove->click();
        QCoreApplication::processEvents();
        if (list->count() != 1) {
            return false;
        }
        remove->click();
        QCoreApplication::processEvents();
        if (list->count() != 0 || !PeripheralSettings::autoConnect(id) || storesDismissal()) {
            return false;
        }
        // A blocked device the radio reports again brings its recovery row back.
        QObject* connection = id == QStringLiteral("tgxl")
            ? static_cast<QObject*>(&tgxl) : static_cast<QObject*>(&pgxl);
        if (!QMetaObject::invokeMethod(connection, "beginAttemptAt", Qt::DirectConnection,
                Q_ARG(QString, host), Q_ARG(quint16, port))
            || !QMetaObject::invokeMethod(connection, "processLine", Qt::DirectConnection,
                Q_ARG(QString, QStringLiteral("V1.2.17 AUTH")))
            || !QMetaObject::invokeMethod(connection, "onAuthTimeout", Qt::DirectConnection)
            || !QMetaObject::invokeMethod(connection, "onAuthTimeout", Qt::DirectConnection)
            || !QMetaObject::invokeMethod(connection, "onAuthTimeout", Qt::DirectConnection)) {
            return false;
        }
        pokeRefresh(model);
        RadioSetupDialog reopened(&model, nullptr, &tgxl, &pgxl);
        reopened.selectTab(QStringLiteral("Peripherals"));
        auto* reopenedList = reopened.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        if (list->count() != 1 || !reopenedList || reopenedList->count() != 1
            || !PeripheralSettings::autoConnect(id)) {
            return false;
        }
    }
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    return true;
}

// Exercise the real Remove/close handlers with a held vault completion. No
// socket, firmware peer, or OS credential store is used.
bool checkPendingRemoval()
{
    for (const QString& id : {QStringLiteral("tgxl"), QStringLiteral("pgxl"), QStringLiteral("ag")}) {
        for (bool deletionSucceeds : {false, true}) {
            AppSettings& settings = AppSettings::instance();
            settings.remove("Peripherals");
            PeripheralSettings::setVisibleDeviceIds({id});
            const QString ipKey = id == "ag" ? "AG_ManualIp"
                : id == "tgxl" ? "TGXL_ManualIp" : "PGXL_ManualIp";
            const QString host = QStringLiteral("192.0.2.75");
            const quint16 port = id == "tgxl" ? 9010 : id == "pgxl" ? 9008 : 9007;
            settings.setValue(ipKey, host);
            RadioModel model;
            TgxlConnection tgxl;
            PgxlConnection pgxl;
            AntennaGeniusModel ag;
            int reconnects = 0;
            PeripheralConnectionTestAccess::injectConnect(tgxl, reconnects);
            PeripheralConnectionTestAccess::injectConnect(pgxl, reconnects);
            PeripheralConnectionTestAccess::injectConnect(ag, reconnects);
            const auto reconnect = [&]() {
                if (id == "tgxl") {
                    tgxl.connectToTgxl(host, port);
                } else if (id == "pgxl") {
                    pgxl.connectToPgxl(host, port);
                } else {
                    ag.connectToAddress(host, port);
                }
            };
            reconnect();
            if (reconnects != 1) {
                return false;
            }
            reconnects = 0;
            AntennaGeniusModelTestAccess::setAuthWriter(ag);
            QWidget owner;
            QPointer<RadioSetupDialog> dialog = new RadioSetupDialog(
                &model, nullptr, &tgxl, &pgxl, &ag, nullptr,
                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &owner);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->selectTab("Peripherals");
            dialog->show();
            QCoreApplication::processEvents();
            QObject* connection = id == "tgxl" ? static_cast<QObject*>(&tgxl)
                : id == "pgxl" ? static_cast<QObject*>(&pgxl) : static_cast<QObject*>(&ag);
            if (!QMetaObject::invokeMethod(connection, "beginAttemptAt", Qt::DirectConnection,
                    Q_ARG(QString, host), Q_ARG(quint16, port))) {
                return false;
            }
            if (id == "tgxl") {
                tgxl.setAuthCode("pending-code");
            } else if (id == "pgxl") {
                pgxl.setAuthCode("pending-code");
            } else {
                ag.setAuthCode("pending-code");
            }
            int accepted = 0;
            QObject::connect(&tgxl, &TgxlConnection::authCodeAccepted, &owner,
                             [&](const QString&) { ++accepted; });
            QObject::connect(&pgxl, &PgxlConnection::authCodeAccepted, &owner,
                             [&](const QString&) { ++accepted; });
            QObject::connect(&ag, &AntennaGeniusModel::authCodeAccepted, &owner,
                             [&](const QString&) { ++accepted; });
            const auto feed = [&](bool success) {
                return id == "ag"
                    ? QMetaObject::invokeMethod(connection, "processTcpBytes", Qt::DirectConnection,
                        Q_ARG(QByteArray, success ? QByteArray("R1|0|OK\r\n") : QByteArray("V4.0.22 AG AUTH\r\n")))
                    : QMetaObject::invokeMethod(connection, "processLine", Qt::DirectConnection,
                        Q_ARG(QString, success
                            ? (id == "pgxl" ? QStringLiteral("R1|0|Authorized") : QStringLiteral("R1|0|auth OK"))
                            : (id == "pgxl" ? QStringLiteral("V3.9.1 AUTH") : QStringLiteral("V1.2.17 AUTH"))));
            };
            if (!feed(false)) {
                return false;
            }
            auto* remove = dialog->findChild<QPushButton*>("peripheralRemoveButton");
            auto* notice = dialog->findChild<QLabel*>("peripheralRemovalNotice");
            auto* list = dialog->findChild<QListWidget*>("peripheralDeviceList");
            if (!remove || !notice || !list) {
                return false;
            }
            // A refused close must not run save-on-close edits either.
            auto* address = dialog->findChild<QLineEdit*>("peripheralAddress_" + id);
            if (!address) {
                return false;
            }
            address->setText(QString());
            address->setModified(true);
            FakePeripheralAuthStore::deferClear(true);
            FakePeripheralAuthStore::setNextClearResult(deletionSucceeds);
            remove->click();
            reconnect();
            if (id == "ag") {
                AgDeviceInfo discovered;
                discovered.ip = QHostAddress(host);
                discovered.port = port;
                ag.connectToDevice(discovered); // applet discovery path
                discovered.radioPorts = 1;
                discovered.name = QStringLiteral("ShackSwitch");
                ag.connectToDevice(discovered); // shared model's ShackSwitch path
                ag.connectToAddress(QHostAddress(host), port);
            }
            if (reconnects || storesDismissal()) {
                std::fprintf(stderr, "Pending removal allowed reconnect or persisted transient state\n");
                return false;
            }
            if (!feed(true) || accepted != 0 || remove->isEnabled()
                || notice->isHidden() || !notice->accessibleDescription().contains("Wait")) {
                std::fprintf(stderr, "Pending Remove accepted late AUTH or lacked its busy state (%s)\n", qPrintable(id));
                return false;
            }
            // Cover window-manager close and all QDialog done paths (including Escape).
            dialog->close();
            dialog->reject();
            dialog->accept();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            if (!dialog || !dialog->isVisible() || settings.value(ipKey, QString()).toString() != host) {
                std::fprintf(stderr, "Setup closed or saved edits before removal completed\n");
                return false;
            }
            FakePeripheralAuthStore::finishClear();
            QCoreApplication::processEvents();
            reconnect();
            if (reconnects != 1) {
                return false;
            }
            if (list->count() != (deletionSucceeds ? 0 : 1)
                || settings.value(ipKey, QString()).toString() != (deletionSucceeds ? QString() : host)
                || storesDismissal()
                || (!deletionSucceeds && !remove->isEnabled())
                || (deletionSucceeds && !remove->accessibleDescription().contains("Select"))) {
                std::fprintf(stderr, "Pending removal completion did not preserve success/failure semantics\n");
                return false;
            }
            if (!deletionSucceeds) {
                const QString failureNotice = notice->text();
                // The operation result must outlive later connection updates.
                QMetaObject::invokeMethod(connection, "connected", Qt::DirectConnection);
                QCoreApplication::processEvents();
                if (notice->isHidden() || notice->text() != failureNotice
                    || !failureNotice.contains("Retry Remove")
                    || !notice->accessibleDescription().contains("connection was stopped")) {
                    return false;
                }
            }
            dialog->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            if (dialog) {
                return false;
            }
            settings.remove(ipKey);
        }
    }
    AppSettings::instance().remove("Peripherals");
    return true;
}

bool checkRemovalTimeout()
{
    for (const QString& id : {QStringLiteral("tgxl"), QStringLiteral("pgxl"), QStringLiteral("ag")}) {
        for (bool success : {false, true}) {
            for (bool destroyDialog : {false, true}) {
                AppSettings& settings = AppSettings::instance();
                settings.remove("Peripherals");
                PeripheralSettings::setVisibleDeviceIds({id});
                const QString ipKey = id == "ag" ? "AG_ManualIp"
                    : id == "tgxl" ? "TGXL_ManualIp" : "PGXL_ManualIp";
                settings.setValue(ipKey, QStringLiteral("192.0.2.90"));
                RadioModel model;
                TgxlConnection tgxl;
                PgxlConnection pgxl;
                AntennaGeniusModel ag;
                AcomConnection acom;
                PeripheralSettings::setDeviceString("Acom", "ManualIp", "192.0.2.100");
                int connects = 0;
                PeripheralConnectionTestAccess::injectConnect(tgxl, connects);
                PeripheralConnectionTestAccess::injectConnect(pgxl, connects);
                PeripheralConnectionTestAccess::injectConnect(ag, connects);
                const auto reconnect = [&]() {
                    if (id == "tgxl") {
                        tgxl.connectToTgxl("192.0.2.91", 9010);
                    } else if (id == "pgxl") {
                        pgxl.connectToPgxl("192.0.2.91", 9008);
                    } else {
                        ag.connectToAddress("192.0.2.91", 9007);
                    }
                };
                auto dialog = std::make_unique<RadioSetupDialog>(
                    &model, nullptr, &tgxl, &pgxl, &ag, nullptr, &acom);
                dialog->selectTab("Peripherals");
                dialog->show();
                QCoreApplication::processEvents();
                auto* remove = dialog->findChild<QPushButton*>("peripheralRemoveButton");
                auto* address = dialog->findChild<QLineEdit*>("peripheralAddress_" + id);
                auto* notice = dialog->findChild<QLabel*>("peripheralRemovalNotice");
                if (!remove || !address || !notice) {
                    return false;
                }
                auto* acomField = dialog->findChild<QWidget*>("peripheralAddress_acom");
                QLineEdit* acomAddress = nullptr;
                for (QLineEdit* edit : acomField->findChildren<QLineEdit*>()) {
                    if (edit->text() == "192.0.2.100") {
                        acomAddress = edit;
                    }
                }
                if (!acomAddress) {
                    return false;
                }
                acomAddress->clear();
                acomAddress->setModified(true);
                address->clear();
                address->setModified(true);
                FakePeripheralAuthStore::deferClear(true);
                FakePeripheralAuthStore::setNextClearResult(success);
                remove->click();
                auto* deadline = dialog->findChild<QTimer*>("peripheralRemovalDeadline");
                if (!deadline || !deadline->isActive() || !deadline->isSingleShot()
                    || deadline->interval() != 15000) {
                    return false;
                }
                deadline->stop(); // Inject expiry without a wall-clock sleep.
                QMetaObject::invokeMethod(deadline, "timeout", Qt::DirectConnection);
                if (!notice->text().contains("unconfirmed")
                    || !notice->accessibleDescription().contains("unconfirmed")) {
                    return false;
                }
                reconnect();
                if (connects != 0 || !dialog->close() || dialog->isVisible()
                    || settings.value(ipKey).toString() != "192.0.2.90"
                    || !PeripheralSettings::deviceString("Acom", "ManualIp").isEmpty()) {
                    std::fprintf(stderr, "Removal timeout failed to bound close or retain state/lease\n");
                    return false;
                }
                if (destroyDialog) {
                    dialog.reset();
                }
                settings.setValue(ipKey, QStringLiteral("192.0.2.91"));
                FakePeripheralAuthStore::finishClear();
                QCoreApplication::processEvents();
                reconnect();
                if (connects != 1 || settings.value(ipKey).toString() != "192.0.2.91"
                    || storesDismissal()
                    || PeripheralSettings::visibleDeviceIds() != std::optional<QStringList>({id})) {
                    std::fprintf(stderr, "Late removal changed newer settings or retained lease\n");
                    return false;
                }
                settings.remove(ipKey);
            }
        }
    }
    return true;
}

bool checkSharedModelRemovalIsolation()
{
    for (bool removeAg : {false, true}) {
        AppSettings& settings = AppSettings::instance();
        settings.remove("Peripherals");
        const QString removed = removeAg ? "ag" : "shackswitch";
        PeripheralSettings::setVisibleDeviceIds({removed});
        RadioModel model;
        AntennaGeniusModel ag;
        int connects = 0;
        PeripheralConnectionTestAccess::injectConnect(ag, connects);
        AgDeviceInfo target;
        target.name = removeAg ? "ShackSwitch" : "Antenna Genius";
        target.host = QStringLiteral("192.0.2.92");
        target.port = 9007;
        ag.connectToDevice(target);
        AntennaGeniusModelTestAccess::markConnected(ag);
        RadioSetupDialog dialog(&model, nullptr, nullptr, nullptr, &ag);
        dialog.selectTab("Peripherals");
        auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
        auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
        if (!list || !remove) {
            return false;
        }
        for (int row = 0; row < list->count(); ++row) {
            if (list->item(row)->data(Qt::UserRole).toString() == removed) {
                list->setCurrentRow(row);
            }
        }
        remove->click();
        // The ownership check reads the live device's code first, so let the
        // asynchronous vault hops finish before the next pass.
        for (int pass = 0; pass < 10
             && PeripheralRemovalGuard::pending(PeripheralRemovalGuard::Device::AntennaGenius); ++pass) {
            QCoreApplication::processEvents();
        }
        if (!ag.isConnected() || ag.connectedDevice().name != target.name || connects != 1) {
            std::fprintf(stderr, "Remove disconnected the other shared-model device "
                         "(removing %s: connected=%d device=%s connects=%d)\n",
                         qPrintable(removed), ag.isConnected(),
                         qPrintable(ag.connectedDevice().name), connects);
            return false;
        }
    }
    return true;
}

// A device that was never configured or connected has no discovery intent, so
// removing it must not dismiss radio discovery.
bool checkNeverConfiguredRemovalKeepsDiscovery()
{
    for (const QString& id : {QStringLiteral("tgxl"), QStringLiteral("pgxl")}) {
        AppSettings::instance().remove(QStringLiteral("Peripherals"));
        AppSettings::instance().remove(QStringLiteral("TGXL_ManualIp"));
        AppSettings::instance().remove(QStringLiteral("PGXL_ManualIp"));
        PeripheralSettings::setVisibleDeviceIds({});
        RadioModel model;
        TgxlConnection tgxl;
        PgxlConnection pgxl;
        RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl);
        dialog.selectTab(QStringLiteral("Peripherals"));
        auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
        auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        auto* add = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAddButton"));
        if (!remove || !list || !add) {
            return false;
        }
        for (QAction* action : add->menu()->actions()) {
            if (action->data().toString() == id) {
                action->trigger();
            }
        }
        if (list->count() != 1) {
            return false;
        }
        list->setCurrentRow(0);
        remove->click();
        QCoreApplication::processEvents();
        if (list->count() != 0 || storesDismissal()) {
            std::fprintf(stderr, "Removing a never-configured %s dismissed discovery\n",
                         qPrintable(id));
            return false;
        }
    }
    return true;
}

// Remove announces the removed row so MainWindow can retire its applet button.
bool checkRemovalSignalAndPendingNotice()
{
    AppSettings& settings = AppSettings::instance();
    settings.remove("Peripherals");
    settings.remove("AG_ManualIp"); // A retained AG target would add a second row.
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("shackswitch")});
    settings.setValue("SS_ManualIp", "192.0.2.120");
    RadioModel radio;
    AntennaGeniusModel ag;
    RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
    dialog.selectTab("Peripherals");
    auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
    auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
    auto* notice = dialog.findChild<QLabel*>("peripheralRemovalNotice");
    if (!remove || !list || !notice || list->count() != 1) {
        return false;
    }
    list->setCurrentRow(0);
    QSignalSpy removed(&dialog, &RadioSetupDialog::peripheralRemoved);
    FakePeripheralAuthStore::deferClear(true);
    remove->click();
    auto* deadline = dialog.findChild<QTimer*>("peripheralRemovalDeadline");
    if (!deadline || !removed.isEmpty()) {
        return false;
    }
    deadline->stop();
    QMetaObject::invokeMethod(deadline, "timeout", Qt::DirectConnection);
    // A reopened Setup meets the lease the timed-out removal still holds.
    RadioSetupDialog second(&radio, nullptr, nullptr, nullptr, &ag);
    second.selectTab("Peripherals");
    auto* secondRemove = second.findChild<QPushButton*>("peripheralRemoveButton");
    auto* secondList = second.findChild<QListWidget*>("peripheralDeviceList");
    auto* secondNotice = second.findChild<QLabel*>("peripheralRemovalNotice");
    if (!secondRemove || !secondList || !secondNotice || secondList->count() != 1) {
        return false;
    }
    secondList->setCurrentRow(0);
    QSignalSpy secondRemoved(&second, &RadioSetupDialog::peripheralRemoved);
    secondRemove->click();
    const bool named = !secondNotice->isHidden() && secondNotice->text().contains("still pending")
        && secondNotice->text().contains("ShackSwitch");
    if (!named || settings.value("SS_ManualIp").toString() != "192.0.2.120") {
        std::fprintf(stderr, "Remove under a held lease returned silently\n");
        return false;
    }
    FakePeripheralAuthStore::finishClear();
    QCoreApplication::processEvents();
    // The timed-out removal's completion must not announce a removal it skipped.
    if (!removed.isEmpty() || !secondRemoved.isEmpty()) {
        return false;
    }
    secondRemove->click();
    QCoreApplication::processEvents();
    return secondRemoved.count() == 1
        && secondRemoved.first().first().toString() == QStringLiteral("shackswitch");
}

bool checkRemovalWithFailedVaultRead()
{
    for (bool unavailable : {true, false}) {
        AppSettings& settings = AppSettings::instance();
        settings.remove("Peripherals");
        PeripheralSettings::setVisibleDeviceIds({QStringLiteral("ag")});
        settings.setValue("AG_ManualIp", "192.0.2.112");
        const auto restoreSettings = qScopeGuard([&settings] { settings.remove("AG_ManualIp"); });
        RadioModel radio;
        AntennaGeniusModel ag;
        RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
        dialog.selectTab("Peripherals");
        auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
        auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
        auto* notice = dialog.findChild<QLabel*>("peripheralRemovalNotice");
        if (!remove || !list || !notice || list->count() != 1) {
            return false;
        }
        list->setCurrentRow(0);
        FakePeripheralAuthStore::setNextReadFailure(unavailable
            ? FakePeripheralAuthStore::ReadFailure::Unavailable
            : FakePeripheralAuthStore::ReadFailure::Denied);
        remove->click();
        QCoreApplication::processEvents();
        const bool removed = list->count() == 0 && !settings.contains("AG_ManualIp");
        if (unavailable
            ? !removed || notice->isHidden() || !notice->text().contains("deletion unconfirmed")
            : removed || list->count() != 1 || notice->isHidden()) {
            std::fprintf(stderr, "Shared removal with a failed vault read (unavailable=%d)\n", unavailable);
            return false;
        }
    }
    return true;
}

bool checkSharedCredentialRemoval()
{
    for (bool removeAg : {false, true}) {
        for (bool ownsCode : {false, true}) {
            AppSettings& settings = AppSettings::instance();
            settings.remove("Peripherals");
            const QString id = removeAg ? "ag" : "shackswitch";
            const QString ipKey = removeAg ? "AG_ManualIp" : "SS_ManualIp";
            PeripheralSettings::setVisibleDeviceIds({id});
            settings.setValue(ipKey, "192.0.2.110");
            const QString endpoint = PeripheralAuthStore::configuredEndpoint(
                ownsCode ? "192.0.2.110" : "192.0.2.111", 9007);
            PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius,
                                      endpoint, "shared-code", qApp);
            RadioModel radio;
            AntennaGeniusModel ag;
            int connects = 0;
            PeripheralConnectionTestAccess::injectConnect(ag, connects);
            RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
            dialog.selectTab("Peripherals");
            auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
            auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
            for (int row = 0; row < list->count(); ++row) {
                if (list->item(row)->data(Qt::UserRole).toString() == id) {
                    list->setCurrentRow(row);
                }
            }
            FakePeripheralAuthStore::deferClear(true);
            remove->click();
            if (ownsCode) {
                ag.connectToAddress("192.0.2.110", 9007);
                if (connects || !PeripheralRemovalGuard::pending(PeripheralRemovalGuard::Device::AntennaGenius)) {
                    return false;
                }
            }
            FakePeripheralAuthStore::finishClear();
            QCoreApplication::processEvents();
            PeripheralAuthStore::LoadResult loaded;
            PeripheralAuthStore::load(PeripheralAuthStore::Device::AntennaGenius,
                endpoint, qApp, [&](const auto& result) { loaded = result; });
            QCoreApplication::processEvents();
            if ((!loaded.code.isEmpty()) == ownsCode || settings.contains(ipKey)
                || PeripheralSettings::visibleDeviceIds().value_or(QStringList()).contains(id)) {
                std::fprintf(stderr, "Shared credential ownership removal failed\n");
                return false;
            }
            PeripheralAuthStore::clear(PeripheralAuthStore::Device::AntennaGenius, qApp, [](auto) {});
            QCoreApplication::processEvents();
        }
    }
    return true;
}

bool checkRemovalOwnerTeardown()
{
    for (const QString& id : {QStringLiteral("tgxl"), QStringLiteral("pgxl")}) {
        for (bool success : {false, true}) {
            AppSettings& settings = AppSettings::instance();
            settings.remove("Peripherals");
            PeripheralSettings::setVisibleDeviceIds({id});
            const QString ipKey = id == "tgxl" ? "TGXL_ManualIp" : "PGXL_ManualIp";
            settings.setValue(ipKey, QStringLiteral("192.0.2.90"));
            settings.save();
            const auto device = id == "tgxl" ? PeripheralAuthStore::Device::Tgxl : PeripheralAuthStore::Device::Pgxl;
            const QString endpoint = PeripheralAuthStore::configuredEndpoint("192.0.2.90", id == "tgxl" ? 9010 : 9008);
            PeripheralAuthStore::save(device, endpoint, "saved-code", qApp);
            QCoreApplication::processEvents();
            RadioModel model;
            TgxlConnection tgxl;
            PgxlConnection pgxl;
            int reconnects = 0;
            PeripheralConnectionTestAccess::injectConnect(tgxl, reconnects);
            PeripheralConnectionTestAccess::injectConnect(pgxl, reconnects);
            const auto reconnect = [&]() {
                if (id == "tgxl") {
                    tgxl.connectToTgxl("192.0.2.90", 9010);
                } else {
                    pgxl.connectToPgxl("192.0.2.90", 9008);
                }
            };
            auto owner = std::make_unique<QWidget>();
            QPointer<RadioSetupDialog> dialog = new RadioSetupDialog(
                &model, nullptr, &tgxl, &pgxl, nullptr, nullptr,
                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, owner.get());
            dialog->selectTab("Peripherals");
            auto* remove = dialog->findChild<QPushButton*>("peripheralRemoveButton");
            if (!remove) {
                return false;
            }
            bool readDelivered = false;
            PeripheralAuthStore::load(device, endpoint, qApp, [&](const PeripheralAuthStore::LoadResult& result) {
                readDelivered = result.status == PeripheralAuthStore::LoadStatus::Missing && result.code.isEmpty();
            });
            FakePeripheralAuthStore::deferClear(true);
            FakePeripheralAuthStore::setNextClearResult(success);
            remove->click();
            owner.reset(); // Parent destruction bypasses closeEvent/done entirely.
            QCoreApplication::processEvents();
            settings.load(); // Read persisted data, not just the in-memory snapshot.
            if (dialog || !readDelivered || storesDismissal()
                || settings.value(ipKey).toString() != "192.0.2.90"
                || PeripheralSettings::visibleDeviceIds() != std::optional<QStringList>({id})) {
                return false;
            }
            reconnect();
            if (reconnects) {
                return false; // The vault, not the destroyed widget, owns the guard.
            }
            FakePeripheralAuthStore::finishClear();
            QCoreApplication::processEvents();
            reconnect();
            if (reconnects != 1 || storesDismissal()
                || settings.value(ipKey).toString() != "192.0.2.90") {
                return false;
            }
            settings.remove(ipKey);
        }
    }
    AppSettings::instance().remove("Peripherals");
    return true;
}

// An empty AG address is not a newer target: MainWindow clears AG_ManualIp when
// a ShackSwitch is discovered, and a pending Remove must still finish.
bool checkRemovalIgnoresClearedAddress()
{
    AppSettings& settings = AppSettings::instance();
    settings.remove("Peripherals");
    settings.setValue("AG_ManualIp", QStringLiteral("192.0.2.122"));
    settings.setValue("AG_ManualPort", QStringLiteral("9007"));
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("ag")});
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius,
        PeripheralAuthStore::configuredEndpoint(QStringLiteral("192.0.2.122"), 9007),
        QStringLiteral("saved-code"), qApp);
    QCoreApplication::processEvents();
    RadioModel radio;
    AntennaGeniusModel ag;
    RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
    dialog.selectTab("Peripherals");
    auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
    auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
    if (!remove || !list || list->count() != 1) {
        return false;
    }
    FakePeripheralAuthStore::deferClear(true);
    remove->click();
    settings.setValue("AG_ManualIp", QString());   // a ShackSwitch beacon arrived
    FakePeripheralAuthStore::finishClear();
    QCoreApplication::processEvents();
    const bool removed = list->count() == 0
        && settings.value("AG_ManualIp").toString().isEmpty()
        && !PeripheralSettings::visibleDeviceIds().value().contains(QStringLiteral("ag"));
    FakePeripheralAuthStore::deferClear(false);
    settings.remove("Peripherals");
    settings.remove("AG_ManualIp");
    settings.remove("AG_ManualPort");
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius, QString(), QString(), qApp);
    QCoreApplication::processEvents();
    if (!removed) {
        std::fprintf(stderr, "A cleared AG address during Remove kept the row\n");
    }
    return removed;
}

// A ShackSwitch row with no address beside a live, discovered Antenna Genius
// whose code holds the shared slot: Remove clears the row and keeps the code.
bool checkRemovalBesideLiveSharedDevice()
{
    AppSettings& settings = AppSettings::instance();
    settings.remove("Peripherals");
    settings.remove("AG_ManualIp");
    settings.remove("SS_ManualIp");
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("shackswitch")});
    const QString agEndpoint = PeripheralAuthStore::configuredEndpoint(QStringLiteral("192.0.2.131"), 9007);
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius, agEndpoint,
                              QStringLiteral("ag-code"), qApp);
    QCoreApplication::processEvents();
    RadioModel radio;
    AntennaGeniusModel ag;
    int connections = 0;
    PeripheralConnectionTestAccess::injectConnect(ag, connections);
    AgDeviceInfo discovered;
    discovered.name = QStringLiteral("Antenna Genius");
    discovered.ip = QHostAddress(QStringLiteral("192.0.2.131"));
    discovered.port = 9007;
    ag.connectToDevice(discovered);
    AntennaGeniusModelTestAccess::markConnected(ag);
    RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
    dialog.selectTab("Peripherals");
    auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
    auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
    int row = -1;
    for (int i = 0; list && i < list->count(); ++i) {
        if (list->item(i)->data(Qt::UserRole).toString() == QStringLiteral("shackswitch")) {
            row = i;
        }
    }
    if (!remove || row < 0) {
        return false;
    }
    list->setCurrentRow(row);
    remove->click();
    QCoreApplication::processEvents();
    bool rowGone = true;
    for (int i = 0; i < list->count(); ++i) {
        rowGone = rowGone && list->item(i)->data(Qt::UserRole).toString() != QStringLiteral("shackswitch");
    }
    PeripheralAuthStore::LoadResult left;
    PeripheralAuthStore::load(PeripheralAuthStore::Device::AntennaGenius, agEndpoint, qApp,
        [&left](const PeripheralAuthStore::LoadResult& result) { left = result; });
    QCoreApplication::processEvents();
    const bool kept = left.status == PeripheralAuthStore::LoadStatus::Found;
    settings.remove("Peripherals");
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius, QString(), QString(), qApp);
    QCoreApplication::processEvents();
    if (!rowGone || !kept) {
        std::fprintf(stderr, "Unaddressed ShackSwitch row beside a live AG: removed=%d kept=%d\n",
                     rowGone, kept);
    }
    return rowGone && kept;
}

bool checkShackSwitchRetryDuringRemoval()
{
    for (bool deletionSucceeds : {false, true}) {
        for (bool cancelRetry : {false, true}) {
            AppSettings::instance().remove("Peripherals");
            PeripheralSettings::setVisibleDeviceIds({QStringLiteral("ag")});
            RadioModel radio;
            AntennaGeniusModel ag;
            ag.setAutoReconnect(true);
            int connections = 0;
            PeripheralConnectionTestAccess::injectConnect(ag, connections);
            AgDeviceInfo shackSwitch;
            shackSwitch.name = QStringLiteral("ShackSwitch");
            shackSwitch.host = QStringLiteral("shackswitch.example.invalid");
            shackSwitch.port = 9007;
            ag.connectToDevice(shackSwitch);
            AntennaGeniusModelTestAccess::markConnected(ag);
            if (!QMetaObject::invokeMethod(&ag, "onTcpDisconnected", Qt::DirectConnection)) {
                return false;
            }
            auto* retry = ag.findChild<QTimer*>("agReconnectTimer");
            if (!retry || !retry->isActive() || connections != 1) {
                return false;
            }
            RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
            dialog.selectTab("Peripherals");
            auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
            if (!remove) {
                return false;
            }
            FakePeripheralAuthStore::deferClear(true);
            FakePeripheralAuthStore::setNextClearResult(deletionSucceeds);
            remove->click();
            // Deliver deterministic single-shot expirations, without waiting
            // five seconds or opening any socket. A real expiry is inactive
            // before it delivers timeout, so stop it before injecting the signal.
            for (int expiry = 0; expiry < 2; ++expiry) {
                retry->stop();
                QMetaObject::invokeMethod(retry, "timeout", Qt::DirectConnection);
                if (!retry->isActive() || retry->interval() != 5000 || connections != 1) {
                    std::fprintf(stderr, "AG removal consumed ShackSwitch retry\n");
                    return false;
                }
            }
            if (cancelRetry) {
                ag.disconnectFromDevice();
                if (retry->isActive()) {
                    return false;
                }
            }
            FakePeripheralAuthStore::finishClear();
            QCoreApplication::processEvents();
            if (retry->isActive() == cancelRetry || connections != 1) {
                return false;
            }
            if (!cancelRetry) {
                retry->stop();
                QMetaObject::invokeMethod(retry, "timeout", Qt::DirectConnection);
                if (connections != 2 || retry->isActive()) {
                    std::fprintf(stderr, "ShackSwitch retry did not resume after removal\n");
                    return false;
                }
            }
        }
    }
    AppSettings::instance().remove("Peripherals");
    return true;
}

bool checkOneShotShackSwitchDuringRemoval()
{
    for (bool deletionSucceeds : {false, true}) {
        for (bool discovered : {false, true}) {
            for (int outcome = 0; outcome < 3; ++outcome) {
                AppSettings::instance().remove("Peripherals");
                PeripheralSettings::setVisibleDeviceIds({QStringLiteral("ag")});
                RadioModel radio;
                AntennaGeniusModel ag;
                ag.setAutoReconnect(false); // A one-shot request is sufficient.
                int connections = 0;
                PeripheralConnectionTestAccess::injectConnect(ag, connections);
                AgDeviceInfo oldAg;
                oldAg.name = QStringLiteral("Antenna Genius");
                oldAg.host = QStringLiteral("old-ag.example.invalid");
                ag.connectToDevice(oldAg);
                AntennaGeniusModelTestAccess::markConnected(ag);
                RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
                dialog.selectTab("Peripherals");
                auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
                auto* retry = ag.findChild<QTimer*>("agReconnectTimer");
                if (!remove || !retry) {
                    return false;
                }
                FakePeripheralAuthStore::deferClear(true);
                FakePeripheralAuthStore::setNextClearResult(deletionSucceeds);
                remove->click();
                AgDeviceInfo request;
                request.name = QStringLiteral("ShackSwitch");
                request.radioPorts = 1;
                request.port = 9007;
                if (discovered) {
                    request.ip = QHostAddress("192.0.2.97");
                } else {
                    request.host = QStringLiteral("switch.example.invalid");
                }
                ag.connectToDevice(request); // No existing retry or socket event.
                if (!retry->isActive() || connections != 1
                    || ag.connectedDevice().host != oldAg.host) {
                    std::fprintf(stderr, "One-shot ShackSwitch request was lost or changed live state\n");
                    return false;
                }
                for (int expiry = 0; expiry < 2; ++expiry) {
                    retry->stop();
                    QMetaObject::invokeMethod(retry, "timeout", Qt::DirectConnection);
                    if (!retry->isActive() || connections != 1) {
                        return false;
                    }
                }
                if (outcome == 1) {
                    ag.disconnectFromDevice();
                }
                FakePeripheralAuthStore::finishClear();
                QCoreApplication::processEvents();
                if (connections != 1 || retry->isActive() != (outcome != 1)) {
                    std::fprintf(stderr, "Removal completion lost or revived deferred intent\n");
                    return false;
                }
                if (outcome == 0) {
                    retry->stop();
                    QMetaObject::invokeMethod(retry, "timeout", Qt::DirectConnection);
                    if (connections != 2 || retry->isActive()
                        || ag.connectedDevice().host != request.host
                        || ag.connectedDevice().ip != request.ip) {
                        return false;
                    }
                } else if (outcome == 2) {
                    AgDeviceInfo newer = request;
                    newer.host = QStringLiteral("newer-switch.example.invalid");
                    ag.connectToDevice(newer);
                    if (connections != 2 || retry->isActive()
                        || ag.connectedDevice().host != newer.host) {
                        return false;
                    }
                }
            }
        }
    }
    AppSettings::instance().remove("Peripherals");
    return true;
}

bool checkRemovalDuringAuthRead()
{
    for (const QString& id : {QStringLiteral("tgxl"), QStringLiteral("pgxl"), QStringLiteral("ag")}) {
        AppSettings::instance().remove("Peripherals");
        PeripheralSettings::setVisibleDeviceIds({id});
        RadioModel model;
        TgxlConnection tgxl;
        PgxlConnection pgxl;
        AntennaGeniusModel ag;
        quint64 attempt = 0;
        int failures = 0;
        QObject::connect(&tgxl, &TgxlConnection::authCodeRequired, &tgxl,
                         [&](quint64 token) { attempt = token; });
        QObject::connect(&pgxl, &PgxlConnection::authCodeRequired, &pgxl,
                         [&](quint64 token) { attempt = token; });
        QObject::connect(&ag, &AntennaGeniusModel::authCodeRequired, &ag,
                         [&](quint64 token) { attempt = token; });
        QObject::connect(&tgxl, &TgxlConnection::connectionFailed, &tgxl,
                         [&](const QString&) { ++failures; });
        QObject::connect(&pgxl, &PgxlConnection::connectionFailed, &pgxl,
                         [&](const QString&) { ++failures; });
        QObject::connect(&ag, &AntennaGeniusModel::connectionError, &ag,
                         [&](const QString&) { ++failures; });
        RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl, &ag);
        dialog.selectTab(QStringLiteral("Peripherals"));
        QObject* connection = id == "tgxl" ? static_cast<QObject*>(&tgxl)
            : id == "pgxl" ? static_cast<QObject*>(&pgxl) : static_cast<QObject*>(&ag);
        const QString host = QStringLiteral("192.0.2.70");
        const quint16 port = id == "tgxl" ? 9010 : id == "pgxl" ? 9008 : 9007;
        if (!QMetaObject::invokeMethod(connection, "beginAttemptAt", Qt::DirectConnection,
                Q_ARG(QString, host), Q_ARG(quint16, port))) {
            return false;
        }
        const bool fed = id == "ag"
            ? QMetaObject::invokeMethod(connection, "processTcpBytes", Qt::DirectConnection,
                Q_ARG(QByteArray, QByteArray("V4.0.22 AG AUTH\r\n")))
            : QMetaObject::invokeMethod(connection, "processLine", Qt::DirectConnection,
                Q_ARG(QString, QStringLiteral("V1.2.17 AUTH")));
        auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
        if (!fed || !attempt || failures || !remove) {
            return false;
        }
        // Leave the credential request unanswered while the asynchronous delete
        // completes. No OS vault or device socket is involved.
        remove->click();
        QCoreApplication::processEvents();
        if (id == "tgxl") {
            tgxl.setAuthCodeForAttempt(attempt, QStringLiteral("late-code"));
        } else if (id == "pgxl") {
            pgxl.setAuthCodeForAttempt(attempt, QStringLiteral("late-code"));
        } else {
            ag.setAuthCodeForAttempt(attempt, QStringLiteral("late-code"));
        }
        if (failures || tgxl.isAuthBlocked() || pgxl.isAuthBlocked()
            || ag.isAuthBlockedFor(host, port)) {
            return false;
        }
    }
    AppSettings::instance().remove("Peripherals");
    return true;
}

bool checkManualRecoveryProvenance()
{
    for (bool tuner : {true, false}) {
        for (bool matchingHost : {false, true}) {
            AppSettings::instance().remove("Peripherals");
            const QString id = tuner ? QStringLiteral("tgxl") : QStringLiteral("pgxl");
            const QString ipKey = tuner ? QStringLiteral("TGXL_ManualIp") : QStringLiteral("PGXL_ManualIp");
            const QString portKey = tuner ? QStringLiteral("TGXL_ManualPort") : QStringLiteral("PGXL_ManualPort");
            const QString host = QStringLiteral("192.0.2.80");
            const quint16 port = (tuner ? 9010 : 9008) + (matchingHost ? 10000 : 0);
            AppSettings::instance().setValue(ipKey, host);
            AppSettings::instance().setValue(portKey, port);
            RadioModel model;
            TunerDelta td;
            AmpDelta ad;
            ad.detectedModel = QStringLiteral("PowerGeniusXL");
            ad.handle = QStringLiteral("1");
            td.ip = ad.ip = matchingHost ? host : QStringLiteral("192.0.2.81");
            model.tunerModel().applyChanges(td);
            model.amplifier().applyChanges(ad);
            TgxlConnection tgxl;
            PgxlConnection pgxl;
            QObject* connection = tuner ? static_cast<QObject*>(&tgxl) : static_cast<QObject*>(&pgxl);
            QMetaObject::invokeMethod(connection, "beginAttemptAt", Qt::DirectConnection,
                Q_ARG(QString, host), Q_ARG(quint16, port));
            QMetaObject::invokeMethod(connection, "processLine", Qt::DirectConnection,
                Q_ARG(QString, QStringLiteral("V1.2.17 AUTH")));
            for (int i = 0; i < 3; ++i) {
                QMetaObject::invokeMethod(connection, "onAuthTimeout", Qt::DirectConnection);
            }
            {
                RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl);
                dialog.selectTab(QStringLiteral("Peripherals"));
                auto* address = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_%1").arg(id));
                auto* connect = dialog.findChild<QPushButton*>(QStringLiteral("peripheralConnect_%1").arg(id));
                if (!address || !connect) {
                    return false;
                }
                address->clear();
                connect->click(); // Clear saved target without contacting a device.
            }
            if (AppSettings::instance().contains(ipKey)) {
                return false;
            }
            RadioSetupDialog reopened(&model, nullptr, &tgxl, &pgxl);
            reopened.selectTab(QStringLiteral("Peripherals"));
            auto* address = reopened.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_%1").arg(id));
            if (!address) {
                return false;
            }
            // The TGXL builder can prefill the radio address; select the old WAN
            // target explicitly when exercising recovery of that manual target.
            address->setText(host);
            connectPeripheralTarget(address, ipKey, portKey, port, [](const QString&, quint16) {});
            if (AppSettings::instance().value(ipKey).toString() != host
                || AppSettings::instance().value(portKey).toUInt() != port) {
                return false;
            }
            AppSettings::instance().remove(ipKey);
            AppSettings::instance().remove(portKey);
        }
    }
    AppSettings::instance().remove("Peripherals");
    return true;
}

bool checkExternalAgConfiguration()
{
    for (int scenario = 0; scenario < 5; ++scenario) {
        const bool beforeOpening = scenario == 0;
        AppSettings::instance().remove(QStringLiteral("Peripherals"));
        AppSettings::instance().remove(QStringLiteral("AG_ManualIp"));
        PeripheralSettings::setVisibleDeviceIds({});
        if (beforeOpening) {
            AppSettings::instance().setValue("AG_ManualIp", QStringLiteral("192.0.2.60"));
        }
        RadioModel model;
        AntennaGeniusModel ag;
        RadioSetupDialog dialog(&model, nullptr, nullptr, nullptr, &ag);
        dialog.selectTab(QStringLiteral("Peripherals"));
        if (!beforeOpening) {
            auto* prefill = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_ag"));
            if (!prefill) {
                return false;
            }
            if (scenario >= 2) {
                prefill->setText(QStringLiteral("192.0.2.61")); // Untouched live-peer pre-fill.
            }
            if (scenario == 4) {
                auto* port = dialog.findChild<QSpinBox*>(QStringLiteral("peripheralPort_ag"));
                if (!port) {
                    return false;
                }
                port->setValue(19007);
            }
            if (scenario == 3) {
                prefill->selectAll();
                prefill->insert(QStringLiteral("192.0.2.62")); // Actual operator edit.
            }
            AppSettings::instance().setValue("AG_ManualIp", QStringLiteral("192.0.2.60"));
            pokeRefresh(model);
        }
        auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        auto* address = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_ag"));
        auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
        if (!list || list->count() != 1 || list->item(0)->data(Qt::UserRole) != QStringLiteral("ag")
            || !address || address->text() != (scenario == 3 ? QStringLiteral("192.0.2.62")
                : scenario == 4 ? QStringLiteral("192.0.2.61") : QStringLiteral("192.0.2.60")) || !remove) {
            return false;
        }
        remove->click();
        QCoreApplication::processEvents();
        if (list->count() != 0 || AppSettings::instance().contains("AG_ManualIp")) {
            return false;
        }
    }
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    return true;
}

bool checkAgCloseAfterExternalConfiguration()
{
    // Add, saved row, Remove/reconfigure, close before refresh, deliberate clear,
    // stale clear, port-only edit with an externally configured address, and
    // the deliberate clear again closed with Escape (reject()) instead.
    for (int scenario = 0; scenario < 9; ++scenario) {
        AppSettings& settings = AppSettings::instance();
        settings.remove("Peripherals");
        settings.remove("AG_ManualIp");
        settings.remove("AG_ManualPort");
        PeripheralSettings::setVisibleDeviceIds(scenario == 0
            ? QStringList{} : QStringList{QStringLiteral("ag")});
        const QString oldHost = QStringLiteral("192.0.2.90");
        const QString newHost = QStringLiteral("192.0.2.91");
        if (scenario == 2 || scenario == 4 || scenario == 5 || scenario == 7 || scenario == 8) {
            settings.setValue("AG_ManualIp", oldHost);
            settings.setValue("AG_ManualPort", 19007);
        }
        RadioModel model;
        AntennaGeniusModel ag;
        RadioSetupDialog dialog(&model, nullptr, nullptr, nullptr, &ag);
        dialog.selectTab(QStringLiteral("Peripherals"));
        dialog.show();
        auto* address = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_ag"));
        auto* port = dialog.findChild<QSpinBox*>(QStringLiteral("peripheralPort_ag"));
        auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        if (!address || !port || !list) {
            return false;
        }
        if (scenario == 0) {
            auto* add = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAddButton"));
            if (!add || !add->menu()) {
                return false;
            }
            for (QAction* action : add->menu()->actions()) {
                if (action->data().toString() == QStringLiteral("ag")) {
                    action->trigger();
                }
            }
        } else if (scenario == 2) {
            auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
            if (!remove) {
                return false;
            }
            remove->click();
            QCoreApplication::processEvents();
            if (!address->text().isEmpty() || port->value() != 9007) {
                return false;
            }
        } else if (scenario == 4 || scenario == 5 || scenario == 8) {
            address->selectAll();
            address->backspace(); // Deliberate user edit, unlike a programmatic reset.
            if (!address->isModified()) {
                return false;
            }
        } else if (scenario == 6) {
            port->setValue(29007); // Protect an in-progress port edit too.
        } else if (scenario == 7) {
            address->setText(QString()); // Programmatic clear carries no user intent.
        }
        if (scenario != 4 && scenario != 7 && scenario != 8) {
            settings.setValue("AG_ManualIp", newHost);
            settings.setValue("AG_ManualPort", 9007);
        }
        // Inject a connected LAN prologue; no socket or firmware peer is used.
        const QString connectedHost = (scenario == 4 || scenario == 7 || scenario == 8) ? oldHost : newHost;
        if (!QMetaObject::invokeMethod(&ag, "beginAttemptAt", Qt::DirectConnection,
                Q_ARG(QString, connectedHost), Q_ARG(quint16, quint16(9007)))
            || !QMetaObject::invokeMethod(&ag, "processTcpBytes", Qt::DirectConnection,
                Q_ARG(QByteArray, QByteArray("V4.0.22 AG\r\n"))) || !ag.isConnected()) {
            return false;
        }
        if (scenario != 3 && scenario != 7) {
            pokeRefresh(model);
        }
        if (scenario <= 2 && (address->text() != newHost || port->value() != 9007
                             || list->count() != 1)) {
            std::fprintf(stderr, "AG reconciliation failed for scenario %d\n", scenario);
            return false;
        }
        if (scenario == 1) {
            // Subsequent applet edits also refresh an already configured row.
            settings.setValue("AG_ManualIp", oldHost);
            settings.setValue("AG_ManualPort", 19007);
            pokeRefresh(model);
            if (address->text() != oldHost || port->value() != 19007) {
                return false;
            }
        }
        // Exercise the production close paths and their savers, not destruction.
        if (scenario == 8) {
            dialog.reject();   // what Escape calls
        } else {
            dialog.close();
        }
        const bool cleared = !settings.contains("AG_ManualIp") && !settings.contains("AG_ManualPort");
        if (scenario == 4 || scenario == 8) {
            if (!cleared || ag.isConnected()) {
                std::fprintf(stderr, "Intentional AG clear was not saved on close\n");
                return false;
            }
        } else {
            const QString expected = (scenario == 1 || scenario == 7) ? oldHost : newHost;
            if (settings.value("AG_ManualIp").toString() != expected || !ag.isConnected()) {
                std::fprintf(stderr, "Closing Setup erased external AG configuration (scenario %d)\n", scenario);
                return false;
            }
        }
    }
    AppSettings::instance().remove("Peripherals");
    AppSettings::instance().remove("AG_ManualIp");
    AppSettings::instance().remove("AG_ManualPort");
    return true;
}

// UnknownOwner: a stored code exists but the selected row has no endpoint to
// match it against. Configuration is kept and the operator is told how to recover.
bool checkRemovalWithUnknownOwner()
{
    AppSettings& settings = AppSettings::instance();
    settings.remove("Peripherals");
    settings.remove("AG_ManualIp");
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("ag")});
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius,
        PeripheralAuthStore::configuredEndpoint(QStringLiteral("192.0.2.113"), 9007),
        QStringLiteral("saved-code"), qApp);
    QCoreApplication::processEvents();
    RadioModel radio;
    AntennaGeniusModel ag;
    RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
    dialog.selectTab("Peripherals");
    auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
    auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
    auto* notice = dialog.findChild<QLabel*>("peripheralRemovalNotice");
    if (!remove || !list || !notice || list->count() != 1) {
        return false;
    }
    list->setCurrentRow(0);
    remove->click();
    QCoreApplication::processEvents();
    const bool kept = list->count() == 1
        && PeripheralSettings::visibleDeviceIds() == std::optional<QStringList>({QStringLiteral("ag")})
        && !notice->isHidden() && notice->text().contains("ownership is unknown")
        && dialog.peripheralStatusForTest(QStringLiteral("ag")).attention == Attention::CredentialError;
    settings.remove("Peripherals");
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius, QString(), QString(), qApp);
    QCoreApplication::processEvents();
    if (!kept) {
        std::fprintf(stderr, "UnknownOwner removal did not keep the row and explain recovery\n");
    }
    return kept;
}

// An address saved from the Antenna Genius applet while a credential deletion
// is pending is newer than the Remove: it survives the completion.
bool checkRemovalKeepsNewerEndpoint()
{
    AppSettings& settings = AppSettings::instance();
    settings.remove("Peripherals");
    settings.setValue("AG_ManualIp", QStringLiteral("192.0.2.120"));
    settings.setValue("AG_ManualPort", QStringLiteral("9007"));
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("ag")});
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius,
        PeripheralAuthStore::configuredEndpoint(QStringLiteral("192.0.2.120"), 9007),
        QStringLiteral("saved-code"), qApp);
    QCoreApplication::processEvents();
    RadioModel radio;
    AntennaGeniusModel ag;
    RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
    dialog.selectTab("Peripherals");
    auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
    auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
    auto* address = dialog.findChild<QLineEdit*>("peripheralAddress_ag");
    if (!remove || !list || !address || list->count() != 1) {
        std::fprintf(stderr, "newer-endpoint setup: list=%d\n", list ? list->count() : -1);
        return false;
    }
    FakePeripheralAuthStore::deferClear(true);
    remove->click();
    settings.setValue("AG_ManualIp", QStringLiteral("192.0.2.121"));
    FakePeripheralAuthStore::finishClear();
    QCoreApplication::processEvents();
    const bool kept = settings.value("AG_ManualIp").toString() == QStringLiteral("192.0.2.121")
        && list->count() == 1 && address->text() == QStringLiteral("192.0.2.121");
    FakePeripheralAuthStore::deferClear(false);
    settings.remove("Peripherals");
    settings.remove("AG_ManualIp");
    settings.remove("AG_ManualPort");
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius, QString(), QString(), qApp);
    QCoreApplication::processEvents();
    if (!kept) {
        std::fprintf(stderr, "A newer endpoint saved during Remove was erased\n");
    }
    return kept;
}

// A device with no address of its own can be removed when the shared slot holds
// the other device's code; only an unknown owner stops Remove.
bool checkRemovalOfUnconfiguredSharedRow()
{
    AppSettings& settings = AppSettings::instance();
    settings.remove("Peripherals");
    settings.remove("AG_ManualIp");
    settings.setValue("SS_ManualIp", QStringLiteral("192.0.2.113"));
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("ag")});
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius,
        PeripheralAuthStore::configuredEndpoint(QStringLiteral("192.0.2.113"), 9007),
        QStringLiteral("shackswitch-code"), qApp);
    QCoreApplication::processEvents();
    RadioModel radio;
    AntennaGeniusModel ag;
    RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
    dialog.selectTab("Peripherals");
    auto* remove = dialog.findChild<QPushButton*>("peripheralRemoveButton");
    auto* list = dialog.findChild<QListWidget*>("peripheralDeviceList");
    // The saved ShackSwitch address lists that row too; select the AG row.
    if (!remove || !list || list->count() != 2
        || list->item(0)->data(Qt::UserRole).toString() != QStringLiteral("ag")) {
        return false;
    }
    list->setCurrentRow(0);
    remove->click();
    QCoreApplication::processEvents();
    const bool removed = list->count() == 1
        && list->item(0)->data(Qt::UserRole).toString() == QStringLiteral("shackswitch");
    PeripheralAuthStore::LoadResult left;
    PeripheralAuthStore::load(PeripheralAuthStore::Device::AntennaGenius,
        PeripheralAuthStore::configuredEndpoint(QStringLiteral("192.0.2.113"), 9007), qApp,
        [&left](const PeripheralAuthStore::LoadResult& result) { left = result; });
    QCoreApplication::processEvents();
    const bool otherCodeKept = left.status == PeripheralAuthStore::LoadStatus::Found;
    settings.remove("Peripherals");
    settings.remove("SS_ManualIp");
    PeripheralAuthStore::save(PeripheralAuthStore::Device::AntennaGenius, QString(), QString(), qApp);
    QCoreApplication::processEvents();
    if (!removed || !otherCodeKept) {
        std::fprintf(stderr, "Unconfigured AG row was not removable beside a ShackSwitch code\n");
    }
    return removed && otherCodeKept;
}

bool checkUnavailableKeychainRemoval()
{
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("tgxl")});
    AppSettings::instance().setValue(QStringLiteral("TGXL_ManualIp"), QStringLiteral("192.0.2.40"));
    RadioModel model;
    TgxlConnection tgxl;
    RadioSetupDialog dialog(&model, nullptr, &tgxl);
    dialog.selectTab(QStringLiteral("Peripherals"));
    auto* clear = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAuth_tgxl_6"));
    auto* status = dialog.findChild<QLabel*>(QStringLiteral("peripheralStatus_tgxl"));
    auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
    auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
    auto* notice = dialog.findChild<QLabel*>(QStringLiteral("peripheralRemovalNotice"));
    if (!clear || !status || !remove || !list || !notice) {
        return false;
    }
    FakePeripheralAuthStore::setBackendAvailable(false);
    clear->click();
    QCoreApplication::processEvents();
    const bool clearExplained = status->text().contains(QStringLiteral("session code cleared"))
        && status->text().contains(QStringLiteral("deletion unconfirmed"));
    remove->click();
    QCoreApplication::processEvents();
    FakePeripheralAuthStore::setBackendAvailable(true);
    return clearExplained && list->count() == 0
        && !AppSettings::instance().contains(QStringLiteral("TGXL_ManualIp"))
        && PeripheralSettings::visibleDeviceIds().value_or(QStringList{}).isEmpty()
        && !notice->isHidden() && notice->text().contains(QStringLiteral("deletion unconfirmed"))
        && notice->accessibleDescription() == notice->text();
}

bool checkFieldDescriptions()
{
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("vkamp")});
    RadioModel model;
    VkampConnection vkamp;
    RadioSetupDialog dialog(&model, nullptr, nullptr, nullptr, nullptr, nullptr,
                            nullptr, nullptr, &vkamp);
    dialog.selectTab(QStringLiteral("Peripherals"));
    auto* address = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_vkamp"));
    auto* port = dialog.findChild<QSpinBox*>(QStringLiteral("peripheralPort_vkamp"));
    if (!address || !port) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        pokeRefresh(model);
        if (address->accessibleDescription() != QStringLiteral("IP address or host name of the VK3AMP amplifier")
            || port->accessibleDescription() != QStringLiteral("TCP control port, 1 to 65535, default 5005")) {
            return false;
        }
    }
    return true;
}

// LP-100A over Radio USB: the chooser follows what the radio reports. Saved in
// Radio mode with the dialog open before any cable is reported, the row is
// dimmed with a reason; once the radio reports a CAT cable, the chooser, the
// Radio USB item and Connect are usable again, with the chooser's own help
// text. Connect asks before changing any cable setting, and only then.
bool checkRadioCableChooser()
{
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("lp100a")});
    PeripheralSettings::setDeviceString(QStringLiteral("Lp100a"), QStringLiteral("ConnectionMode"),
                                        QStringLiteral("Radio"));
    const auto cleanup = qScopeGuard([] { AppSettings::instance().remove(QStringLiteral("Peripherals")); });
    const QString sn = QStringLiteral("ABBDMO0I");
    const QString help = QStringLiteral(
        "The USB cable on the radio this device is plugged into. Connecting sets "
        "that cable to passthrough at the device's serial speed.");
    const QString noCable = QStringLiteral("The radio reports no CAT or passthrough USB cable for the LP-100A.");

    RadioModel model;
    LpMeterConnection meter;
    int configures = 0;
    LpMeterConnection::RadioCableHooks hooks;
    // The radio's view, read from the model as MainWindow's hook does.
    hooks.snapshot = [&model](const QString& serial) {
        LpMeter::CableSnapshot snap;
        const auto& cables = model.usbCableModel().cables();
        const auto it = cables.constFind(serial);
        if (it == cables.constEnd()) {
            return snap;
        }
        snap = {true, it->present, it->type, it->speed, it->dataBits, it->parity, it->stopBits,
                it->flowControl};
        return snap;
    };
    hooks.configure = [&configures](const QString&, const LpMeter::CableChange&) {
        ++configures;
        return true;
    };
    hooks.write = [](const QString&, const QByteArray&) { return true; };
    meter.setRadioCableHooks(std::move(hooks));
    RadioSetupDialog dialog(&model, nullptr, nullptr, nullptr, nullptr, nullptr,
                            nullptr, nullptr, nullptr, &meter);
    dialog.resize(960, 720);
    dialog.show();
    dialog.selectTab(QStringLiteral("Peripherals"));
    QCoreApplication::processEvents();
    auto* mode = dialog.findChild<QComboBox*>(QStringLiteral("peripheralMode_lp100a"));
    auto* chooser = dialog.findChild<QComboBox*>(QStringLiteral("peripheralRadioCable_lp100a"));
    auto* connectButton = dialog.findChild<QPushButton*>(QStringLiteral("peripheralConnect_lp100a"));
    auto* items = mode ? qobject_cast<QStandardItemModel*>(mode->model()) : nullptr;
    if (!mode || !chooser || !connectButton || !items
        || mode->currentData().toString() != QStringLiteral("Radio")) {
        std::fprintf(stderr, "LP-100A Radio USB controls missing or not in Radio mode\n");
        return false;
    }
    QStandardItem* radioItem = items->item(mode->findData(QStringLiteral("Radio")));
    auto state = [&](const char* when) {
        std::fprintf(stderr, "  %s: radioItem=%d chooser=%d items=%d connect=%d\n"
                             "    chooser description=\"%s\"\n    chooser tooltip=\"%s\"\n",
                     when, radioItem && radioItem->isEnabled(), chooser->isEnabled(), chooser->count(),
                     connectButton->isEnabled(), qPrintable(chooser->accessibleDescription()),
                     qPrintable(chooser->toolTip()));
    };
    auto observe = [&model](UsbCableStatusValues value) {
        model.usbCableModel().applyObservation(value);
        pokeRefresh(model);
        QCoreApplication::processEvents();
    };
    auto blockedWithReason = [&] {
        return radioItem && !radioItem->isEnabled() && !chooser->isEnabled() && !connectButton->isEnabled()
            && chooser->accessibleDescription() == help + QStringLiteral(" ") + noCable
            && connectButton->accessibleDescription() == noCable;
    };
    auto usable = [&] {
        return radioItem && radioItem->isEnabled() && chooser->isEnabled() && connectButton->isEnabled()
            && chooser->count() == 1 && chooser->currentData().toString() == sn
            && chooser->accessibleDescription() == help && chooser->toolTip().isEmpty()
            && connectButton->accessibleDescription().isEmpty();
    };

    pokeRefresh(model);
    QCoreApplication::processEvents();
    if (!blockedWithReason()) {
        state("before the radio reports a cable");
        std::fprintf(stderr, "Radio USB was not dimmed, with its reason, before any cable was reported\n");
        return false;
    }

    UsbCableStatusValues cat;
    cat.serial = sn;
    cat.type = QStringLiteral("cat");
    cat.present = true;
    cat.speed = 9600;
    cat.dataBits = 8;
    cat.parity = QStringLiteral("none");
    cat.stopBits = 1;
    cat.flowControl = QStringLiteral("none");
    observe(cat);
    if (!usable()) {
        state("after the radio reports a CAT cable");
        std::fprintf(stderr, "The Radio USB cable chooser stayed dimmed after the radio reported a cable\n");
        return false;
    }

    // Another client retypes it to BIT: an excluded type the radio still
    // reports, so it is not offered back as "not reported by the radio".
    UsbCableStatusValues bit;
    bit.serial = sn;
    bit.type = QStringLiteral("bit");
    observe(bit);
    for (int i = 0; i < chooser->count(); ++i) {
        if (chooser->itemText(i).contains(QStringLiteral("not reported"))) {
            state("after the cable became a BIT cable");
            std::fprintf(stderr, "A reported BIT cable was offered as not reported by the radio\n");
            return false;
        }
    }
    if (chooser->count() != 0 || !blockedWithReason()) {
        state("after the cable became a BIT cable");
        std::fprintf(stderr, "A cable retyped to BIT left Radio USB usable\n");
        return false;
    }
    observe(cat);
    if (!usable()) {
        state("after the cable came back as CAT");
        std::fprintf(stderr, "The Radio USB cable chooser stayed dimmed after the cable came back\n");
        return false;
    }

    // Connect asks whenever any setting would change. Every prompt is answered
    // Cancel, so an unexpected one cannot block the test.
    int prompts = 0;
    QTimer answer;
    answer.setInterval(10);
    QObject::connect(&answer, &QTimer::timeout, [&prompts] {
        for (QWidget* top : QApplication::topLevelWidgets()) {
            if (top->objectName() == QStringLiteral("lp100aRadioCableConfirm") && top->isVisible()) {
                if (auto* cancel = top->findChild<QPushButton*>(QStringLiteral("lp100aRadioCableCancel"))) {
                    ++prompts;
                    cancel->click();
                }
            }
        }
    });
    answer.start();
    struct Ask {
        const char* what;
        UsbCableStatusValues status;
        bool expectPrompt;
    };
    UsbCableStatusValues ready = cat;
    ready.type = QStringLiteral("passthrough");
    ready.speed = 115200;
    UsbCableStatusValues slowPassthrough = ready;
    slowPassthrough.speed = 9600;  // driving some other serial device
    UsbCableStatusValues sevenBits = ready;
    sevenBits.dataBits = 7;
    UsbCableStatusValues unpluggedReady = ready;
    unpluggedReady.present = false;
    for (const Ask& ask : {Ask{"a CAT cable", cat, true},
                           Ask{"a passthrough cable at 9600", slowPassthrough, true},
                           Ask{"a passthrough 115200 7N1 cable", sevenBits, true},
                           Ask{"an unplugged passthrough 115200 8N1 cable", unpluggedReady, false},
                           Ask{"a passthrough 115200 8N1 cable", ready, false}}) {
        observe(ask.status);
        prompts = 0;
        configures = 0;
        connectButton->click();
        QCoreApplication::processEvents();
        const bool prompted = prompts > 0;
        if (prompted != ask.expectPrompt || (prompted && configures != 0)) {
            std::fprintf(stderr, "Connect on %s: prompted=%d (expected %d), cable settings sent=%d\n",
                         ask.what, prompted, ask.expectPrompt, configures);
            return false;
        }
        meter.disconnect();
        pokeRefresh(model);
        QCoreApplication::processEvents();
    }
    return true;
}
} // namespace

// The per-device "Connect automatically" toggle: default on, stored under
// Peripherals.<id>.AutoConnect, reset by Remove, never changed by Connect.
bool checkConnectAutomaticallyToggle()
{
    for (const QString& id : {QStringLiteral("tgxl"), QStringLiteral("pgxl"),
                              QStringLiteral("ag"), QStringLiteral("shackswitch")}) {
        AppSettings::instance().remove(QStringLiteral("Peripherals"));
        AppSettings::instance().setValue("AG_ManualIp", QString());
        AppSettings::instance().setValue("SS_ManualIp", QString());
        PeripheralSettings::setVisibleDeviceIds({});
        RadioModel model;
        TgxlConnection tgxl;
        PgxlConnection pgxl;
        AntennaGeniusModel ag;
        RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl, &ag);
        dialog.selectTab(QStringLiteral("Peripherals"));
        auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        auto* add = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAddButton"));
        auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
        if (!list || !add || !add->menu() || !remove) {
            return false;
        }
        const QString before = AppSettings::instance().value(QStringLiteral("Peripherals")).toString();
        for (QAction* action : add->menu()->actions()) {
            if (action->data().toString() == id) {
                action->trigger();
            }
        }
        // TGXL and PGXL choose the direct link over the radio's relay.
        const QString toggleLabel = id == QStringLiteral("tgxl") || id == QStringLiteral("pgxl")
            ? QStringLiteral("Connect directly when available")
            : QStringLiteral("Connect automatically");
        // Add creates and selects the row and changes nothing else.
        auto* toggle = dialog.findChild<QCheckBox*>(QStringLiteral("peripheralAutoConnect_%1").arg(id));
        if (list->count() != 1 || list->currentRow() != 0 || !toggle || !toggle->isChecked()
            || toggle->text() != toggleLabel
            || toggle->accessibleName().isEmpty() || toggle->accessibleDescription().isEmpty()
            || !PeripheralSettings::autoConnect(id) || storesDismissal()
            || AppSettings::instance().value(QStringLiteral("Peripherals")).toString().contains(
                   QStringLiteral("AutoConnect"))
            || AppSettings::instance().value(QStringLiteral("Peripherals")).toString().size()
                   != QString(before).replace(QStringLiteral("[]"),
                          QStringLiteral("[\"%1\"]").arg(id)).size()) {
            std::fprintf(stderr, "Add did more than create the row, or the toggle lacks its default (%s)\n",
                         qPrintable(id));
            return false;
        }
        toggle->setChecked(false);
        if (PeripheralSettings::autoConnect(id)) {
            return false;
        }
        for (const QString& other : {QStringLiteral("tgxl"), QStringLiteral("pgxl"),
                                     QStringLiteral("ag"), QStringLiteral("shackswitch")}) {
            if (other != id && !PeripheralSettings::autoConnect(other)) {
                return false; // The toggle is per device.
            }
        }
        // Remove asks first; Cancel changes nothing.
        QString asked;
        int confirmations = 0;
        RadioSetupDialog::setRemovalConfirmationHookForTest(
            [&](const QString&, const QString& text) { ++confirmations; asked = text; return false; });
        const auto restore = qScopeGuard([] {
            RadioSetupDialog::setRemovalConfirmationHookForTest(
                [](const QString&, const QString&) { return true; });
        });
        AppSettings::instance().setValue(id == "ag" ? "AG_ManualIp" : id == "shackswitch" ? "SS_ManualIp"
            : id == "tgxl" ? "TGXL_ManualIp" : "PGXL_ManualIp", QStringLiteral("192.0.2.77"));
        remove->click();
        QCoreApplication::processEvents();
        if (confirmations != 1 || list->count() != 1 || toggle->isChecked()
            || PeripheralSettings::autoConnect(id)
            || !asked.contains(toggleLabel)
            || !asked.contains(QStringLiteral("connect again"))
            || remove->isEnabled() == false || !dialog.isEnabled()) {
            std::fprintf(stderr, "Cancel changed state or the confirmation lacks its text (%s)\n",
                         qPrintable(id));
            return false;
        }
        // OK removes the row and returns the toggle to its default, with no
        // suppression key left behind.
        RadioSetupDialog::setRemovalConfirmationHookForTest(
            [&](const QString&, const QString&) { ++confirmations; return true; });
        remove->click();
        QCoreApplication::processEvents();
        if (confirmations != 2 || list->count() != 0 || !PeripheralSettings::autoConnect(id)
            || !toggle->isChecked() || storesDismissal()
            || AppSettings::instance().value(QStringLiteral("Peripherals")).toString().contains(
                   QStringLiteral("AutoConnect"))) {
            std::fprintf(stderr, "Remove did not reset the toggle (%s)\n", qPrintable(id));
            return false;
        }
    }
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    return true;
}

// Off blocks automatic reconnect and discovery connects; an explicit Connect
// still connects and leaves the toggle alone.
bool checkConnectAutomaticallyGates()
{
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    const QString host = QStringLiteral("192.0.2.88");
    const QStringList allIds{QStringLiteral("tgxl"), QStringLiteral("pgxl"),
                             QStringLiteral("ag"), QStringLiteral("shackswitch")};
    // Every other device holds the opposite value, so a wrong key is caught.
    const auto setOnly = [&](const QString& id, bool on) {
        for (const QString& other : allIds) {
            PeripheralSettings::setAutoConnect(other, !on);
        }
        PeripheralSettings::setAutoConnect(id, on);
    };
    for (bool on : {false, true}) {
        for (const QString& id : {QStringLiteral("tgxl"), QStringLiteral("pgxl")}) {
            setOnly(id, on);
            TgxlConnection tgxl;
            PgxlConnection pgxl;
            int opened = 0;
            PeripheralConnectionTestAccess::injectConnect(tgxl, opened);
            PeripheralConnectionTestAccess::injectConnect(pgxl, opened);
            tgxl.setAutoReconnect(true);
            pgxl.setAutoReconnect(true);
            QObject* connection = id == "tgxl" ? static_cast<QObject*>(&tgxl) : static_cast<QObject*>(&pgxl);
            auto* retry = connection->findChild<QTimer*>(id + QStringLiteral("ReconnectTimer"));
            if (!retry) {
                return false;
            }
            if (id == "tgxl") {
                tgxl.autoConnectToTgxl(host, 9010);
            } else {
                pgxl.autoConnectToPgxl(host, 9008);
            }
            opened = 0;
            QMetaObject::invokeMethod(connection, "onError", Qt::DirectConnection,
                Q_ARG(QAbstractSocket::SocketError, QAbstractSocket::ConnectionRefusedError));
            retry->stop();
            QMetaObject::invokeMethod(retry, "timeout", Qt::DirectConnection);
            if (opened != (on ? 1 : 0)) {
                std::fprintf(stderr, "Reconnect ignored the toggle (%s, %d)\n", qPrintable(id), on);
                return false;
            }
            // Explicit Connect always connects and never writes the toggle.
            opened = 0;
            if (id == "tgxl") {
                tgxl.connectToTgxl(host, 9010);
            } else {
                pgxl.connectToPgxl(host, 9008);
            }
            retry->stop();
            if (opened != 1 || PeripheralSettings::autoConnect(id) != on) {
                return false;
            }
        }
        // The shared AG model follows the toggle of the device it is on.
        for (const QString& id : {QStringLiteral("ag"), QStringLiteral("shackswitch")}) {
            setOnly(id, on);
            AntennaGeniusModel ag;
            int opened = 0;
            PeripheralConnectionTestAccess::injectConnect(ag, opened);
            ag.setAutoReconnect(true);
            AgDeviceInfo info;
            info.ip = QHostAddress(host);
            info.port = 9007;
            info.name = id == "ag" ? QStringLiteral("Antenna Genius") : QStringLiteral("ShackSwitch");
            ag.connectToDevice(info);
            opened = 0;
            auto* retry = ag.findChild<QTimer*>(QStringLiteral("agReconnectTimer"));
            if (!retry) {
                return false;
            }
            retry->stop();
            QMetaObject::invokeMethod(retry, "timeout", Qt::DirectConnection);
            if (opened != (on ? 1 : 0)) {
                std::fprintf(stderr, "AG reconnect ignored the toggle (%s, %d)\n", qPrintable(id), on);
                return false;
            }
        }
        // Discovery connects honour the toggle: the AG applet for an AG, the
        // ShackSwitch applet for a ShackSwitch.
        for (const QString& id : {QStringLiteral("ag"), QStringLiteral("shackswitch")}) {
            setOnly(id, on);
            AntennaGeniusModel ag;
            int opened = 0;
            PeripheralConnectionTestAccess::injectConnect(ag, opened);
            AgDeviceInfo info;
            info.ip = QHostAddress(host);
            info.port = 9007;
            info.serial = QStringLiteral("serial-%1").arg(id);
            info.name = id == "ag" ? QStringLiteral("Antenna Genius") : QStringLiteral("ShackSwitch");
            AntennaGeniusApplet agApplet;
            ShackSwitchApplet ssApplet;
            agApplet.setModel(&ag);
            ssApplet.setModel(&ag);
            emit ag.deviceDiscovered(info);
            if (opened != (on ? 1 : 0)) {
                std::fprintf(stderr, "Discovery ignored the toggle (%s, %d)\n", qPrintable(id), on);
                return false;
            }
        }
    }
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    return true;
}

// What Setup shows follows the device's explicit status, never text, and the
// page is signal-driven (no presentation timer).
// Pixels of exactly the color a theme token resolves to, in the list as
// painted: the connection-source dot is drawn in its token, solid at its core.
int pixelsOfToken(QWidget* widget, const char* token)
{
    const QColor color = AetherSDR::ThemeManager::instance().color(QString::fromLatin1(token));
    const QImage image = widget->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    int n = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixel(x, y) == color.rgb()) {
                ++n;
            }
        }
    }
    return n;
}

bool checkStatusPresentation()
{
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("tgxl")});
    RadioModel model;
    TgxlConnection tgxl;
    PgxlConnection pgxl;
    RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl);
    dialog.selectTab(QStringLiteral("Peripherals"));
    dialog.show();
    auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
    auto* status = dialog.findChild<QLabel*>(QStringLiteral("peripheralStatus_tgxl"));
    auto* add = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAddButton"));
    if (!list || !status || !add || !add->menu() || list->count() != 1
        || dialog.findChild<QTimer*>(QStringLiteral("peripheralPresentationTimer"))) {
        return false;
    }

    // The detail status is always visible and carries the accessible state.
    if (!status->isVisible() || status->text() != QStringLiteral("Not connected")
        || status->accessibleName().isEmpty()
        || status->accessibleDescription() != status->text()
        || !list->item(0)->text().contains(QStringLiteral("OFFLINE"))
        || list->item(0)->text().contains(QStringLiteral("Needs attention"))) {
        std::fprintf(stderr, "Idle status not shown on the detail page\n");
        return false;
    }
    // The dot before the source word follows the connection: OFFLINE orange,
    // RADIO amber, DIRECT green. Each state is read against the other two.
    {
        using PeripheralConnectionSource::Source;
        struct Expect {
            Source source; const char* word; const char* on; const char* off1; const char* off2;
        };
        RadioSetupDialog::PeripheralLinkProbes original;
        bool saved = false;
        for (const Expect e : {Expect{Source::Offline, "OFFLINE", "color.accent.offline",
                                      "color.accent.success", "color.accent.warning"},
                               Expect{Source::Radio, "RADIO", "color.accent.warning",
                                      "color.accent.success", "color.accent.offline"},
                               Expect{Source::Direct, "DIRECT", "color.accent.success",
                                      "color.accent.warning", "color.accent.offline"}}) {
            // The refresh derives the source from the link probes: connected
            // is DIRECT, relayed by the radio is RADIO, neither is OFFLINE.
            auto previous = dialog.swapPeripheralLinkForTest(
                QStringLiteral("tgxl"),
                {[e] { return e.source == Source::Direct; },
                 [e] { return e.source == Source::Radio; }});
            if (!saved) {
                original = std::move(previous);
                saved = true;
            }
            pokeRefresh(model);
            QCoreApplication::processEvents();
            const int on = pixelsOfToken(list, e.on);
            if (!list->item(0)->text().endsWith(QLatin1String(e.word)) || on <= 0 || pixelsOfToken(list, e.off1) != 0 || pixelsOfToken(list, e.off2) != 0) {
                std::fprintf(stderr, "Source dot not drawn in %s (%d pixels): %s\n",
                             e.on, on, qPrintable(list->item(0)->text()));
                return false;
            }
        }
        dialog.swapPeripheralLinkForTest(QStringLiteral("tgxl"), std::move(original));
        pokeRefresh(model);
    }
    // A message that happens to start with "Error:" or hold a dash changes nothing
    // by itself; only the explicit attention does.
    dialog.editPeripheralStatusForTest(QStringLiteral("tgxl"), [](PeripheralDeviceStatus& state) {
        state.note = QStringLiteral("Error: looks like one — but is only a note");
    });
    pokeRefresh(model);
    if (list->item(0)->text().contains(QStringLiteral("Needs attention"))) {
        return false;
    }
    dialog.editPeripheralStatusForTest(QStringLiteral("tgxl"), [](PeripheralDeviceStatus& state) {
        state = PeripheralDeviceStatus{};
        state.attention = Attention::CredentialError;
        state.message = QStringLiteral("Stored code needs your attention");
    });
    const QString nameBefore = status->accessibleName();
    pokeRefresh(model);
    if (!list->item(0)->text().contains(QStringLiteral("Needs attention"))
        || status->text() != QStringLiteral("Stored code needs your attention")
        || status->accessibleName() == nameBefore
        || !status->accessibleName().contains(QStringLiteral("needs attention"))) {
        std::fprintf(stderr, "Attention was not carried to the list and detail status\n");
        return false;
    }
    // A disabled Add entry shows and speaks why.
    bool sawDisabled = false;
    for (QAction* action : add->menu()->actions()) {
        QMetaObject::invokeMethod(add->menu(), "aboutToShow");
        if (action->data().toString() == QStringLiteral("tgxl")) {
            sawDisabled = !action->isEnabled()
                && action->text().contains(QStringLiteral("already added"))
                && !action->statusTip().isEmpty();
        } else if (action->isEnabled() && action->text().contains(QStringLiteral("already added"))) {
            return false;
        }
    }
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    return sawDisabled;
}

bool checkAgAntennaStatusLabel()
{
    AntennaGeniusModel model;
    AntennaGeniusApplet applet;
    applet.setModel(&model, AntennaGeniusApplet::Discovery::Skip);
    QWidget* header = applet.findChild<QWidget*>(QStringLiteral("agPortAHeader"));
    if (!header) {
        return false;
    }

    AntennaGeniusModelTestAccess::markConnected(model);
    AntennaGeniusModelTestAccess::setPortAntennaStatus(model, 1, 1);
    if (header->accessibleDescription() != QStringLiteral("Beam")) {
        return false;
    }

    AntennaGeniusModelTestAccess::setPortAntennaStatus(model, 1, 2);
    return header->accessibleDescription() == QStringLiteral("RX:Beam  TX:Vertical");
}

bool checkAgAccessibility()
{
    AntennaGeniusModel model;
    AntennaGeniusApplet applet;
    applet.setModel(&model, AntennaGeniusApplet::Discovery::Skip);
    QHash<QString, QWidget*> named;
    for (QWidget* widget : applet.findChildren<QWidget*>()) {
        named.insert(widget->accessibleName(), widget);
    }
    const QStringList expected{
        "Antenna Genius status", "Antenna Genius Port A", "Antenna Genius Port B",
        "Port A band", "Port B band",
        "Port A band source", "Port B band source",
    };
    for (const QString& name : expected) {
        if (!named.contains(name)) {
            std::fprintf(stderr, "Missing Antenna Genius accessible name: %s\n", qPrintable(name));
            return false;
        }
    }
    QWidget* status = named.value("Antenna Genius status");
    // Offline, the applet says where to connect; connected, the line is hidden.
    if (status->isHidden() || !status->accessibleDescription().contains("Peripherals")) {
        return false;
    }

    static QObject* watched = nullptr;
    static QStringList announcements;
    watched = &applet;
    announcements.clear();
    const bool wasActive = QAccessible::isActive();
    const QAccessible::UpdateHandler previous =
        QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
            if (event->object() == watched && event->type() == QAccessible::Announcement) {
                const auto* message = static_cast<QAccessibleAnnouncementEvent*>(event);
                if (message->politeness() == QAccessible::AnnouncementPoliteness::Polite) {
                    announcements.append(message->message());
                }
            }
        });
    const auto restoreAccessibility = qScopeGuard([&] {
        watched = nullptr;
        QAccessible::installUpdateHandler(previous);
        QAccessible::setActive(wasActive);
    });
    QAccessible::setActive(true);

    AntennaGeniusModelTestAccess::markConnected(model);
    AntennaGeniusModelTestAccess::setDeviceName(model, QStringLiteral("Fixture"));
    emit model.connected();
    emit model.deviceDiscovered(model.connectedDevice());
    applet.show();
    if (status->accessibleDescription() != "Connected — Fixture v" || !status->isHidden()) {
        return false;
    }
    AntennaGeniusModelTestAccess::setPortAntennaStatus(model, 1, 1);
    AntennaGeniusModelTestAccess::setPortAntennaStatus(model, 1, 1);
    AntennaGeniusModelTestAccess::setPortAntennaStatus(model, 1, 2);
    AntennaGeniusModelTestAccess::setPortAntennaStatus(model, 1, 2, 6);
    const bool portDescribed = named.value("Port A band")->accessibleDescription().startsWith("20m")
        && named.value("Antenna Genius Port A")->accessibleDescription() == "RX:Beam  TX:Vertical";
    emit model.connectionError(QStringLiteral("No response"));
    const bool errorShown = !status->isHidden();
    emit model.disconnected();
    AntennaGeniusModelTestAccess::setDeviceName(model, QStringLiteral("ShackSwitch"));
    emit model.connected();
    emit model.connectionError(QStringLiteral("No response"));
    emit model.disconnected();
    return portDescribed && errorShown && !status->isHidden()
        && announcements == QStringList{
            "Connected — Fixture v", "Port A band: 40m. Port A antenna: Beam",
            "Port A antenna: RX:Beam  TX:Vertical", "Port A band: 20m",
            "Error: No response", "Disconnected",
        };
}

bool checkAgAntennaSelectionMode()
{
    AppSettings::instance().remove(QStringLiteral("AntennaGenius"));
    AppSettings::instance().remove(QStringLiteral("AG_SplitRxTxMode"));
    const auto cleanup = qScopeGuard([] {
        AppSettings::instance().remove(QStringLiteral("AntennaGenius"));
        AppSettings::instance().remove(QStringLiteral("AG_SplitRxTxMode"));
    });
    AntennaGeniusModel model;
    QStringList commands;
    AntennaGeniusModelTestAccess::prepareSelectionMode(model, commands);
    model.setSplitRxTxMode(true);
    AntennaGeniusApplet applet;
    applet.setModel(&model, AntennaGeniusApplet::Discovery::Skip);
    emit model.antennasChanged();

    QCheckBox* split = applet.findChild<QCheckBox*>(QStringLiteral("agSplitRxTxMode"));
    const bool initializedFromModel = split && split->isChecked();
    if (split)
        split->setChecked(false);
    QPushButton* bothButton = applet.findChild<QPushButton*>(QStringLiteral("agPort1RxAntenna2"));
    QPushButton* rxOnlyButton = applet.findChild<QPushButton*>(QStringLiteral("agPort1RxAntenna3"));
    QPushButton* txBothButton = applet.findChild<QPushButton*>(QStringLiteral("agPort1TxAntenna2"));
    QPushButton* port2Button = applet.findChild<QPushButton*>(QStringLiteral("agPort2RxAntenna2"));
    QPushButton* port2TxButton = applet.findChild<QPushButton*>(QStringLiteral("agPort2TxAntenna1"));
    // One row per antenna: Port A's buttons, the name, Port B's buttons.
    auto* name = applet.findChild<QLabel*>(QStringLiteral("agAntennaName2"));
    if (!split || split->isChecked() || !bothButton || !rxOnlyButton || !txBothButton
        || !port2Button || !port2TxButton
        || !rxOnlyButton->isEnabled() || !name
        || rxOnlyButton->accessibleName() != QStringLiteral("Port A receive antenna Receive-only")
        || txBothButton->accessibleName() != QStringLiteral("Port A transmit antenna Both")
        || port2Button->accessibleName() != QStringLiteral("Port B receive antenna Both")
        || !txBothButton->isHidden() || bothButton->text() != QStringLiteral("A")
        || port2Button->text() != QStringLiteral("B")) {
        return false;
    }

    applet.resize(248, 400);
    applet.show();
    const auto place = [&applet](const QWidget* w) {
        return QRect(w->mapTo(&applet, QPoint(0, 0)), w->size());
    };
    QApplication::processEvents();
    const auto inOneRow = [&place](const QList<QWidget*>& widgets) {
        for (int i = 1; i < widgets.size(); ++i) {
            if (place(widgets[i]).top() != place(widgets[0]).top()
                || place(widgets[i]).left() <= place(widgets[i - 1]).right()) {
                return false;
            }
        }
        return true;
    };
    if (!inOneRow({bothButton, name, port2Button})
        || place(split).top() <= place(rxOnlyButton).bottom() || !bothButton->isEnabled()) {
        return false;
    }

    rxOnlyButton->click();
    const bool pendingSelectionNotShown = !rxOnlyButton->isChecked();
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=MANUAL band=5 rxant=3 txant=1 tx=0 inhibit=0"));
    const bool rxOnlyDefaultSelection = commands.size() == 1
        && commands.constLast().contains(QStringLiteral("port set 1 rxant=3 txant=1"))
        && model.portA().rxAntenna == 3 && model.portA().txAntenna == 1
        && rxOnlyButton->isChecked();
    rxOnlyButton->click();
    const bool pendingClearNotShown = rxOnlyButton->isChecked();
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=MANUAL band=5 rxant=0 txant=0 tx=0 inhibit=0"));
    const bool clearsByRx = commands.size() == 2
        && model.portA().rxAntenna == 0 && !rxOnlyButton->isChecked();

    bothButton->click();
    const bool pendingCoupledSelectionNotShown = !bothButton->isChecked();
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=MANUAL band=5 rxant=2 txant=2 tx=0 inhibit=0"));
    const bool coupled = commands.size() == 3
        && commands.constLast().contains(QStringLiteral("port set 1 rxant=2 txant=2"))
        && model.portA().rxAntenna == 2 && model.portA().txAntenna == 2
        && bothButton->isChecked();
    const QRect nameBeforeSplit = place(name);
    split->setChecked(true);
    const bool splitEnabled = model.splitRxTxMode() && rxOnlyButton->isEnabled()
        && !txBothButton->isHidden();
    // A disabled button carries its reason to a screen reader, not only in the tooltip.
    QPushButton* txRxOnlyButton =
        applet.findChild<QPushButton*>(QStringLiteral("agPort1TxAntenna3"));
    const bool disabledReasonDescribed = txRxOnlyButton && !txRxOnlyButton->isEnabled()
        && txRxOnlyButton->accessibleDescription().contains(QStringLiteral("not permitted for TX"));
    QApplication::processEvents();
    // Each port's button is halved in place: RX on the left, TX on the right.
    auto* port2TxHalf = applet.findChild<QPushButton*>(QStringLiteral("agPort2TxAntenna2"));
    const bool splitGridLayout = port2TxHalf && place(name) == nameBeforeSplit
        && inOneRow({bothButton, txBothButton, name, port2Button, port2TxHalf})
        && place(txBothButton).left() == place(bothButton).right() + 1
        && bothButton->text() == QStringLiteral("RX")
        && txBothButton->text() == QStringLiteral("TX");
    rxOnlyButton->click();
    const bool pendingSplitSelectionNotShown = !rxOnlyButton->isChecked();
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=MANUAL band=5 rxant=3 txant=2 tx=0 inhibit=0"));
    const bool splitSelection = commands.size() == 4
        && commands.constLast().contains(QStringLiteral("port set 1 rxant=3 txant=2"))
        && model.portA().rxAntenna == 3 && model.portA().txAntenna == 2
        && rxOnlyButton->isChecked() && txBothButton->isChecked();
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 2 auto=1 source=MANUAL band=0 rxant=0 txant=0 tx=0 inhibit=0"));
    const bool unknownBandTxBlocked = !port2TxButton->isEnabled()
        && port2TxButton->accessibleDescription().contains(QStringLiteral("known band"));
    QLabel* connectionStatus = applet.findChild<QLabel*>(QStringLiteral("agConnectionStatus"));
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=MANUAL band=5 rxant=3 txant=2 tx=1 inhibit=0"));
    const int commandsBeforeKeyedPick = commands.size();
    // The refusal is also announced politely, from the applet.
    static QObject* announcementSource = nullptr;
    static QStringList politeAnnouncements;
    announcementSource = &applet;
    politeAnnouncements.clear();
    const bool accessibilityWasActive = QAccessible::isActive();
    const QAccessible::UpdateHandler previousUpdateHandler =
        QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
            if (event->type() != QAccessible::Announcement
                || event->object() != announcementSource)
                return;
            const auto* announcement = static_cast<QAccessibleAnnouncementEvent*>(event);
            if (announcement->politeness() == QAccessible::AnnouncementPoliteness::Polite)
                politeAnnouncements.append(announcement->message());
        });
    QAccessible::setActive(true);
    model.selectRxAntenna(1, 2);
    QAccessible::installUpdateHandler(previousUpdateHandler);
    QAccessible::setActive(accessibilityWasActive);
    const bool keyedPickRefused = connectionStatus
        && !connectionStatus->isHidden()
        && connectionStatus->text() == QStringLiteral("Antenna can't change while transmitting.")
        && commands.size() == commandsBeforeKeyedPick
        && politeAnnouncements
            == QStringList{QStringLiteral("Antenna can't change while transmitting.")};

    commands.clear();
    if (applet.toggleAutoFromShortcut(1) || applet.selectAntennaFromShortcut(1, 99)
        || applet.cycleAntennaFromShortcut(3)) {
        return false;
    }
    applet.selectAntennaFromShortcut(1, 3);
    if (!commands.isEmpty()) {
        return false;
    }
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 2 auto=1 source=MANUAL band=5 rxant=1 txant=1 tx=0"));
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=MANUAL band=5 rxant=3 txant=2 tx=0"));
    if (!applet.selectAntennaFromShortcut(1, 3) || !applet.cycleAntennaFromShortcut(1)) {
        return false;
    }
    if (commands.size() != 1 || !commands.constLast().contains("port set 1 rxant=2 txant=2")) {
        return false;
    }
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=MANUAL band=5 rxant=2 txant=2 tx=0"));
    applet.selectAntennaFromShortcut(2, 3);
    applet.toggleAutoFromShortcut(2);
    const bool shortcutsUsePortAndPreserveTx = commands.size() == 3
        && commands[1].contains("port set 2 rxant=3 txant=1")
        && commands[2].contains("port set 2 auto=0");

    // An antenna with no TX or RX band has no row and no shortcut, unless a
    // port is on it. Antenna 4 has none, 5 only TX, 6 only RX outside the bands.
    const quint16 band5 = quint16(1U << 5);
    AntennaGeniusModelTestAccess::setAntennas(model, {
        {2, QStringLiteral("Both"), band5, band5, 0}, {4, QStringLiteral("Unused"), 0, 0, 0},
        {5, QStringLiteral("TX"), band5, 0, 0}, {6, QStringLiteral("Wire"), 0, 1, 0}});
    const auto rowShown = [&applet](int id) {
        auto* label = applet.findChild<QLabel*>(QStringLiteral("agAntennaName%1").arg(id));
        auto* a = applet.findChild<QPushButton*>(QStringLiteral("agPort1RxAntenna%1").arg(id));
        auto* b = applet.findChild<QPushButton*>(QStringLiteral("agPort2RxAntenna%1").arg(id));
        return label && a && b && label->isVisible() && a->isVisible() && b->isVisible();
    };
    commands.clear();
    bool unusedHidden = rowShown(2) && !rowShown(4) && rowShown(5) && rowShown(6)
        && !applet.selectAntennaFromShortcut(1, 4) && commands.isEmpty();
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 2 auto=1 source=MANUAL band=5 rxant=4 txant=0 tx=0"));
    unusedHidden = unusedHidden && rowShown(4);
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 2 auto=1 source=MANUAL band=5 rxant=0 txant=0 tx=0"));
    unusedHidden = unusedHidden && !rowShown(4);
    // Bit 0 is "no band": a new device permits only that, so the hint still shows.
    AntennaGeniusModelTestAccess::setAntennas(model, {{4, QStringLiteral("Unused"), 0, 1, 0}});
    unusedHidden = unusedHidden && connectionStatus->isVisible()
        && connectionStatus->text().contains(QStringLiteral("No antenna has any bands"));
    if (!unusedHidden) {
        std::fprintf(stderr, "AG applet: antennas without bands are not hidden correctly\n");
        return false;
    }

    // The top tile is the port's band source, not its antenna selection.
    auto* tile = applet.findChild<QWidget*>(QStringLiteral("agPortAHeader"))->findChild<QPushButton*>();
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=FLEX band=5 rxant=0 txant=0 tx=0"));
    bool tileOk = tile->text() == QStringLiteral("FLEX · AUTO");
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=0 source=FLEX band=5 rxant=0 txant=0 tx=0"));
    tileOk = tileOk && tile->text() == QStringLiteral("FLEX")
        && tile->toolTip().contains(QStringLiteral("Band source detection is off"));
    // Clicking it opens the choice of sources; the pick is sent, unless keyed.
    const auto pick = [&](const char* source) {
        commands.clear();
        tile->click();
        auto* menu = applet.findChild<QMenu*>(QStringLiteral("agSourceMenu"));
        auto* flex = menu ? menu->findChild<QAction*>(QStringLiteral("agSourceFLEX")) : nullptr;
        auto* action = menu ? menu->findChild<QAction*>(QLatin1String(source)) : nullptr;
        if (!flex || !flex->isChecked() || !action || menu->actions().size() != 5) {
            return QString();
        }
        action->trigger();
        delete menu;
        return commands.isEmpty() ? QStringLiteral("none") : QString(commands.constLast()).section(QLatin1Char('|'), 1).trimmed();
    };
    tileOk = tileOk && pick("agSourceAUTO") == QStringLiteral("port set 1 auto=1 source=AUTO")
        && pick("agSourceBCD") == QStringLiteral("port set 1 auto=0 source=BCD")
        && pick("agSourceMANUAL") == QStringLiteral("port set 1 auto=0 source=MANUAL band=5");
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=0 source=FLEX band=5 rxant=0 txant=0 tx=1"));
    tileOk = tileOk && pick("agSourceBCD") == QStringLiteral("none");
    // The band tile offers the bands only while the port is steered by hand.
    auto* bandA = applet.findChild<QPushButton*>(QStringLiteral("agPort1Band"));
    tileOk = tileOk && !bandA->isEnabled();
    const auto pickBand = [&](const char* state) {
        AntennaGeniusModelTestAccess::processStatus(model, QString::fromLatin1(state));
        commands.clear();
        bandA->click();
        auto* menu = applet.findChild<QMenu*>(QStringLiteral("agBandMenu"));
        auto* now = menu ? menu->findChild<QAction*>(QStringLiteral("agBand5")) : nullptr;
        if (!now || !now->isChecked()) {
            return QString();
        }
        menu->findChild<QAction*>(QStringLiteral("agBand0"))->trigger();
        delete menu;
        return commands.isEmpty() ? QStringLiteral("none") : QString(commands.constLast()).section(QLatin1Char('|'), 1).trimmed();
    };
    tileOk = tileOk && pickBand("port 1 auto=0 source=MANUAL band=5 rxant=0 txant=0 tx=0")
            == QStringLiteral("port set 1 auto=0 source=MANUAL band=0")
        && pickBand("port 1 auto=0 source=MANUAL band=5 rxant=0 txant=0 tx=1") == QStringLiteral("none");
    // Port A's band can be inferred from the radio; that explains no inhibit.
    auto* bandB = applet.findChild<QWidget*>(QStringLiteral("agPortBHeader"))->findChild<QPushButton*>(QStringLiteral("agPort2Band"));
    AntennaGeniusModelTestAccess::setPortAReportsNoBand(model, 5);
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 2 auto=1 source=MANUAL band=5 rxant=0 txant=0 tx=0 inhibit=1"));
    tileOk = tileOk && model.effectiveBand(1) == 5
        && !bandB->toolTip().contains(QStringLiteral("both ports"));
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 1 auto=1 source=MANUAL band=5 rxant=0 txant=0 tx=0"));
    tileOk = tileOk && bandB->toolTip().contains(QStringLiteral("both ports"));
    if (!tileOk) {
        std::fprintf(stderr, "AG applet: band source tile or inhibit reason is wrong\n");
        return false;
    }

    return initializedFromModel && pendingSelectionNotShown && rxOnlyDefaultSelection
        && pendingClearNotShown && clearsByRx
        && pendingCoupledSelectionNotShown && coupled && splitEnabled
        && splitGridLayout && pendingSplitSelectionNotShown && splitSelection
        && unknownBandTxBlocked && keyedPickRefused && disabledReasonDescribed
        && shortcutsUsePortAndPreserveTx;
}

// A ShackSwitch shows and announces a refused pick on its own status line, and
// its dummy-load reroute waits for tx=0 instead of being dropped.
// A second Antenna Genius, or one found after a ShackSwitch, can be chosen
// without knowing its address.
bool checkAgDiscoveredDevices()
{
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    AppSettings::instance().remove(QStringLiteral("AG_ManualIp"));
    AppSettings::instance().remove(QStringLiteral("AG_ManualPort"));
    const auto cleanup = qScopeGuard([] {
        AppSettings::instance().remove(QStringLiteral("AG_ManualIp"));
        AppSettings::instance().remove(QStringLiteral("AG_ManualPort"));
    });
    const auto device = [](const char* name, const char* serial, const char* ip, quint16 port) {
        AgDeviceInfo info;
        info.name = QString::fromLatin1(name);
        info.serial = QString::fromLatin1(serial);
        info.ip = QHostAddress(QString::fromLatin1(ip));
        info.port = port;
        return info;
    };
    RadioModel radio;
    AntennaGeniusModel ag;
    QStringList connects;
    AntennaGeniusModelTestAccess::setConnectTransport(ag, [&connects](const QString& host, quint16 port) {
        connects.append(QStringLiteral("%1:%2").arg(host).arg(port));
    });
    AntennaGeniusApplet applet;
    applet.setModel(&ag, AntennaGeniusApplet::Discovery::Skip);
    RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, &ag);
    dialog.selectTab(QStringLiteral("Peripherals"));
    auto* found = dialog.findChild<QComboBox*>(QStringLiteral("peripheralDiscovered_ag"));
    auto* address = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_ag"));
    auto* port = dialog.findChild<QSpinBox*>(QStringLiteral("peripheralPort_ag"));
    if (!found || !address || !port || found->isEnabled()
        || !found->accessibleDescription().contains(QStringLiteral("No Antenna Genius found"))) {
        return false;
    }
    AntennaGeniusModelTestAccess::discover(ag, device("ShackSwitch", "SS-1", "192.0.2.9", 9007));
    if (!connects.isEmpty() || found->isEnabled()) {
        return false;
    }
    AntennaGeniusModelTestAccess::discover(ag, device("First", "00-01", "192.0.2.10", 9007));
    AntennaGeniusModelTestAccess::discover(ag, device("Second", "00-02", "192.0.2.11", 9107));
    AntennaGeniusModelTestAccess::discover(ag, device("Typed", "manual-192.0.2.12", "192.0.2.12", 9007));
    // Only the first Antenna Genius connects by itself; both are offered.
    if (connects != QStringList{QStringLiteral("192.0.2.10:9007")} || !found->isEnabled()
        || found->count() != 3 || found->itemText(2) != QStringLiteral("Second (192.0.2.11)")) {
        return false;
    }
    found->setCurrentIndex(2);
    if (address->text() != QStringLiteral("192.0.2.11") || port->value() != 9107
        || !address->isModified() || found->currentIndex() != 2) {
        return false;
    }
    address->setText(QStringLiteral("192.0.2.50"));
    return found->currentIndex() == 0;
}

bool checkShackSwitchRefusal()
{
    AppSettings::instance().remove(QStringLiteral("AntennaGenius"));
    AppSettings::instance().setValue(QStringLiteral("SS_DummyLoadAnt"), 3);
    const auto cleanup = qScopeGuard([] {
        AppSettings::instance().remove(QStringLiteral("AntennaGenius"));
        AppSettings::instance().remove(QStringLiteral("SS_DummyLoadAnt"));
    });
    const QString sentence = QStringLiteral("Antenna can't change while transmitting.");
    AntennaGeniusModel model;
    QStringList commands;
    AntennaGeniusModelTestAccess::prepareSelectionMode(model, commands);
    AntennaGeniusModelTestAccess::setDeviceName(model, QStringLiteral("ShackSwitch"));
    AntennaGeniusApplet agApplet;
    agApplet.setModel(&model);
    ShackSwitchApplet applet;
    applet.setModel(&model);
    emit model.antennasChanged();
    QLabel* status = applet.findChild<QLabel*>(QStringLiteral("ssConnectionStatus"));
    QLabel* agStatus = agApplet.findChild<QLabel*>(QStringLiteral("agConnectionStatus"));
    if (!status || !agStatus) {
        std::fprintf(stderr, "ShackSwitch or AG status label missing\n");
        return false;
    }

    // Both ports on antenna 1 while B is keyed: the reroute waits.
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 2 auto=1 source=MANUAL band=5 rxant=1 txant=0 tx=1 inhibit=0"));
    const bool rerouteWaitsWhileKeyed = commands.isEmpty();

    static QObject* announcementSource = nullptr;
    static QStringList politeAnnouncements;
    announcementSource = status;
    politeAnnouncements.clear();
    const bool accessibilityWasActive = QAccessible::isActive();
    const QAccessible::UpdateHandler previousUpdateHandler =
        QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
            if (event->type() != QAccessible::Announcement)
                return;
            const auto* announcement = static_cast<QAccessibleAnnouncementEvent*>(event);
            if (announcement->politeness() == QAccessible::AnnouncementPoliteness::Polite)
                politeAnnouncements.append(
                    (event->object() == announcementSource ? QStringLiteral("ss:")
                                                           : QStringLiteral("other:"))
                    + announcement->message());
        });
    QAccessible::setActive(true);
    model.selectAntenna(2, 2); // A manual pick while keyed.
    QAccessible::installUpdateHandler(previousUpdateHandler);
    QAccessible::setActive(accessibilityWasActive);
    const bool manualPickRefused = commands.isEmpty() && status->text() == sentence
        && agStatus->text() != sentence
        && politeAnnouncements == QStringList{QStringLiteral("ss:") + sentence};

    // tx=0 with the conflict still there: the reroute is sent now.
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 2 auto=1 source=MANUAL band=5 rxant=1 txant=0 tx=0 inhibit=0"));
    const bool reroutedAfterTx = commands.size() == 1
        && commands.constLast().contains(QStringLiteral("port set 2 rxant=3"));
    // Sent once per conflict, not on every status before the switch confirms.
    AntennaGeniusModelTestAccess::processStatus(
        model, QStringLiteral("port 2 auto=1 source=MANUAL band=5 rxant=1 txant=0 tx=0 inhibit=0"));
    const bool sentOnce = commands.size() == 1;

    if (!rerouteWaitsWhileKeyed || !manualPickRefused || !reroutedAfterTx || !sentOnce) {
        std::fprintf(stderr, "ShackSwitch refusal: waits=%d refused=%d (\"%s\", %lld) rerouted=%d once=%d\n",
                     rerouteWaitsWhileKeyed, manualPickRefused, qPrintable(status->text()),
                     static_cast<long long>(politeAnnouncements.size()), reroutedAfterTx, sentOnce);
        return false;
    }
    return true;
}

bool checkKpa500NetworkSetup()
{
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    PeripheralSettings::setVisibleDeviceIds({QStringLiteral("kpa500")});
    PeripheralSettings::setDeviceString("Kpa500", "SerialPort", "COM4");
    PeripheralSettings::setDeviceInt("Kpa500", "BaudRate", 38400);
    PeripheralSettings::setDeviceString("Kpa500", "ManualIp", "amp.example.test");
    PeripheralSettings::setDeviceInt("Kpa500", "ManualPort", 4200);
    PeripheralSettings::setAutoConnect("kpa500", false);
    RadioModel model;
    Kpa500Connection amp;
    {
        RadioSetupDialog dialog(&model, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr, nullptr, nullptr, &amp);
        dialog.selectTab(QStringLiteral("Peripherals"));
        auto* mode = dialog.findChild<QComboBox*>("peripheralMode_kpa500");
        auto* host = dialog.findChild<QLineEdit*>("peripheralNetworkHost_kpa500");
        auto* ports = dialog.findChild<QStackedWidget*>("peripheralPort_kpa500");
        auto* info = dialog.findChild<QLabel*>("peripheralDeviceInfo_kpa500");
        auto* automatic = dialog.findChild<QCheckBox*>("peripheralAutoConnect_kpa500");
        if (!mode || !host || !ports || !info || !automatic || automatic->isChecked()
            || host->text() != "amp.example.test" || amp.isConnected() || amp.isConnecting()
            || !info->text().contains("Not reported")) {
            return false;
        }
#ifdef HAVE_SERIALPORT
        if (mode->currentData().toString() != "Serial") { return false; }
        auto* baud = dialog.findChild<QComboBox*>("peripheralBaud_kpa500");
        if (!baud || baud->currentData().toInt() != 38400) { return false; }
#endif
        dialog.revealKpa500AdvancedSettings();
        auto* advanced = dialog.findChild<QPushButton*>("peripheralAdvanced_kpa500");
        auto* maintenance = dialog.findChild<QWidget*>("kpa500Advanced");
        auto* backup = dialog.findChild<QPushButton*>("kpaSaveBackup");
        auto* banner = dialog.findChild<QPushButton*>("kpaWriteBanner");
        if (!advanced || !advanced->isChecked() || !maintenance || maintenance->isHidden()
            || !backup || backup->isEnabled() || !banner || banner->isEnabled()) {
            return false;
        }
        mode->setCurrentIndex(mode->findData("Network"));
        auto* tcpPort = qobject_cast<QSpinBox*>(ports->currentWidget());
        if (!tcpPort || tcpPort->value() != 4200
            || PeripheralSettings::deviceString("Kpa500", "ConnectionMode") != "Network"
            || PeripheralSettings::deviceString("Kpa500", "SerialPort") != "COM4"
            || PeripheralSettings::deviceInt("Kpa500", "BaudRate") != 38400) {
            return false;
        }
        dialog.editPeripheralStatusForTest("kpa500", [](PeripheralDeviceStatus& state) {
            state.connecting = true;
        });
        pokeRefresh(model);
        auto* connect = dialog.findChild<QPushButton*>("peripheralConnect_kpa500");
        if (!connect || connect->text() != "Cancel" || mode->isEnabled() || host->isEnabled()) {
            return false;
        }
        dialog.editPeripheralStatusForTest("kpa500", [](PeripheralDeviceStatus& state) {
            state.connecting = false;
        });
        pokeRefresh(model);
        if (!mode->isEnabled() || !host->isEnabled() || connect->text() != "Connect") {
            return false;
        }
    }
    RadioSetupDialog reopened(&model, nullptr, nullptr, nullptr, nullptr, nullptr,
                              nullptr, nullptr, nullptr, nullptr, nullptr, &amp);
    reopened.selectTab(QStringLiteral("Peripherals"));
    auto* restoredMode = reopened.findChild<QComboBox*>("peripheralMode_kpa500");
    const bool ok = restoredMode && restoredMode->currentData().toString() == "Network"
        && !amp.isConnected() && !amp.isConnecting() && !PeripheralSettings::autoConnect("kpa500");
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    return ok;
}

int checkInteraction(QApplication& app)
{
    AppSettings::instance().remove(QStringLiteral("Peripherals"));
    PeripheralSettings::setDeviceInt(QStringLiteral("Vkamp"), QStringLiteral("Variant"), 1);
    PeripheralSettings::setDeviceInt(QStringLiteral("Lp100a"), QStringLiteral("RangeHighW"), 3000);
    PeripheralSettings::setDeviceString(QStringLiteral("Vkamp"), QStringLiteral("ManualIp"),
                                        QStringLiteral("192.0.2.20"));
    PeripheralSettings::setDeviceString(QStringLiteral("Lp100a"), QStringLiteral("ConnectionMode"),
                                        QStringLiteral("Radio"));
    PeripheralSettings::setDeviceString(QStringLiteral("Lp100a"), QStringLiteral("RadioCable"),
                                        QStringLiteral("ABBDMO0I"));
    PeripheralSettings::setDeviceInt(QStringLiteral("Lp100a"), QStringLiteral("PollIntervalMs"), 500);
    PeripheralSettings::clearDeviceConnection(QStringLiteral("Vkamp"));
    PeripheralSettings::clearDeviceConnection(QStringLiteral("Lp100a"));
    // A removed Radio USB target must not survive to be reused at startup,
    // where a saved cable counts as the go-ahead to configure it.
    if (!PeripheralSettings::deviceString(QStringLiteral("Lp100a"), QStringLiteral("RadioCable")).isEmpty()
        || !PeripheralSettings::deviceString(QStringLiteral("Lp100a"),
                                              QStringLiteral("ConnectionMode")).isEmpty()
        || PeripheralSettings::deviceInt(QStringLiteral("Lp100a"), QStringLiteral("PollIntervalMs")) != 500) {
        std::fprintf(stderr, "Removing the LP-100A left its Radio USB cable, or dropped its poll interval\n");
        return 1;
    }
    if (PeripheralSettings::deviceInt(QStringLiteral("Vkamp"), QStringLiteral("Variant")) != 1
        || PeripheralSettings::deviceInt(QStringLiteral("Lp100a"),
                                         QStringLiteral("RangeHighW")) != 3000
        || !PeripheralSettings::deviceString(QStringLiteral("Vkamp"),
                                              QStringLiteral("ManualIp")).isEmpty()) {
        std::fprintf(stderr, "Removing connection settings changed device preferences\n");
        return 1;
    }
    RadioModel model;
    TgxlConnection tgxl;
    PgxlConnection pgxl;
    AntennaGeniusModel ag;
    AcomConnection acom;
    SpeConnection spe;
    VkampConnection vkamp;
    LpMeterConnection meter;
    RadioSetupDialog dialog(&model, nullptr, &tgxl, &pgxl, &ag, nullptr,
                            &acom, &spe, &vkamp, &meter);
    dialog.resize(960, 720);
    dialog.show();
    dialog.selectTab(QStringLiteral("Peripherals"));
    QCoreApplication::processEvents();

    auto* deviceList = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
    auto* addButton = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAddButton"));
    auto* removeButton = dialog.findChild<QPushButton*>(QStringLiteral("peripheralRemoveButton"));
    if (!deviceList || !addButton || !addButton->menu() || !removeButton
        || deviceList->count() != 0 || removeButton->isEnabled()) {
        std::fprintf(stderr, "Peripheral list did not start empty with Add and Remove controls\n");
        return 1;
    }
    QAction* addTgxl = nullptr;
    for (QAction* action : addButton->menu()->actions()) {
        if (action->data().toString() == QStringLiteral("tgxl")) {
            addTgxl = action;
        }
    }
    if (!addTgxl) {
        std::fprintf(stderr, "TGXL was missing from Add device menu\n");
        return 1;
    }
    addTgxl->trigger();
    if (deviceList->count() != 1 || !removeButton->isEnabled()
        || !PeripheralSettings::visibleDeviceIds().value_or(QStringList{}).contains(QStringLiteral("tgxl"))) {
        std::fprintf(stderr, "Add did not select and persist TGXL\n");
        return 1;
    }

    // What Setup shows for a device, read from its explicit status.
    auto snap = [&dialog](const char* id) {
        return dialog.peripheralStatusForTest(QString::fromLatin1(id));
    };
    auto edit = [&dialog](const char* id, const std::function<void(PeripheralDeviceStatus&)>& change) {
        dialog.editPeripheralStatusForTest(QString::fromLatin1(id), change);
    };
    auto setPending = [&edit](const char* id, bool pending) {
        edit(id, [pending](PeripheralDeviceStatus& state) { state.pendingAuthCode = pending; });
    };
    QLineEdit* code = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAuth_tgxl_4"));
    QLabel* status = dialog.findChild<QLabel*>(QStringLiteral("peripheralStatus_tgxl"));
    QPushButton* show = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAuth_tgxl_5"));
    QPushButton* connectButton = dialog.findChild<QPushButton*>(QStringLiteral("peripheralConnect_tgxl"));
    QPushButton* clearButton = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAuth_tgxl_6"));
    QLineEdit* ip = dialog.findChild<QLineEdit*>(QStringLiteral("peripheralAddress_tgxl"));
    if (!code || !status || !show || !connectButton || !clearButton || !ip
        || !code->property("aetherSensitiveValue").toBool()) {
        std::fprintf(stderr, "TGXL credential controls missing or not sensitive\n");
        return 1;
    }
    auto fitsViewport = [](QWidget* widget) {
        for (QWidget* ancestor = widget->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
            if (QScrollArea* scroll = qobject_cast<QScrollArea*>(ancestor)) {
                const QRect bounds(widget->mapTo(scroll->viewport(), QPoint()), widget->size());
                return scroll->horizontalScrollBar()->maximum() == 0
                    && bounds.left() >= 0 && bounds.right() < scroll->viewport()->width();
            }
        }
        return false;
    };
    QCoreApplication::processEvents();
    if (dialog.size() != QSize(960, 720) || !fitsViewport(clearButton) || !fitsViewport(status)) {
        std::fprintf(stderr, "Clear code or Status is clipped at the default dialog size\n");
        // The page's width depends on the host: each serial-port combo is as
        // wide as its longest "port — description" label. Name the widest one.
        for (QWidget* ancestor = clearButton->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
            if (QScrollArea* scroll = qobject_cast<QScrollArea*>(ancestor)) {
                std::fprintf(stderr, "  dialog %dx%d, viewport %d, page minimum %d, horizontal scroll max %d\n",
                             dialog.width(), dialog.height(), scroll->viewport()->width(),
                             scroll->widget()->minimumSizeHint().width(),
                             scroll->horizontalScrollBar()->maximum());
                break;
            }
        }
        for (QComboBox* combo : dialog.findChildren<QComboBox*>()) {
            if (combo->findData(QStringLiteral("__custom__")) < 0) {
                continue;
            }
            QString widest;
            for (int i = 0; i < combo->count(); ++i) {
                if (combo->itemText(i).size() > widest.size()) {
                    widest = combo->itemText(i);
                }
            }
            std::fprintf(stderr, "  serial combo %s: minimum %d, widest item \"%s\"\n",
                         combo->isVisibleTo(&dialog) ? "(shown)" : "(hidden)",
                         combo->minimumSizeHint().width(), widest.toUtf8().constData());
        }
        return 1;
    }
    code->setText(QStringLiteral("sample"));
    show->click();
    if (code->echoMode() != QLineEdit::Normal
        || automationLineEditValue(code) != QStringLiteral("<hidden>")) {
        std::fprintf(stderr, "Show exposed the code to automation\n");
        return 1;
    }

    // The invalid-code path rejects the click before opening a socket.
    // The credential store linked here is an in-memory test adapter.
    ip->setText(QStringLiteral("192.0.2.10"));
    code->setText(QStringLiteral("bad code"));
    connectButton->click();
    if (snap("tgxl").attention != PeripheralDeviceStatus::Attention::InvalidCode
        || !status->text().contains(QStringLiteral("authorization code"), Qt::CaseInsensitive)
        || tgxl.isConnecting()) {
        std::fprintf(stderr, "Connect button did not reject invalid code\n");
        return 1;
    }
    const QString endpoint = PeripheralAuthStore::endpoint(QStringLiteral("192.0.2.10"), QStringLiteral("192.0.2.10"), 9010);
    // The dialog names a row's saved code from what is typed, before any
    // connection. That must be the identity the connection saves under, for a
    // literal address and for a name, or Clear and the status would miss it.
    if (PeripheralAuthStore::configuredEndpoint(QStringLiteral("192.0.2.10"), 9010) != endpoint
        || PeripheralAuthStore::configuredEndpoint(QStringLiteral(" Home.Example.Net "), 9010)
               != PeripheralAuthStore::endpoint(QStringLiteral("home.example.net"),
                                                QStringLiteral("198.51.100.7"), 9010)
        || !PeripheralAuthStore::configuredEndpoint(QString(), 9010).isEmpty()
        || !PeripheralAuthStore::configuredEndpoint(QStringLiteral("192.0.2.10"), 0).isEmpty()) {
        std::fprintf(stderr, "configuredEndpoint disagrees with endpoint\n");
        return 1;
    }
    PeripheralAuthStore::save(PeripheralAuthStore::Device::Tgxl, endpoint,
                              QStringLiteral("session-code"), &app);
    clearButton->click();
    QCoreApplication::processEvents();
    PeripheralAuthStore::LoadResult afterClear;
    PeripheralAuthStore::load(PeripheralAuthStore::Device::Tgxl, endpoint, &app,
        [&afterClear](const PeripheralAuthStore::LoadResult& result) { afterClear = result; });
    QCoreApplication::processEvents();
    if (afterClear.status != PeripheralAuthStore::LoadStatus::Missing || !code->text().isEmpty()) {
        std::fprintf(stderr, "Clear code button did not clear saved credential\n");
        return 1;
    }

    // A denied delete must leave a visible, actionable error in the dialog.
    PeripheralAuthStore::save(PeripheralAuthStore::Device::Tgxl, endpoint,
                              QStringLiteral("session-code"), &app);
    FakePeripheralAuthStore::setNextClearResult(false);
    clearButton->click();
    QCoreApplication::processEvents();
    if (snap("tgxl").attention != PeripheralDeviceStatus::Attention::CredentialError
        || !status->text().contains(QStringLiteral("saved code remains in keychain"), Qt::CaseInsensitive)) {
        std::fprintf(stderr, "Clear code failure was not shown\n");
        return 1;
    }

    pokeRefresh(model);
    QCoreApplication::processEvents();
    if (!status->isVisible() || !fitsViewport(clearButton)
        || !fitsViewport(status) || !status->wordWrap()) {
        std::fprintf(stderr, "Authorization error requires horizontal scrolling\n");
        return 1;
    }

    // Show retrieves the endpoint-bound saved value only on explicit intent.
    show->click();
    QCoreApplication::processEvents();
    if (code->text() != QStringLiteral("session-code")
        || code->echoMode() != QLineEdit::Normal || show->text() != QStringLiteral("Hide")
        || automationLineEditValue(code).contains(QStringLiteral("session-code"))) {
        std::fprintf(stderr, "Show did not reveal the saved code safely\n");
        return 1;
    }
    show->click();
    if (!code->text().isEmpty() || code->echoMode() != QLineEdit::Password) {
        std::fprintf(stderr, "Hide retained the revealed vault value\n");
        return 1;
    }
    show->click();
    ip->setText(QStringLiteral("192.0.2.11"));
    QCoreApplication::processEvents();
    if (!code->text().isEmpty() || code->echoMode() != QLineEdit::Password) {
        std::fprintf(stderr, "A delayed Show reply followed an address change\n");
        return 1;
    }
    ip->setText(QStringLiteral("192.0.2.10"));
    show->click();
    QCoreApplication::processEvents();
    QString replayedCode = QStringLiteral("not-called");
    bool connectCalled = false;
    PeripheralDeviceStatus shownCodeStatus;
    connectPeripheralWithCode(code, shownCodeStatus, QStringLiteral("192.0.2.10"), 9010,
        [&connectCalled](const QString&, quint16) { connectCalled = true; },
        [&replayedCode](const QString& value) { replayedCode = value; });
    if (!connectCalled || !replayedCode.isEmpty() || !code->text().isEmpty()
        || shownCodeStatus.pendingAuthCode) {
        std::fprintf(stderr, "Showing a saved code converted it to a new connection credential\n");
        return 1;
    }

    // Simulate the state reached after a newly entered code meets a LAN
    // greeting without AUTH. The status must say why the code was not saved.
    setPending("tgxl", true);
    tgxl.setAuthCode(QStringLiteral("sample"));
    if (!QMetaObject::invokeMethod(&tgxl, "processLine", Qt::DirectConnection,
                                   Q_ARG(QString, QStringLiteral("V1.2.17")))) {
        return 1;
    }
    if (!status->text().contains(QStringLiteral("code not saved"))
        || snap("tgxl").pendingAuthCode) {
        std::fprintf(stderr, "unchallenged connection did not explain unsaved code\n");
        return 1;
    }

    pokeRefresh(model);
    if (ip->isEnabled() || !ip->accessibleDescription().contains(QStringLiteral("Disconnect"))
        || !deviceList->item(0)->text().contains(QStringLiteral("DIRECT"))) {
        std::fprintf(stderr, "Connected device did not lock its address or update its list status\n");
        return 1;
    }

    // Recovery retires the prior error; a subsequent disconnect must show
    // the actual offline state instead of leaving "Connected" on screen.
    tgxl.connectionFailed(QStringLiteral("temporary connection failure"));
    if (snap("tgxl").attention != Attention::ConnectError
        || !deviceList->item(0)->text().contains(QStringLiteral("Needs attention"))) {
        std::fprintf(stderr, "connection failure was not marked\n");
        return 1;
    }
    tgxl.connected();
    if (snap("tgxl").needsAttention() || status->text() != QStringLiteral("Connected")) {
        std::fprintf(stderr, "recovery retained a stale error\n");
        return 1;
    }
    tgxl.disconnect();
    if (status->text() != QStringLiteral("Not connected")) {
        std::fprintf(stderr, "disconnect left a stale connected status\n");
        return 1;
    }

    pokeRefresh(model);
    if (!ip->isEnabled() || !deviceList->item(0)->text().contains(QStringLiteral("OFFLINE"))) {
        std::fprintf(stderr, "Disconnected device did not unlock its address or update its list status\n");
        return 1;
    }
    ip->setText(QStringLiteral("192.0.2.10"));
    pokeRefresh(model);
    if (code->placeholderText() != QStringLiteral("****") || !code->text().isEmpty()) {
        std::fprintf(stderr, "Cached credential availability was not shown\n");
        return 1;
    }
    ip->setText(QStringLiteral("192.0.2.11"));
    pokeRefresh(model);
    if (code->placeholderText() != QStringLiteral("Code blank")) {
        std::fprintf(stderr, "Credential availability followed the wrong endpoint\n");
        return 1;
    }
    QTreeWidget* navigation = dialog.findChild<QTreeWidget*>(QStringLiteral("radioSetupNavigation"));
    QPushButton* help = dialog.findChild<QPushButton*>(QStringLiteral("peripheralConnectionHelp"));
    if (!navigation || !help || help->mapTo(&dialog, help->rect().bottomLeft()).y()
        > navigation->mapTo(&dialog, navigation->rect().bottomLeft()).y()) {
        std::fprintf(stderr, "Peripheral content extends below the navigation tree\n");
        return 1;
    }

    // A rejected typed code cannot make a later authenticated connection
    // look like a connection that never requested authentication.
    setPending("tgxl", true);
    tgxl.connectionFailed(QStringLiteral("temporary socket failure"));
    if (!snap("tgxl").pendingAuthCode) {
        std::fprintf(stderr, "transient failure discarded pending code state\n");
        return 1;
    }
    if (!QMetaObject::invokeMethod(&tgxl, "beginAttempt", Qt::DirectConnection)) {
        return 1;
    }
    tgxl.setAuthCode(QStringLiteral("rejected-code"));
    if (!QMetaObject::invokeMethod(&tgxl, "processLine", Qt::DirectConnection,
                                   Q_ARG(QString, QStringLiteral("V1.2.17 AUTH")))
        || !QMetaObject::invokeMethod(&tgxl, "processLine", Qt::DirectConnection,
                                      Q_ARG(QString, QStringLiteral("R1|0|Unauthorized")))) {
        return 1;
    }
    if (snap("tgxl").pendingAuthCode) {
        std::fprintf(stderr, "failed attempt retained pending code state\n");
        return 1;
    }
    if (!QMetaObject::invokeMethod(&tgxl, "processLine", Qt::DirectConnection,
                                   Q_ARG(QString, QStringLiteral("V1.2.17")))) {
        return 1;
    }
    if (status->text().contains(QStringLiteral("did not request authentication"))) {
        std::fprintf(stderr, "later connection inherited stale code note\n");
        return 1;
    }
    QLabel* pgxlStatus = dialog.findChild<QLabel*>(QStringLiteral("peripheralStatus_pgxl"));
    if (!pgxlStatus) {
        return 1;
    }
    setPending("pgxl", true);
    pgxl.setAuthCode(QStringLiteral("rejected-code"));
    if (!QMetaObject::invokeMethod(&pgxl, "processLine", Qt::DirectConnection,
                                   Q_ARG(QString, QStringLiteral("V3.9.1 AUTH")))
        || !QMetaObject::invokeMethod(&pgxl, "processLine", Qt::DirectConnection,
                                      Q_ARG(QString, QStringLiteral("R1|FF|Denied")))) {
        return 1;
    }
    if (snap("pgxl").pendingAuthCode) {
        std::fprintf(stderr, "PGXL failure retained pending code state\n");
        return 1;
    }
    // Disconnecting before an AUTH reply discards an entered code. A later
    // greeting must not claim that this old code was merely unchallenged.
    for (const auto& item : {std::pair<QLabel*, QObject*>{status, &tgxl},
                             std::pair<QLabel*, QObject*>{pgxlStatus, &pgxl}}) {
        const char* const id = item.second == &tgxl ? "tgxl" : "pgxl";
        edit(id, [](PeripheralDeviceStatus& state) {
            state = PeripheralDeviceStatus{};
            state.pendingAuthCode = true;
        });
        if (item.second == &tgxl) {
            tgxl.setAuthCode(QStringLiteral("interrupted-code"));
            tgxl.disconnect();
        } else {
            pgxl.setAuthCode(QStringLiteral("interrupted-code"));
            pgxl.disconnect();
        }
        if (snap(id).pendingAuthCode || !snap(id).discardedAuthCode
            || !item.first->text().contains(QStringLiteral("discarded before verification"))) {
            std::fprintf(stderr, "discarded TGXL/PGXL code was not explained: %s pending=%d discarded=%d\n",
                         item.first->text().toUtf8().constData(),
                         snap(id).pendingAuthCode, snap(id).discardedAuthCode);
            return 1;
        }
    }

    // Set only the model's current-attempt metadata, without opening a socket.
    // The same model backs both rows and retains this metadata on TCP failure.
    AgDeviceInfo& attempt = const_cast<AgDeviceInfo&>(ag.connectedDevice());
    QLabel* agStatus = dialog.findChild<QLabel*>(QStringLiteral("peripheralStatus_ag"));
    QLabel* shackSwitchStatus = dialog.findChild<QLabel*>(QStringLiteral("peripheralStatus_shackswitch"));
    if (!agStatus || !shackSwitchStatus) {
        std::fprintf(stderr, "Antenna Genius or ShackSwitch status row missing\n");
        return 1;
    }
    attempt.name = QStringLiteral("ShackSwitch");
    ag.connectionError(QStringLiteral("ShackSwitch connection failed"));
    if (!shackSwitchStatus->text().contains(QStringLiteral("ShackSwitch connection failed"))
        || agStatus->text().contains(QStringLiteral("ShackSwitch connection failed"))) {
        std::fprintf(stderr, "ShackSwitch error appeared on the Antenna Genius row\n");
        return 1;
    }
    attempt.name = QStringLiteral("Antenna Genius");
    setPending("ag", true);
    if (!QMetaObject::invokeMethod(&ag, "beginAttemptAt", Qt::DirectConnection,
                                   Q_ARG(QString, QStringLiteral("192.0.2.10")), Q_ARG(quint16, 9007))) {
        return 1;
    }
    ag.setAuthCode(QStringLiteral("rejected-code"));
    if (!QMetaObject::invokeMethod(&ag, "processTcpBytes", Qt::DirectConnection,
                                   Q_ARG(QByteArray, QByteArray("V4.0.22 AG AUTH\r\n")))) {
        return 1;
    }
    if (!agStatus->text().contains(QStringLiteral("Connection closed before authorization command"))
        || shackSwitchStatus->text().contains(QStringLiteral("Connection closed before authorization command"))
        || snap("ag").pendingAuthCode) {
        std::fprintf(stderr, "Antenna Genius error routing or pending code state failed\n");
        return 1;
    }
    edit("ag", [](PeripheralDeviceStatus& state) {
        state = PeripheralDeviceStatus{};
        state.pendingAuthCode = true;
    });
    if (!QMetaObject::invokeMethod(&ag, "beginAttemptAt", Qt::DirectConnection,
                                   Q_ARG(QString, QStringLiteral("192.0.2.10")), Q_ARG(quint16, 9007))) {
        return 1;
    }
    ag.setAuthCode(QStringLiteral("interrupted-ag-code"));
    if (!QMetaObject::invokeMethod(&ag, "beginAttemptAt", Qt::DirectConnection,
                                   Q_ARG(QString, QStringLiteral("192.0.2.11")), Q_ARG(quint16, 9007))
        || snap("ag").pendingAuthCode || !snap("ag").discardedAuthCode
        || !agStatus->text().contains(QStringLiteral("discarded before verification"))) {
        std::fprintf(stderr, "discarded AG code was not explained\n");
        return 1;
    }

    // Clearing AG's saved credential must leave the shared model's current
    // ShackSwitch auth block intact.
    attempt.name = QStringLiteral("ShackSwitch");
    if (!QMetaObject::invokeMethod(&ag, "beginAttemptAt", Qt::DirectConnection,
                                   Q_ARG(QString, QStringLiteral("192.0.2.11")), Q_ARG(quint16, 9007))) {
        return 1;
    }
    ag.setAuthCode(QStringLiteral("rejected-switch-code"));
    if (!QMetaObject::invokeMethod(&ag, "processTcpBytes", Qt::DirectConnection,
                                   Q_ARG(QByteArray, QByteArray("V4.0.22 AG AUTH\r\n")))
        || !ag.isAuthBlockedFor(QStringLiteral("192.0.2.11"), 9007)) {
        std::fprintf(stderr, "ShackSwitch block setup failed\n");
        return 1;
    }
    QPushButton* clearAg = dialog.findChild<QPushButton*>(QStringLiteral("peripheralAuth_ag_6"));
    if (!clearAg) {
        return 1;
    }
    clearAg->click();
    QCoreApplication::processEvents();
    if (!ag.isAuthBlockedFor(QStringLiteral("192.0.2.11"), 9007)) {
        std::fprintf(stderr, "AG Clear code reset ShackSwitch auth block\n");
        return 1;
    }

    // Inject a synchronous target-switch discard at the same seam used by
    // each Connect row. This pins ordering without opening a TCP socket.
    QLineEdit replacement;
    PeripheralDeviceStatus replacementStatus;
    replacement.setText(QStringLiteral("replacement-code"));
    replacementStatus.pendingAuthCode = true;
    QString appliedCode;
    bool stalePendingObserved = false;
    connectPeripheralWithCode(&replacement, replacementStatus,
        QStringLiteral("192.0.2.11"), 9010,
        [&replacementStatus, &stalePendingObserved](const QString&, quint16) {
            stalePendingObserved = replacementStatus.pendingAuthCode;
            if (stalePendingObserved) {
                replacementStatus.discardedAuthCode = true;
            }
        },
        [&appliedCode](const QString& value) { appliedCode = value; });
    if (stalePendingObserved || !replacementStatus.pendingAuthCode
        || replacementStatus.discardedAuthCode
        || appliedCode != QStringLiteral("replacement-code")) {
        std::fprintf(stderr, "replacement code was discarded during target switch\n");
        return 1;
    }

    // Remove first refuses a failed Keychain deletion, then clears the saved
    // target and list entry. Re-adding it starts with an empty address.
    FakePeripheralAuthStore::setNextClearResult(false);
    removeButton->click();
    QCoreApplication::processEvents();
    if (deviceList->count() != 1 || snap("tgxl").attention != Attention::CredentialError
        || !status->text().contains(QStringLiteral("saved code remains in keychain"), Qt::CaseInsensitive)) {
        std::fprintf(stderr, "Remove hid a device after Keychain deletion failed\n");
        return 1;
    }
    removeButton->click();
    QCoreApplication::processEvents();
    if (deviceList->count() != 0
        || !AppSettings::instance().value(QStringLiteral("TGXL_ManualIp"), QString()).toString().isEmpty()
        || PeripheralSettings::visibleDeviceIds().value_or(QStringList{}).contains(QStringLiteral("tgxl"))) {
        std::fprintf(stderr, "Remove retained the TGXL connection configuration\n");
        return 1;
    }
    addTgxl->trigger();
    if (deviceList->count() != 1 || !ip->text().isEmpty()) {
        std::fprintf(stderr, "Re-adding a removed device restored a stale address: count=%d address=%s\n",
                     deviceList->count(), ip->text().toUtf8().constData());
        return 1;
    }
    for (const QString& id : {QStringLiteral("pgxl"), QStringLiteral("ag"),
                              QStringLiteral("shackswitch")}) {
        QAction* actionToAdd = nullptr;
        for (QAction* action : addButton->menu()->actions()) {
            if (action->data().toString() == id) {
                actionToAdd = action;
                break;
            }
        }
        if (!actionToAdd) {
            std::fprintf(stderr, "A device type was missing from Add\n");
            return 1;
        }
        actionToAdd->trigger();
    }
    QStackedWidget* details = dialog.findChild<QStackedWidget*>(
        QStringLiteral("peripheralDetailStack"));
    if (deviceList->count() != 4 || !details
        || details->currentWidget()->objectName() != QStringLiteral("peripheralDetail_shackswitch")) {
        std::fprintf(stderr, "Add did not select the matching device detail page\n");
        return 1;
    }
    removeButton->click();
    QCoreApplication::processEvents();
    if (deviceList->count() != 3
        || PeripheralSettings::visibleDeviceIds().value_or(QStringList{}).contains(
            QStringLiteral("shackswitch"))) {
        std::fprintf(stderr, "Remove retained the selected ShackSwitch entry\n");
        return 1;
    }
    RadioSetupDialog reopened(&model, nullptr, &tgxl, &pgxl, &ag);
    reopened.selectTab(QStringLiteral("Peripherals"));
    QListWidget* restoredList = reopened.findChild<QListWidget*>(
        QStringLiteral("peripheralDeviceList"));
    if (!restoredList || restoredList->count() != 3
        || restoredList->item(0)->data(Qt::UserRole).toString() != QStringLiteral("tgxl")
        || restoredList->item(1)->data(Qt::UserRole).toString() != QStringLiteral("pgxl")
        || restoredList->item(2)->data(Qt::UserRole).toString() != QStringLiteral("ag")) {
        std::fprintf(stderr, "Added and removed devices did not survive reopening Setup\n");
        return 1;
    }
    if (qEnvironmentVariableIsSet("AETHER_PERIPHERAL_SCREENSHOT")) {
        QCoreApplication::processEvents();
        dialog.grab().save(qEnvironmentVariable("AETHER_PERIPHERAL_SCREENSHOT"));
    }
    return 0;
}

struct Case {
    const char* name;
};

void printUsage(const char* program)
{
    std::fprintf(stderr,
        "usage: %s [--case=automatic|removal|auth-read|manual-recovery|external-ag|"
        "discovery|availability|discovered-recovery|interaction|ag-antenna-status|"
        "ag-discovered-devices|ag-antenna-selection-mode|ss-antenna-refusal]\n", program);
}

const char* parseCase(int argc, char** argv, bool& valid)
{
    valid = true;
    if (argc == 1) {
        return nullptr;
    }
    if (argc != 2 || std::strncmp(argv[1], "--case=", 7) != 0) {
        valid = false;
        return nullptr;
    }
    const char* name = argv[1] + 7;
    for (const Case candidate : {Case{"automatic"}, Case{"removal"}, Case{"auth-read"},
                                 Case{"manual-recovery"}, Case{"external-ag"},
                                 Case{"discovery"}, Case{"availability"},
                                 Case{"discovered-recovery"}, Case{"interaction"},
                                 Case{"ag-antenna-status"}, Case{"ag-discovered-devices"},
                                 Case{"ag-antenna-selection-mode"},
                                 Case{"ss-antenna-refusal"}}) {
        if (std::strcmp(name, candidate.name) == 0) {
            return candidate.name;
        }
    }
    valid = false;
    return nullptr;
}

template <class Function>
int runStage(const char* name, Function function)
{
    QElapsedTimer elapsed;
    elapsed.start();
    std::fprintf(stderr, "STAGE start %s\n", name);
    std::fflush(stderr);
    const int result = function();
    std::fprintf(stderr, "STAGE finish %s elapsed_ms=%lld result=%d\n", name,
                 static_cast<long long>(elapsed.elapsed()), result);
    std::fflush(stderr);
    return result;
}

int main(int argc, char** argv)
{
    bool validCase = false;
    const char* const selectedCase = parseCase(argc, argv, validCase);
    if (!validCase) {
        printUsage(argv[0]);
        return 2;
    }
    TestSettingsProfile profile(QStringLiteral("peripheral-auth-dialog-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    // Remove asks first; the lifecycle checks below confirm it. The confirmation
    // itself is covered by checkConnectAutomaticallyToggle.
    RadioSetupDialog::setRemovalConfirmationHookForTest(
        [](const QString&, const QString&) { return true; });
    const auto selected = [selectedCase](const char* name) {
        return !selectedCase || std::strcmp(selectedCase, name) == 0;
    };
    if (selected("automatic") && runStage("automatic", [] {
            if (!checkKpa500NetworkSetup() || !checkRemovalWithUnknownOwner() || !checkRemovalKeepsNewerEndpoint()
                || !checkRemovalOfUnconfiguredSharedRow() || !checkConnectAutomaticallyToggle()
                || !checkConnectAutomaticallyGates() || !checkStatusPresentation()) {
                std::fprintf(stderr, "Connect automatically regressed\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("removal") && runStage("removal", [] {
            if (!checkSharedCredentialRemoval() || !checkRemovalWithFailedVaultRead()
                || !checkNeverConfiguredRemovalKeepsDiscovery() || !checkRemovalSignalAndPendingNotice()
                || !checkRemovalTimeout() || !checkSharedModelRemovalIsolation()
                || !checkPendingRemoval() || !checkRemovalOwnerTeardown()
                || !checkShackSwitchRetryDuringRemoval() || !checkOneShotShackSwitchDuringRemoval()
                || !checkRemovalIgnoresClearedAddress() || !checkRemovalBesideLiveSharedDevice()
                || !checkRecoveryShowsRefusingEndpoint()) {
                std::fprintf(stderr, "Pending removal lifecycle regressed\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("auth-read") && runStage("auth-read", [] {
            if (!checkRemovalDuringAuthRead()) {
                std::fprintf(stderr, "Removal during a pending auth read created a false failure\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("manual-recovery") && runStage("manual-recovery", [] {
            if (!checkManualRecoveryProvenance()) {
                std::fprintf(stderr, "Manual recovery was mistaken for radio discovery\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("external-ag") && runStage("external-ag", [] {
            if (!checkAgCloseAfterExternalConfiguration()) {
                std::fprintf(stderr, "AG external configuration/close regression\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("discovery") && runStage("discovery", [] {
            if (!checkRemovedDiscovery() || !checkExternalAgConfiguration()) {
                std::fprintf(stderr, "Removed discovery or external AG configuration regressed\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("availability") && runStage("availability", [] {
            if (!checkUnavailableKeychainRemoval() || !checkFieldDescriptions()
                || !checkRadioCableChooser()) {
                std::fprintf(stderr, "Keychain-unavailable removal, field descriptions or the Radio USB chooser regressed\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("discovered-recovery") && runStage("discovered-recovery", [] {
            for (bool savedEmptyList : {false, true}) {
                for (bool blockedBeforeOpening : {false, true}) {
                    if (!checkDiscoveredAuthRecovery(savedEmptyList, blockedBeforeOpening)) {
                        std::fprintf(stderr,
                            "Blocked discovered devices lacked recovery controls (saved=%d, before=%d)\n",
                            savedEmptyList, blockedBeforeOpening);
                        return 1;
                    }
                }
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("interaction") && runStage("interaction", [&app] { return checkInteraction(app); }) != 0) {
        return 1;
    }
    if (selected("ag-antenna-status") && runStage("ag-antenna-status", [] {
            if (!checkAgAntennaStatusLabel() || !checkAgAccessibility()) {
                std::fprintf(stderr, "Antenna Genius status or accessible information regressed\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("ss-antenna-refusal") && runStage("ss-antenna-refusal", [] {
            if (!checkShackSwitchRefusal()) {
                std::fprintf(stderr, "ShackSwitch keyed refusal regressed\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("ag-discovered-devices") && runStage("ag-discovered-devices", [] {
            if (!checkAgDiscoveredDevices()) {
                std::fprintf(stderr, "Antenna Genius discovered-device list regressed\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    if (selected("ag-antenna-selection-mode") && runStage("ag-antenna-selection-mode", [] {
            if (!checkAgAntennaSelectionMode()) {
                std::fprintf(stderr, "Antenna Genius selection mode regressed\n");
                return 1;
            }
            return 0;
        }) != 0) {
        return 1;
    }
    return 0;
}
