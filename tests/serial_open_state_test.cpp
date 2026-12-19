#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/SerialOpenError.h"
#include "core/SerialPortController.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QMetaObject>
#include <QSerialPort>
#include <QString>
#include <QTimer>
#include <QtLogging>

#include <cerrno>
#include <cstdio>
#include <vector>

#ifdef Q_OS_LINUX
#include <QStringList>
#include <QThread>

#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace AetherSDR;

#ifdef Q_OS_LINUX
namespace AetherSDR {
class SerialInputBaselineTestAccess {
public:
    // One sample of the input lines, past the PTT debounce that follows open().
    static void sample(SerialPortController& c, bool cts, bool dsr, bool dcd)
    {
        QThread::msleep(SerialPortController::DEBOUNCE_MS + 5);
        c.applyInputSample(cts, dsr, dcd, {});
    }
    static quint64 portEpoch(const SerialPortController& c) { return c.m_inputPortEpoch.load(); }
    // A device-loss report raised while the port had this epoch.
    static void queueLoss(SerialPortController& c, quint64 epoch)
    {
        SerialOpenFailure failure;
        failure.kind = SerialOpenFailureKind::NotFound;
        failure.error = QStringLiteral("Input/output error");
        c.queuePortLoss(epoch, failure);
    }
    // Qt reporting this error on the open port, through the real connection.
    static void reportPortError(SerialPortController& c, QSerialPort::SerialPortError error)
    {
        Q_EMIT c.m_port.errorOccurred(error);
    }
    // The same report, with the error text Qt would carry for it.
    static void portError(SerialPortController& c, QSerialPort::SerialPortError error,
                          const QString& text)
    {
        c.handlePortError(error, text);
    }
};
} // namespace AetherSDR
#endif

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

