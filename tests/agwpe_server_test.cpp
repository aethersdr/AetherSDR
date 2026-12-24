// AGWPE server tests. A QTcpSocket plays Pat (the request sequence follows
// wl2k-go transport/ax25/agwpe, which Pat uses), and a bare Ax25Connection
// plays the Winlink gateway, cross-wired to the server over a simulated air
// channel. Air frames are delivered queued, like the real RX path.

#include "core/tnc/AgwpeAutoSetup.h"
#include "core/tnc/AgwpeFraming.h"
#include "core/tnc/AgwpeServer.h"
#include "core/tnc/AgwpeTxSlice.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25Connection.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtEndian>

#include <cstdio>
#include <functional>
#include <utility>

using namespace AetherSDR;
using AetherSDR::ax25::Address;
using AetherSDR::ax25::Frame;

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);\
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

namespace {

constexpr quint16 kPort = 18000;
const char* kMyCall = "N0PAT";
const char* kGateway = "N0GW-10";

Address call(const char* text)
{
    auto a = Address::parse(QString::fromLatin1(text));
    return a ? *a : Address{};
}

bool waitFor(const std::function<bool()>& done, int timeoutMs = 10000)
{
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > timeoutMs)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

// The host program side, speaking AGWPE like Pat.
struct FakePat {
    QTcpSocket socket;
    agwpe::Decoder decoder;
    QVector<agwpe::Frame> rx;

    bool open()
    {
        QObject::connect(&socket, &QTcpSocket::readyRead, [this] {
            rx += decoder.feed(socket.readAll());
        });
        socket.connectToHost(QHostAddress::LocalHost, kPort);
        return socket.waitForConnected(3000);
    }
    void send(const agwpe::Frame& f)
    {
        socket.write(agwpe::encode(f));
        socket.flush();
    }
    // Wait for the next frame of `kind`, consuming everything before it.
    std::optional<agwpe::Frame> next(char kind, int timeoutMs = 10000)
    {
        std::optional<agwpe::Frame> found;
        waitFor([&] {
            for (int i = 0; i < rx.size(); ++i) {
                if (rx[i].kind == kind) {
                    found = rx[i];
                    rx.remove(0, i + 1);
                    return true;
                }
            }
            return false;
        }, timeoutMs);
        return found;
    }
    quint32 outstanding()
    {
        send({0, 'Y', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), {}});
        const auto y = next('Y');
        return (y && y->data.size() == 4) ? qFromLittleEndian<quint32>(y->data.constData())
                                          : 0xFFFFFFFFu;
    }
};

// Server + gateway wired over a queued air channel.
struct Rig {
    AgwpeServer server;
    Ax25Connection gateway;
    QByteArray gatewayRx;
    bool gatewayConnected{false};
    bool gatewayDisconnected{false};
    // While set, the server's frames wait here instead of reaching the gateway:
    // real airtime, which a test can't rely on the event loop to provide.
    bool holdAir{false};
    QVector<QByteArray> heldAir;

    void deliverToGateway(const QByteArray& raw)
    {
        QTimer::singleShot(0, [this, raw] {
            if (auto f = Frame::decode(raw))
                gateway.onFrameReceived(*f);
        });
    }
    void releaseAir()
    {
        holdAir = false;
        for (const QByteArray& raw : std::as_const(heldAir))
            deliverToGateway(raw);
        heldAir.clear();
    }

    Rig()
    {
        gateway.setLocalAddress(call(kGateway));
        QObject::connect(&server, &AgwpeServer::transmitFrame, [this](const QByteArray& raw) {
            if (holdAir)
                heldAir.append(raw);
            else
                deliverToGateway(raw);
        });
        QObject::connect(&gateway, &Ax25Connection::sendFrame, [this](const QByteArray& raw) {
            QTimer::singleShot(0, [this, raw] {
                // Mirror the dialog: only claimed frames reach the server.
                if (auto f = Frame::decode(raw); f && server.claimsFrame(*f))
                    server.onAirFrame(raw);
            });
        });
        QObject::connect(&gateway, &Ax25Connection::dataReceived,
                         [this](const QByteArray& d) { gatewayRx += d; });
        QObject::connect(&gateway, &Ax25Connection::connected,
                         [this](const Address&) { gatewayConnected = true; });
        QObject::connect(&gateway, &Ax25Connection::disconnected,
                         [this](const Address&, bool) { gatewayDisconnected = true; });
    }
};

