// CTR2 USB link carrying TCI (RFC #7720): TciReady framing, the relay's TCI
// session, the restart rule for devices that can carry TCI, and the bounds on
// a TCI link. Socket-free: the TCI server is a fake TciLocalClient, and the
// one Flex session is a socket that never connects anywhere.

#include "core/Ctr2HidFraming.h"
#include "core/Ctr2HidPort.h"
#include "core/Ctr2UsbRelay.h"
#include "core/TciLocalClient.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QPointer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>

#include <cstdio>
#include <deque>
#include <functional>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::ctr2hid;
using State = Ctr2UsbRelay::State;
using Link = Ctr2UsbRelay::Link;

namespace {

int g_failures = 0;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

bool waitUntil(const std::function<bool()>& predicate, int timeoutMs = 3000)
{
    QElapsedTimer t;
    t.start();
    while (!predicate()) {
        if (t.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        // deleteLater() runs in the event loop proper; processEvents() alone
        // never runs it, and the TCI client's deletion is what detaches it.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(1);
    }
    return true;
}

void spin(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(1);
    }
}

class FakePort : public Ctr2HidPort {
public:
    bool open{true};
    bool autoAck{true};
    std::vector<Report> sent;
    std::deque<Report> queue;

    bool isOpen() const override { return open; }
    void send(const std::vector<Report>& reports) override
    {
        queue.insert(queue.end(), reports.begin(), reports.end());
        if (autoAck) {
            ack(static_cast<int>(queue.size()));
        }
    }
    void discardQueued() override
    {
        queue.clear();
        ++m_generation;
    }
    void shutdown(const std::vector<Report>& final) override
    {
        sent.insert(sent.end(), final.begin(), final.end());
        open = false;
        deleteLater();
    }
    QString description() const override { return QStringLiteral("Fake CTR2-Max"); }
    void negotiate(quint32 extensions) { setExtensions(extensions); }
    void ack(int n)
    {
        n = std::min<int>(n, static_cast<int>(queue.size()));
        if (n <= 0) {
            return;
        }
        for (int i = 0; i < n; ++i) {
            sent.push_back(queue.front());
            queue.pop_front();
        }
        const quint64 generation = m_generation;
        QTimer::singleShot(0, this, [this, n, generation] {
            if (generation == m_generation) {
                emit reportsSent(n);
            }
        });
    }
    void deliver(const std::vector<Report>& reports)
    {
        QByteArray bytes;
        for (const Report& r : reports) {
            bytes.append(reinterpret_cast<const char*>(r.data()), kReportBytes);
        }
        emit reportsReceived(bytes);
    }
    void failNow(const QString& msg)
    {
        open = false;
        emit failed(msg);
    }

private:
    quint64 m_generation{0};
};

// What the device sees and sends.
struct Device {
    FakePort* port;
    FrameEncoder tx;
    FrameReassembler rx;
    size_t decoded{0};
    std::vector<Message> messages;
    QByteArray data;
    bool awaiting{false};

