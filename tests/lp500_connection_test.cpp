#include "core/Lp500Connection.h"
#include "core/Lp500Protocol.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QEventLoop>
#include <QList>
#include <QPointer>
#include <QTimer>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void check(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) {
        ++g_failed;
    }
}

// Injected HID port: records what the connection asks for and lets the test
// play the device's side. No USB device or hidapi is touched.
class FakePort final : public Lp500HidPort {
public:
    using Lp500HidPort::Lp500HidPort;
    void open(const QString& path) override { openedPath = path; }
    void write(const QByteArray& report) override { writes.append(report); }
    void close() override { ++closes; }

    QString openedPath;
    QList<QByteArray> writes;
    int closes{0};
};

// Captured idle report from an LP-700 (see lp500_protocol_test.cpp).
const QByteArray kIdle = QByteArray::fromHex(
    "0000000001010b000000010a01050700010b0100020000000000002c010e001400000000006400003d50030303"
    "0000000000000000000000000000000000008f");

struct Rig {
    Lp500Connection connection;
    QList<Lp500UsbDevice> present;
    QPointer<FakePort> port;
    int ports{0};
    int connected{0};
    int disconnected{0};
    QStringList failures;
    QList<Lp500::Reading> readings;
    QList<bool> flowing;

    Rig()
    {
        connection.setDeviceSource([this] { return present; });
        connection.setPortFactory([this](QObject* parent) -> Lp500HidPort* {
            ++ports;
            port = new FakePort(parent);
            return port;
        });
        QObject::connect(&connection, &Lp500Connection::connected, [this] { ++connected; });
        QObject::connect(&connection, &Lp500Connection::disconnected, [this] { ++disconnected; });
        QObject::connect(&connection, &Lp500Connection::connectionFailed,
                         [this](const QString& e) { failures.append(e); });
        QObject::connect(&connection, &Lp500Connection::readingUpdated,
                         [this](const Lp500::Reading& r) { readings.append(r); });
        QObject::connect(&connection, &Lp500Connection::dataFlowingChanged,
                         [this](bool f) { flowing.append(f); });
    }

    void plugIn(const QString& serial = QStringLiteral("0x00000001"),
                const QString& path = QStringLiteral("/dev/hidraw3"))
    {
        present.append({path, serial, QStringLiteral("LP-500")});
    }

    void openNow()
    {
        if (port) {
            emit port->opened();
        }
    }
};

unsigned char commandOf(const QByteArray& report)
{
    return report.size() > 1 ? static_cast<unsigned char>(report.at(1)) : 0;
}

void testNoMeter()
{
    Rig rig;
    rig.connection.setAutoReconnect(true);
    rig.connection.connectDevice();
    check("no meter: one failure reported", rig.failures.size() == 1);
    check("no meter: no port created", rig.ports == 0);
    check("no meter: keeps waiting with auto-reconnect", rig.connection.isConnecting()
          && rig.connection.reconnectPending());

    Rig manual;
    manual.connection.setAutoReconnect(false);
    manual.connection.connectDevice();
    check("no meter, no auto-reconnect: attempt ends",
          !manual.connection.isConnecting() && !manual.connection.reconnectPending());

    // Unticking auto-reconnect while waiting ends the wait, as a failed
    // attempt without auto-reconnect does; it does not read as connecting.
    Rig toggled;
    toggled.connection.setAutoReconnect(true);
    toggled.connection.connectDevice();
    toggled.connection.setAutoReconnect(false);
    check("auto-reconnect off while waiting: wait ends",
          !toggled.connection.isConnecting() && !toggled.connection.reconnectPending()
              && toggled.connection.description().isEmpty());
}