// Pat's TNC open + port registration: 'R', then 'g', then 'X'.
bool handshake(FakePat& pat)
{
    pat.send({0, 'R', 0, {}, {}, {}});
    const auto r = pat.next('R');
    CHECK(r && r->data.size() == 8, "version reply carries 8 data bytes");
    pat.send({0, 'g', 0, {}, {}, {}});
    const auto g = pat.next('g');
    CHECK(g && g->data.size() >= 7 && g->data.at(6) == 1, "capabilities report MAXFRAME 1");
    pat.send({0, 'X', 0, QString::fromLatin1(kMyCall), {}, {}});
    const auto x = pat.next('X');
    CHECK(x && x->data == QByteArray(1, '\x01'), "callsign registration succeeds");
    return r && g && x;
}

bool dial(FakePat& pat)
{
    pat.send({0, 'C', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), {}});
    const auto c = pat.next('C');
    CHECK(c.has_value(), "connect is answered with 'C'");
    CHECK(c && c->data.startsWith("*** CONNECTED With "),
          "outbound connect text matches what Pat checks for");
    CHECK(c && c->from == QLatin1String(kGateway), "'C' carries the peer in CallFrom");
    return c.has_value();
}

} // namespace

static void testFramingRoundTrip()
{
    agwpe::Frame f{2, 'D', 0xF0, QStringLiteral("N0PAT"), QStringLiteral("N0GW-10"),
                   QByteArrayLiteral("hello")};
    const QByteArray wire = agwpe::encode(f);
    CHECK(wire.size() == agwpe::kHeaderBytes + 5, "header is 36 bytes");
    agwpe::Decoder d;
    // Split mid-header and mid-data: the decoder must reassemble.
    QVector<agwpe::Frame> out = d.feed(wire.left(10));
    out += d.feed(wire.mid(10, 30));
    out += d.feed(wire.mid(40));
    CHECK(out.size() == 1, "one frame reassembled from three chunks");
    CHECK(!out.isEmpty() && out[0].port == 2 && out[0].kind == 'D' && out[0].pid == 0xF0
              && out[0].from == QLatin1String("N0PAT") && out[0].to == QLatin1String("N0GW-10")
              && out[0].data == "hello",
          "all header fields and data survive the round trip");

    QByteArray huge(agwpe::kHeaderBytes, '\0');
    qToLittleEndian<quint32>(agwpe::kMaxDataBytes + 1, huge.data() + 28);
    agwpe::Decoder bad;
    CHECK(bad.feed(huge).isEmpty() && bad.failed(), "oversized data length latches failure");
}

static void testOutboundSessionWithData()
{
    Rig rig;
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat) || !dial(pat))
        return;
    CHECK(rig.gatewayConnected, "gateway sees the link up");

    // Gateway -> Pat: the welcome arrives as 'D', peer in CallFrom.
    rig.gateway.sendData(QByteArrayLiteral("[WL2K-5.0-B2FWIHJM$]\r"));
    const auto d = pat.next('D');
    CHECK(d && d->data == "[WL2K-5.0-B2FWIHJM$]\r", "gateway data reaches the host");
    CHECK(d && d->from == QLatin1String(kGateway) && d->to == QLatin1String(kMyCall),
          "'D' addressed peer -> mycall");

    // Pat -> gateway, the way Pat writes: data, then poll 'Y' until > 0. The
    // air is held while Pat polls: on Linux the event loop can otherwise
    // deliver every frame and its ack before the server reads the 'Y'.
    QByteArray block(600, 'x');
    rig.holdAir = true;
    pat.send({0, 'D', 0xF0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), block});
    CHECK(pat.outstanding() > 0, "outstanding is non-zero right after a write");
    rig.releaseAir();
    CHECK(waitFor([&] { return rig.gatewayRx.size() == block.size(); }),
          "all 600 bytes reach the gateway");
    CHECK(waitFor([&] { return pat.outstanding() == 0; }), "outstanding drains to zero");

    // Pat's Close(): 'd' and wait for 'd'.
    pat.send({0, 'd', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), {}});
    CHECK(pat.next('d').has_value(), "host disconnect is acknowledged with 'd'");
    CHECK(waitFor([&] { return rig.gatewayDisconnected; }), "gateway sees the link go down");
    CHECK(!rig.server.sessionActive(), "server is idle again");
}