    void pump()
    {
        for (; decoded < port->sent.size(); ++decoded) {
            const Report& r = port->sent[decoded];
            if (awaiting) {
                const bool answer = r[0] == kMarker
                    && (r[3] == static_cast<std::uint8_t>(MessageType::Ready)
                        || r[3] == static_cast<std::uint8_t>(MessageType::Closed)
                        || r[3] == static_cast<std::uint8_t>(MessageType::Hello));
                if (!answer) {
                    continue;
                }
                awaiting = false;
                rx.reset();
            }
            std::vector<Message> m;
            if (!rx.feed(r, &m)) {
                rx.reset();
            }
            for (const Message& msg : m) {
                messages.push_back(msg);
                if (msg.type == MessageType::Data) {
                    data += msg.payload;
                }
            }
        }
    }
    int count(MessageType t)
    {
        pump();
        int n = 0;
        for (const Message& m : messages) {
            n += m.type == t;
        }
        return n;
    }
    void control(MessageType type)
    {
        pump();
        awaiting = type == MessageType::Hello || type == MessageType::Ready
            || type == MessageType::TciReady;
        if (awaiting) {
            tx.reset();
        }
        std::vector<Report> r;
        tx.encodeControl(type, &r);
        port->deliver(r);
    }
    // Waits for an unanswered HELLO from the host, then answers it.
    bool answer(MessageType type, int* answered)
    {
        if (!waitUntil([&] { return count(MessageType::Hello) > *answered; })) {
            return false;
        }
        *answered = count(MessageType::Hello);
        control(type);
        return true;
    }
    void send(const QByteArray& bytes)
    {
        std::vector<Report> r;
        tx.encodeData(bytes, &r);
        port->deliver(r);
    }
    void datagram(const QByteArray& bytes)
    {
        std::vector<Report> r;
        tx.encodeDatagram(4992, bytes, &r);
        port->deliver(r);
    }
};

// AetherSDR's TCI server, as far as one client sees it.
class FakeTciClient : public TciLocalClient {
public:
    QStringList received;          // text the device sent
    QStringList initBurst{QStringLiteral("protocol:ExpertSDR3,2.1;"), QStringLiteral("ready;")};
    bool started{false};
    bool* deletedFlag{nullptr};

    ~FakeTciClient() override
    {
        if (deletedFlag) {
            *deletedFlag = true;
        }
    }
    void start() override
    {
        started = true;
        for (const QString& t : initBurst) {
            emit textReceived(t);
        }
    }
    bool sendText(const QString& text) override
    {
        received << text;
        return true;
    }
    void serverSays(const QString& text) { emit textReceived(text); }
    void serverCloses() { emit closed(QStringLiteral("The TCI server stopped")); }
};

// Never connects, and opens nothing: a Flex session that stays Connecting.
class InertSocket : public QTcpSocket {
public:
    void connectToHost(const QString&, quint16, OpenMode, NetworkLayerProtocol) override {}
};

struct Rig {
    Ctr2UsbRelay relay;
    FakePort* port{new FakePort};
    Device dev{port, {}, {}};
    QPointer<FakeTciClient> client;
    int attaches{0};
    bool clientDeleted{false};
    QString refuse;   // non-empty: the factory refuses with this
    int flexSockets{0};
    int answered{0};

