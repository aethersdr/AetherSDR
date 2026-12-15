#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/SerialOpenError.h"
#include "core/SerialPortController.h"

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QString>

#include <cstdio>
#include <vector>

using namespace AetherSDR;

namespace {

struct State {
    bool open;
    QString device;
    QString error;
    int kind;
    SerialOpenOrigin origin;
};

int failures = 0;

void check(bool passed, const char* message)
{
    if (!passed) {
        std::fprintf(stderr, "serial_open_state_test: %s\n", message);
        ++failures;
    }
}

} // namespace

int main(int argc, char** argv)
{
    const TestSettingsProfile profile(QStringLiteral("serial-open-state"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "serial_open_state_test: could not isolate settings\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    const QString missing = QDir(profile.path()).filePath(QStringLiteral("missing/ttyUSB99"));
    std::vector<State> observed;
    SerialPortController controller;
    QObject::connect(&controller, &SerialPortController::connectionStateChanged, &app,
                     [&observed](bool open, const QString& device, const QString& error,
                                 int, int kind, const QString&, SerialOpenOrigin origin) {
        observed.push_back({open, device, error, kind, origin});
    }, Qt::QueuedConnection);

    auto& settings = AppSettings::instance();
    const auto is = [&settings](const char* key, const char* value) {
        return settings.value(key).toString() == QLatin1String(value);
    };

    // One-shot upgrade migration (#6972 ruling (a)). An upgrading station
    // whose port was open last session keeps opening it at launch.
    settings.remove("SerialAutoOpenMigrated");
    settings.setValue("SerialPortOpen", "True");
    settings.setValue("SerialAutoOpen", "False");
    SerialPortController::seedStartupSettings();
    check(is("SerialAutoOpen", "True") && is("SerialPortOpen", "True"),
          "upgrade: a port left open becomes Auto-open and is requested this session");
    check(is("SerialAutoOpenMigrated", "True"), "upgrade: the migration marker is written");

    // After the migration the checkbox alone rules: a leftover session
    // request does not re-enable an Auto-open the operator unticked.
    settings.setValue("SerialAutoOpen", "False");
    settings.setValue("SerialPortOpen", "True");
    SerialPortController::seedStartupSettings();
    check(is("SerialAutoOpen", "False") && is("SerialPortOpen", "False"),
          "migrated: an unticked Auto-open stays off and clears the stale request");

    // A fresh install only records the marker.
    settings.remove("SerialAutoOpenMigrated");
    settings.remove("SerialAutoOpen");
    settings.remove("SerialPortOpen");
    SerialPortController::seedStartupSettings();
    check(is("SerialAutoOpenMigrated", "True") && !settings.contains("SerialAutoOpen")
              && is("SerialPortOpen", "False"),
          "fresh install: only the marker is written and nothing is requested");

    settings.setValue("SerialPortName", missing);
    settings.setValue("SerialAutoOpen", "True");
    settings.setValue("SerialPortOpen", "False");
    check(controller.loadSettings(), "Auto-open alone must not attempt an open");
    check(observed.empty(), "Auto-open alone must leave the controller closed");

    settings.setValue("SerialPortOpen", "True");
    check(!controller.loadSettings(SerialOpenOrigin::Startup), "a missing port fails the startup attempt");
    check(!controller.loadSettings(), "a missing port fails an explicit request too");
    QCoreApplication::sendPostedEvents(&app, QEvent::MetaCall);
    check(observed.size() == 2, "each failed open publishes one queued state update");
    for (const State& state : observed) {
        check(!state.open && !controller.isOpen(), "a failed port must be closed");
        check(state.device == missing, "the failure must identify the full device path");
        check(!state.error.isEmpty(), "the failure must carry the OS error");
        check(state.kind == static_cast<int>(SerialOpenFailureKind::NotFound),
              "a missing device must be classified as NotFound");
    }
    if (observed.size() == 2) {
        check(observed[0].origin == SerialOpenOrigin::Startup
                  && !serialOpenFailureShowsDialog(SerialOpenFailureKind::NotFound, observed[0].origin),
              "startup NotFound keeps the error state without a dialog");
        check(observed[1].origin == SerialOpenOrigin::Requested
                  && serialOpenFailureShowsDialog(SerialOpenFailureKind::NotFound, observed[1].origin),
              "an explicit NotFound still shows the dialog even after a startup attempt");
    }
    check(serialOpenFailureShowsDialog(SerialOpenFailureKind::Permission, SerialOpenOrigin::Startup)
              && serialOpenFailureShowsDialog(SerialOpenFailureKind::InUse, SerialOpenOrigin::Startup),
          "startup permission and port-in-use failures still show their remedies");

    return failures == 0 ? 0 : 1;
}