// Pat flushes for at most a minute, then disconnects anyway. A 'd' that
// arrives with data still queued must not throw that data away.
static void testDisconnectDrainsQueuedData()
{
    Rig rig;
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat) || !dial(pat))
        return;
    QByteArray block(1000, 'y');
    pat.send({0, 'D', 0xF0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), block});
    pat.send({0, 'd', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), {}});
    CHECK(pat.next('d').has_value(), "disconnect completes");
    CHECK(rig.gatewayRx.size() == block.size(), "every queued byte was delivered before DISC");
}

static void testConnectViaAndBusy()
{
    Rig rig;
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;

    // A malformed 'v' (zero digipeaters) is refused at once with 'd'.
    pat.send({0, 'v', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway),
              QByteArray(1, '\0')});
    CHECK(pat.next('d').has_value(), "bad digipeater list is refused with 'd'");

    if (!dial(pat))
        return;
    // A second connect while busy is refused, and the first session survives.
    pat.send({0, 'C', 0, QString::fromLatin1(kMyCall), QStringLiteral("N0XYZ"), {}});
    const auto d = pat.next('d');
    CHECK(d && d->from == QLatin1String("N0XYZ"), "busy refusal names the second peer");
    CHECK(rig.server.sessionActive() && rig.gatewayConnected, "first session is untouched");
}

// Pat's listen mode: a station dials the registered callsign.
static void testInboundConnect()
{
    Rig rig;
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;
    rig.gateway.connectTo(call(kMyCall));
    const auto c = pat.next('C');
    CHECK(c && c->data.startsWith("*** CONNECTED To "),
          "inbound connect text matches what Pat's listener checks for");
    CHECK(c && c->to == QLatin1String(kMyCall), "inbound 'C' is addressed to the registered call");
}

// Not armed: a dial is refused at once, with the reason in the text Pat shows.
static void testDisarmedRefusesConnect()
{
    Rig rig;
    rig.server.setTransmitAllowed(false);
    int keyed = 0;
    QObject::connect(&rig.server, &AgwpeServer::transmitFrame, [&](const QByteArray&) { ++keyed; });
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;
    pat.send({0, 'C', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), {}});
    const auto d = pat.next('d');
    CHECK(d && d->data.contains("Allow transmit"), "refusal names the setting that is off");
    pat.send({0, 'M', 0, QString::fromLatin1(kMyCall), QStringLiteral("IDENT"), "beacon"});
    pat.outstanding(); // round trip, so the 'M' has been handled
    CHECK(keyed == 0, "nothing is keyed while disarmed, beacon included");
    // An inbound call is not answered either.
    const Frame sabm = Frame::makeU(call(kMyCall), call(kGateway), ax25::FrameType::SABM,
                                    true, true);
    CHECK(!rig.server.claimsFrame(sabm), "disarmed: inbound connects are left alone");
}

// Disarming mid-session drops the link at once and never keys a DISC.
static void testDisarmDropsSessionSilently()
{
    Rig rig;
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat) || !dial(pat))
        return;
    int keyed = 0;
    QObject::connect(&rig.server, &AgwpeServer::transmitFrame, [&](const QByteArray&) { ++keyed; });
    rig.server.setTransmitAllowed(false);
    CHECK(!rig.server.sessionActive(), "session is gone immediately");
    CHECK(pat.next('d').has_value(), "the host is told the link is down");
    CHECK(keyed == 0, "no DISC (or anything else) was keyed after the disarm");
}

