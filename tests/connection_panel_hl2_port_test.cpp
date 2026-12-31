// Socket-free: the Hermes-Lite 2 UDP port on the Connect by IP page. A relay
// (hl2_relay) or a port forward answers on a port other than 1024; the probe
// stands in for the socket and records where it would have sent.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/ConnectionPanel.h"

#include <QApplication>
#include <QHostAddress>
#include <QComboBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QSpinBox>
#include <cstdio>

using namespace AetherSDR;

namespace AetherSDR {
struct ConnectionPanelHl2PortTestAccess {
    struct Probe {
        QString ip;
        quint16 port = 0;
    };
    static void recordProbes(ConnectionPanel& panel, QList<Probe>* probes)
    {
        panel.m_hl2ProbeForTest = [probes](const QString& ip, const RadioBindSettings&, quint16 port) {
            probes->append({ip, port});
            return ConnectionPanel::Hl2ProbeResult::NoAnswer;
        };
    }
    // As recordProbes, but the radio answers: the success path of the real probe
    // runs, which saves the port with the connection being made.
    static void answerProbes(ConnectionPanel& panel, QList<Probe>* probes)
    {
        panel.m_hl2ProbeForTest = [&panel, probes](const QString& ip, const RadioBindSettings& bind, quint16 port) {
            probes->append({ip, port});
            RadioInfo info;
            info.family = QStringLiteral("hl2");
            info.model = QStringLiteral("Hermes-Lite 2");
            info.serial = QStringLiteral("00:1C:C0:00:%1").arg(port);
            panel.saveManualProfile(ip, bind, QHostAddress());
            panel.finishManualProbe(info);
            return ConnectionPanel::Hl2ProbeResult::Answered;
        };
    }
    static void newConnection(ConnectionPanel& panel) { panel.m_pendingWorkspaceConnection.clear(); }
};
}

namespace {
int failures = 0;
void check(bool ok, const char* claim)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", claim);
    failures += !ok;
}

