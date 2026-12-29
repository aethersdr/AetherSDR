#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/SerialPortController.h"
#include "serial_line_fake.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QObject>
#include <QSerialPort>
#include <QString>

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

using namespace AetherSDR;
using SerialLineFake::Supply;

namespace {

constexpr int kSkipped = 77;
constexpr int kAdapterLagMs = 25;
constexpr int kQuietMs = 150;

int failures = 0;

void check(bool passed, const std::string& what)
{
    std::printf("%s %s\n", passed ? "[ OK ]" : "[FAIL]", what.c_str());
    if (!passed) {
        ++failures;
    }
}

void runFor(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 5);
        ::usleep(1000);
    }
}

struct PseudoTerminal {
    int master{-1};
    QString device;
    PseudoTerminal()
    {
        master = ::posix_openpt(O_RDWR | O_NOCTTY);
        if (master >= 0 && ::grantpt(master) == 0 && ::unlockpt(master) == 0) {
            device = QFile::decodeName(::ptsname(master));
        }
    }
    ~PseudoTerminal()
    {
        if (master >= 0) {
            ::close(master);
        }
    }
    PseudoTerminal(const PseudoTerminal&) = delete;
    PseudoTerminal& operator=(const PseudoTerminal&) = delete;
};

struct PttLog {
    std::vector<bool> edges;
    void watch(SerialPortController& controller)
    {
        QObject::connect(&controller, &SerialPortController::externalPttChanged, &controller,
                         [this](bool active, const TxCoordinator::Request&) {
            edges.push_back(active);
        });
    }
    bool pressed() const { return !edges.empty() && edges.back(); }
};

void configure(const QString& device, const QString& dtr, const QString& rts)
{
    auto& settings = AppSettings::instance();
    settings.setValue("SerialPortName", device);
    settings.setValue("SerialPortOpen", "True");
    settings.setValue("SerialDtrFunction", dtr);
    settings.setValue("SerialRtsFunction", rts);
    settings.setValue("SerialDtrPolarity", "ActiveHigh");
    settings.setValue("SerialRtsPolarity", "ActiveHigh");
    settings.setValue("SerialCtsFunction", "PttInput");
    settings.setValue("SerialCtsPolarity", "ActiveHigh");
}

bool fakeIsInPlace(const QString& device)
{
    SerialLineFake::powerDown();
    QSerialPort port(device);
    if (!port.open(QIODevice::ReadWrite) || !port.setDataTerminalReady(true)) {
        return false;
    }
    return SerialLineFake::dtr()
        && port.pinoutSignals().testFlag(QSerialPort::DataTerminalReadySignal);
}

void testFootSwitchPoweredByAnUnassignedLine(const QString& device)
{
    for (const Supply supply : {Supply::Dtr, Supply::Rts}) {
        const std::string line = supply == Supply::Dtr ? "DTR" : "RTS";
        SerialLineFake::powerDown();
        SerialLineFake::wireFootSwitch(supply, kAdapterLagMs);
        configure(device, "None", "None");
        PttLog ptt;
        SerialPortController controller;
        ptt.watch(controller);
        check(controller.loadSettings() && controller.isOpen(), line + ": the port opens");
        check(SerialLineFake::dtr() && SerialLineFake::rts(),
              line + ": open holds both unassigned lines high");
        runFor(kQuietMs);
        check(ptt.edges.empty(), line + ": opening keys nothing");
        SerialLineFake::setFootSwitch(true);
        runFor(kQuietMs);
        check(ptt.edges == std::vector<bool>{true}, line + ": pressing the foot switch keys PTT");
        SerialLineFake::setFootSwitch(false);
        runFor(kQuietMs);
        check(ptt.edges == std::vector<bool>({true, false}), line + ": releasing it unkeys PTT");
    }
}

void testAssignedLinesOpenIdle(const QString& device)
{
    SerialLineFake::powerDown();
    configure(device, "PTT", "CwKey");
    AppSettings::instance().setValue("SerialRtsPolarity", "ActiveLow");
    SerialPortController controller;
    check(controller.loadSettings() && controller.isOpen(), "assigned lines: the port opens");
    check(!SerialLineFake::dtr(), "assigned lines: an active-high PTT line opens low");
    check(SerialLineFake::rts(), "assigned lines: an active-low CW line opens high");
}

void testFootSwitchHeldAtOpen(const QString& device)
{
    SerialLineFake::powerDown();
    SerialLineFake::wireFootSwitch(Supply::Dtr, kAdapterLagMs);
    SerialLineFake::setFootSwitch(true);
    configure(device, "None", "None");
    PttLog ptt;
    SerialPortController controller;
    ptt.watch(controller);
    check(controller.loadSettings() && controller.isOpen(), "held at open: the port opens");
    runFor(kQuietMs);
    check(!ptt.pressed(), "held at open: a switch that open() powers keys nothing");
    SerialLineFake::setFootSwitch(false);
    runFor(kQuietMs);
    SerialLineFake::setFootSwitch(true);
    runFor(kQuietMs);
    check(ptt.pressed(), "held at open: the next press keys");
}

void testReloadInPlace(const QString& device)
{
    auto& settings = AppSettings::instance();
    SerialLineFake::powerDown();
    SerialLineFake::wireFootSwitch(Supply::Dtr, kAdapterLagMs);
    configure(device, "PTT", "PTT");
    PttLog ptt;
    int states = 0;
    SerialPortController controller;
    ptt.watch(controller);
    QObject::connect(&controller, &SerialPortController::connectionStateChanged, &controller,
                     [&states] { ++states; });
    check(controller.loadSettings() && controller.isOpen(), "reload: the port opens");
    check(!SerialLineFake::dtr() && !SerialLineFake::rts(), "reload: both PTT lines open low");

    settings.setValue("SerialDtrFunction", "None");
    SerialLineFake::setFootSwitch(true);
    check(controller.loadSettings() && SerialLineFake::dtr() && !SerialLineFake::rts(),
          "reload: DTR returned to None is held high, RTS stays idle");
    runFor(kQuietMs);
    check(!ptt.pressed(), "reload: a switch held while DTR powers it keys nothing");

    controller.setTransmitting(true);
    check(controller.loadSettings() && SerialLineFake::rts(),
          "reload: an unchanged PTT line stays asserted while transmitting");
    controller.setTransmitting(false);
    check(SerialLineFake::dtr() && !SerialLineFake::rts(), "reload: unkeying drops RTS alone");

    SerialLineFake::setFootSwitch(false);
    runFor(kQuietMs);
    settings.setValue("SerialDtrFunction", "PTT");
    check(controller.loadSettings() && !SerialLineFake::dtr(),
          "reload: DTR assigned to PTT drops to idle, not keyed");
    check(states == 1, "reload: every change applied without a reopen");
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("serial-output-line-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "no settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    const PseudoTerminal terminal;
    if (terminal.device.isEmpty() || !fakeIsInPlace(terminal.device)) {
        std::fprintf(stderr, "skipped: no pseudo-terminal, or its modem lines cannot be faked\n");
        return kSkipped;
    }

    testFootSwitchPoweredByAnUnassignedLine(terminal.device);
    testAssignedLinesOpenIdle(terminal.device);
    testFootSwitchHeldAtOpen(terminal.device);
    testReloadInPlace(terminal.device);

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
