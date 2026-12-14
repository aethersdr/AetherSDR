// Ctr2ProxyModel destination handling: the relay targets only the radio its
// owner pushes in, and every unusable case keeps Start disabled with the
// pushed reason. Socket-free but for one case: a relay that reaches its radio
// connection gets an injected socket, except in testSeveralDevicesAtOnce,
// whose links go all the way up to a QTcpServer listening on 127.0.0.1 (an
// ephemeral port; a generic byte peer, no radio protocol). When that case cannot
// bind or reach it, the binary exits 77 (skipped) once every other case has passed.
// No real USB device is enumerated or opened: every model is built with an
// injected backend, and the default one is a tripwire that fails the run.

#include "Ctr2ProxyTestBackend.h"
#include "TestSettingsProfile.h"
#include "core/Ctr2HidFraming.h"
#include "core/AppSettings.h"
#include "core/Ctr2RelaySettings.h"
#include "core/Ctr2HidPort.h"
#include "core/Ctr2UsbRelay.h"
#include "models/Ctr2ProxyModel.h"
#include "gui/Ctr2AccessRule.h"
#include "gui/Ctr2ActionRetry.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QMutex>
#include <QSemaphore>
#include <QTimer>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#ifdef Q_OS_LINUX
#include <unistd.h>
#endif

using AetherSDR::Ctr2ProxyModel;