// The radio-side gate (the attached slice must already be the TX slice) holds
// on every path that keys: dial, beacon, answering an inbound call, and a live
// session, which is dropped without keying when the gate closes.
static void testTransmitGate()
{
    Rig rig;
    QString block = QStringLiteral("slice B (7.160 MHz) is not the TX slice");
    rig.server.setTransmitGate([&block] { return block; });
    int keyed = 0;
    QObject::connect(&rig.server, &AgwpeServer::transmitFrame, [&](const QByteArray&) { ++keyed; });
    int connectRequests = 0;
    QObject::connect(&rig.server, &AgwpeServer::connectRequested,
                     [&](const QString&) { ++connectRequests; });
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;

    pat.send({0, 'C', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), {}});
    const auto d = pat.next('d');
    CHECK(d && d->data.contains("slice B (7.160 MHz) is not the TX slice"),
          "a gated connect is refused with the slice and frequency");
    CHECK(connectRequests == 0, "a refused connect never reaches auto setup");
    pat.send({0, 'M', 0, QString::fromLatin1(kMyCall), QStringLiteral("IDENT"), "beacon"});
    pat.outstanding();
    const Frame sabm = Frame::makeU(call(kMyCall), call(kGateway), ax25::FrameType::SABM,
                                    true, true);
    CHECK(!rig.server.claimsFrame(sabm), "gated: inbound connects are left alone");
    CHECK(keyed == 0, "nothing is keyed while the gate is closed, beacon included");

    block.clear();
    if (!dial(pat))
        return;
    CHECK(connectRequests == 1, "an allowed connect reaches auto setup");
    const int keyedBefore = keyed;
    int dropped = 0;
    QObject::connect(&rig.server, &AgwpeServer::sessionDropped, [&] { ++dropped; });
    block = QStringLiteral("slice A (14.100 MHz) is not the TX slice");
    pat.send({0, 'D', 0xF0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway),
              "data after the TX slice moved"});
    const auto gone = pat.next('d');
    CHECK(gone && gone->data.contains("not the TX slice"),
          "a live session is dropped with the reason when the gate closes");
    CHECK(waitFor([&] { return !rig.server.sessionActive(); }), "the session is gone");
    CHECK(keyed == keyedBefore, "nothing was keyed after the gate closed, not even a DISC");
    CHECK(dropped == 1, "the gate drop is signalled, so queued frames lose their authority");
}

static void testTxSliceRule()
{
    AgwpeTxSlice slice;
    CHECK(agwpe::txSliceBlockReason(slice).contains("no slice is attached"),
          "no attached slice blocks transmit");
    slice.attached = true;
    slice.letter = QStringLiteral("B");
    slice.frequencyMhz = 7.16;
    CHECK(agwpe::txSliceBlockReason(slice) == "slice B (7.160 MHz) is not the TX slice",
          "an attached slice that is not the TX slice blocks transmit, naming it");
    CHECK(agwpe::txStatus(true, slice)
              == "transmit allowed, but slice B (7.160 MHz) is not the TX slice",
          "status says why an allowed host still cannot key");
    slice.isTxSlice = true;
    CHECK(agwpe::txSliceBlockReason(slice).isEmpty(), "the TX slice may key");
    CHECK(agwpe::txStatus(true, slice) == "transmit allowed on slice B, 7.160 MHz",
          "status names the slice and frequency that will key");
    CHECK(agwpe::txStatus(false, slice) == "transmit NOT allowed",
          "status when Allow transmit is off");
}