void runEventsFor(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

// A meter left off backs off from 2 s instead of a whole-bus HID scan every
// 2 s; an operator connect, or the meter opening, starts again at 2 s.
void testRetryBackoff()
{
    Rig rig;
    rig.connection.setAutoReconnect(true);
    rig.connection.connectDevice();
    check("first retry after 2 s",
          rig.connection.reconnectPending() && rig.connection.retryIntervalMs() == 2000);

    runEventsFor(Lp500Connection::kRetryIntervalMs + 300);
    check("next retry backs off to 4 s",
          rig.connection.reconnectPending() && rig.connection.retryIntervalMs() == 4000);
    check("a retry that finds nothing reports no new failure", rig.failures.size() == 1);

    rig.plugIn();
    rig.connection.connectDevice();
    rig.openNow();
    check("operator connect finds the meter", rig.connection.isConnected());
    emit rig.port->failed(QStringLiteral("HID read failed"));
    rig.present.clear();
    check("after the meter was open, the first retry is 2 s again",
          rig.connection.reconnectPending() && rig.connection.retryIntervalMs() == 2000);
}

void testConnectPollAndRead()
{
    Rig rig;
    rig.plugIn();
    rig.connection.connectDevice();
    check("opens the meter's HID path", rig.port && rig.port->openedPath == QStringLiteral("/dev/hidraw3"));
    check("not connected before the port opens", !rig.connection.isConnected() && rig.connected == 0);

    rig.openNow();
    check("connected once open", rig.connection.isConnected() && rig.connected == 1);
    check("polls at once on open", rig.port->writes.size() == 1 && commandOf(rig.port->writes[0]) == 0x30);
    check("poll report carries report ID 0",
          rig.port->writes[0].size() == Lp500::kReportSize + 1 && rig.port->writes[0].at(0) == 0);
    check("no data flowing before a report", !rig.connection.isDataFlowing());
    check("description names the meter",
          rig.connection.description() == QStringLiteral("LP-500 · USB 0x00000001"));

    emit rig.port->reportReceived(kIdle);
    check("a valid report is delivered", rig.readings.size() == 1);
    check("data flowing after a valid report", rig.connection.isDataFlowing()
          && rig.flowing == QList<bool>{true});

    emit rig.port->reportReceived(kIdle.left(10));
    check("a malformed report is dropped", rig.readings.size() == 1);
}

void testSteps()
{
    Rig rig;
    rig.connection.stepChannel();
    check("step ignored while disconnected", rig.ports == 0);

    rig.plugIn();
    rig.connection.connectDevice();
    rig.connection.stepRange();
    check("step ignored before the port opens", rig.port && rig.port->writes.isEmpty());

    rig.openNow();
    rig.port->writes.clear();
    rig.connection.stepChannel();
    rig.connection.stepRange();
    check("channel then range steps written",
          rig.port->writes.size() == 2 && commandOf(rig.port->writes[0]) == 56
              && commandOf(rig.port->writes[1]) == 57);
}

void testSerialPreference()
{
    Rig rig;
    rig.plugIn(QStringLiteral("A"), QStringLiteral("path-a"));
    rig.plugIn(QStringLiteral("B"), QStringLiteral("path-b"));
    rig.connection.connectDevice(QStringLiteral("B"));
    check("saved serial is preferred", rig.port && rig.port->openedPath == QStringLiteral("path-b"));

    Rig fallback;
    fallback.plugIn(QStringLiteral("A"), QStringLiteral("path-a"));
    fallback.connection.connectDevice(QStringLiteral("gone"));
    check("first meter used when the saved one is absent",
          fallback.port && fallback.port->openedPath == QStringLiteral("path-a"));
}

void testUnplugAndDisconnect()
{
    Rig rig;
    rig.connection.setAutoReconnect(true);
    rig.plugIn();
    rig.connection.connectDevice();
    rig.openNow();
    emit rig.port->reportReceived(kIdle);
    FakePort* first = rig.port;

    emit first->failed(QStringLiteral("HID read failed"));
    check("unplug: disconnected once", rig.disconnected == 1 && !rig.connection.isConnected());
    check("unplug: port closed", first->closes == 1);
    check("unplug: data no longer flowing", !rig.connection.isDataFlowing());
    check("unplug: retry armed", rig.connection.reconnectPending());
    check("unplug: failure reported", rig.failures == QStringList{QStringLiteral("HID read failed")});

    rig.connection.disconnect();
    check("disconnect cancels the retry", !rig.connection.reconnectPending()
          && !rig.connection.isConnecting());
    check("disconnect while down emits nothing more", rig.disconnected == 1);

    Rig live;
    live.plugIn();
    live.connection.connectDevice();
    live.openNow();
    FakePort* port = live.port;
    live.connection.disconnect();
    check("operator disconnect: disconnected and closed",
          live.disconnected == 1 && port->closes == 1 && live.connection.description().isEmpty());
}

// Enumeration keeps only devices whose USB strings name a TelePost meter;
// anything else on Microchip's shared 04D8:0001 is never opened.
void testDeviceMatching()
{
    check("TelePost LP-500 / LP-700 matches",
          Lp500::isTelePostMeter(QStringLiteral("TelePost Inc."), QStringLiteral("LP-500")));
    check("manufacturer alone matches",
          Lp500::isTelePostMeter(QStringLiteral("TELEPOST INC."), QString()));
    check("unreadable manufacturer, LP- product matches",
          Lp500::isTelePostMeter(QString(), QStringLiteral("LP-700")));
    check("Microchip demo device on 04D8:0001 rejected",
          !Lp500::isTelePostMeter(QStringLiteral("Microchip Technology Inc."),
                                  QStringLiteral("Simple HID Device Demo")));
    check("other vendor's product on the shared PID rejected",
          !Lp500::isTelePostMeter(QStringLiteral("Example Corp"), QStringLiteral("USB Relay")));
    check("LP- product under another readable manufacturer rejected",
          !Lp500::isTelePostMeter(QStringLiteral("Microchip Technology Inc."),
                                  QStringLiteral("LP-700")));
    check("no strings at all rejected", !Lp500::isTelePostMeter(QString(), QString()));
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testNoMeter();
    testRetryBackoff();
    testConnectPollAndRead();
    testSteps();
    testSerialPreference();
    testUnplugAndDisconnect();
    testDeviceMatching();
    std::printf("%d failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