namespace {

int g_failures = 0;
bool g_socketCaseSkipped = false;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

struct PortLog {
    int opened{0};
    int shutdowns{0};
    bool openOnCreate{true};
    bool closedWithClosed{false};
};

// Injected HID port: records whether the relay told the CTR2 CLOSED on close.
class FakePort : public AetherSDR::Ctr2HidPort {
public:
    explicit FakePort(std::shared_ptr<PortLog> log) : m_log(std::move(log)), m_open(m_log->openOnCreate)
    {
        ++m_log->opened;
    }
    bool isOpen() const override { return m_open; }
    void send(const std::vector<AetherSDR::ctr2hid::Report>&) override {}
    void discardQueued() override {}
    void shutdown(const std::vector<AetherSDR::ctr2hid::Report>& final) override
    {
        ++m_log->shutdowns;
        m_log->closedWithClosed = final.size() == 1
            && final[0][3] == static_cast<std::uint8_t>(AetherSDR::ctr2hid::MessageType::Closed);
        m_open = false;
        deleteLater();
    }
    QString description() const override { return QStringLiteral("Fake CTR2"); }

private:
    std::shared_ptr<PortLog> m_log;
    bool m_open{true};
};

// A radio socket that never connects: a test whose CTR2 answers READY keeps
// the relay Connecting without reaching the network.
class InertRadioSocket final : public QTcpSocket {
public:
    using QTcpSocket::connectToHost;
    void connectToHost(const QString&, quint16, OpenMode = ReadWrite,
                       NetworkLayerProtocol = AnyIPProtocol) override
    {
    }
};

void injectInertRadio(Ctr2ProxyModel& model)
{
    model.setUsbRadioSocketFactory([] { return new InertRadioSocket; });
}

using Ctr2ProxyTestBackend::inertUsb;

// A relay port whose device offers link extensions it did not take.
class OfferPort : public FakePort {
public:
    using FakePort::FakePort;
    void offer(quint32 offered) { setExtensions(0, std::nullopt, offered); }
};

// Injected firmware-probe port: the test decides when negotiation finishes.
class ProbePort : public AetherSDR::Ctr2HidPort {
public:
    explicit ProbePort(QString path, std::shared_ptr<PortLog> log)
        : m_path(std::move(path)), m_log(std::move(log))
    {
        ++m_log->opened;
    }
    bool isOpen() const override { return true; }
    void send(const std::vector<AetherSDR::ctr2hid::Report>&) override {}
    void discardQueued() override {}
    void shutdown(const std::vector<AetherSDR::ctr2hid::Report>&) override
    {
        ++m_log->shutdowns;
        deleteLater();
    }
    QString description() const override { return m_path; }
    void negotiate(int major, quint32 offered = 0)
    {
        AetherSDR::ctr2hid::deviceinfo::Info info;
        info.major = major;
        setExtensions(0, info, offered);
    }
    QString path() const { return m_path; }

private:
    QString m_path;
    std::shared_ptr<PortLog> m_log;
};

// RFC #7720: a TCI-capable CTR2 on a link that carries TCI.
class TciPort : public FakePort {
public:
    using FakePort::FakePort;
    void offerTci()
    {
        setExtensions(AetherSDR::ctr2hid::kTciBit, std::nullopt, AetherSDR::ctr2hid::kTciBit);
    }
    void ready()
    {
        std::vector<AetherSDR::ctr2hid::Report> r;
        AetherSDR::ctr2hid::FrameEncoder e;
        e.encodeControl(AetherSDR::ctr2hid::MessageType::Ready, &r);
        emit reportsReceived(QByteArray(reinterpret_cast<const char*>(r[0].data()),
                                        AetherSDR::ctr2hid::kReportBytes));
    }
    void tciReady()
    {
        std::vector<AetherSDR::ctr2hid::Report> r;
        AetherSDR::ctr2hid::FrameEncoder e;
        e.encodeControl(AetherSDR::ctr2hid::MessageType::TciReady, &r);
        emit reportsReceived(QByteArray(reinterpret_cast<const char*>(r[0].data()),
                                        AetherSDR::ctr2hid::kReportBytes));
    }
    void hello()   // the controller restarts its link, as on a change of mode
    {
        std::vector<AetherSDR::ctr2hid::Report> r;
        AetherSDR::ctr2hid::FrameEncoder e;
        e.encodeControl(AetherSDR::ctr2hid::MessageType::Hello, &r);
        emit reportsReceived(QByteArray(reinterpret_cast<const char*>(r[0].data()),
                                        AetherSDR::ctr2hid::kReportBytes));
    }
};

class StubTciClient : public AetherSDR::TciLocalClient {
public:
    explicit StubTciClient(bool* deleted) : m_deleted(deleted) { *m_deleted = false; }
    ~StubTciClient() override { *m_deleted = true; }
    void start() override {}
    bool sendText(const QString&) override { return true; }

private:
    bool* m_deleted;
};

void testUsbTciWithAnyRadio()
{
    Ctr2ProxyModel model(inertUsb());
    auto log = std::make_shared<PortLog>();
    QPointer<TciPort> port;
    AetherSDR::Ctr2HidPort::DeviceInfo ctr2{QStringLiteral("fake-path"), 0x303A, 0x1001,
                                            {}, QStringLiteral("ESP32S3_DEV"), {}};
    model.setUsbBackend([ctr2] { return QList<AetherSDR::Ctr2HidPort::DeviceInfo>{ctr2}; },
                        [log, &port](const AetherSDR::Ctr2HidPort::DeviceInfo&, QString*) {
                            auto* p = new TciPort(log);
                            p->offerTci();
                            port = p;
                            return static_cast<AetherSDR::Ctr2HidPort*>(p);
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbDevicePath(ctr2.path);
    int attaches = 0;
    bool detached = false;
    model.setTciClientFactory([&](const QString&, QString*) -> AetherSDR::TciLocalClient* {
        ++attaches;
        return new StubTciClient(&detached);
    });
    const auto settle = [] {
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::processEvents();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
    };

    model.setAetherRadio({}, 0, {}, QStringLiteral("Connect AetherSDR to a radio first"));
    check(!model.configurationProblem().isEmpty(), "with no radio at all, USB cannot start");
    model.setAetherConnected(true, QStringLiteral("Hermes-Lite 2"));
    model.setAetherRadio({}, 0, {},
                         QStringLiteral("This radio does not accept another client alongside AetherSDR"));
    check(model.configurationProblem().isEmpty(), "with any connected radio, USB can start");
    check(model.aetherRadioLabel().contains(QStringLiteral("Hermes-Lite 2"))
              && model.aetherRadioLabel().contains(QStringLiteral("TCI")),
          "the Radio row says the radio is reached over USB TCI only");
    check(model.start() && model.isRunning(), "the relay starts with a non-Flex radio");
    check(port, "fixture: the port is open");
    if (!port) { return; }
    port->tciReady();
    settle();
    check(attaches == 1 && model.usbCarriesTci(ctr2.path), "a TCI_READY attaches a TCI client");
    check(model.stateText() == QStringLiteral("Relaying TCI"), "the row says it relays TCI");

    model.setAetherConnected(false, {});
    model.setAetherRadio({}, 0, {}, QStringLiteral("Connect AetherSDR to a radio first"));
    settle();
    check(model.isRunning() && model.usbCarriesTci(ctr2.path) && !detached,
          "a TCI link stays when AetherSDR disconnects, as a network TCI client does");
    model.setAetherConnected(true, QStringLiteral("FLEX-8600"));
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992,
                         QStringLiteral("FLEX-8600  192.0.2.10"), {});
    settle();
    check(model.isRunning() && model.usbCarriesTci(ctr2.path) && !detached,
          "and when it connects to another radio");
    model.stop();
    settle();
    check(detached, "Stop detaches the TCI client");
}

bool waitUntil(const std::function<bool()>& predicate, int timeoutMs);

// With a radio that is not a Flex: an idle relay stops when AetherSDR
// disconnects, a rename is not a new connection, and a controller refused a
// Flex link did answer.
void testUsbNonFlexRadioEdges()
{
    Ctr2ProxyModel model(inertUsb());
    auto log = std::make_shared<PortLog>();
    QPointer<TciPort> port;
    AetherSDR::Ctr2HidPort::DeviceInfo ctr2{QStringLiteral("fake-path"), 0x303A, 0x1001,
                                            {}, QStringLiteral("ESP32S3_DEV"), {}};
    model.setUsbBackend([ctr2] { return QList<AetherSDR::Ctr2HidPort::DeviceInfo>{ctr2}; },
                        [log, &port](const AetherSDR::Ctr2HidPort::DeviceInfo&, QString*) {
                            auto* p = new TciPort(log);
                            p->offerTci();
                            port = p;
                            return static_cast<AetherSDR::Ctr2HidPort*>(p);
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbDevicePath(ctr2.path);
    model.setNoAnswerHintMs(150);
    const QString noFlex = QStringLiteral("This radio does not accept another client alongside AetherSDR");
    model.setAetherConnected(true, QStringLiteral("Hermes-Lite 2"));
    model.setAetherRadio({}, 0, {}, noFlex);

    check(model.start(ctr2.path) && port, "fixture: the relay starts with a non-Flex radio");
    if (!port) { return; }
    port->ready();   // the controller asks for Flex
    waitUntil([] { return false; }, 400);
    check(model.lastError(ctr2.path).contains(noFlex),
          "a controller asking for Flex is told why there is none");
    check(model.isRunning(ctr2.path),
          "and, able to ask for TCI instead, is still called");
    check(model.noAnswerHint(ctr2.path).isEmpty(),
          "and is not reported as never having answered");

    model.setAetherConnected(false, {});
    model.setAetherRadio({}, 0, {}, QStringLiteral("Connect AetherSDR to a radio first"));
    check(!model.isRunning(ctr2.path), "an idle relay stops when AetherSDR disconnects");
    check(model.lastError(ctr2.path).contains(QStringLiteral("Hermes-Lite 2")),
          "and the reason names the radio");

    model.setAetherConnected(true, QStringLiteral("Hermes-Lite 2"));
    model.setAetherRadio({}, 0, {}, noFlex);
    model.setAutoStart(true);
    waitUntil([&] { return model.isRunning(ctr2.path); }, 3000);
    check(model.isRunning(ctr2.path), "fixture: the relay starts automatically");
    model.stopByOperator(ctr2.path);
    model.setAetherConnected(true, QStringLiteral("Hermes-Lite 2 \"Shack\""));
    waitUntil([] { return false; }, 400);
    check(!model.isRunning(ctr2.path), "a rename is not a new connection: Stop still holds");
    model.setAutoStart(false);
}

// Firmware with no USB TCI (no link bit 6) can use only the Flex radio. With
// none to give it, its relay stops after the first refusal instead of being
// refused every few seconds, and only a new radio connection starts it again.
void testUsbNoTciFirmwareStopsWhenRefused()
{
    Ctr2ProxyModel model(inertUsb());
    auto log = std::make_shared<PortLog>();
    QPointer<TciPort> port;
    AetherSDR::Ctr2HidPort::DeviceInfo ctr2{QStringLiteral("fake-path"), 0x303A, 0x1001,
                                            {}, QStringLiteral("ESP32S3_DEV"), {}};
    model.setUsbBackend([ctr2] { return QList<AetherSDR::Ctr2HidPort::DeviceInfo>{ctr2}; },
                        [log, &port](const AetherSDR::Ctr2HidPort::DeviceInfo&, QString*) {
                            port = new TciPort(log);   // offers no TCI
                            return static_cast<AetherSDR::Ctr2HidPort*>(port.data());
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbDevicePath(ctr2.path);
    const QString noFlex = QStringLiteral("This radio does not accept another client alongside AetherSDR");
    model.setAetherConnected(true, QStringLiteral("Hermes-Lite 2"));
    model.setAetherRadio({}, 0, {}, noFlex);
    model.setAutoStart(true);
    check(waitUntil([&] { return model.isRunning(ctr2.path) && port; }, 3000),
          "fixture: the relay starts automatically with a non-Flex radio");
    if (!port) {
        model.setAutoStart(false);
        return;
    }
    port->ready();
    check(waitUntil([&] { return !model.isRunning(ctr2.path); }, 2000),
          "firmware with no USB TCI, refused the Flex radio, stops");
    check(model.lastError(ctr2.path).contains(noFlex)
              && model.lastError(ctr2.path).contains(QStringLiteral("no USB TCI")),
          "and the row says why");
    const int opened = log->opened;
    check(!waitUntil([&] { return model.isRunning(ctr2.path); },
                     Ctr2ProxyModel::kAutoStartRetryMs + 2000)
              && log->opened == opened,
          "it is not started again automatically");
    model.setAetherConnected(false, {});
    model.setAetherRadio({}, 0, {}, QStringLiteral("Connect AetherSDR to a radio first"));
    model.setAetherConnected(true, QStringLiteral("Hermes-Lite 2"));
    model.setAetherRadio({}, 0, {}, noFlex);
    check(waitUntil([&] { return model.isRunning(ctr2.path); }, 3000),
          "until AetherSDR's next radio connection");
    model.setAutoStart(false);
    model.stop();
}

// A controller in TCI mode keeps its relay across a radio change even between
// sessions: here its TCI_READY was refused while the TCI server was off.
void testUsbTciModeSurvivesBetweenSessions()
{
    Ctr2ProxyModel model(inertUsb());
    auto log = std::make_shared<PortLog>();
    QPointer<TciPort> port;
    AetherSDR::Ctr2HidPort::DeviceInfo ctr2{QStringLiteral("fake-path"), 0x303A, 0x1001,
                                            {}, QStringLiteral("ESP32S3_DEV"), {}};
    model.setUsbBackend([ctr2] { return QList<AetherSDR::Ctr2HidPort::DeviceInfo>{ctr2}; },
                        [log, &port](const AetherSDR::Ctr2HidPort::DeviceInfo&, QString*) {
                            auto* p = new TciPort(log);
                            p->offerTci();
                            port = p;
                            return static_cast<AetherSDR::Ctr2HidPort*>(p);
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbDevicePath(ctr2.path);
    const QString tciOff = QStringLiteral("Turn on the TCI server");
    model.setTciClientFactory([&](const QString&, QString* whyNot) -> AetherSDR::TciLocalClient* {
        *whyNot = tciOff;
        return nullptr;
    });
    model.setAetherConnected(true, QStringLiteral("Hermes-Lite 2"));
    model.setAetherRadio({}, 0, {},
                         QStringLiteral("This radio does not accept another client alongside AetherSDR"));
    check(model.start(ctr2.path) && port, "fixture: the relay starts");
    if (!port) { return; }
    port->tciReady();
    waitUntil([] { return false; }, 200);
    check(model.isRunning(ctr2.path) && !model.usbCarriesTci(ctr2.path)
              && model.lastError(ctr2.path).contains(tciOff),
          "fixture: the controller asked for TCI and was refused");
    model.setAetherConnected(true, QStringLiteral("FLEX-8600"));
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992,
                         QStringLiteral("FLEX-8600  192.0.2.10"), {});
    check(model.isRunning(ctr2.path),
          "a controller in TCI mode, between sessions, keeps its relay across a radio switch");
    model.setAetherConnected(false, {});
    model.setAetherRadio({}, 0, {}, QStringLiteral("Connect AetherSDR to a radio first"));
    check(model.isRunning(ctr2.path), "and across a disconnect");
    model.stop();
}

// A stop reason names the radio AetherSDR left, Flex or not, and a change to a
// radio with no Flex endpoint is a switch, not a disconnect.
void testUsbStopReasonsNameTheRadio()
{
    Ctr2ProxyModel model(inertUsb());
    auto log = std::make_shared<PortLog>();
    QPointer<TciPort> port;
    AetherSDR::Ctr2HidPort::DeviceInfo ctr2{QStringLiteral("fake-path"), 0x303A, 0x1001,
                                            {}, QStringLiteral("ESP32S3_DEV"), {}};
    model.setUsbBackend([ctr2] { return QList<AetherSDR::Ctr2HidPort::DeviceInfo>{ctr2}; },
                        [log, &port](const AetherSDR::Ctr2HidPort::DeviceInfo&, QString*) {
                            auto* p = new TciPort(log);
                            p->offerTci();
                            port = p;
                            return static_cast<AetherSDR::Ctr2HidPort*>(p);
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbDevicePath(ctr2.path);
    bool detached = false;
    model.setTciClientFactory([&](const QString&, QString*) -> AetherSDR::TciLocalClient* {
        return new StubTciClient(&detached);
    });
    const QString noFlex = QStringLiteral("This radio does not accept another client alongside AetherSDR");
    const auto onFlex = [&model](const QString& name, const char* address) {
        model.setAetherConnected(true, name);
        model.setAetherRadio(QHostAddress(QString::fromLatin1(address)), 4992, name, {});
    };
    const auto onHl2 = [&model, &noFlex] {
        model.setAetherConnected(true, QStringLiteral("Hermes-Lite 2"));
        model.setAetherRadio({}, 0, {}, noFlex);
    };

    onFlex(QStringLiteral("FLEX-8600"), "192.0.2.10");
    check(model.start(ctr2.path) && port, "fixture: the relay starts");
    if (!port) { return; }
    onHl2();   // the controller has not answered: an idle relay
    check(!model.isRunning(ctr2.path), "an idle relay stops when AetherSDR switches to a non-Flex radio");
    check(model.lastError(ctr2.path).contains(QStringLiteral("switched from FLEX-8600")),
          "and says AetherSDR switched radios, naming the one it left");

    onFlex(QStringLiteral("FLEX-8600"), "192.0.2.10");
    check(model.start(ctr2.path) && port, "fixture: started again");
    if (!port) { return; }
    port->tciReady();
    waitUntil([] { return false; }, 200);
    onHl2();
    check(model.isRunning(ctr2.path) && model.usbCarriesTci(ctr2.path),
          "fixture: the TCI link stays on the non-Flex radio");
    port->hello();   // the controller changes to Flex mode
    waitUntil([] { return false; }, 200);
    port->ready();
    waitUntil([] { return false; }, 200);
    check(model.isRunning(ctr2.path) && !model.usbCarriesTci(ctr2.path)
              && model.lastError(ctr2.path).contains(noFlex),
          "fixture: in Flex mode it is refused, and still called");
    onFlex(QStringLiteral("FLEX-6600"), "192.0.2.11");
    check(!model.isRunning(ctr2.path), "a relay in Flex mode stops on the next switch");
    check(model.lastError(ctr2.path).contains(QStringLiteral("switched from Hermes-Lite 2")),
          "and names the non-Flex radio it was on");
}

void testRelayFollowsAetherSdrsRadio()
{
    Ctr2ProxyModel model(inertUsb());
    auto log = std::make_shared<PortLog>();
    AetherSDR::Ctr2HidPort::DeviceInfo ctr2{QStringLiteral("fake-path"), 0x303A, 0x1001,
                                            {}, QStringLiteral("ESP32S3_DEV"), {}};
    model.setUsbBackend([ctr2] { return QList<AetherSDR::Ctr2HidPort::DeviceInfo>{ctr2}; },
                        [log](const AetherSDR::Ctr2HidPort::DeviceInfo&, QString*) {
                            return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbDevicePath(ctr2.path);
    const QHostAddress radioA(QStringLiteral("192.0.2.10"));
    const QHostAddress radioB(QStringLiteral("192.0.2.11"));
    model.setAetherRadio(radioA, 4992, QStringLiteral("FLEX-8600 \"Shack\"  192.0.2.10"), {});
    check(model.configurationProblem().isEmpty(), "USB relay is ready with a radio and a device");
    check(model.start() && model.isRunning() && log->opened == 1, "relay starts on the pushed radio");
    check(model.radioEndpoint() == QStringLiteral("192.0.2.10:4992"), "it targets that radio on 4992");
    check(model.peerEndpoint() == ctr2.shortName() && !model.peerEndpoint().contains(QLatin1Char('(')),
          "the status names the device, without the IDs the list shows");

    model.setAetherRadio(radioA, 4992, QStringLiteral("FLEX-8600 \"Renamed\"  192.0.2.10"), {});
    check(model.isRunning(), "an info update about the same radio keeps the relay running");

    model.setAetherRadio(radioB, 4992, QStringLiteral("FLEX-6600  192.0.2.11"), {});
    check(!model.isRunning(), "switching radios in AetherSDR stops the relay");
    check(log->closedWithClosed, "the CTR2 is told CLOSED when the relay is torn down");
    check(model.lastError().contains(QStringLiteral("switched from")), "the reason is shown");
    check(model.configurationProblem().isEmpty(), "the operator may start again on the new radio");

    log->closedWithClosed = false;
    check(model.start() && model.radioEndpoint() == QStringLiteral("192.0.2.11:4992"),
          "a new Start captures the new radio");
    check(model.lastError().isEmpty(), "starting clears the old stop reason");
    model.setAetherRadio({}, 0, {}, {});
    check(!model.isRunning() && log->closedWithClosed, "disconnecting AetherSDR stops the relay");
    check(model.lastError().contains(QStringLiteral("no longer connected")), "the disconnect reason is shown");

    model.setAetherRadio(radioA, 5000, QStringLiteral("FLEX-8600  192.0.2.10"), {});
    check(model.start() && model.radioEndpoint() == QStringLiteral("192.0.2.10:5000"),
          "the radio's own port is used, not an assumed 4992");
    model.setAetherRadio(radioA, 4992, QStringLiteral("FLEX-8600  192.0.2.10"), {});
    check(!model.isRunning(), "a different port on the same address is a different radio endpoint");
    check(model.start(), "restart after reconnect");
    model.stop();
    check(!model.isRunning() && model.lastError().isEmpty(), "a manual Stop leaves no error behind");

    // A port the relay refuses is shut down, never deleted in place: deleting
    // waits on its I/O thread, which may still be waiting for the last port.
    log->openOnCreate = false;
    const int shutdownsBefore = log->shutdowns;
    check(!model.start() && log->shutdowns == shutdownsBefore + 1,
          "a refused port is handed back with shutdown(), which never blocks");
    QCoreApplication::processEvents();
}

// The packaged udev rule lists exactly the product patterns the app labels as
// a CTR2: a recognised device the rule misses would loop forever on the
// install prompt, and an extra one would open an unrelated ESP32-S3 board.
// This compares the patterns, not the devices they match: udev's "Aether*"
// also matches names the app refuses, which testSelfNamedDevices() pins.
void testUdevRuleMatchesKnownCtr2s()
{
    QFile file(QStringLiteral(AETHER_CTR2_UDEV_RULES));
    check(file.open(QIODevice::ReadOnly | QIODevice::Text), "the packaged CTR2 udev rule is readable");
    const auto key = [](quint16 vid, quint16 pid, const QString& product) {
        return QStringLiteral("%1:%2:%3")
            .arg(vid, 4, 16, QLatin1Char('0')).arg(pid, 4, 16, QLatin1Char('0')).arg(product);
    };
    static const QRegularExpression attr(QStringLiteral(R"re(ATTRS\{(idVendor|idProduct|product)\}=="([^"]*)")re"));
    QSet<QString> granted;
    QStringList ttyLines;
    for (const QString& line : QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'))) {
        if (line.trimmed().isEmpty() || line.trimmed().startsWith(QLatin1Char('#'))) {
            continue;
        }
        // The download-mode serial port is not a CTR2 HID device: checked below.
        if (line.contains(QLatin1String("SUBSYSTEM==\"tty\""))) {
            ttyLines << line;
            continue;
        }
        check(line.contains(QLatin1String("SUBSYSTEM==\"hidraw\"")),
              "every other rule line is for hidraw");
        QString vid, pid, products;
        for (auto it = attr.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            (m.captured(1) == QLatin1String("idVendor") ? vid
             : m.captured(1) == QLatin1String("idProduct") ? pid : products) = m.captured(2);
        }
        check(!vid.isEmpty() && !pid.isEmpty() && !products.isEmpty(),
              "every rule line pins VID, PID and product string");
        for (const QString& product : products.split(QLatin1Char('|'))) {
            granted.insert(key(vid.toUShort(nullptr, 16), pid.toUShort(nullptr, 16), product));
        }
    }
    QSet<QString> known;
    for (const auto& d : AetherSDR::Ctr2HidPort::knownCtr2Devices()) {
        known.insert(key(d.vendorId, d.productId, QString::fromLatin1(d.product)));
    }
    for (const QString& k : known - granted) {
        std::fprintf(stderr, "  recognised but not granted: %s\n", qPrintable(k));
    }
    for (const QString& k : granted - known) {
        std::fprintf(stderr, "  granted but not recognised: %s\n", qPrintable(k));
    }
    check(granted == known, "the udev rule lists exactly the recognized CTR2 product patterns");

    // One tty line: the ESP32-S3 ROM's USB serial port, which is what the
    // CTR2-Max is in download mode, opened to the seat's user only.
    check(ttyLines.size() == 1, "the rule has one tty line, for download mode");
    const QString tty = ttyLines.value(0);
    check(tty.contains(QLatin1String("ATTRS{idVendor}==\"303a\""))
              && tty.contains(QLatin1String("ATTRS{idProduct}==\"1001\""))
              && tty.contains(QLatin1String("ATTRS{product}==\"USB JTAG/serial debug unit\""))
              && tty.contains(QLatin1String("TAG+=\"uaccess\""))
              && !tty.contains(QLatin1String("MODE")) && !tty.contains(QLatin1String("GROUP")),
          "the tty line pins the ROM's USB serial identity and grants only the seat's user");

    // Every name the app recognizes must be one the rule's glob grants, or a
    // self-named device would loop on the install prompt.
    const QStringList probes{QStringLiteral("AetherX"), QStringLiteral("AetherDial"), QStringLiteral("Aether ~"),
                             QStringLiteral("Aether") + QString(26, QLatin1Char('x'))};
    for (const QString& probe : probes) {
        const AetherSDR::Ctr2HidPort::DeviceInfo info{QStringLiteral("p"), 0x303A, 0x1001, {}, probe, {}};
        bool covered = false;
        for (const QString& g : granted) {
            const QString prefix = key(0x303A, 0x1001, QString());
            const QRegularExpression glob(QRegularExpression::wildcardToRegularExpression(
                g.mid(prefix.size()), QRegularExpression::NonPathWildcardConversion));
            covered = covered || (g.startsWith(prefix) && glob.match(probe).hasMatch());
        }
        check(!info.ctr2Model().isEmpty(), "a self-named probe is recognized");
        check(covered, "a recognized self-named product is granted by the rule's glob");
    }
}

// udev uses the first copy of a rule file in precedence order; a copy in
// /etc masks the packaged one. "Already installed" must mean the copy in
// effect, or an operator with an older rule in /etc is never offered the new one.
void testUdevRuleInEffect()
{
    QTemporaryDir root;
    const QString etc = root.filePath(QStringLiteral("etc"));
    const QString lib = root.filePath(QStringLiteral("lib"));
    QDir().mkpath(etc);
    QDir().mkpath(lib);
    const QStringList dirs{etc, lib};
    const QString name = QStringLiteral("70-aethersdr-ctr2.rules");
    const QString current = QStringLiteral("current rule\n");
    const auto put = [&name](const QString& dir, const QString& text) {
        QFile f(dir + QLatin1Char('/') + name);
        check(f.open(QIODevice::WriteOnly), "the fixture rule file can be written");
        f.write(text.toUtf8());
    };
    check(!AetherSDR::udevRuleInEffect(dirs, name, current), "no copy: not installed");
    put(lib, current);
    check(AetherSDR::udevRuleInEffect(dirs, name, current), "only the packaged copy: installed");
    put(etc, QStringLiteral("older rule\n"));
    check(!AetherSDR::udevRuleInEffect(dirs, name, current),
          "an older copy in /etc masks the current packaged one: not installed");
    put(etc, current);
    check(AetherSDR::udevRuleInEffect(dirs, name, current), "the current copy in /etc: installed");
    check(AetherSDR::udevRuleDirs().first() == QStringLiteral("/etc/udev/rules.d"),
          "/etc is udev's highest precedence");
    // An administrator's mask: never offered, so never written through.
    QFile::remove(etc + QLatin1Char('/') + name);
    check(QFile::link(QStringLiteral("/dev/null"), etc + QLatin1Char('/') + name)
              && AetherSDR::udevRuleInEffect(dirs, name, current),
          "a /dev/null mask in /etc counts as settled");
}

// A retry armed for one CTR2 window action runs only while that action is
// still the operator's latest: another action or Cancel drops it.
void testActionRetryTickets()
{
    AetherSDR::Ctr2ActionRetry actions;
    int runs = 0;
    const AetherSDR::Ctr2ActionRetry::Job first = [&runs](bool, QString*) { ++runs; return false; };
    actions.started(first, QStringLiteral("first done"));
    const auto ticket = actions.ticket();
    check(actions.current(ticket) && !actions.retried(), "the failed action's ticket is current");
    check(ticket.doneText == QStringLiteral("first done") && ticket.job, "and carries that action");
    actions.started([](bool, QString*) { return true; }, QStringLiteral("second done"));
    check(!actions.current(ticket), "a newer action makes the old ticket stale");

    actions.started(first, QStringLiteral("first done"));
    const auto again = actions.ticket();
    actions.invalidate();
    check(!actions.current(again), "Cancel makes it stale");

    const auto pressed = actions.mark();
    check(actions.current(pressed), "a press waiting on the access question is current");
    actions.started(first, QStringLiteral("first done"), true);
    check(!actions.current(pressed) && actions.retried(),
          "until an action starts; a retry is marked as the one retry");

    // A press waiting on a read of the device belongs to that device.
    const auto forA = actions.mark(QStringLiteral("/sim/A|AA"));
    check(actions.current(forA, QStringLiteral("/sim/A|AA")), "a press for A is current while A is selected");
    check(!actions.current(forA, QStringLiteral("/sim/B|BB")),
          "and not once another unit is selected");
}

// Firmware that names itself: a 303A:1001 product string starting "Aether" is
// shown as the model if it is a short printable name; otherwise it is unknown.
void testSelfNamedDevices()
{
    const auto named = [](const QString& product, quint16 vid = 0x303A) {
        return AetherSDR::Ctr2HidPort::DeviceInfo{QStringLiteral("p"), vid, 0x1001, QStringLiteral("AetherSDR"),
                                                  product, QStringLiteral("0123ABCD")};
    };
    check(named(QStringLiteral("AetherDial")).ctr2Model() == QStringLiteral("AetherDial"),
          "a self-named device shows its own name");
    check(named(QStringLiteral("AetherDial")).label()
              == QStringLiteral("AetherDial (303a:1001 #0123ABCD)"),
          "a self-named device's label names it once");
    check(named(QStringLiteral("AetherDial")).shortName() == QStringLiteral("AetherDial"),
          "and its short name is just the name");
    check(named(QStringLiteral("AETHER_KNOB")).ctr2Model() == QStringLiteral("AetherKnob"),
          "the fixed AetherKnob entry is not shadowed by the prefix");
    const QString longest = QStringLiteral("Aether") + QString(26, QLatin1Char('x'));
    check(named(longest).ctr2Model() == longest, "a 32-character name is accepted");
    check(named(longest + QLatin1Char('x')).ctr2Model().isEmpty(), "a 33-character name is refused");
    check(named(QStringLiteral("Aether")).ctr2Model().isEmpty(), "the prefix alone is not a name");
    check(named(QStringLiteral("AetherX")).ctr2Model() == QStringLiteral("AetherX"),
          "one character past the prefix is a name");
    check(named(QStringLiteral("Aether\tTab")).ctr2Model().isEmpty()
              && named(QStringLiteral("Aether\u00e9")).ctr2Model().isEmpty()
              && named(QStringLiteral("Aether\x7f")).ctr2Model().isEmpty(),
          "a name with control or non-ASCII characters is refused");
    check(named(QStringLiteral("Aether ~")).ctr2Model() == QStringLiteral("Aether ~"),
          "space and tilde bound the accepted range");
    check(named(QStringLiteral("aetherdial")).ctr2Model().isEmpty()
              && named(QStringLiteral("AetherDial"), 0x1234).ctr2Model().isEmpty(),
          "the prefix is case-sensitive and needs the Espressif IDs");
}

bool waitUntil(const std::function<bool()>& predicate, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (!predicate() && t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return predicate();
}

// The relay starts by itself when AetherSDR connects to a radio, retries
// until the device is plugged in, stays stopped after the operator's Stop
// until the next connection, and remembers its device.
void testAutoStart(const QString& product)
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    AetherSDR::Ctr2RelaySettings{}.save();
    const Info stock{QStringLiteral("stock"), 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"),
                     QStringLiteral("000000000001")};
    const Info aether{QStringLiteral("aether"), 0x303A, 0x1001, {}, product,
                      QStringLiteral("B81F3FC45888")};
    auto devices = std::make_shared<QList<Info>>();
    auto log = std::make_shared<PortLog>();
    const auto backend = [&](Ctr2ProxyModel& m) {
        m.setUsbBackend([devices] { return *devices; },
                        [log](const Info&, QString*) {
                            return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
                        });
        m.setTransport(Ctr2ProxyModel::Transport::Usb);
    };
    const QHostAddress radio(QStringLiteral("192.0.2.10"));
    const int retry = Ctr2ProxyModel::kAutoStartRetryMs + 2000;
    {
        Ctr2ProxyModel model(inertUsb());
        backend(model);
        model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
        waitUntil([] { return false; }, 50);
        check(!model.isRunning(), "with auto-start off, connecting starts nothing");

        model.setAutoStart(true);
        waitUntil([] { return false; }, 50);
        check(!model.isRunning(), "no device: nothing starts");
        devices->append(aether);
        check(waitUntil([&] { return model.isRunning(); }, retry),
              "the relay starts once the device is plugged in");

        model.stopByOperator();
        check(!waitUntil([&] { return model.isRunning(); }, retry),
              "after the operator's Stop it stays stopped");
        model.setAetherRadio({}, 0, {}, {});
        model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
        check(waitUntil([&] { return model.isRunning(); }, 500),
              "the next connection starts it again");
        model.stop();
    }
    check(AetherSDR::Ctr2RelaySettings::load().autoStart
              && AetherSDR::Ctr2RelaySettings::load().usbDevices
                     == QList<AetherSDR::Ctr2RelaySettings::UsbDevice>{
                         {aether.serial, aether.vendorId, aether.productId}},
          "auto-start and the device are saved");
    {
        *devices = {stock, aether};
        Ctr2ProxyModel model(inertUsb());
        backend(model);
        check(model.usbDevicePath() == aether.path, "the saved device is selected again");
        model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
        check(waitUntil([&] { return model.isRunning(); }, 500),
              "and the relay starts on connecting");
        model.stop();
    }
    AetherSDR::Ctr2RelaySettings{}.save();
}

// Lynovation's firmware relays over USB from v2.00.00 on, so a CTR2-Max on
// it starts by itself like AetherCTR2; one that never answers the link (an
// earlier version) gets the hint, which an answer or a stop clears. So does
// a CTR2-MIDI, whose firmware has the same HID reports from the version with
// USB support. The M5Dial CTR2s have no USB mode yet.
void testStockFirmwareOverUsb()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info stock{QStringLiteral("stock"), 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"),
                     QStringLiteral("000000000001")};
    const Info dial{QStringLiteral("dial"), 0x303A, 0x1001, {}, QStringLiteral("M5STACK_DIAL"),
                    QStringLiteral("000000000002")};
    check(stock.usbLink(), "a CTR2-Max on Lynovation's firmware relays over USB");
    check(!dial.usbLink(), "a stock M5Dial CTR2 has no USB mode");
    const Info midi{QStringLiteral("midi"), 0x2886, 0x0056, {}, QStringLiteral("XIAO_ESP32S3"),
                    QStringLiteral("000000000003")};
    check(midi.usbLink() && midi.ctr2Model() == QLatin1String("CTR2-MIDI"),
          "a CTR2-MIDI relays over USB");

    AetherSDR::Ctr2RelaySettings settings;
    settings.autoStart = true;
    settings.save();
    auto devices = std::make_shared<QList<Info>>(QList<Info>{stock});
    auto log = std::make_shared<PortLog>();
    QPointer<FakePort> port;
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([devices] { return *devices; },
                        [log, &port](const Info&, QString*) {
                            port = new FakePort(log);
                            return static_cast<AetherSDR::Ctr2HidPort*>(port.data());
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    injectInertRadio(model);
    model.setNoAnswerHintMs(300);
    const QHostAddress radio(QStringLiteral("192.0.2.10"));
    model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
    check(waitUntil([&] { return model.isRunning(); }, 1000),
          "a CTR2-Max on Lynovation's firmware is started automatically");
    check(model.noAnswerHint().isEmpty(), "no hint while the CTR2 may still answer");
    check(waitUntil([&] { return !model.noAnswerHint().isEmpty(); }, 2000),
          "a CTR2 that never answers gets the hint");
    check(model.noAnswerHint().contains(QStringLiteral("v2.00.00"))
              && model.noAnswerHint().contains(QStringLiteral("Wi-Fi")),
          "the hint names the firmware needed and the Wi-Fi alternative");
    model.stop();
    check(model.noAnswerHint().isEmpty(), "stopping clears the hint");

    model.start();
    check(waitUntil([&] { return model.isRunning() && port; }, 1000), "started again");
    const auto ready = QByteArray::fromHex("ff00000200010000");   // READY, counter 0
    emit port->reportsReceived(ready);
    check(!waitUntil([&] { return !model.noAnswerHint().isEmpty(); }, 800),
          "a CTR2 that answered gets no hint");
    model.stop();

    model.setAetherRadio({}, 0, {}, {});
    *devices = {dial};
    check(waitUntil([&] { return model.usbDevicePath() == dial.path; },
                    Ctr2ProxyModel::kDeviceRescanMs + 2000),
          "the M5Dial is selected");
    model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
    check(!waitUntil([&] { return model.isRunning(); }, Ctr2ProxyModel::kAutoStartRetryMs + 2000),
          "a CTR2 identity with no USB mode is never started automatically");
    AetherSDR::Ctr2RelaySettings{}.save();
}

// A relay that fails before the CTR2 ever answered (firmware with no USB
// mode, whose first write fails on Windows and macOS) is not reopened every
// kAutoStartRetryMs on the GUI thread: it waits for the device list to
// change. One that fails after an answer is retried as before.
void testNoRetryWithoutAnswer()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info stock{QStringLiteral("stock"), 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"),
                     QStringLiteral("000000000001")};
    AetherSDR::Ctr2RelaySettings settings;
    settings.autoStart = true;
    settings.save();
    auto devices = std::make_shared<QList<Info>>(QList<Info>{stock});
    auto log = std::make_shared<PortLog>();
    QPointer<FakePort> port;
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([devices] { return *devices; },
                        [log, &port](const Info&, QString*) {
                            port = new FakePort(log);
                            return static_cast<AetherSDR::Ctr2HidPort*>(port.data());
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    injectInertRadio(model);
    const QHostAddress radio(QStringLiteral("192.0.2.10"));
    const int retry = Ctr2ProxyModel::kAutoStartRetryMs + 2000;
    model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
    check(waitUntil([&] { return model.isRunning() && port; }, 1000), "auto-start opens the CTR2");
    const int opened = log->opened;
    emit port->failed(QStringLiteral("HID write failed"));
    check(!model.isRunning(), "a failed write stops the relay");
    check(model.lastError().contains(QStringLiteral("never answered"))
              && model.lastError().contains(QStringLiteral("HID write failed")),
          "the error says the CTR2 never answered, after the port's own error");
    check(!waitUntil([&] { return model.isRunning(); }, retry) && log->opened == opened,
          "a CTR2 that never answered is not reopened automatically");
    model.setTransport(Ctr2ProxyModel::Transport::Wifi);
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    check(waitUntil([&] { return model.isRunning() && log->opened > opened; }, retry),
          "changing the mode tries it again");
    emit port->failed(QStringLiteral("HID write failed"));
    check(!model.isRunning(), "and the second unanswered run stops too");
    const int beforeToggle = log->opened;
    model.setAutoStart(false);
    model.setAutoStart(true);
    check(waitUntil([&] { return model.isRunning() && log->opened > beforeToggle; }, 1000),
          "ticking Start automatically again tries it again");
    emit port->failed(QStringLiteral("HID write failed"));

    // Still the remembered device (serial and IDs), listed anew.
    Info replugged = stock;
    replugged.manufacturer = QStringLiteral("Lynovation");
    *devices = {replugged};
    check(waitUntil([&] { return model.isRunning(); }, Ctr2ProxyModel::kDeviceRescanMs + retry),
          "a change in the device list tries it again");

    check(waitUntil([&] { return bool(port); }, 1000), "with a new port");
    emit port->reportsReceived(QByteArray::fromHex("ff00000200010000"));   // READY
    waitUntil([] { return false; }, 100);
    const int answeredOpens = log->opened;
    emit port->failed(QStringLiteral("HID read failed"));
    check(waitUntil([&] { return model.isRunning() && log->opened > answeredOpens; }, retry),
          "a CTR2 that had answered is retried as before");

    // The hold is a slower retry, not a stop: a fault on the way up heals.
    model.setNoAnswerRetryMs(500);
    check(waitUntil([&] { return bool(port); }, 1000), "the retry has a port");
    const int slowOpens = log->opened;
    emit port->failed(QStringLiteral("HID write failed"));
    check(!model.isRunning(), "the retry failed without an answer");
    check(waitUntil([&] { return model.isRunning() && log->opened > slowOpens; }, retry),
          "once the hold expires it is tried again");
    model.stop();
    AetherSDR::Ctr2RelaySettings{}.save();
}

// A controller that switches firmware changes its USB identity; while the
// relay is stopped the list follows without a Rescan.
void testDevicesRescanByThemselves()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info aether{QStringLiteral("aether"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                      QStringLiteral("B81F3FC45888")};
    const Info stock{QStringLiteral("stock"), 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"),
                     QStringLiteral("B81F3FC45888")};
    auto devices = std::make_shared<QList<Info>>(QList<Info>{stock});
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([devices] { return *devices; },
                        [](const Info&, QString*) { return static_cast<AetherSDR::Ctr2HidPort*>(nullptr); });
    check(model.usbDevicePath() == stock.path, "the stock firmware's device is listed");
    *devices = {aether};
    check(waitUntil([&] { return model.usbDevicePath() == aether.path; },
                    Ctr2ProxyModel::kDeviceRescanMs + 2000),
          "after a firmware switch the new device is found without a Rescan");

    // On Linux the switched firmware comes back at the same hidraw path.
    Info samePath = stock;
    samePath.path = aether.path;
    samePath.serial.clear();
    *devices = {samePath};
    check(waitUntil([&] {
              const auto list = model.availableUsbDevices();
              return list.size() == 1 && list[0].product == samePath.product;
          }, Ctr2ProxyModel::kDeviceRescanMs + 2000),
          "a firmware switch at the same device path is noticed too");
}

// The periodic rescan enumerates a thread-safe source off the GUI thread:
// the event loop keeps turning during a slow scan, the result still reaches
// the list, and a scan overtaken by an explicit Rescan is dropped.
void testRescanRunsOffGuiThread()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info a{QStringLiteral("ctr2-a"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"), {}};
    const Info b{QStringLiteral("ctr2-b"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"), {}};
    struct Source {
        QMutex mutex;
        QList<Info> devices;
        int slowMs{0};
        int workerCalls{0};
        QThread* gui{nullptr};
    };
    auto source = std::make_shared<Source>();
    source->devices = {a};
    source->gui = QThread::currentThread();
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend(
        [source] {
            int slowMs = 0;
            QList<Info> devices;
            {
                const QMutexLocker lock(&source->mutex);
                if (QThread::currentThread() != source->gui) {
                    ++source->workerCalls;
                    slowMs = source->slowMs;
                }
                devices = source->devices;
            }
            QThread::msleep(slowMs);
            return devices;
        },
        [](const Info&, QString*) { return static_cast<AetherSDR::Ctr2HidPort*>(nullptr); },
        {}, true);
    check(model.usbDevicePath() == a.path, "the first scan lists the device");

    {
        const QMutexLocker lock(&source->mutex);
        source->slowMs = 1500;
        source->devices = {b};
    }
    const auto workerCalls = [&] {
        const QMutexLocker lock(&source->mutex);
        return source->workerCalls;
    };
    check(waitUntil([&] { return workerCalls() > 0; }, Ctr2ProxyModel::kDeviceRescanMs + 2000),
          "the periodic rescan calls the source off the GUI thread");
    // The scan now sleeps 1.5 s on its worker; the event loop must not.
    int ticks = 0;
    QTimer tick;
    tick.setInterval(20);
    QObject::connect(&tick, &QTimer::timeout, [&] { ++ticks; });
    tick.start();
    waitUntil([] { return false; }, 600);
    tick.stop();
    check(ticks >= 10, "the event loop keeps running while a slow scan is out");
    check(model.usbDevicePath() == a.path, "the list changes only when the scan completes");
    check(waitUntil([&] { return model.usbDevicePath() == b.path; }, 3000),
          "the background scan's result reaches the device list");

    // A synchronous Rescan while a background scan is out wins: the older
    // result, which still lists b, is dropped when it arrives.
    const int before = workerCalls();
    check(waitUntil([&] { return workerCalls() > before; }, Ctr2ProxyModel::kDeviceRescanMs + 2000),
          "another background scan starts");
    {
        const QMutexLocker lock(&source->mutex);
        source->slowMs = 0;
        source->devices = {a};
    }
    model.refreshDevices();
    check(model.usbDevicePath() == a.path, "an explicit Rescan applies at once");
    waitUntil([] { return false; }, 1800);
    check(model.usbDevicePath() == a.path, "a background scan overtaken by a Rescan is dropped");
}

// Without a USB source (a build without hidapi) the periodic rescan still
// follows the network interfaces, off the GUI thread, so a listen address
// that appears after startup is offered without pressing Rescan.
void testInterfacesRescanWithoutUsbSource()
{
    struct Source {
        QMutex mutex;
        QStringList addresses{QStringLiteral("192.0.2.1")};
        int guiCalls{0};
        int workerCalls{0};
        QThread* gui{nullptr};
    };
    auto source = std::make_shared<Source>();
    source->gui = QThread::currentThread();
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend({}, {});
    model.setListenAddressSource([source] {
        const QMutexLocker lock(&source->mutex);
        ++(QThread::currentThread() == source->gui ? source->guiCalls : source->workerCalls);
        return source->addresses;
    });
    check(model.availableListenAddresses() == QStringList{QStringLiteral("192.0.2.1")},
          "the injected interfaces are listed");
    {
        const QMutexLocker lock(&source->mutex);
        source->addresses.append(QStringLiteral("192.0.2.2"));
        source->guiCalls = 0;
    }
    check(waitUntil([&] { return model.availableListenAddresses().size() == 2; },
                    Ctr2ProxyModel::kDeviceRescanMs + 2000),
          "with no USB source, a new interface is still found without a Rescan");
    const QMutexLocker lock(&source->mutex);
    check(source->workerCalls > 0 && source->guiCalls == 0,
          "and the interfaces are enumerated off the GUI thread");
}

// A scan that was out while the relay started belongs to the time before
// that session: when it lands after the relay has stopped again, it is
// dropped rather than replacing the list.
void testScanFromBeforeAStartIsDropped()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info a{QStringLiteral("ctr2-a"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                 QStringLiteral("A00000000001")};
    const Info b{QStringLiteral("ctr2-b"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                 QStringLiteral("B00000000002")};
    struct Source {
        QMutex mutex;
        QList<Info> devices;
        bool hold{false};
        int entered{0};
        int returned{0};
        QThread* gui{nullptr};
        QSemaphore release;
    };
    auto source = std::make_shared<Source>();
    source->devices = {a, b};
    source->gui = QThread::currentThread();
    auto log = std::make_shared<PortLog>();
    Ctr2ProxyModel model(inertUsb());
    model.setListenAddressSource([] { return QStringList{QStringLiteral("192.0.2.1")}; });
    model.setUsbBackend(
        [source] {
            bool hold = false;
            QList<Info> devices;
            {
                const QMutexLocker lock(&source->mutex);
                if (QThread::currentThread() != source->gui) {
                    ++source->entered;
                    hold = source->hold;
                }
                devices = source->devices;
            }
            if (hold) {
                source->release.acquire();
            }
            const QMutexLocker lock(&source->mutex);
            if (QThread::currentThread() != source->gui) {
                ++source->returned;
            }
            return devices;
        },
        [log](const Info&, QString*) {
            return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
        },
        {}, true);
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992, QStringLiteral("FLEX"), {});
    model.setUsbDevicePath(a.path);
    {
        const QMutexLocker lock(&source->mutex);
        source->hold = true;
        source->devices = {b};   // what the held scan reports: a has gone
    }
    const auto counts = [&] {
        const QMutexLocker lock(&source->mutex);
        return std::pair{source->entered, source->returned};
    };
    check(waitUntil([&] { return counts().first > 0; }, Ctr2ProxyModel::kDeviceRescanMs + 2000),
          "a background scan is held");
    {
        const QMutexLocker lock(&source->mutex);
        source->devices = {a, b};
    }
    check(model.start() && model.isRunning(), "the relay starts on a while that scan is out");
    model.stop();
    source->release.release();
    check(waitUntil([&] { return counts().second > 0; }, 2000), "the held scan returns");
    waitUntil([] { return false; }, 100);
    check(model.usbDevicePath() == a.path,
          "a scan from before the relay started is dropped after it stops");
    {
        const QMutexLocker lock(&source->mutex);
        source->hold = false;
    }
}

// Selecting another CTR2 while the first one's version probe is still
// pending probes the new one once the first finishes; a model destroyed
// mid-probe closes the probe's port.
void testProbeFollowsSelection()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info a{QStringLiteral("ctr2-a"), 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"), {}};
    const Info b{QStringLiteral("ctr2-b"), 0x303A, 0x1001, {}, QStringLiteral("M5STACK_DIAL"), {}};
    auto log = std::make_shared<PortLog>();
    auto probes = std::make_shared<std::vector<QPointer<ProbePort>>>();
    const auto settle = [] {
        for (int i = 0; i < 5; ++i)
            QCoreApplication::processEvents();
    };
    {
        Ctr2ProxyModel model(inertUsb());
        model.setTransport(Ctr2ProxyModel::Transport::Usb);
        model.setUsbBackend(
            [a, b] { return QList<Info>{a, b}; },
            [](const Info&, QString*) { return static_cast<AetherSDR::Ctr2HidPort*>(nullptr); },
            [log, probes](const Info& d, quint32, QString*) -> AetherSDR::Ctr2HidPort* {
                auto* port = new ProbePort(d.path, log);
                probes->push_back(port);
                return port;
            });
        settle();
        check(probes->size() == 1 && probes->back() && probes->back()->path() == a.path,
              "the preselected CTR2 is probed");

        model.setUsbDevicePath(b.path);
        settle();
        check(probes->size() == 1, "one probe at a time");
        (*probes)[0]->negotiate(1);
        settle();
        check(probes->size() == 2 && (*probes)[1] && (*probes)[1]->path() == b.path,
              "the newly selected CTR2 is probed once the first probe finishes");
        if (probes->size() == 2 && (*probes)[1]) {
            (*probes)[1]->negotiate(2);
            settle();
        }
        check(model.usbFirmwareVersion() == QStringLiteral("2.0.0"),
              "the selected CTR2's own version is reported");
        check(probes->size() == 2, "and nothing is probed again");

        // Back to the first: probed again, and the model goes before it answers.
        model.setUsbDevicePath(a.path);
        settle();
        check(probes->size() == 3, "selecting another CTR2 probes it");
    }
    settle();
    check(log->shutdowns == log->opened, "every probe port is closed, including one mid-probe");
}

// Whether the selected CTR2 takes the link's FIRMWARE commands (restart
// into its other firmware or download mode): read with its version while
// idle, and from the relay's own port while the relay holds it, as the idle
// probe never opens it then.
void testFirmwareCommandsOffered()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const quint32 firmware =
        AetherSDR::ctr2hid::capabilityBit(AetherSDR::ctr2hid::MessageType::Firmware);
    const Info stock{QStringLiteral("stock"), 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"), {}};
    auto log = std::make_shared<PortLog>();
    auto probes = std::make_shared<std::vector<QPointer<ProbePort>>>();
    QPointer<OfferPort> relayPort;
    const auto settle = [] {
        for (int i = 0; i < 5; ++i)
            QCoreApplication::processEvents();
    };
    Ctr2ProxyModel model(inertUsb());
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbBackend(
        [stock] { return QList<Info>{stock}; },
        [log, &relayPort](const Info&, QString*) -> AetherSDR::Ctr2HidPort* {
            auto* port = new OfferPort(log);
            relayPort = port;
            return port;
        },
        [log, probes](const Info& d, quint32, QString*) -> AetherSDR::Ctr2HidPort* {
            auto* port = new ProbePort(d.path, log);
            probes->push_back(port);
            return port;
        });
    settle();
    check(!probes->empty() && probes->back(), "the stock unit is probed");
    if (!probes->empty() && probes->back())
        probes->back()->negotiate(1, firmware);
    settle();
    check(model.usbFirmwareCommands(), "an offer of FIRMWARE is read with the version");

    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992,
                         QStringLiteral("FLEX-8600  192.0.2.10"), {});
    check(model.start() && relayPort, "the relay starts on the unit");
    check(!model.usbFirmwareCommands(), "while it runs, its own port is asked, not the probe");
    if (relayPort)
        relayPort->offer(firmware);
    check(model.usbFirmwareCommands(), "and its port's offer counts");
    model.stop();
    settle();
}

// USB is the default mode when the build can open a CTR2, and the first
// recognized CTR2 is preselected; an explicit choice survives a rescan.
void testUsbDefaults()
{
    Ctr2ProxyModel fresh(inertUsb());
    check(fresh.usbAvailable() && fresh.transport() == Ctr2ProxyModel::Transport::Usb,
          "USB is the default mode when the backend can open a device");
    Ctr2ProxyModel none(Ctr2ProxyModel::UsbBackend{});
    check(!none.usbAvailable() && none.transport() == Ctr2ProxyModel::Transport::Wifi,
          "and Wi-Fi when it cannot (a build without hidapi)");

    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info other{QStringLiteral("other"), 0x1234, 0x5678, {}, QStringLiteral("Keyboard"), {}};
    const Info first{QStringLiteral("ctr2-a"), 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"), {}};
    const Info second{QStringLiteral("ctr2-b"), 0x303A, 0x1001, {}, QStringLiteral("M5STACK_DIAL"), {}};
    auto devices = std::make_shared<QList<Info>>(QList<Info>{other, first, second});
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([devices] { return *devices; },
                        [](const Info&, QString*) { return static_cast<AetherSDR::Ctr2HidPort*>(nullptr); });
    check(model.usbDevicePath() == first.path, "the first recognized CTR2 is preselected");

    model.setUsbDevicePath(second.path);
    devices->append(Info{QStringLiteral("ctr2-c"), 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"), {}});
    model.refreshDevices();
    check(model.usbDevicePath() == second.path, "a rescan keeps the operator's choice");

    devices->removeIf([&](const Info& d) { return d.path == second.path; });
    model.refreshDevices();
    check(model.usbDevicePath() == first.path, "a vanished choice falls back to the first CTR2");

    *devices = {other};
    model.refreshDevices();
    check(model.usbDevicePath().isEmpty(), "an unrecognized device is never preselected");
}

// The Start-time udev prompt keys off this: a node the user may not open
// needs the rule; a missing node, an open one, or Wi-Fi mode does not.
void testUsbAccessRuleDetection()
{
#ifdef Q_OS_LINUX
    if (::geteuid() == 0) {
        std::printf("ctr2_proxy_model_test: root ignores permissions, access-rule checks skipped\n");
        return;
    }
    QTemporaryDir dir;
    check(dir.isValid(), "temp dir for the fake device node");
    const QString locked = dir.filePath(QStringLiteral("hidraw-locked"));
    const QString open = dir.filePath(QStringLiteral("hidraw-open"));
    const QString missing = dir.filePath(QStringLiteral("hidraw-missing"));
    for (const QString& path : {locked, open}) {
        QFile f(path);
        check(f.open(QIODevice::WriteOnly), "create fake device node");
    }
    QFile::setPermissions(locked, QFileDevice::Permissions());

    QList<AetherSDR::Ctr2HidPort::DeviceInfo> devices;
    for (const QString& path : {locked, open, missing}) {
        devices.append({path, 0x303A, 0x1001, {}, QStringLiteral("ESP32S3_DEV"), {}});
    }
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([devices] { return devices; },
                        [](const AetherSDR::Ctr2HidPort::DeviceInfo&, QString*) {
                            return static_cast<AetherSDR::Ctr2HidPort*>(nullptr);
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbDevicePath(QString());
    check(!model.usbDeviceNeedsAccessRule(), "no device selected needs no rule");
    model.setUsbDevicePath(locked);
    check(model.usbDeviceNeedsAccessRule(), "a node the user cannot open needs the rule");
    model.setTransport(Ctr2ProxyModel::Transport::Wifi);
    check(!model.usbDeviceNeedsAccessRule(), "Wi-Fi mode never asks for the USB rule");
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbDevicePath(open);
    check(!model.usbDeviceNeedsAccessRule(), "an openable node needs no rule");
    model.setUsbDevicePath(missing);
    check(!model.usbDeviceNeedsAccessRule(), "a vanished node is not a permissions problem");
#endif
}

} // namespace

// A relay port that negotiated link extensions, and counts the messages of
// each type the host sent it.
class LinkPort : public FakePort {
public:
    using FakePort::FakePort;
    void negotiate(quint32 bits) { setExtensions(bits, std::nullopt, bits); }
    void send(const std::vector<AetherSDR::ctr2hid::Report>& reports) override
    {
        for (const AetherSDR::ctr2hid::Report& r : reports) {
            if (r[0] == AetherSDR::ctr2hid::kMarker)
                ++sentTypes[r[3]];
        }
    }
    int sent(AetherSDR::ctr2hid::MessageType type) const
    {
        const auto it = sentTypes.find(static_cast<std::uint8_t>(type));
        return it == sentTypes.end() ? 0 : it->second;
    }
    std::map<std::uint8_t, int> sentTypes;
};

// Several controllers relay at once, each its own link to the same radio:
// they start and stop independently, a change of focus touches none of
// them, extension traffic goes only to the device that negotiated it, and
// a change of radio stops them all. Every one started is remembered.
void testSeveralDevicesAtOnce()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    using AetherSDR::ctr2hid::MessageType;
    AetherSDR::Ctr2RelaySettings{}.save();
    QTcpServer radio;
    if (!radio.listen(QHostAddress::LocalHost, 0)) {
        std::fprintf(stderr, "SKIP: testSeveralDevicesAtOnce cannot bind 127.0.0.1: %s\n",
                     qPrintable(radio.errorString()));
        g_socketCaseSkipped = true;   // main() exits 77
        return;
    }
    // Bound is not enough: with loopback down (a network namespace) the bind
    // succeeds and every connection fails. Skip then too.
    {
        QTcpSocket probe;
        probe.connectToHost(QHostAddress::LocalHost, radio.serverPort());
        const bool reached = probe.waitForConnected(2000) && radio.waitForNewConnection(2000);
        delete radio.nextPendingConnection();
        if (!reached) {
            std::fprintf(stderr, "SKIP: testSeveralDevicesAtOnce cannot connect to 127.0.0.1: %s\n",
                         qPrintable(probe.errorString()));
            g_socketCaseSkipped = true;
            return;
        }
    }
    std::vector<QTcpSocket*> radioConns;
    QObject::connect(&radio, &QTcpServer::newConnection, &radio, [&] {
        while (QTcpSocket* s = radio.nextPendingConnection())
            radioConns.push_back(s);
    });
    const Info ctr2{QStringLiteral("ctr2"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                    QStringLiteral("B81F3FC45888")};
    const Info knob{QStringLiteral("knob"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                    QStringLiteral("DC0A69526454")};
    const quint32 knobBits = AetherSDR::ctr2hid::capabilityBit(MessageType::AudioSpectrum)
        | AetherSDR::ctr2hid::capabilityBit(MessageType::CwText);
    auto log = std::make_shared<PortLog>();
    std::map<QString, QPointer<LinkPort>> ports;
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([&] { return QList<Info>{ctr2, knob}; },
                        [&](const Info& d, QString*) {
                            auto* port = new LinkPort(log);
                            if (d.path == knob.path)
                                port->negotiate(knobBits);
                            ports[d.path] = port;
                            return static_cast<AetherSDR::Ctr2HidPort*>(port);
                        });
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setAetherRadio(QHostAddress::LocalHost, radio.serverPort(), QStringLiteral("FLEX"), {});

    check(model.start(ctr2.path) && model.start(knob.path), "two controllers start");
    check(model.isRunning(ctr2.path) && model.isRunning(knob.path)
              && model.runningUsbDevices().size() == 2 && log->opened == 2,
          "both relay, each through its own port");
    const auto ready = QByteArray::fromHex("ff00000200010000");   // READY, counter 0
    emit ports[ctr2.path]->reportsReceived(ready);
    emit ports[knob.path]->reportsReceived(ready);
    check(waitUntil([&] {
              return model.state(ctr2.path) == AetherSDR::TcpByteProxy::State::Relaying
                  && model.state(knob.path) == AetherSDR::TcpByteProxy::State::Relaying;
          }, 3000),
          "both links come up");
    check(radioConns.size() == 2, "each is its own client of the radio");

    check(model.audioSpectrumWanted() && model.cwTextWanted(),
          "the knob's extensions are wanted while it relays");
    check(model.sendAudioSpectrum(66, 4000, std::vector<float>(32, -40.0f))
              && ports[knob.path]->sent(MessageType::AudioSpectrum) == 1
              && ports[ctr2.path]->sent(MessageType::AudioSpectrum) == 0,
          "a spectrum goes to the device that negotiated it, and no other");
    check(model.sendCwText(QStringLiteral("CQ"), 0.1f)
              && ports[knob.path]->sent(MessageType::CwText) == 1
              && ports[ctr2.path]->sent(MessageType::CwText) == 0,
          "so does CW text");

    model.setUsbDevicePath(knob.path);
    check(model.isRunning(ctr2.path) && model.isRunning(knob.path),
          "changing the focus stops nothing");
    model.stopByOperator(ctr2.path);
    check(!model.isRunning(ctr2.path) && model.isRunning(knob.path)
              && model.state(knob.path) == AetherSDR::TcpByteProxy::State::Relaying,
          "stopping one leaves the other relaying");
    check(model.audioSpectrumWanted(), "and its extensions wanted");
    emit ports[knob.path]->failed(QStringLiteral("HID read failed"));
    check(!model.isRunning(knob.path) && !model.isRunning(),
          "a device that fails stops only its own relay");

    check(model.start(ctr2.path) && model.start(knob.path), "both start again");
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.77")), 4992, QStringLiteral("Other"), {});
    check(!model.isRunning(ctr2.path) && !model.isRunning(knob.path),
          "a change of radio stops every relay");
    check(model.lastError(ctr2.path).contains(QStringLiteral("another radio"))
              && model.lastError(knob.path).contains(QStringLiteral("another radio")),
          "and each says why");
    model.stop();

    using Saved = AetherSDR::Ctr2RelaySettings::UsbDevice;
    check(AetherSDR::Ctr2RelaySettings::load().usbDevices
              == QList<Saved>{{ctr2.serial, ctr2.vendorId, ctr2.productId},
                              {knob.serial, knob.vendorId, knob.productId}},
          "every device started is remembered, in the order first started");
    AetherSDR::Ctr2RelaySettings{}.save();
}

// Auto-start starts every remembered controller that is plugged in (not the
// focus, while any is remembered); an operator's Stop holds one device until
// the next connection, as it held the single relay.
void testAutoStartsEveryRememberedDevice()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info ctr2{QStringLiteral("ctr2"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                    QStringLiteral("B81F3FC45888")};
    const Info knob{QStringLiteral("knob"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                    QStringLiteral("DC0A69526454")};
    const Info spare{QStringLiteral("spare"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                     QStringLiteral("000000000077")};
    AetherSDR::Ctr2RelaySettings settings;
    settings.autoStart = true;
    settings.hasSetup = true;
    settings.usbDevices = {{knob.serial, knob.vendorId, knob.productId},
                           {ctr2.serial, ctr2.vendorId, ctr2.productId}};
    settings.save();
    auto log = std::make_shared<PortLog>();
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([&] { return QList<Info>{spare, ctr2, knob}; },
                        [log](const Info&, QString*) {
                            return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
                        });
    injectInertRadio(model);
    check(model.usbDevicePath() == ctr2.path, "the first remembered device listed is the focus");
    const QHostAddress radio(QStringLiteral("192.0.2.10"));
    model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
    check(waitUntil([&] { return model.isRunning(ctr2.path) && model.isRunning(knob.path); }, 1000),
          "connecting starts both remembered controllers");
    check(!model.isRunning(spare.path), "a controller never relayed is left alone");

    model.stopByOperator(knob.path);
    check(!waitUntil([&] { return model.isRunning(knob.path); }, Ctr2ProxyModel::kAutoStartRetryMs + 2000)
              && model.isRunning(ctr2.path),
          "the operator's Stop holds that one for this connection");
    model.setAetherRadio({}, 0, {}, {});
    model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
    check(waitUntil([&] { return model.isRunning(ctr2.path) && model.isRunning(knob.path); }, 1000),
          "the next connection starts both again");
    model.stop();
    AetherSDR::Ctr2RelaySettings{}.save();
}

// A hand Stop holds the controller, not its HID path or its relay: unplugged
// and plugged back in, at the same path or another (a hidraw or IOService
// path can change), it stays stopped until AetherSDR next connects.
void testHandStopSurvivesReplug(bool newPath)
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const char* const which = newPath ? " (new path)" : " (same path)";
    const auto say = [which](const char* text) { return std::string(text) + which; };
    const Info knob{QStringLiteral("knob"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                    QStringLiteral("DC0A69526454")};
    Info back = knob;
    if (newPath)
        back.path = QStringLiteral("knob-replugged");
    AetherSDR::Ctr2RelaySettings settings;
    settings.autoStart = true;
    settings.hasSetup = true;
    settings.usbDevices = {{knob.serial, knob.vendorId, knob.productId}};
    settings.save();
    auto devices = std::make_shared<QList<Info>>(QList<Info>{knob});
    auto log = std::make_shared<PortLog>();
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([devices] { return *devices; },
                        [log](const Info&, QString*) {
                            return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
                        });
    injectInertRadio(model);
    const QHostAddress radio(QStringLiteral("192.0.2.10"));
    model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
    check(waitUntil([&] { return model.isRunning(knob.path); }, 1000),
          say("the remembered knob starts on connecting").c_str());

    model.stopByOperator(knob.path);
    devices->clear();
    model.refreshDevices();
    check(model.availableUsbDevices().isEmpty() && !model.isRunning(),
          say("unplugged after its Stop, it is gone").c_str());
    *devices = {back};
    model.refreshDevices();
    check(!waitUntil([&] { return model.isRunning(back.path); },
                     Ctr2ProxyModel::kAutoStartRetryMs + 2000),
          say("plugged back in, the hand Stop still holds it").c_str());

    model.setAetherRadio({}, 0, {}, {});
    model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
    check(waitUntil([&] { return model.isRunning(back.path); }, 1000),
          say("the next connection starts it again").c_str());
    model.stop();
    AetherSDR::Ctr2RelaySettings{}.save();
}

// With Start automatically on, selecting an idle row to look at it neither
// starts it nor remembers it: only remembered controllers start by themselves.
void testSelectingARowStartsNothing()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    using Saved = AetherSDR::Ctr2RelaySettings::UsbDevice;
    const Info ctr2{QStringLiteral("ctr2"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                    QStringLiteral("B81F3FC45888")};
    const Info knob{QStringLiteral("knob"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                    QStringLiteral("DC0A69526454")};
    AetherSDR::Ctr2RelaySettings settings;
    settings.autoStart = true;
    settings.hasSetup = true;
    settings.usbDevices = {{ctr2.serial, ctr2.vendorId, ctr2.productId}};
    settings.save();
    auto log = std::make_shared<PortLog>();
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([ctr2, knob] { return QList<Info>{ctr2, knob}; },
                        [log](const Info&, QString*) {
                            return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
                        });
    injectInertRadio(model);
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992, QStringLiteral("FLEX"), {});
    check(waitUntil([&] { return model.isRunning(ctr2.path); }, 1000),
          "the remembered CTR2 starts on connecting");

    model.setUsbDevicePath(knob.path);
    check(!waitUntil([&] { return model.isRunning(knob.path); },
                     Ctr2ProxyModel::kAutoStartRetryMs + 2000),
          "selecting the idle knob does not start it");
    check(AetherSDR::Ctr2RelaySettings::load().usbDevices
              == QList<Saved>{{ctr2.serial, ctr2.vendorId, ctr2.productId}},
          "nor remembers it");
    check(model.isRunning(ctr2.path), "and the CTR2 relays on");
    check(model.start(knob.path) && model.isRunning(knob.path),
          "a hand Start still starts the knob");
    check(AetherSDR::Ctr2RelaySettings::load().usbDevices.size() == 2, "and remembers it");
    model.stop();
    AetherSDR::Ctr2RelaySettings{}.save();
}

// A firmware port that answers nothing: the update waits in its first step
// until it is cancelled.
class SilentPort : public AetherSDR::Ctr2HidPort {
public:
    bool isOpen() const override { return true; }
    void send(const std::vector<AetherSDR::ctr2hid::Report>&) override {}
    void discardQueued() override {}
    void shutdown(const std::vector<AetherSDR::ctr2hid::Report>&) override { deleteLater(); }
    QString description() const override { return QStringLiteral("Silent"); }
};

// After a firmware update the relay that comes back is the updated device's,
// found by its identity: not whichever row has the focus by then, and also
// when the device re-enumerated at a new path and another took the focus.
void testFirmwareRestartFollowsTheUpdatedDevice(bool newPath)
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const char* const which = newPath ? " (re-enumerated at a new path)" : " (focus moved)";
    const auto say = [which](const char* text) { return std::string(text) + which; };
    AetherSDR::Ctr2RelaySettings{}.save();   // auto-start off: only the restart may start a relay
    const Info ctr2{QStringLiteral("ctr2"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                    QStringLiteral("B81F3FC45888")};
    const Info knob{QStringLiteral("knob"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                    QStringLiteral("DC0A69526454")};
    Info updated = knob;
    if (newPath)
        updated.path = QStringLiteral("knob-after-update");
    auto devices = std::make_shared<QList<Info>>(QList<Info>{ctr2, knob});
    auto log = std::make_shared<PortLog>();
    Ctr2ProxyModel model(inertUsb());
    model.setUsbBackend([devices] { return *devices; },
                        [log](const Info&, QString*) {
                            return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
                        },
                        [](const Info&, quint32, QString*) {
                            return static_cast<AetherSDR::Ctr2HidPort*>(new SilentPort);
                        });
    injectInertRadio(model);
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992, QStringLiteral("FLEX"), {});
    // The CTR2 is remembered too, so it is the focus a lost path falls back to.
    check(model.start(ctr2.path) && model.start(knob.path), say("both controllers start").c_str());
    model.stop(ctr2.path);
    model.setUsbDevicePath(knob.path);

    const AetherSDR::Ctr2FirmwareUpdater::Image image{QByteArray(4096, '\x5a'),
                                                     QStringLiteral("AetherKnob"),
                                                     QStringLiteral("1.2.3"), QStringLiteral("1.2.3")};
    QString problem;
    check(model.startFirmwareUpdate(image, &problem) && model.firmwareUpdateRunning()
              && !model.isRunning(knob.path),
          say("the update stops the knob's relay").c_str());
    if (newPath)
        *devices = {ctr2, updated};   // the focus's path goes; the CTR2 takes the focus
    else
        model.setUsbDevicePath(ctr2.path);   // the operator looks at the idle CTR2
    model.cancelFirmwareUpdate();
    check(!model.firmwareUpdateRunning(), say("the update ends").c_str());
    check(model.isRunning(updated.path), say("the updated knob relays again").c_str());
    check(!model.isRunning(ctr2.path), say("and the CTR2, never restarted, stays idle").c_str());
    model.stop();
    QCoreApplication::processEvents();
    AetherSDR::Ctr2RelaySettings{}.save();
}

// Settings saved before several devices could relay name one device; it
// loads as the list's only entry, and is saved back as a list.
// Forget, on a remembered device that is not relaying: the automatic start no
// longer starts it, and its Stop hold goes with it. Forgetting the last one
// leaves the automatic start nothing to start, the selected device included,
// until one is started by hand. Socket-free: the radio socket is inert.
void testForgetARememberedDevice()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    using Saved = AetherSDR::Ctr2RelaySettings::UsbDevice;
    const Info ctr2{QStringLiteral("ctr2"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                    QStringLiteral("B81F3FC45888")};
    const Info knob{QStringLiteral("knob"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                    QStringLiteral("DC0A69526454")};
    const Info bare{QStringLiteral("bare"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"), {}};
    AetherSDR::Ctr2RelaySettings settings;
    settings.autoStart = true;
    settings.hasSetup = true;
    settings.usbDevices = {{ctr2.serial, ctr2.vendorId, ctr2.productId},
                           {knob.serial, knob.vendorId, knob.productId}};
    settings.save();
    auto log = std::make_shared<PortLog>();
    const QHostAddress radio(QStringLiteral("192.0.2.10"));
    const int retry = Ctr2ProxyModel::kAutoStartRetryMs + 2000;
    {
        Ctr2ProxyModel model(inertUsb());
        model.setUsbBackend([=] { return QList<Info>{ctr2, knob, bare}; },
                            [log](const Info&, QString*) {
                                return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
                            });
        injectInertRadio(model);
        model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
        check(waitUntil([&] { return model.isRunning(ctr2.path) && model.isRunning(knob.path); }, 1000),
              "forget: both remembered controllers start on connecting");
        check(!model.canForgetUsbDevice(knob.path) && !model.forgetUsbDevice(knob.path),
              "forget: refused while the knob relays");
        check(!model.canForgetUsbDevice(bare.path) && !model.forgetUsbDevice(bare.path),
              "forget: refused for a device that is not remembered");

        model.stopByOperator(knob.path);
        check(model.usbDeviceHeldByOperator(knob.path), "forget: the hand Stop holds the knob");
        check(model.canForgetUsbDevice(knob.path) && model.forgetUsbDevice(knob.path),
              "forget: offered and done once the knob is stopped");
        check(AetherSDR::Ctr2RelaySettings::load().usbDevices
                  == QList<Saved>{{ctr2.serial, ctr2.vendorId, ctr2.productId}},
              "forget: the knob leaves the saved list, the CTR2 stays");
        check(!model.usbDeviceHeldByOperator(knob.path), "forget: and its Stop hold goes with it");
        check(!model.usbDeviceRemembered(knob.path) && !model.canForgetUsbDevice(knob.path),
              "forget: the knob is no longer remembered, so not offered again");
        model.setUsbDevicePath(knob.path);
        check(!waitUntil([&] { return model.isRunning(knob.path); }, retry),
              "forget: the automatic start no longer starts the knob, selected or not");
        check(model.isRunning(ctr2.path), "forget: and the CTR2 relays on");

        // The last one: the focus fallback for an empty list must not undo it.
        model.stopByOperator(ctr2.path);
        check(model.forgetUsbDevice(ctr2.path), "forget: the last remembered controller");
        check(AetherSDR::Ctr2RelaySettings::load().usbDevices.isEmpty()
                  && AetherSDR::Ctr2RelaySettings::load().usbForgotten,
              "forget: nothing is remembered, and that is saved as chosen");
        model.setUsbDevicePath(ctr2.path);
        check(!waitUntil([&] { return model.isRunning(); }, retry),
              "forget: with nothing remembered, the selected controller is not started either");
        model.setAetherRadio({}, 0, {}, {});
        model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
        check(!waitUntil([&] { return model.isRunning(); }, 500),
              "forget: nor on the next connection");
        check(model.start(ctr2.path) && model.isRunning(ctr2.path),
              "forget: a hand Start still starts it");
        check(AetherSDR::Ctr2RelaySettings::load().usbDevices
                      == QList<Saved>{{ctr2.serial, ctr2.vendorId, ctr2.productId}}
                  && !AetherSDR::Ctr2RelaySettings::load().usbForgotten,
              "forget: and remembers it again");
        model.stop();
    }
    AetherSDR::Ctr2RelaySettings{}.save();
}

// A remembered device that is not plugged in can be forgotten too: it is
// listed as absent, Forget takes it off the saved list and drops its Stop
// hold, and plugged back in it is neither held nor started. Its name, as
// listed when it was last started, is saved for showing it while it is
// away. Socket-free: an inert radio socket.
void testForgetAnUnpluggedDevice()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    using Saved = AetherSDR::Ctr2RelaySettings::UsbDevice;
    const Info ctr2{QStringLiteral("ctr2"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                    QStringLiteral("B81F3FC45888")};
    const Info knob{QStringLiteral("knob"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                    QStringLiteral("DC0A69526454")};
    const Saved knobId{knob.serial, knob.vendorId, knob.productId};
    AetherSDR::Ctr2RelaySettings settings;
    settings.autoStart = true;
    settings.hasSetup = true;
    settings.usbDevices = {{ctr2.serial, ctr2.vendorId, ctr2.productId}};
    settings.save();
    auto listed = std::make_shared<QList<Info>>(QList<Info>{ctr2, knob});
    auto log = std::make_shared<PortLog>();
    const QHostAddress radio(QStringLiteral("192.0.2.10"));
    const int retry = Ctr2ProxyModel::kAutoStartRetryMs + 2000;
    {
        Ctr2ProxyModel model(inertUsb());
        model.setUsbBackend([listed] { return *listed; },
                            [log](const Info&, QString*) {
                                return static_cast<AetherSDR::Ctr2HidPort*>(new FakePort(log));
                            });
        injectInertRadio(model);
        model.setAetherRadio(radio, 4992, QStringLiteral("FLEX"), {});
        check(waitUntil([&] { return model.isRunning(ctr2.path); }, 1000),
              "unplugged forget: the remembered CTR2 starts");
        check(model.absentUsbDevices().isEmpty(), "unplugged forget: nothing is absent yet");
        check(model.start(knob.path), "unplugged forget: the knob is started by hand");
        const QList<Saved> saved = AetherSDR::Ctr2RelaySettings::load().usbDevices;
        check(saved.size() == 2 && saved.last() == knobId
                  && saved.last().name == QStringLiteral("AetherKnob"),
              "unplugged forget: and remembered, with its name as listed");
        model.stopByOperator(knob.path);
        check(model.usbDeviceHeldByOperator(knob.path), "unplugged forget: the hand Stop holds the knob");

        *listed = {ctr2};
        model.refreshDevices();
        const QList<Saved> absent = model.absentUsbDevices();
        check(absent.size() == 1 && absent.first() == knobId,
              "unplugged forget: the unplugged knob is listed as absent");
        check(!absent.isEmpty() && Ctr2ProxyModel::rememberedName(absent.first()) == QStringLiteral("AetherKnob"),
              "unplugged forget: by its saved name");
        check(!model.canForgetUsbDevice(Saved{QStringLiteral("000000000000"), 0x303A, 0x1001}),
              "unplugged forget: refused for a device never remembered");
        check(!model.canForgetUsbDevice(Saved{ctr2.serial, ctr2.vendorId, ctr2.productId}),
              "unplugged forget: refused for the CTR2 while it relays");
        check(model.canForgetUsbDevice(knobId) && model.forgetUsbDevice(knobId),
              "unplugged forget: offered and done for the unplugged knob");
        check(AetherSDR::Ctr2RelaySettings::load().usbDevices
                  == QList<Saved>{{ctr2.serial, ctr2.vendorId, ctr2.productId}},
              "unplugged forget: the knob leaves the saved list, the CTR2 stays");
        check(model.absentUsbDevices().isEmpty(), "unplugged forget: and is no longer absent");
        check(!model.forgetUsbDevice(knobId), "unplugged forget: not twice");

        *listed = {ctr2, knob};
        model.refreshDevices();
        check(!model.usbDeviceHeldByOperator(knob.path),
              "unplugged forget: plugged back in, its Stop hold went with it");
        check(!model.usbDeviceRemembered(knob.path), "unplugged forget: nor is it remembered");
        check(!waitUntil([&] { return model.isRunning(knob.path); }, retry),
              "unplugged forget: so the automatic start leaves it");

        // Saved entries from before names were kept: named by their USB IDs
        // and serial, so two with the same IDs never read the same.
        check(Ctr2ProxyModel::rememberedName(Saved{QStringLiteral("X1"), 0x1234, 0xABCD})
                  == QStringLiteral("USB device 1234:ABCD #X1"),
              "unplugged forget: an unnamed, unknown device is named by its IDs and serial");
        check(Ctr2ProxyModel::rememberedName(Saved{ctr2.serial, ctr2.vendorId, ctr2.productId})
                  != Ctr2ProxyModel::rememberedName(Saved{knob.serial, knob.vendorId, knob.productId}),
              "unplugged forget: two unnamed entries with the same IDs are named apart");
        model.stop();
    }
    AetherSDR::Ctr2RelaySettings{}.save();
}

// Each device keeps the firmware version last read from it, whether the idle
// probe read it while it was the focus or its relay did: an idle row keeps
// showing it after the focus moves on, after its relay stops, and across a
// rescan that adds another device. A device with no serial number loses it
// once unplugged, as another may take its path. Socket-free.
void testFirmwareVersionKeptPerDevice()
{
    using Info = AetherSDR::Ctr2HidPort::DeviceInfo;
    const Info a{QStringLiteral("ver-a"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"),
                 QStringLiteral("AAAAAAAAAAAA")};
    const Info b{QStringLiteral("ver-b"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                 QStringLiteral("BBBBBBBBBBBB")};
    const Info c{QStringLiteral("ver-c"), 0x303A, 0x1001, {}, QStringLiteral("AETHER_KNOB"),
                 QStringLiteral("CCCCCCCCCCCC")};
    const Info bare{QStringLiteral("ver-bare"), 0x303A, 0x1001, {}, QStringLiteral("AetherCTR2"), {}};
    AetherSDR::Ctr2RelaySettings{}.save();
    auto devices = std::make_shared<QList<Info>>(QList<Info>{a, b, bare});
    auto log = std::make_shared<PortLog>();
    auto probes = std::make_shared<std::vector<QPointer<ProbePort>>>();
    auto relayPorts = std::make_shared<std::vector<QPointer<ProbePort>>>();
    const auto settle = [] {
        for (int i = 0; i < 5; ++i)
            QCoreApplication::processEvents();
    };
    // Answers the probe now open, if any.
    const auto answer = [&](int major) {
        if (!probes->empty() && probes->back())
            probes->back()->negotiate(major);
        settle();
    };
    Ctr2ProxyModel model(inertUsb());
    injectInertRadio(model);
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    model.setUsbBackend(
        [devices] { return *devices; },
        [log, relayPorts](const Info& d, QString*) -> AetherSDR::Ctr2HidPort* {
            auto* port = new ProbePort(d.path, log);
            relayPorts->push_back(port);
            return port;
        },
        [log, probes](const Info& d, quint32, QString*) -> AetherSDR::Ctr2HidPort* {
            auto* port = new ProbePort(d.path, log);
            probes->push_back(port);
            return port;
        });
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992, QStringLiteral("FLEX"), {});
    model.setUsbDevicePath(a.path);
    settle();
    answer(1);
    check(model.usbFirmwareVersion(a.path) == QStringLiteral("1.0.0"), "fw cache: the focus is read");

    model.setUsbDevicePath(b.path);
    settle();
    answer(2);
    check(model.usbFirmwareVersion(b.path) == QStringLiteral("2.0.0"), "fw cache: the new focus is read");
    check(model.usbFirmwareVersion(a.path) == QStringLiteral("1.0.0"),
          "fw cache: the idle row the focus left keeps its version");

    *devices = {a, b, c, bare};
    model.refreshDevices();
    settle();
    answer(2);   // the rescan reads the focus again
    check(model.usbFirmwareVersion(a.path) == QStringLiteral("1.0.0"),
          "fw cache: and keeps it across a rescan that adds a device");
    check(model.usbFirmwareVersion(c.path).isEmpty(), "fw cache: a device never read shows none");

    // Read by its relay while it is not the focus, then stopped.
    check(model.start(c.path) && !relayPorts->empty() && relayPorts->back(),
          "fw cache: the new knob's relay starts");
    if (!relayPorts->empty() && relayPorts->back())
        relayPorts->back()->negotiate(3);
    settle();
    check(model.usbFirmwareVersion(c.path) == QStringLiteral("3.0.0"),
          "fw cache: a relaying row shows what its relay read");
    model.stop(c.path);
    settle();
    check(model.usbFirmwareVersion(c.path) == QStringLiteral("3.0.0"),
          "fw cache: and keeps it once the relay stops");

    // No serial: known by its path, so gone once unplugged.
    model.setUsbDevicePath(bare.path);
    settle();
    answer(4);
    check(model.usbFirmwareVersion(bare.path) == QStringLiteral("4.0.0"),
          "fw cache: a device with no serial is read");
    model.setUsbDevicePath(a.path);
    settle();
    answer(1);
    *devices = {a, b, c};
    model.refreshDevices();
    settle();
    answer(1);
    *devices = {a, b, c, bare};
    model.refreshDevices();
    settle();
    answer(1);
    check(model.usbFirmwareVersion(bare.path).isEmpty(),
          "fw cache: unplugged, what it read is forgotten (another may take its path)");
    check(model.usbFirmwareVersion(b.path) == QStringLiteral("2.0.0"),
          "fw cache: while a device with a serial keeps its own");
    model.stop();
    settle();
    AetherSDR::Ctr2RelaySettings{}.save();
}

void testSingleDeviceSettingsMigrate()
{
    auto& app = AetherSDR::AppSettings::instance();
    app.setValue(QStringLiteral("Ctr2Relay"),
                 QStringLiteral("{\"autoStart\":true,\"transport\":\"usb\",\"usbSerial\":\"B81F3FC45888\","
                                "\"usbVendorId\":12346,\"usbProductId\":4097}"));
    AetherSDR::Ctr2RelaySettings s = AetherSDR::Ctr2RelaySettings::load();
    using Saved = AetherSDR::Ctr2RelaySettings::UsbDevice;
    check(s.autoStart && s.hasSetup && s.usb
              && s.usbDevices == QList<Saved>{{QStringLiteral("B81F3FC45888"), 0x303A, 0x1001}},
          "the one remembered device becomes the list");
    s.save();
    const QJsonObject o = QJsonDocument::fromJson(
        app.value(QStringLiteral("Ctr2Relay"), QString{}).toString().toUtf8()).object();
    check(o.contains(QStringLiteral("usbDevices")) && !o.contains(QStringLiteral("usbSerial")),
          "it is saved back as a list only");
    check(AetherSDR::Ctr2RelaySettings::load().usbDevices == s.usbDevices, "and loads the same");
    AetherSDR::Ctr2RelaySettings{}.save();
}

int main(int argc, char** argv)
{
    // Before the app: starting the relay saves its setup.
    TestSettingsProfile profile(QStringLiteral("ctr2_proxy_model_test"));
    QCoreApplication app(argc, argv);
    AetherSDR::AppSettings::instance().load();
    // Tripwire: a model built without an injected backend would reach hidapi
    // and could open a real CTR2. It gets this one instead, which counts.
    Ctr2ProxyTestBackend::installUsbTripwire();
    Ctr2ProxyModel model(inertUsb());

    check(model.configurationProblem() == QStringLiteral("Connect AetherSDR to a radio first"),
          "with no radio pushed, Start explains that AetherSDR must connect first");
    check(!model.start() && !model.isRunning(), "Start refuses without a radio");

    const QString smartLink = QStringLiteral("AetherSDR is connected through SmartLink");
    model.setAetherRadio({}, 0, {}, smartLink);
    check(model.configurationProblem() == smartLink, "the pushed reason is shown as-is");
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    check(model.configurationProblem() == smartLink || !model.usbAvailable(),
          "USB mode also needs the radio");
    model.setTransport(Ctr2ProxyModel::Transport::Wifi);

    model.setAetherRadio(QHostAddress(QStringLiteral("0.0.0.0")), 4992, QStringLiteral("bogus"), {});
    check(!model.configurationProblem().isEmpty() && !model.start(),
          "an unspecified address is never a destination");
    model.setAetherRadio(QHostAddress(QStringLiteral("ff02::1")), 4992, QStringLiteral("v6"), {});
    check(model.configurationProblem().contains(QStringLiteral("radio"), Qt::CaseInsensitive),
          "an IPv6 multicast address is never a destination");
    model.setAetherRadio(QHostAddress(QStringLiteral("fd58:eee:46e8::10")), 4992,
                         QStringLiteral("FLEX-8600  fd58:eee:46e8::10"), {});
    check(!model.configurationProblem().contains(QStringLiteral("radio"), Qt::CaseInsensitive),
          "a radio AetherSDR reached over IPv6 is a usable destination");
    model.setAetherRadio({}, 0, {}, {});

    int changes = 0;
    QObject::connect(&model, &Ctr2ProxyModel::configurationChanged, &model, [&] { ++changes; });
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992,
                         QStringLiteral("FLEX-8600 \"Shack\"  192.0.2.10"), {});
    check(changes == 1, "a new radio is announced once");
    model.setAetherRadio(QHostAddress(QStringLiteral("192.0.2.10")), 4992,
                         QStringLiteral("FLEX-8600 \"Shack\"  192.0.2.10"), {});
    check(changes == 1, "re-pushing the same radio is not a change");
    model.setAetherRadio(QHostAddress(QStringLiteral("::ffff:192.0.2.10")), 4992,
                         QStringLiteral("FLEX-8600 \"Shack\"  192.0.2.10"), {});
    check(changes == 1, "the IPv4-mapped form of the same radio is not a change");
    check(model.aetherRadioLabel() == QStringLiteral("FLEX-8600 \"Shack\"  192.0.2.10"),
          "the radio label is exposed for display");
    const QString wifi = model.configurationProblem();
    check(!wifi.contains(QStringLiteral("radio"), Qt::CaseInsensitive),
          "with a radio pushed, Wi-Fi mode only asks for its own settings");
    model.setTransport(Ctr2ProxyModel::Transport::Usb);
    const QString usb = model.configurationProblem();
    check(!usb.contains(QStringLiteral("Connect AetherSDR")), "USB mode accepts the pushed radio");

    model.setAetherRadio({}, 0, {}, {});
    model.setTransport(Ctr2ProxyModel::Transport::Wifi);
    check(model.configurationProblem() == QStringLiteral("Connect AetherSDR to a radio first"),
          "losing the radio falls back to the default reason");

    AetherSDR::Ctr2RelaySettings{}.save();
    testRelayFollowsAetherSdrsRadio();
    testUsbTciWithAnyRadio();
    testUsbNonFlexRadioEdges();
    testUsbNoTciFirmwareStopsWhenRefused();
    testUsbTciModeSurvivesBetweenSessions();
    testUsbStopReasonsNameTheRadio();
    AetherSDR::Ctr2RelaySettings{}.save();
    testUsbAccessRuleDetection();
    testUsbDefaults();
    testProbeFollowsSelection();
    testUdevRuleMatchesKnownCtr2s();
    testUdevRuleInEffect();
    testActionRetryTickets();
    testSelfNamedDevices();
    testAutoStart(QStringLiteral("AetherCTR2"));   // names itself
    testAutoStart(QStringLiteral("AETHER_KNOB"));  // the fixed AetherKnob identity
    testStockFirmwareOverUsb();
    testNoRetryWithoutAnswer();
    testDevicesRescanByThemselves();
    testRescanRunsOffGuiThread();
    testInterfacesRescanWithoutUsbSource();
    testScanFromBeforeAStartIsDropped();
    testFirmwareCommandsOffered();
    testSeveralDevicesAtOnce();
    testAutoStartsEveryRememberedDevice();
    testHandStopSurvivesReplug(false);
    testHandStopSurvivesReplug(true);
    testSelectingARowStartsNothing();
    testFirmwareRestartFollowsTheUpdatedDevice(false);
    testFirmwareRestartFollowsTheUpdatedDevice(true);
    testSingleDeviceSettingsMigrate();
    testForgetARememberedDevice();
    testForgetAnUnpluggedDevice();
    testFirmwareVersionKeptPerDevice();

    check(Ctr2ProxyTestBackend::usbTripwireCalls() == 0,
          "every model was built with an injected USB backend, never the default (hidapi)");
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    if (g_socketCaseSkipped) {
        std::printf("ctr2_proxy_model_test: loopback unavailable, testSeveralDevicesAtOnce skipped\n");
        return 77;
    }
    std::printf("ctr2_proxy_model_test: all checks passed\n");
    return 0;
}