QJsonObject routedProfiles()
{
    return QJsonDocument::fromJson(
        AppSettings::instance().value("RoutedProfilesJson", "{}").toString().toUtf8()).object();
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("connection-panel-hl2-port"));
    if (!profile.isValid()) { return 1; }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) { qputenv("QT_QPA_PLATFORM", "offscreen"); }
    QApplication app(argc, argv);

    AppSettings::instance().load();
    // An HL2 address saved before the port row existed: no "hl2" object.
    const QString legacy = QStringLiteral("192.0.2.21");
    const QString relay = QStringLiteral("192.0.2.22");
    QJsonObject profiles;
    profiles[legacy] = QJsonObject{
        {"schema_version", 1},
        {"identity", QJsonObject{{"target_address", legacy}, {"family", "hl2"}}},
        {"bind", QJsonObject{{"mode", "auto"}}}};
    AppSettings::instance().setValue("RoutedProfilesJson",
        QString::fromUtf8(QJsonDocument(profiles).toJson(QJsonDocument::Compact)));

    ConnectionPanel panel;
    QList<ConnectionPanelHl2PortTestAccess::Probe> probes;
    ConnectionPanelHl2PortTestAccess::recordProbes(panel, &probes);
    auto* type = panel.findChild<QComboBox*>(QStringLiteral("connectionManualRadioType"));
    auto* ip = panel.findChild<QLineEdit*>(QStringLiteral("connectionManualIp"));
    auto* port = panel.findChild<QSpinBox*>(QStringLiteral("connectionManualHl2Port"));
    auto* save = panel.findChild<QPushButton*>(QStringLiteral("connectionSaveManual"));
    if (!type || !ip || !port || !save) {
        std::fprintf(stderr, "FAIL: connection panel controls not found\n");
        return 1;
    }

    type->setCurrentIndex(type->findData(QStringLiteral("flex")));
    check(port->parentWidget()->isHidden(), "the HL2 port row is hidden for another radio type");
    type->setCurrentIndex(type->findData(QStringLiteral("hl2")));
    check(!port->parentWidget()->isHidden() && port->value() == 1024,
          "the HL2 port row is shown for a Hermes-Lite 2, at 1024");

    port->setValue(4000);   // shown for another address; the saved one must win
    panel.probeRadio(legacy, /*restoreSavedFamily=*/true);
    check(probes.size() == 1 && probes.last().ip == legacy && probes.last().port == 1024,
          "an address saved without a port is probed on 1024");

    // A relay: the operator sets its port and saves the connection.
    ip->setText(relay);
    type->setCurrentIndex(type->findData(QStringLiteral("hl2")));
    port->setValue(1030);
    save->click();
    check(routedProfiles().value(relay).toObject().value("hl2").toObject().value("port").toInt() == 1030,
          "the port is saved with the address");
    check(!routedProfiles().value(legacy).toObject().contains("hl2"),
          "a saved address that was not touched keeps its old form");

    QString error;
    port->setValue(1024);
    check(panel.automationConnectByIp(relay, QStringLiteral("hl2"), &error)
              && probes.size() == 2 && probes.last().port == 1030,
          "connecting to the saved relay probes its port, not the one on screen");

    port->setValue(1031);
    check(panel.automationConnectByIp(relay, QString(), &error)
              && probes.size() == 3 && probes.last().port == 1031,
          "an interactive connect probes the port the operator set");

    {
        ConnectionPanel restarted;
        QList<ConnectionPanelHl2PortTestAccess::Probe> resumed;
        ConnectionPanelHl2PortTestAccess::recordProbes(restarted, &resumed);
        restarted.probeRadio(relay, /*restoreSavedFamily=*/true);
        check(resumed.size() == 1 && resumed.last().port == 1030,
              "startup probes the relay on the port saved with it");
    }

    // Two relays behind one host, each on its own port. Connecting a saved one
    // must dial its own port, whichever connection to that host is listed first.
    const QString shared = QStringLiteral("192.0.2.23");
    const auto savedHl2Ports = [&panel, &shared] {
        QMap<QString, int> ports;     // connection id -> saved port
        for (const QJsonValue& station : panel.workspaceSnapshot().value("stations").toArray()) {
            for (const QJsonValue& value : station.toObject().value("connections").toArray()) {
                const QJsonObject path = value.toObject();
                if (path.value("host").toString() == shared && path.value("family").toString() == QLatin1String("hl2")) {
                    ports[path.value("id").toString()] = path.value("route").toObject().value("hl2").toObject().value("port").toInt();
                }
            }
        }
        return ports;
    };
    const auto saveHl2 = [&](quint16 at) {
        ConnectionPanelHl2PortTestAccess::newConnection(panel);
        ip->setText(shared);
        type->setCurrentIndex(type->findData(QStringLiteral("hl2")));
        port->setValue(at);
        save->click();
    };
    saveHl2(1030);
    saveHl2(1031);
    const QMap<QString, int> before = savedHl2Ports();
    check(before.size() == 2 && before.values().contains(1030) && before.values().contains(1031),
          "two HL2 connections on one host are saved with their own ports");
    QList<QJsonObject> sharedTargets;
    for (const QJsonValue& value : panel.connectionTargets()) {
        QJsonObject target = value.toObject();
        for (const QJsonValue& path : target.value("paths").toArray()) {
            if (path.toObject().value("host").toString() != shared) { continue; }
            target["path"] = path;
            sharedTargets.append(target);
        }
    }
    check(sharedTargets.size() == 2, "both saved connections are offered");
    QList<ConnectionPanelHl2PortTestAccess::Probe> sharedProbes;
    ConnectionPanelHl2PortTestAccess::answerProbes(panel, &sharedProbes);
    bool ownPorts = true;
    for (const QJsonObject& target : sharedTargets) {
        const QJsonObject path = target.value("path").toObject();
        port->setValue(1024);     // a restart shows the default, not either port
        const qsizetype n = sharedProbes.size();
        panel.connectTarget(target);
        ownPorts = ownPorts && sharedProbes.size() == n + 1
            && sharedProbes.last().port == before.value(path.value("id").toString());
    }
    check(ownPorts, "each saved connection on a shared host is probed on its own port");
    check(savedHl2Ports() == before, "connecting one does not overwrite the other's saved port");

    // rtl_tcp and hl2_relay on one computer, the rtl_tcp connection saved first.
    if (type->findData(QStringLiteral("rtl")) >= 0) {
        auto* rtlPort = panel.findChild<QSpinBox*>(QStringLiteral("connectionManualRtlPort"));
        const QString pi = QStringLiteral("192.0.2.24");
        ConnectionPanelHl2PortTestAccess::newConnection(panel);
        ip->setText(pi);
        type->setCurrentIndex(type->findData(QStringLiteral("rtl")));
        if (rtlPort) { rtlPort->setValue(1234); }
        save->click();
        ConnectionPanelHl2PortTestAccess::newConnection(panel);
        ip->setText(pi);
        type->setCurrentIndex(type->findData(QStringLiteral("hl2")));
        port->setValue(1032);
        save->click();
        ConnectionPanelHl2PortTestAccess::recordProbes(panel, &sharedProbes);
        bool found = false;
        for (const QJsonValue& value : panel.connectionTargets()) {
            QJsonObject target = value.toObject();
            for (const QJsonValue& path : target.value("paths").toArray()) {
                if (path.toObject().value("host").toString() != pi
                    || path.toObject().value("family").toString() != QLatin1String("hl2")) { continue; }
                found = true;
                target["path"] = path;
                port->setValue(1024);
                const qsizetype n = sharedProbes.size();
                panel.connectTarget(target);
                check(sharedProbes.size() == n + 1 && sharedProbes.last().port == 1032,
                      "an HL2 sharing its host with an rtl_tcp server is probed on its own port");
            }
        }
        check(found, "the HL2 beside an rtl_tcp server is offered");

        // The same computer then used as an rtl_tcp server: its address profile
        // now names rtl, and the saved HL2 connection still holds the port.
        ConnectionPanelHl2PortTestAccess::newConnection(panel);
        ip->setText(pi);
        type->setCurrentIndex(type->findData(QStringLiteral("rtl")));
        save->click();
        check(!routedProfiles().value(pi).toObject().contains("hl2"), "the address was last used as rtl_tcp");
        ConnectionPanelHl2PortTestAccess::recordProbes(panel, &sharedProbes);
        port->setValue(1024);
        const qsizetype n = sharedProbes.size();
        check(panel.automationConnectByIp(pi, QStringLiteral("hl2"), &error)
                  && sharedProbes.size() == n + 1 && sharedProbes.last().port == 1032,
              "connect ip <host> hl2 uses the saved HL2 port after rtl_tcp was used there");
    }

    // A host name typed in another case than it was saved with.
    {
        ConnectionPanelHl2PortTestAccess::newConnection(panel);
        ip->setText(QStringLiteral("Relay-Case.test"));
        type->setCurrentIndex(type->findData(QStringLiteral("hl2")));
        port->setValue(1035);
        save->click();
        ConnectionPanelHl2PortTestAccess::recordProbes(panel, &sharedProbes);
        port->setValue(1024);
        const qsizetype n = sharedProbes.size();
        check(panel.automationConnectByIp(QStringLiteral("relay-case.test"), QStringLiteral("hl2"), &error)
                  && sharedProbes.size() == n + 1 && sharedProbes.last().port == 1035,
              "connect ip <host> hl2 finds the saved port whatever the host name's case");
    }

    return failures == 0 ? 0 : 1;
}