// Frames for another station are never claimed, and nothing is claimed with
// no host client.
static void testClaims()
{
    AgwpeServer server;
    const Frame sabm = Frame::makeU(call(kMyCall), call(kGateway), ax25::FrameType::SABM,
                                    true, true);
    CHECK(!server.claimsFrame(sabm), "nothing is claimed without a client");
    CHECK(server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;
    CHECK(server.claimsFrame(sabm), "idle: a SABM to the registered call is claimed");
    const Frame other = Frame::makeU(call("N0ELSE"), call(kGateway), ax25::FrameType::SABM,
                                     true, true);
    CHECK(!server.claimsFrame(other), "idle: a SABM to another call is not claimed");
    const Frame iframe = Frame::makeI(call(kMyCall), call(kGateway), 0, 0, false, "x");
    CHECK(!server.claimsFrame(iframe), "idle: a stray I-frame is not claimed");
}

// Band -> baud/mode. The friend's three failures: 300 baud left on for VHF,
// plain FM (transmits mic audio), and a repeater offset.
static void testAutoSetup()
{
    const QStringList flex{"USB", "LSB", "CW", "AM", "FM", "DFM", "DIGU", "DIGL"};
    auto vhf = agwpe::recommendedSetup(144.990, flex);
    CHECK(vhf.profile == Ax25ModemProfile::Vhf1200 && vhf.mode == "DFM" && vhf.simplex,
          "2 m: 1200 baud, DFM, simplex");
    auto ten = agwpe::recommendedSetup(29.250, flex);
    CHECK(ten.profile == Ax25ModemProfile::Vhf1200 && ten.mode == "DFM",
          "10 m FM sub-band is 1200 baud FM");
    auto hf = agwpe::recommendedSetup(14.105, flex);
    CHECK(hf.profile == Ax25ModemProfile::Hf300 && hf.mode == "DIGU" && !hf.simplex,
          "20 m: 300 baud, DIGU, offset untouched");
    auto edge = agwpe::recommendedSetup(28.999, flex);
    CHECK(edge.profile == Ax25ModemProfile::Hf300, "below 29 MHz is HF packet");
    auto noData = agwpe::recommendedSetup(145.010, {"USB", "LSB", "FM"});
    CHECK(noData.mode == "FM", "falls back to FM when the radio has no DFM");
    auto unknown = agwpe::recommendedSetup(145.010, {});
    CHECK(unknown.mode == "DFM", "an unreported mode list still gets DFM");
}

// ---- RFC #7715 ruling: conditions 1, 2, 4 and a vanished client --------------

namespace {

AgwpeTxSlice txSlice20m()
{
    AgwpeTxSlice s;
    s.attached = true;
    s.isTxSlice = true;
    s.letter = QStringLiteral("A");
    s.frequencyMhz = 14.105;
    s.mode = QStringLiteral("USB");
    s.baud = 300;
    return s;
}

} // namespace

static void testChannelChangeRule()
{
    const AgwpeTxSlice a = txSlice20m();
    AgwpeTxSlice b = a;
    CHECK(agwpe::channelChangeReason(a, b).isEmpty(), "an unchanged channel is not a change");
    b.frequencyMhz = 14.105 + 0.4e-6;
    CHECK(agwpe::channelChangeReason(a, b).isEmpty(), "under half a hertz is the same frequency");
    b.frequencyMhz = 14.106;
    CHECK(agwpe::channelChangeReason(a, b)
              == "slice A retuned from 14.105000 to 14.106000 MHz",
          "a retune names the slice and both frequencies");
    b = a;
    b.mode = QStringLiteral("CW");
    CHECK(agwpe::channelChangeReason(a, b) == "slice A changed mode from USB to CW",
          "a mode change names both modes");
    b = a;
    b.mode = QStringLiteral("usb");
    CHECK(agwpe::channelChangeReason(a, b).isEmpty(), "mode case does not matter");
    b = a;
    b.xitHz = 250;
    CHECK(agwpe::channelChangeReason(a, b) == "slice A changed XIT from 0 to 250 Hz",
          "turning XIT on moves the transmit frequency, so it is a change");
    b = a;
    b.baud = 1200;
    CHECK(agwpe::channelChangeReason(a, b) == "AetherModem changed from 300 to 1200 baud",
          "a baud change is a change");
    b = a;
    b.letter = QStringLiteral("B");
    CHECK(agwpe::channelChangeReason(a, b) == "the slice attached to AetherModem changed",
          "another slice is a change");
    b = a;
    b.attached = false;
    CHECK(!agwpe::channelChangeReason(a, b).isEmpty(), "a detached slice is a change");
}

// Condition 1: the port's own setup before the first SABM does not count; a
// retune or mode change after it drops the link at once, without keying, and
// tells the host why.
static void testRetuneDropsSessionWithoutKeying()
{
    for (int variant = 0; variant < 2; ++variant) {
        Rig rig;
        AgwpeTxSlice channel = txSlice20m();
        rig.server.setChannelProvider([&channel] { return channel; });
        // Auto setup runs from connectRequested, before the first SABM.
        QObject::connect(&rig.server, &AgwpeServer::connectRequested, [&](const QString&) {
            channel.mode = QStringLiteral("DIGU");
            channel.baud = 300;
            rig.server.channelChanged();
        });
        CHECK(rig.server.start(kPort), "server listens");
        FakePat pat;
        CHECK(pat.open(), "client connects");
        if (!handshake(pat) || !dial(pat))
            return;
        CHECK(rig.server.sessionActive(), "the port's own setup before the SABM keeps the session");
        int keyed = 0;
        QObject::connect(&rig.server, &AgwpeServer::transmitFrame,
                         [&](const QByteArray&) { ++keyed; });
        int dropped = 0;
        QObject::connect(&rig.server, &AgwpeServer::sessionDropped, [&] { ++dropped; });
        // An echo of the same frequency is not a retune.
        rig.server.channelChanged();
        CHECK(rig.server.sessionActive(), "a repeated report of the same channel changes nothing");
        if (variant == 0) {
            channel.frequencyMhz = 14.110;
            rig.server.channelChanged();
            CHECK(!rig.server.sessionActive(), "a retune drops the session at once");
            const auto d = pat.next('d');
            CHECK(d && d->data.contains("slice A retuned from 14.105000 to 14.110000 MHz"),
                  "the host is told the slice was retuned, and to what");
        } else {
            channel.mode = QStringLiteral("USB");
            rig.server.channelChanged();
            CHECK(!rig.server.sessionActive(), "a mode change drops the session at once");
            const auto d = pat.next('d');
            CHECK(d && d->data.contains("slice A changed mode from DIGU to USB"),
                  "the host is told the mode changed");
        }
        CHECK(dropped == 1, "the drop is signalled, so queued frames lose their authority");
        pat.send({0, 'D', 0xF0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway),
                  "data after the retune"});
        pat.outstanding();
        CHECK(keyed == 0, "nothing was keyed after the change, not even a DISC");
    }
}

