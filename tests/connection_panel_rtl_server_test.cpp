// Socket-free: choosing an rtl_tcp server on the Connect by IP page. Stops at
// the connect request, which is where the backend takes over.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/ConnectionPanel.h"

#include <QApplication>
#include <QComboBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QSpinBox>
#include <cstdio>
#include <optional>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool ok, const char* claim)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", claim);
    failures += !ok;
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("connection-panel-rtl-server"));
    if (!profile.isValid()) { return 1; }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) { qputenv("QT_QPA_PLATFORM", "offscreen"); }
    QApplication app(argc, argv);

    AppSettings::instance().load();     // the saved connections need it

    ConnectionPanel panel;
    check(!panel.workspaceSnapshot().isEmpty(), "the list of saved connections is available");
    auto* type = panel.findChild<QComboBox*>(QStringLiteral("connectionManualRadioType"));
    auto* ip = panel.findChild<QLineEdit*>(QStringLiteral("connectionManualIp"));
    auto* port = panel.findChild<QSpinBox*>(QStringLiteral("connectionManualRtlPort"));
    auto* rate = panel.findChild<QComboBox*>(QStringLiteral("connectionManualRtlRate"));
    if (!type || !ip || !port || !rate) {
        std::fprintf(stderr, "FAIL: connection panel controls not found\n");
        return 1;
    }
    std::optional<RadioInfo> requested;
    QObject::connect(&panel, &ConnectionPanel::connectRequested, &panel,
                     [&requested](const RadioInfo& info) { requested = info; });

    type->setCurrentIndex(type->findData(QStringLiteral("rtl")));
    port->setValue(1235);
    rate->setCurrentIndex(rate->findData(250'000u));
    QString error;
    check(panel.automationConnectByIp(QStringLiteral("192.0.2.40"), QString(), &error)
          && requested, "an RTL-SDR server is requested without a separate probe");
    if (requested) {
        check(requested->family == QLatin1String("rtl") && requested->port == 1235
              && requested->connectHost() == QLatin1String("192.0.2.40"), "host and port are carried");
        check(requested->requestedSampleRateHz == 250'000, "the chosen sample rate is carried");
        check(requested->serialIdentity.reportedSerial == QLatin1String("tcp:192.0.2.40:1235"),
              "the endpoint is the dongle's settings identity");
    }

    requested.reset();
    port->setValue(1234);
    rate->setCurrentIndex(rate->findData(2'400'000u));
    check(panel.automationConnectByIp(QStringLiteral("Shack-Pi.local"), QString(), &error)
          && requested && requested->address.isNull()
          && requested->connectHost() == QLatin1String("Shack-Pi.local")
          && requested->serial == QLatin1String("tcp:shack-pi.local:1234"),
          "a host name is kept for reconnecting and folded to one identity");

    requested.reset();
    panel.probeRadio(QStringLiteral("192.0.2.40"), /*restoreSavedFamily=*/true);
    check(requested && requested->port == 1235
          && requested->serialIdentity.networkEndpoint
          && requested->requestedSampleRateHz == 250'000,
          "startup restores the port and sample rate saved with the address");

    requested.reset();
    check(panel.automationConnectFamilies().contains(QStringLiteral("rtl"))
          && panel.automationConnectByIp(QStringLiteral("192.0.2.40"), QStringLiteral("rtl"), &error)
          && requested && requested->port == 1235 && requested->requestedSampleRateHz == 250'000,
          "automation reaches a saved server by address and radio type");

    // Two sessions with one server at different rates, then a restart.
    QString shack = QStringLiteral("Shack-Test.local");
    const auto connectAt = [&](quint32 hz) {
        panel.rememberSuccessfulTarget({});     // the previous session is over
        ip->setText(shack);
        type->setCurrentIndex(type->findData(QStringLiteral("rtl")));
        port->setValue(1234);
        rate->setCurrentIndex(rate->findData(hz));
        requested.reset();
        return panel.automationConnectByIp(shack, QString(), &error)
            && requested && requested->requestedSampleRateHz == hz;
    };
    check(connectAt(2'400'000), "first connection saves the rate");
    shack = shack.toLower();
    check(connectAt(2'000'000), "the same server is used at two rates");
    {
        ConnectionPanel restarted;
        std::optional<RadioInfo> resumed;
        QObject::connect(&restarted, &ConnectionPanel::connectRequested, &restarted,
                         [&resumed](const RadioInfo& info) { resumed = info; });
        QObject::connect(&restarted, &ConnectionPanel::routedRadioFound, &restarted,
                         [&resumed](const RadioInfo& info) { resumed = info; });
        restarted.probeRadio(shack, /*restoreSavedFamily=*/true);
        check(resumed && resumed->port == 1234 && resumed->requestedSampleRateHz == 2'000'000,
              "a restart resumes at the rate last used, not the first one saved");

        int copies = 0;
        for (const QJsonValue& value : restarted.connectionTargets()) {
            QJsonObject target = value.toObject();
            for (const QJsonValue& path : target.value("paths").toArray()) {
                if (path.toObject().value("host").toString().compare(shack, Qt::CaseInsensitive) != 0) { continue; }
                ++copies;
                target["path"] = path;
                resumed.reset();
                restarted.connectTarget(target);
                check(resumed && resumed->port == 1234 && resumed->requestedSampleRateHz == 2'000'000,
                      "the saved connection uses the rate last used");
            }
        }
        check(copies == 1, "another rate does not save the same server twice");
    }

    std::printf("%s connection_panel_rtl_server_test\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