#ifdef Q_OS_LINUX
void testDeviceLoss()
{
    const int fd = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (fd < 0) {
        std::fprintf(stderr, "serial_open_state_test: device loss skipped, no pseudo-terminal available\n");
        return;
    }
    QFile master;
    if (!master.open(fd, QIODevice::ReadWrite, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        check(false, "the test can own the pseudo-terminal master");
        return;
    }
    if (::grantpt(fd) != 0 || ::unlockpt(fd) != 0) {
        check(false, "the test can unlock the pseudo-terminal slave");
        return;
    }
    const QString device = QFile::decodeName(::ptsname(fd));
    if (device.isEmpty()) {
        check(false, "the test can identify the pseudo-terminal slave");
        return;
    }

    SerialPortController controller;
    QEventLoop waitForClose;
    std::vector<State> observed;
    int cancellations = 0;
    QObject::connect(&controller, &SerialPortController::txInputsCancelled, &waitForClose,
                     [&] { ++cancellations; });
    QObject::connect(&controller, &SerialPortController::connectionStateChanged, &waitForClose,
                     [&](bool open, const QString& path, const QString& error,
                         int, int kind, const QString&, SerialOpenOrigin origin) {
        observed.push_back({open, path, error, kind, origin});
        if (!open) {
            waitForClose.quit();
        }
    });
    const bool opened = controller.open(device, 9600, 8, 0, 1, SerialOpenOrigin::Startup);
    check(opened && controller.isOpen(), "the pseudo-terminal opens");
    if (!opened) {
        return;
    }
    master.close();
    QTimer::singleShot(1500, &waitForClose, &QEventLoop::quit);
    waitForClose.exec();
    QCoreApplication::processEvents();
    check(!controller.isOpen(), "loss of the pseudo-terminal closes the port");
    check(cancellations == 1, "losing the port fences pending transmit inputs once");
    check(observed.size() == 2, "device loss publishes one closed state after open");
    if (observed.size() == 2) {
        const State& state = observed.back();
        check(!state.open && state.device == device && !state.error.isEmpty()
              && state.kind == static_cast<int>(SerialOpenFailureKind::NotFound),
              "the closed state retains the lost device path and OS error");
        check(state.origin == SerialOpenOrigin::Requested
                  && serialOpenFailureShowsDialog(SerialOpenFailureKind::NotFound, state.origin),
              "losing a port that startup opened still shows the dialog");
    }
}

// The master side of a new pseudo-terminal, or -1; device is the slave path.
int openPseudoTerminal(QString* device)
{
    const int fd = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (fd < 0) {
        return -1;
    }
    if (::grantpt(fd) != 0 || ::unlockpt(fd) != 0) {
        ::close(fd);
        return -1;
    }
    *device = QFile::decodeName(::ptsname(fd));
    return fd;
}

// A footswitch and a straight key held at hangup are released once, before the
// closed state. The pseudo-terminal has no modem lines, so the hold is injected.
void testHeldInputsAtLoss()
{
    QString device;
    const int master = openPseudoTerminal(&device);
    if (master < 0) {
        check(false, "the test can create a pseudo-terminal");
        return;
    }
    SerialPortController controller;
    controller.setCtsFunction(SerialPortController::InputFunction::PttInput);
    controller.setCtsPolarity(true);
    controller.setDsrFunction(SerialPortController::InputFunction::CwKeyInput);
    controller.setDsrPolarity(true);
    QEventLoop waitForClose;
    QStringList events;
    QObject::connect(&controller, &SerialPortController::externalPttChanged, &waitForClose,
                     [&](bool active, const TxCoordinator::Request&) {
        events << (active ? QStringLiteral("ptt on") : QStringLiteral("ptt off"));
    });
    QObject::connect(&controller, &SerialPortController::cwKeyChanged, &waitForClose,
                     [&](bool down, const TxCoordinator::Request&) {
        events << (down ? QStringLiteral("key down") : QStringLiteral("key up"));
    });
    QObject::connect(&controller, &SerialPortController::connectionStateChanged, &waitForClose,
                     [&](bool open, const QString&, const QString&, int, int, const QString&) {
        if (!open) {
            events << QStringLiteral("closed");
            waitForClose.quit();
        }
    });
    if (!controller.open(device, 9600, 8, 0, 1)) {
        ::close(master);
        check(false, "the pseudo-terminal opens with inputs assigned");
        return;
    }
    // The pseudo-terminal cannot report its lines, so they start out held:
    // release them, then press the footswitch and the key.
    SerialInputBaselineTestAccess::sample(controller, false, false, false);
    SerialInputBaselineTestAccess::sample(controller, true, true, false);
    ::close(master);
    QTimer::singleShot(1500, &waitForClose, &QEventLoop::quit);
    waitForClose.exec();
    check(!controller.isOpen()
              && events == QStringList{QStringLiteral("ptt on"), QStringLiteral("key down"),
                                       QStringLiteral("ptt off"), QStringLiteral("key up"),
                                       QStringLiteral("closed")},
          "inputs held at hangup are released once, before the closed state");
}

// A loss reported against a port that has since closed cannot close the port
// opened after it, whether the old port was replaced by open() or closed first
// (a dead-port write inside close() reports at the closed epoch).
void testLateLossSparesNextPort()
{
    using Access = SerialInputBaselineTestAccess;
    QString first;
    QString second;
    const int firstMaster = openPseudoTerminal(&first);
    const int secondMaster = openPseudoTerminal(&second);
    if (firstMaster < 0 || secondMaster < 0) {
        check(false, "the test can create two pseudo-terminals");
        for (const int fd : {firstMaster, secondMaster}) {
            if (fd >= 0) {
                ::close(fd);
            }
        }
        return;
    }
    std::vector<State> observed;
    {
        SerialPortController controller;
        QObject::connect(&controller, &SerialPortController::connectionStateChanged, &controller,
                         [&observed](bool open, const QString& path, const QString& error,
                                     int, int kind, const QString&) {
            observed.push_back({open, path, error, kind});
        });

        check(controller.open(first, 9600, 8, 0, 1), "the first pseudo-terminal opens");
        const quint64 whileOpen = Access::portEpoch(controller);
        check(controller.open(second, 9600, 8, 0, 1), "a second port replaces it");
        Access::queueLoss(controller, whileOpen);
        QCoreApplication::processEvents();
        check(controller.isOpen() && observed.size() == 3,
              "a loss reported for the replaced port leaves its replacement open");

        controller.close();
        const quint64 afterClose = Access::portEpoch(controller);
        check(controller.open(first, 9600, 8, 0, 1), "a port opens after a close");
        Access::queueLoss(controller, afterClose);
        QCoreApplication::processEvents();
        check(controller.isOpen() && observed.size() == 5,
              "a loss reported during the close leaves the next port open");

        Access::queueLoss(controller, Access::portEpoch(controller));
        QCoreApplication::processEvents();
        check(!controller.isOpen() && observed.size() == 6 && !observed.back().open
                  && observed.back().device == first
                  && observed.back().kind == static_cast<int>(SerialOpenFailureKind::NotFound),
              "a loss reported for the open port closes it");
    }
    ::close(firstMaster);
    ::close(secondMaster);
}

// Which errors Qt raises on an open port close it, and as what. Errors other
// than ResourceError and DeviceNotFoundError leave it open; EIO and ENODEV
// close it as NotFound; EBADF and EAGAIN close it as Other (Qt stops reading
// after a ResourceError).
void testLossErrorsAndKind()
{
    using Access = SerialInputBaselineTestAccess;
    QString device;
    const int master = openPseudoTerminal(&device);
    if (master < 0) {
        check(false, "the test can create a pseudo-terminal");
        return;
    }
    std::vector<State> observed;
    {
        SerialPortController controller;
        QObject::connect(&controller, &SerialPortController::connectionStateChanged, &controller,
                         [&observed](bool open, const QString& path, const QString& error,
                                     int, int kind, const QString&) {
            observed.push_back({open, path, error, kind});
        });
        check(controller.open(device, 9600, 8, 0, 1), "the pseudo-terminal opens");

        Access::reportPortError(controller, QSerialPort::UnsupportedOperationError);
        Access::reportPortError(controller, QSerialPort::UnknownError);
        QCoreApplication::processEvents();
        check(controller.isOpen() && observed.size() == 1,
              "an error that is not a loss leaves the port open");

        struct Row {
            QSerialPort::SerialPortError error;
            int code;
            SerialOpenFailureKind kind;
        };
        for (const Row& row : {Row{QSerialPort::ResourceError, EIO, SerialOpenFailureKind::NotFound},
                               Row{QSerialPort::DeviceNotFoundError, ENODEV,
                                   SerialOpenFailureKind::NotFound},
                               Row{QSerialPort::ResourceError, EBADF, SerialOpenFailureKind::Other},
                               Row{QSerialPort::ResourceError, EAGAIN, SerialOpenFailureKind::Other}}) {
            if (!controller.isOpen()) {
                check(controller.open(device, 9600, 8, 0, 1), "the pseudo-terminal reopens");
            }
            const size_t before = observed.size();
            Access::portError(controller, row.error, qt_error_string(row.code));
            QCoreApplication::processEvents();
            check(!controller.isOpen() && observed.size() == before + 1 && !observed.back().open
                      && observed.back().kind == static_cast<int>(row.kind)
                      && observed.back().error == qt_error_string(row.code),
                  "a loss closes the port with the kind its errno implies");
        }
    }
    ::close(master);
}

// A baseline whose line read fails counts every line as held, at open and on
// an in-place reload, so a line already active keys nothing until it is seen
// released and pressed again (#7175). A pseudo-terminal never reports its
// lines, so every read here fails.
void testUnreadBaselineCountsAsHeld()
{
    using Access = SerialInputBaselineTestAccess;
    auto& settings = AppSettings::instance();
    QString device;
    const int master = openPseudoTerminal(&device);
    if (master < 0) {
        check(false, "the test can create a pseudo-terminal");
        return;
    }
    // Named as the port list names it (pts/N); the reload row below uses the
    // full path a custom entry gives.
    settings.setValue("SerialPortName", device.mid(QStringLiteral("/dev/").size()));
    settings.setValue("SerialPortOpen", "True");
    settings.setValue("SerialCtsFunction", "PttInput");

    // At open: active-high CTS, held through an unreadable open.
    {
        settings.setValue("SerialCtsPolarity", "ActiveHigh");
        SerialPortController controller;
        QStringList events;
        QObject::connect(&controller, &SerialPortController::externalPttChanged, &controller,
                         [&events](bool active, const TxCoordinator::Request&) {
            events << (active ? QStringLiteral("ptt on") : QStringLiteral("ptt off"));
        });
        check(controller.loadSettings() && controller.isOpen(), "the port opens with CTS as PTT");
        Access::sample(controller, true, false, false);
        check(events.isEmpty(), "a line active through an unreadable open keys nothing");
        Access::sample(controller, false, false, false);
        Access::sample(controller, true, false, false);
        check(events == QStringList{QStringLiteral("ptt on")},
              "after a release the next press keys");
        Access::sample(controller, false, false, false);
    }

    // On reload: CTS turns active-high while held, and the read fails. The
    // port is named by its full path, and the reload still keeps it open.
    {
        settings.setValue("SerialPortName", device);
        settings.setValue("SerialCtsPolarity", "ActiveLow");
        SerialPortController controller;
        QStringList events;
        int states = 0;
        QObject::connect(&controller, &SerialPortController::externalPttChanged, &controller,
                         [&events](bool active, const TxCoordinator::Request&) {
            events << (active ? QStringLiteral("ptt on") : QStringLiteral("ptt off"));
        });
        QObject::connect(&controller, &SerialPortController::connectionStateChanged, &controller,
                         [&states] { ++states; });
        check(controller.loadSettings() && controller.isOpen(), "the port opens active-low");
        settings.setValue("SerialCtsPolarity", "ActiveHigh");
        check(controller.loadSettings() && controller.isOpen() && states == 1,
              "the polarity changes in place, without a reopen");
        Access::sample(controller, true, false, false);
        check(events.isEmpty(), "a line active through an unreadable reload keys nothing");
        Access::sample(controller, false, false, false);
        Access::sample(controller, true, false, false);
        check(events == QStringList{QStringLiteral("ptt on")},
              "after a release the next press keys");
        Access::sample(controller, false, false, false);
    }

    ::close(master);
    settings.remove("SerialCtsFunction");
    settings.remove("SerialCtsPolarity");
    settings.remove("SerialPortName");
    settings.setValue("SerialPortOpen", "False");
}

// A device loss withdraws this session's Open request, as a failed open does,
// so no later settings reload reopens the port without the operator, including
// a reload already queued behind the loss. Open requests the port again.
void testLossWithdrawsOpenRequest(const QString& dir)
{
    using Access = SerialInputBaselineTestAccess;
    auto& settings = AppSettings::instance();
    const QString link = QDir(dir).filePath(QStringLiteral("ttyLOSS"));
    const auto requested = [&settings] {
        return settings.value("SerialPortOpen").toString() == QLatin1String("True");
    };
    // The adapter appears under a stable name, as a udev link would give it.
    QString device;
    int master = openPseudoTerminal(&device);
    if (master < 0 || !QFile::link(device, link)) {
        if (master >= 0) {
            ::close(master);
        }
        check(false, "the test can link a pseudo-terminal");
        return;
    }
    settings.setValue("SerialPortName", link);
    settings.setValue("SerialPortOpen", "True");

    {
        SerialPortController controller;
        QEventLoop waitForClose;
        QObject::connect(&controller, &SerialPortController::connectionStateChanged, &waitForClose,
                         [&waitForClose](bool open, const QString&, const QString&, int, int,
                                         const QString&) {
            if (!open) {
                waitForClose.quit();
            }
        });
        check(controller.loadSettings() && controller.isOpen(), "the requested port opens");

        ::close(master);
        QTimer::singleShot(1500, &waitForClose, &QEventLoop::quit);
        waitForClose.exec();
        check(!controller.isOpen() && !requested(), "a device loss withdraws the Open request");

        // The adapter returns under the same name and an unrelated edit reloads.
        master = openPseudoTerminal(&device);
        QFile::remove(link);
        check(master >= 0 && QFile::link(device, link), "the test can relink the pseudo-terminal");
        check(controller.loadSettings() && !controller.isOpen(),
              "a reload after a loss does not reopen the port");

        settings.setValue("SerialPortOpen", "True");
        check(controller.loadSettings() && controller.isOpen(), "Open after a loss reopens the port");

        Access::queueLoss(controller, Access::portEpoch(controller));
        QMetaObject::invokeMethod(&controller, [&controller] { controller.loadSettings(); },
                                  Qt::QueuedConnection);
        QCoreApplication::processEvents();
        check(!controller.isOpen() && !requested(),
              "a reload queued behind a loss does not reopen the port");
    }
    if (master >= 0) {
        ::close(master);
    }
    QFile::remove(link);
    settings.remove("SerialPortName");
    settings.setValue("SerialPortOpen", "False");
}
#endif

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
    QCoreApplication::processEvents();
    check(observed.empty(), "Auto-open alone must leave the controller closed");

    settings.setValue("SerialPortOpen", "True");
    check(!controller.loadSettings(SerialOpenOrigin::Startup), "a missing port fails the startup attempt");
    check(!controller.loadSettings(), "a missing port fails an explicit request too");
    QCoreApplication::processEvents();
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

#ifdef Q_OS_LINUX
    testDeviceLoss();
    testHeldInputsAtLoss();
    testLateLossSparesNextPort();
    testLossErrorsAndKind();
    testLossWithdrawsOpenRequest(profile.path());
    testUnreadBaselineCountsAsHeld();
#endif
    return failures == 0 ? 0 : 1;
}