    explicit Rig(quint32 extensions = kTciBit, bool flexRadio = true,
                 Ctr2UsbRelay::Tuning tuning = fast())
    {
        relay.setTuning(tuning);
        relay.setRadioSocketFactory([this] {
            ++flexSockets;
            return new InertSocket;
        });
        relay.setTciClientFactory([this](const QString& label, QString* whyNot) -> TciLocalClient* {
            ++attaches;
            if (!refuse.isEmpty()) {
                *whyNot = refuse;
                return nullptr;
            }
            check(label == QStringLiteral("Fake CTR2-Max"), "the client is labeled with the device");
            auto* c = new FakeTciClient;
            c->deletedFlag = &clientDeleted;
            clientDeleted = false;
            client = c;
            return c;
        });
        port->negotiate(extensions);
        dev.rx.setExtensions(extensions);
        const bool ok = flexRadio
            ? relay.start(port, QHostAddress(QStringLiteral("192.0.2.10")), 4992)
            : relay.start(port, {}, 0, QStringLiteral("This radio does not accept another client"));
        check(ok, "the relay starts");
    }
    static Ctr2UsbRelay::Tuning fast()
    {
        Ctr2UsbRelay::Tuning t;
        t.helloIntervalMs = 20;
        t.helloRetryAfterFaultMs = 60;
        return t;
    }
    bool tciUp()
    {
        return dev.answer(MessageType::TciReady, &answered)
            && waitUntil([this] { return relay.link() == Link::Tci && dev.count(MessageType::Ready) >= 1; });
    }
};

void testFraming()
{
    std::vector<Report> r;
    FrameEncoder enc;
    enc.encodeControl(MessageType::TciReady, &r);
    check(r.size() == 1 && r[0][0] == kMarker && r[0][3] == 0x46 && r[0][4] == 0 && r[0][5] == 1
              && r[0][6] == 0 && r[0][7] == 0,
          "TCI_READY is one header report, type 0x46, no payload");
    check(isControl(MessageType::TciReady) && kTciBit == (1u << 6),
          "TCI_READY is a control message under capability bit 6");
#ifdef HAVE_WEBSOCKETS
    check((kHostCapabilities & kTciBit) != 0, "a build with a TCI server accepts TCI links");
#else
    check((kHostCapabilities & kTciBit) == 0, "a build without a TCI server never accepts them");
#endif

    std::vector<Message> out;
    FrameReassembler plain;
    check(!plain.feed(r[0], &out), "without bit 6, TCI_READY is a framing error");

    FrameReassembler tci;
    tci.setExtensions(kTciBit);
    check(tci.feed(r[0], &out) && out.size() == 1 && out[0].type == MessageType::TciReady,
          "with bit 6 it is a message, though it has no payload length");
    // It resynchronizes like READY: DATA with any next counter follows.
    Report header = r[0];
    header[2] = 0x33;
    out.clear();
    FrameReassembler resync;
    resync.setExtensions(kTciBit);
    std::vector<Report> data;
    FrameEncoder at34;
    for (int i = 0; i < 0x34; ++i) {
        std::vector<Report> skip;
        at34.encodeData(QByteArrayLiteral("x"), &skip);
    }
    at34.encodeData(QByteArrayLiteral("vfo:0,0;"), &data);
    check(resync.feed(header, &out), "TCI_READY takes any counter");
    bool ok = true;
    for (const Report& d : data) {
        ok = ok && resync.feed(d, &out);
    }
    check(ok && out.size() == 2 && out[1].payload == QByteArrayLiteral("vfo:0,0;"),
          "and sets the counter the next DATA carries, as READY does");

    Report longer = r[0];
    longer[7] = 1;
    longer[5] = 2;
    FrameReassembler bad;
    bad.setExtensions(kTciBit);
    check(!bad.feed(longer, &out) && bad.error() == FrameReassembler::Error::BadLength,
          "a TCI_READY with a payload is a framing error");
}

void testTciLinkBothWays()
{
    Rig rig;
    check(rig.tciUp(), "HELLO answered with TCI_READY brings up a TCI link");
    check(rig.flexSockets == 0, "no radio connection is opened for it");
    check(rig.relay.state() == State::Relaying, "the relay reports Relaying");
    check(rig.client && rig.client->started, "the TCI client is started after READY");
    rig.dev.pump();
    // READY, then the init burst as DATA.
    bool readyFirst = false;
    for (const Message& m : rig.dev.messages) {
        if (m.type == MessageType::Ready) {
            readyFirst = true;
            break;
        }
        if (m.type == MessageType::Data) {
            break;
        }
    }
    check(readyFirst && rig.dev.data == QByteArrayLiteral("protocol:ExpertSDR3,2.1;ready;"),
          "READY comes first, then the server's init burst as DATA");

    rig.dev.send(QByteArrayLiteral("vf"));
    rig.dev.send(QByteArrayLiteral("o:0,0,14074000;modulation:0,"));
    rig.dev.send(QByteArrayLiteral("usb;"));
    check(rig.client->received == QStringList{QStringLiteral("vfo:0,0,14074000;"),
                                              QStringLiteral("modulation:0,usb;")},
          "split commands reach the server whole, up to each last ';'");
    rig.dev.send(QByteArrayLiteral(";"));
    rig.dev.send(QByteArrayLiteral(" ;\r\n"));
    check(rig.client->received.size() == 2, "a bare ';' keepalive is not passed on");
    rig.dev.send(QStringLiteral("spot:EA1ÑW,cw,7012000,0,\"señal\";").toUtf8());
    check(rig.client->received.size() == 3
              && rig.client->received.last().contains(QStringLiteral("EA1ÑW")),
          "UTF-8 text arrives intact");

    rig.dev.data.clear();
    rig.client->serverSays(QStringLiteral("vfo:0,0,7012000;"));
    rig.client->serverSays(QStringLiteral("rx_smeter:0,-73;"));
    check(waitUntil([&] { rig.dev.pump(); return rig.dev.data.size() >= 32; })
              && rig.dev.data == QByteArrayLiteral("vfo:0,0,7012000;rx_smeter:0,-73;"),
          "the server's text reaches the device as DATA, in order");

    // The device ends the link: no reply, the client goes, the host calls again.
    const int closedBefore = rig.dev.count(MessageType::Closed);
    rig.dev.control(MessageType::Closed);
    check(waitUntil([&] { return rig.clientDeleted; }), "device CLOSED detaches the TCI client");
    check(rig.relay.link() == Link::None && rig.relay.state() == State::Listening,
          "and the relay waits for the next link");
    check(rig.dev.count(MessageType::Closed) == closedBefore, "a device CLOSED gets no reply");
    check(rig.tciUp() && rig.attaches == 2, "the next HELLO brings up a fresh TCI client");
}

void testRefusedWithoutTciServer()
{
    Rig rig;
    std::vector<Link> refused;
    QObject::connect(&rig.relay, &Ctr2UsbRelay::linkRefused,
                     [&refused](Link asked, const QString&) { refused.push_back(asked); });
    check(rig.relay.askedLink() == Link::None, "nothing asked for before the device answers");
    rig.refuse = QStringLiteral("Turn on the TCI server");
    rig.dev.answer(MessageType::TciReady, &rig.answered);
    check(waitUntil([&] { return rig.dev.count(MessageType::Closed) == 1; }),
          "TCI_READY with the TCI server off gets CLOSED");
    check(rig.relay.lastError().contains(QStringLiteral("Turn on the TCI server")),
          "and the reason is shown");
    check(rig.relay.link() == Link::None && rig.flexSockets == 0, "no link of either kind");
    check(rig.relay.askedLink() == Link::Tci && refused == std::vector<Link>{Link::Tci},
          "the refusal is reported, and the device is known to want TCI");
}

void testFlexRefusedWithoutFlexRadio()
{
    Rig rig(kTciBit, /*flexRadio=*/false);
    std::vector<Link> refused;
    QObject::connect(&rig.relay, &Ctr2UsbRelay::linkRefused,
                     [&refused](Link asked, const QString&) { refused.push_back(asked); });
    rig.dev.answer(MessageType::Ready, &rig.answered);
    check(waitUntil([&] { return rig.dev.count(MessageType::Closed) == 1; }),
          "a Flex answer with no usable Flex radio gets CLOSED");
    check(rig.relay.lastError().contains(QStringLiteral("does not accept another client")),
          "with the reason there is no Flex radio");
    check(rig.flexSockets == 0, "and no radio connection is attempted");
    check(rig.relay.askedLink() == Link::Flex && refused == std::vector<Link>{Link::Flex},
          "the refusal is reported as a Flex answer's");
    check(rig.tciUp(), "the same relay still carries TCI");
    check(rig.relay.askedLink() == Link::Tci, "and the device is then known to want TCI");
}

void testHelloFromTciDevice()
{
    Rig rig;
    check(rig.tciUp(), "fixture: TCI link up");
    const int hellos = rig.dev.count(MessageType::Hello);
    rig.dev.control(MessageType::Hello);
    check(waitUntil([&] { return rig.clientDeleted; }), "a device HELLO ends the TCI session");
    check(waitUntil([&] { return rig.dev.count(MessageType::Hello) > hellos; }),
          "and the host answers with its own HELLO");
    check(rig.flexSockets == 0, "not with a radio connection");
    rig.answered = rig.dev.count(MessageType::Hello) - 1;
    check(rig.dev.answer(MessageType::Ready, &rig.answered)
              && waitUntil([&] { return rig.relay.link() == Link::Flex; })
              && rig.flexSockets == 1,
          "the device's READY to that HELLO switches it to Flex");
}

void testHelloFromPlainDevice()
{
    Rig rig(/*extensions=*/0);
    rig.dev.control(MessageType::Hello);
    check(waitUntil([&] { return rig.relay.link() == Link::Flex; }) && rig.flexSockets == 1,
          "a device without bit 6 still gets a radio connection on its HELLO");
    check(rig.attaches == 0, "and never a TCI client");
}

void testTciReadyWithoutBit()
{
    Rig rig(/*extensions=*/0);
    rig.dev.answer(MessageType::TciReady, &rig.answered);
    spin(50);
    check(rig.attaches == 0 && rig.relay.link() == Link::None,
          "TCI_READY from a device that did not negotiate bit 6 starts nothing");
}

void testLateTciReadyIgnored()
{
    Rig rig;
    check(rig.tciUp(), "fixture: TCI link up");
    rig.dev.control(MessageType::TciReady);   // a second answer to an earlier HELLO
    spin(50);
    check(rig.attaches == 1 && rig.client && !rig.clientDeleted,
          "a late TCI_READY does not restart the link");
}

void testDatagramOnTciLink()
{
    Rig rig;
    check(rig.tciUp(), "fixture: TCI link up");
    rig.dev.datagram(QByteArrayLiteral("\x01\x02\x03"));
    check(waitUntil([&] { return rig.clientDeleted && rig.dev.count(MessageType::Closed) == 1; }),
          "a DATAGRAM on a TCI link is a fault: the session ends with CLOSED");
}

void testPartialLimit()
{
    Rig rig;
    check(rig.tciUp(), "fixture: TCI link up");
    rig.dev.send(QByteArray(4097, 'a'));
    check(waitUntil([&] { return rig.clientDeleted && rig.dev.count(MessageType::Closed) == 1; }),
          "more than 4 KB without a ';' is a fault");
    check(rig.client.isNull() || rig.client->received.isEmpty(), "and none of it reached the server");
}

void testQueueLimit()
{
    Rig rig;
    check(rig.tciUp(), "fixture: TCI link up");
    rig.port->autoAck = false;   // the device stops taking reports
    const QString line = QStringLiteral("rx_smeter:0,-73;").repeated(64);   // 1 KB
    for (int i = 0; i < 31; ++i) {
        rig.client->serverSays(line);
    }
    check(!rig.clientDeleted && rig.relay.link() == Link::Tci, "31 KB waiting is within the cap");
    rig.client->serverSays(line + line);
    check(waitUntil([&] { return rig.clientDeleted; }), "beyond 32 KB waiting the session ends");
    rig.port->autoAck = true;
    rig.port->ack(static_cast<int>(rig.port->queue.size()));
    check(waitUntil([&] { return rig.dev.count(MessageType::Closed) == 1; }),
          "with CLOSED, ahead of the queued text it discarded");
    check(rig.relay.lastError().contains(QStringLiteral("outran")), "and says why");
}

void testSilenceEndsSession()
{
    Ctr2UsbRelay::Tuning t = Rig::fast();
    t.tciSilentMs = 600;
    Rig rig(kTciBit, true, t);
    check(rig.tciUp(), "fixture: TCI link up");
    for (int i = 0; i < 10; ++i) {   // 1 s: past the window, so each must restart it
        spin(100);   // well inside the window, even on a loaded sanitizer run
        rig.dev.send(QByteArrayLiteral(";"));
    }
    check(!rig.clientDeleted, "keepalives within the window keep the session");
    check(waitUntil([&] { return rig.clientDeleted; }, 5000), "silence past the window ends it");
    check(rig.dev.count(MessageType::Closed) == 1, "with CLOSED to the device");
}

void testStallEndsSession()
{
    Ctr2UsbRelay::Tuning t = Rig::fast();
    t.tciStallMs = 600;
    Rig rig(kTciBit, true, t);
    check(rig.tciUp(), "fixture: TCI link up");
    rig.port->autoAck = false;
    rig.client->serverSays(QStringLiteral("vfo:0,0,7012000;"));
    for (int i = 0; i < 3; ++i) {
        rig.dev.send(QByteArrayLiteral(";"));   // still talking, not reading
        spin(50);
    }
    check(!rig.clientDeleted, "output waiting less than the window is fine");
    check(waitUntil([&] { return rig.clientDeleted; }, 5000),
          "output nobody takes for the window ends the session");
}

// The stall window is time without progress, not time with output waiting: a
// device that keeps taking reports, however slowly, keeps its session.
void testSlowDeviceIsNotStalled()
{
    Ctr2UsbRelay::Tuning t = Rig::fast();
    t.tciStallMs = 400;
    Rig rig(kTciBit, true, t);
    check(rig.tciUp(), "fixture: TCI link up");
    rig.port->autoAck = false;
    const QString line = QStringLiteral("rx_smeter:0,-73;").repeated(16);   // 256 bytes
    for (int i = 0; i < 24 && rig.client; ++i) {   // 1.2 s: three windows, never drained
        rig.client->serverSays(line);
        rig.port->ack(2);
        rig.dev.send(QByteArrayLiteral(";"));
        spin(50);
    }
    check(!rig.port->queue.empty(), "fixture: output was waiting throughout");
    check(!rig.clientDeleted && rig.relay.link() == Link::Tci,
          "a device still taking reports is not stalled");
}

// Like a late READY: a TCI_READY with no HELLO outstanding, here between a
// refusal's CLOSED and the next HELLO, opens nothing and keeps the back-off.
void testTciReadyWithoutHelloIgnored()
{
    Ctr2UsbRelay::Tuning t = Rig::fast();
    t.helloRetryAfterFaultMs = 2000;
    Rig rig(kTciBit, true, t);
    rig.refuse = QStringLiteral("Turn on the TCI server");
    check(rig.dev.answer(MessageType::TciReady, &rig.answered)
              && waitUntil([&] { return rig.dev.count(MessageType::Closed) == 1; }),
          "fixture: the first TCI_READY is refused");
    rig.refuse.clear();
    const int attaches = rig.attaches;
    rig.dev.control(MessageType::TciReady);
    spin(50);
    check(rig.attaches == attaches && rig.relay.link() == Link::None,
          "a TCI_READY with no HELLO outstanding opens nothing");
}

void testStopAndUnplugDetach()
{
    {
        Rig rig;
        check(rig.tciUp(), "fixture: TCI link up");
        rig.relay.stop();
        check(waitUntil([&] { return rig.clientDeleted; }), "Stop detaches the TCI client");
    }
    {
        Rig rig;
        check(rig.tciUp(), "fixture: TCI link up");
        rig.port->failNow(QStringLiteral("device removed"));
        check(waitUntil([&] { return rig.clientDeleted; }), "unplugging detaches the TCI client");
    }
    {
        Rig rig;
        check(rig.tciUp(), "fixture: TCI link up");
        rig.client->serverCloses();
        check(waitUntil([&] { return rig.clientDeleted && rig.dev.count(MessageType::Closed) == 1; }),
              "the server ending the session sends CLOSED");
        check(rig.tciUp(), "and the device can ask again");
    }
}

void testRadioChangeLeavesTci()
{
    Rig rig;
    check(rig.tciUp(), "fixture: TCI link up");
    rig.relay.setRadio(QHostAddress(QStringLiteral("192.0.2.11")), 4992, {});
    spin(30);
    check(rig.relay.link() == Link::Tci && !rig.clientDeleted,
          "a new radio for Flex links leaves a TCI link alone");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testFraming();
    testTciLinkBothWays();
    testRefusedWithoutTciServer();
    testFlexRefusedWithoutFlexRadio();
    testHelloFromTciDevice();
    testHelloFromPlainDevice();
    testTciReadyWithoutBit();
    testLateTciReadyIgnored();
    testDatagramOnTciLink();
    testPartialLimit();
    testQueueLimit();
    testSilenceEndsSession();
    testStallEndsSession();
    testSlowDeviceIsNotStalled();
    testTciReadyWithoutHelloIgnored();
    testStopAndUnplugDetach();
    testRadioChangeLeavesTci();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("ctr2_usb_tci_test: all checks passed\n");
    return 0;
}