// Condition 1, belt and braces: a change nobody reported is caught before the
// next link frame is keyed.
static void testUnreportedRetuneCaughtBeforeKeying()
{
    Rig rig;
    AgwpeTxSlice channel = txSlice20m();
    rig.server.setChannelProvider([&channel] { return channel; });
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat) || !dial(pat))
        return;
    int keyed = 0;
    QObject::connect(&rig.server, &AgwpeServer::transmitFrame, [&](const QByteArray&) { ++keyed; });
    channel.frequencyMhz = 14.095; // no channelChanged()
    pat.send({0, 'D', 0xF0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway),
              "data after a silent retune"});
    const auto d = pat.next('d');
    CHECK(d && d->data.contains("retuned"), "the next frame finds the retune and drops the link");
    CHECK(waitFor([&] { return !rig.server.sessionActive(); }), "the session is gone");
    CHECK(keyed == 0, "the data frame was not keyed on the new frequency");
}

// Condition 2: a dial while the Terminal or Mailbox has a session is refused
// before any setup, and an inbound call is left to them.
static void testOtherSessionRefusesConnect()
{
    Rig rig;
    QString busy = QStringLiteral("the Terminal has a session");
    rig.server.setOtherSessionCheck([&busy] { return busy; });
    int connectRequests = 0;
    QObject::connect(&rig.server, &AgwpeServer::connectRequested,
                     [&](const QString&) { ++connectRequests; });
    int keyed = 0;
    QObject::connect(&rig.server, &AgwpeServer::transmitFrame, [&](const QByteArray&) { ++keyed; });
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;
    pat.send({0, 'C', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), {}});
    const auto d = pat.next('d');
    CHECK(d && d->data.contains("busy: the Terminal has a session"),
          "the dial is refused naming the other session");
    CHECK(connectRequests == 0, "a refused dial never reaches auto setup");
    CHECK(keyed == 0, "nothing was keyed");
    CHECK(rig.server.statusSummary().contains("busy: the Terminal has a session"),
          "the status line says why");
    const Frame sabm = Frame::makeU(call(kMyCall), call(kGateway), ax25::FrameType::SABM,
                                    true, true);
    CHECK(!rig.server.claimsFrame(sabm), "an inbound call is left to the other session");
    busy.clear();
    CHECK(rig.server.claimsFrame(sabm), "with no other session the inbound call is ours again");
    CHECK(dial(pat), "the dial works once the other session ends");
}

