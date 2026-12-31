// Socket-free: the Hermes-Lite 2 UDP port on the Connect by IP page. A relay
// (hl2_relay) or a port forward answers on a port other than 1024; the probe
// stands in for the socket and records where it would have sent.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/ConnectionPanel.h"

#include <QApplication>
#include <QComboBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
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

    return failures == 0 ? 0 : 1;
}