// Condition 4: one responder per callsign. A registered call another responder
// answers is not answered for the host, the status line says so, and the host
// can still dial out under it, with the session's frames routed to it alone.
static void testOneResponderPerCallsign()
{
    Rig rig;
    rig.server.setInboundOwner([](const Address& c) {
        return c == call(kMyCall) ? QStringLiteral("the Mailbox") : QString();
    });
    QStringList log;
    QObject::connect(&rig.server, &AgwpeServer::activity,
                     [&](const QString& line) { log << line; });
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;
    CHECK(log.join('\n').contains("inbound connects to N0PAT are answered by the Mailbox"),
          "registering a taken callsign says who answers it");
    CHECK(rig.server.statusSummary().contains("inbound to N0PAT answered by the Mailbox"),
          "the status line says who answers the callsign");
    const Frame sabm = Frame::makeU(call(kMyCall), call(kGateway), ax25::FrameType::SABM,
                                    true, true);
    CHECK(!rig.server.claimsFrame(sabm), "an inbound call to a taken callsign is not ours");
    if (!dial(pat))
        return;
    const Frame rr = Frame::makeS(call(kMyCall), call(kGateway), ax25::FrameType::RR, 0,
                                  false, false);
    CHECK(rig.server.claimsFrame(rr), "the outbound session's frames are still routed to it");
}

// A client that vanishes mid-session: the link is reset silently (no DISC is
// keyed once the client is gone) and the next client is never told "busy".
static void testVanishedClientResetsSilently()
{
    Rig rig;
    CHECK(rig.server.start(kPort), "server listens");
    {
        FakePat pat;
        CHECK(pat.open(), "client connects");
        if (!handshake(pat) || !dial(pat))
            return;
        int keyed = 0;
        // Scoped to this block: the next client's dial below keys frames
        // after `keyed` is gone, so the connection must go with it.
        QObject scope;
        QObject::connect(&rig.server, &AgwpeServer::transmitFrame, &scope,
                         [&](const QByteArray&) { ++keyed; });
        pat.socket.abort();
        CHECK(waitFor([&] { return !rig.server.hasClient(); }), "the server notices the client left");
        CHECK(!rig.server.sessionActive(), "the session is reset at once");
        waitFor([] { return false; }, 300); // let any queued frame surface
        CHECK(keyed == 0, "no DISC (or anything else) is keyed after the client left");
    }
    FakePat next;
    CHECK(next.open(), "a new client connects");
    if (!handshake(next))
        return;
    next.send({0, 'C', 0, QString::fromLatin1(kMyCall), QString::fromLatin1("N0GW-11"), {}});
    CHECK(waitFor([&] { return rig.server.sessionActive(); }, 3000),
          "the new client's dial is accepted at once");
    const auto reply = next.next('d', 300);
    CHECK(!(reply && reply->data.contains("busy")), "the new client is not told busy");
}

// ---- review round 2 (ON8ST, Nigel G0JKN, triage) ---------------------------

// The TX slice moving away drops a live session at once, not only before the
// next frame: the modem's TX path would otherwise take TX back to this slice.
static void testTxSliceLossDropsSessionAtOnce()
{
    Rig rig;
    AgwpeTxSlice channel = txSlice20m();
    rig.server.setChannelProvider([&channel] { return channel; });
    rig.server.setTransmitGate([&channel] { return agwpe::txSliceBlockReason(channel); });
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat) || !dial(pat))
        return;
    int keyed = 0;
    QObject::connect(&rig.server, &AgwpeServer::transmitFrame, [&](const QByteArray&) { ++keyed; });
    int dropped = 0;
    QObject::connect(&rig.server, &AgwpeServer::sessionDropped, [&] { ++dropped; });
    channel.isTxSlice = false; // the operator makes another slice the TX slice
    rig.server.channelChanged();
    CHECK(!rig.server.sessionActive(), "losing the TX slice drops the session at once");
    CHECK(dropped == 1, "the drop is signalled, so queued frames lose their authority");
    const auto d = pat.next('d');
    CHECK(d && d->data.contains("is not the TX slice"), "the host is told why");
    CHECK(keyed == 0, "nothing was keyed");
}

// A beacon is limited to kMaxUiBytes: the decoder alone would let one frame
// hold the transmitter for minutes.
static void testUiFrameSizeLimit()
{
    Rig rig;
    int keyed = 0;
    QObject::connect(&rig.server, &AgwpeServer::transmitFrame, [&](const QByteArray&) { ++keyed; });
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;
    pat.send({0, 'M', 0xF0, QString::fromLatin1(kMyCall), QStringLiteral("IDENT"),
              QByteArray(AgwpeServer::kMaxUiBytes + 1, 'x')});
    pat.outstanding(); // round trip: the 'M' has been handled
    CHECK(keyed == 0, "a UI frame over the limit is not keyed");
    pat.send({0, 'M', 0xF0, QString::fromLatin1(kMyCall), QStringLiteral("IDENT"),
              QByteArray(AgwpeServer::kMaxUiBytes, 'x')});
    pat.outstanding();
    CHECK(keyed == 1, "a UI frame at the limit is keyed");
}

// Data from the peer reaches the host in 'D' frames of at most
// kMaxHostDataBytes, whatever size of I-frame the peer sends.
static void testHostDataIsSplit()
{
    Rig rig;
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat) || !dial(pat))
        return;
    QByteArray big(400, 'y');
    big[0] = 'a';
    big[399] = 'z';
    // A peer that ignores paclen: one 400-byte I-frame, NS 0.
    rig.server.onAirFrame(Frame::makeI(call(kMyCall), call(kGateway), 0, 0, false, big).encode());
    const auto d1 = pat.next('D');
    const auto d2 = pat.next('D');
    CHECK(d1 && d1->data.size() == AgwpeServer::kMaxHostDataBytes, "first 'D' frame is at the limit");
    CHECK(d2 && d2->data.size() == 400 - AgwpeServer::kMaxHostDataBytes, "second 'D' frame has the rest");
    CHECK(d1 && d2 && d1->data + d2->data == big, "the data arrives whole and in order");
}

// With TX pacing, T1 waits for the frame to have gone out: no retry piles up
// behind a SABM still waiting for a clear channel. Once the owner reports it
// sent, T1 runs and the retry follows.
static void testTxPacingHoldsRetriesWhileQueued()
{
    Rig rig;
    rig.server.setExternalTxPacing([] { return false; });
    rig.holdAir = true; // nothing reaches the gateway: no answer
    QVector<QByteArray> sabms;
    QObject::connect(&rig.server, &AgwpeServer::transmitFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw); f && f->type == ax25::FrameType::SABM)
            sabms.append(raw);
    });
    CHECK(rig.server.start(kPort), "server listens");
    FakePat pat;
    CHECK(pat.open(), "client connects");
    if (!handshake(pat))
        return;
    pat.send({0, 'C', 0, QString::fromLatin1(kMyCall), QString::fromLatin1(kGateway), {}});
    CHECK(waitFor([&] { return sabms.size() == 1; }, 3000), "the SABM is handed out");
    const int t1 = rig.server.link()->effectiveT1Ms();
    waitFor([] { return false; }, t1 + 1500);
    CHECK(sabms.size() == 1, "no retry while the first SABM has not gone out");
    if (sabms.isEmpty())
        return;
    rig.server.notifyTxStarted(sabms.first());
    rig.server.notifyTxCompleted(sabms.first());
    CHECK(waitFor([&] { return sabms.size() == 2; }, t1 + 2000),
          "once it has gone out, T1 runs and the retry follows");
}

// The tests open a loopback TCP listener. Where that is impossible (a sandbox
// without networking) the whole test is skipped, not failed.
static bool canBindLoopback()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, kPort))
        return false;
    probe.close();
    return true;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (!canBindLoopback()) {
        std::printf("agwpe_server_test: skipped, cannot listen on 127.0.0.1:%u\n",
                    static_cast<unsigned>(kPort));
        return 77; // SKIP_RETURN_CODE in tests.cmake
    }
    testFramingRoundTrip();
    testAutoSetup();
    testOutboundSessionWithData();
    testDisconnectDrainsQueuedData();
    testConnectViaAndBusy();
    testInboundConnect();
    testClaims();
    testDisarmedRefusesConnect();
    testDisarmDropsSessionSilently();
    testTxSliceRule();
    testTransmitGate();
    testChannelChangeRule();
    testRetuneDropsSessionWithoutKeying();
    testUnreportedRetuneCaughtBeforeKeying();
    testOtherSessionRefusesConnect();
    testOneResponderPerCallsign();
    testVanishedClientResetsSilently();
    testTxSliceLossDropsSessionAtOnce();
    testUiFrameSizeLimit();
    testHostDataIsSplit();
    testTxPacingHoldsRetriesWhileQueued();
    if (g_failures == 0)
        std::printf("agwpe_server_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
