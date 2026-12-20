// Integration tests for the TNC terminal (connected-mode AX.25 *client*). These
// drive a TncTerminal against a bare Ax25Connection acting as the answering BBS,
// cross-wiring their frames over a simulated half-duplex air channel. Everything
// runs synchronously (nested signal emission) — no DSP, radio, or event loop —
// exactly mirroring how pms_mailbox_test exercises the answering side.

#include "core/tnc/AnsiTerminalBuffer.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25Connection.h"
#include "core/tnc/HeardList.h"
#include "core/tnc/TncTerminal.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>

using namespace AetherSDR;
using AetherSDR::ax25::Address;
using AetherSDR::ax25::Frame;
using AetherSDR::ax25::FrameType;

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);\
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

namespace {
Address call(const char* text)
{
    auto a = Address::parse(QString::fromLatin1(text));
    return a ? *a : Address{};
}
} // namespace

// Full happy-path session: connect, exchange data both ways, escape to command
// mode without dropping the link, then BYE to disconnect.
static void testConnectConverseDisconnect()
{
    TncTerminal client;
    client.setMyCall(QStringLiteral("N0AAA"));

    Ax25Connection bbs; // the answering side (a BBS)
    bbs.setLocalAddress(call("N0BBB-1"));

    // Simulated air: each side's outbound frames are the other's inbound frames.
    QObject::connect(&client, &TncTerminal::transmitFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            bbs.onFrameReceived(*f);
    });
    QObject::connect(&bbs, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        client.onAirFrame(raw);
    });

    QStringList out;
    QObject::connect(&client, &TncTerminal::output, [&](const QString& t) { out += t; });
    QByteArray bbsRx;
    QObject::connect(&bbs, &Ax25Connection::dataReceived,
                     [&](const QByteArray& d) { bbsRx += d; });
    bool bbsConnected = false;
    bool bbsDisconnected = false;
    QObject::connect(&bbs, &Ax25Connection::connected,
                     [&](const Address&) { bbsConnected = true; });
    QObject::connect(&bbs, &Ax25Connection::disconnected,
                     [&](const Address&, bool) { bbsDisconnected = true; });

    // --- CONNECT --------------------------------------------------------------
    client.submitLine(QStringLiteral("C N0BBB-1"));
    CHECK(bbsConnected, "BBS accepted the connect (SABM/UA handshake)");
    CHECK(client.isConnected(), "client reports connected");
    CHECK(client.mode() == TncTerminal::Mode::Converse, "client entered converse mode");
    CHECK(client.requiresTxAuthorization(QStringLiteral("LIST")),
          "a converse line requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("HELP")),
          "in converse mode even a command word goes to the peer and requires TX auth");
    CHECK(!client.requiresTxAuthorization(QStringLiteral("~")),
          "the escape character alone does not transmit");
    CHECK(out.join(QString()).contains(QLatin1String("CONNECTED")),
          "transcript shows CONNECTED");

    // --- RX from the BBS ------------------------------------------------------
    bbs.sendData(QByteArray("Welcome to N0BBB BBS\r"));
    const QString joined = out.join(QString());
    CHECK(joined.contains(QLatin1String("Welcome to N0BBB BBS")), "BBS text shown");
    CHECK(!joined.contains(QLatin1Char('\r')), "CR stripped from displayed text");

    // --- TX to the BBS (converse mode) ---------------------------------------
    client.submitLine(QStringLiteral("LIST"));
    CHECK(bbsRx == QByteArray("LIST\r"), "converse line sent CR-terminated to BBS");

    // --- escape returns to command mode WITHOUT disconnecting -----------------
    client.submitLine(QStringLiteral("~"));
    CHECK(client.mode() == TncTerminal::Mode::Command, "escape returned to command mode");
    CHECK(client.isConnected(), "link still up after escape");

    // --- BYE disconnects ------------------------------------------------------
    client.submitLine(QStringLiteral("BYE"));
    CHECK(bbsDisconnected, "BBS saw the DISC");
    CHECK(!client.isConnected(), "client link is down after BYE");
}

// A busy/unknown peer replies DM — the connect must fail cleanly and land back
// in command mode (no half-open link).
static void testConnectRefusedDm()
{
    TncTerminal client;
    client.setMyCall(QStringLiteral("N0AAA"));

    // Responder: answer any SABM with a DM (refuse).
    QObject::connect(&client, &TncTerminal::transmitFrame, [&](const QByteArray& raw) {
        auto f = Frame::decode(raw);
        if (f && f->type == FrameType::SABM) {
            Frame dm = Frame::makeU(f->src, f->dest, FrameType::DM,
                                    f->pollFinal, /*command=*/false);
            client.onAirFrame(dm.encode());
        }
    });

    QStringList out;
    QObject::connect(&client, &TncTerminal::output, [&](const QString& t) { out += t; });

    client.submitLine(QStringLiteral("C N0BBB"));
    CHECK(!client.isConnected(), "refused connect leaves us disconnected");
    CHECK(!client.isConnecting(), "no lingering connecting state");
    CHECK(client.mode() == TncTerminal::Mode::Command, "back in command mode after refusal");
    CHECK(out.join(QString()).contains(QLatin1String("FAILED")),
          "transcript reports the connect failure");
}

// Guard rails: command parsing without a link.
static void testCommandGuards()
{
    TncTerminal client;
    QStringList out;
    QObject::connect(&client, &TncTerminal::output, [&](const QString& t) { out += t; });

    // CONNECT before MYCALL is set must be rejected.
    client.setMyCall(QString());
    client.submitLine(QStringLiteral("CONNECT N0BBB"));
    CHECK(!client.isConnecting(), "CONNECT without MYCALL does not dial");
    CHECK(out.join(QString()).contains(QLatin1String("MYCALL")),
          "prompted to set MYCALL");

    // MYCALL command sets the address.
    out.clear();
    client.submitLine(QStringLiteral("MYCALL N0AAA-5"));
    CHECK(client.myCall() == QLatin1String("N0AAA-5"), "MYCALL command set the call");

    // Unknown command is reported, not silently ignored.
    out.clear();
    client.submitLine(QStringLiteral("FLOOB"));
    CHECK(out.join(QString()).contains(QLatin1String("unknown")),
          "unknown command reported");

    // BYE while idle is a no-op that says so.
    out.clear();
    client.submitLine(QStringLiteral("BYE"));
    CHECK(out.join(QString()).contains(QLatin1String("Not connected")),
          "BYE while idle reports not connected");
}

// CONNECT ... VIA must attach the digipeater path to the outbound SABM so the
// digi repeats us to the peer.
static void testConnectViaDigipeater()
{
    TncTerminal client;
    client.setMyCall(QStringLiteral("N0AAA"));

    QByteArray firstFrame;
    QObject::connect(&client, &TncTerminal::transmitFrame, [&](const QByteArray& raw) {
        if (firstFrame.isEmpty())
            firstFrame = raw;
    });

    client.submitLine(QStringLiteral("C KX9X-2 VIA WIDE1-1,RELAY"));
    auto f = Frame::decode(firstFrame);
    CHECK(f && f->type == FrameType::SABM, "outbound SABM emitted");
    CHECK(f && f->dest == call("KX9X-2"), "SABM addressed to the peer");
    CHECK(f && f->via.size() == 2, "two digipeaters in the path");
    CHECK(f && f->via.size() == 2 && f->via.at(0) == call("WIDE1-1")
              && f->via.at(1) == call("RELAY"), "digi path in order");
    CHECK(f && !f->via.isEmpty() && !f->via.at(0).hasBeenRepeated,
          "outbound digis not yet repeated (H=0)");
}

// MHEARD lists stations from the shared heard log, including the last UI beacon.
static void testMheard()
{
    HeardList heard;
    // A plain frame and a UI beacon from two stations.
    heard.record(Frame::makeI(call("N0AAA"), call("W1ABC"), 0, 0, false, QByteArray("hi")));
    heard.record(Frame::makeUI(call("BEACON"), call("K7XYZ-1"), {},
                               QByteArray("AetherMailbox online - connect for mail")));

    TncTerminal client;
    client.setHeardList(&heard);

    QStringList out;
    QObject::connect(&client, &TncTerminal::output, [&](const QString& t) { out += t; });

    client.submitLine(QStringLiteral("MHEARD"));
    const QString joined = out.join(QString());
    CHECK(joined.contains(QLatin1String("W1ABC")), "MHEARD lists a heard station");
    CHECK(joined.contains(QLatin1String("K7XYZ-1")), "MHEARD shows SSID");
    CHECK(joined.contains(QLatin1String("AetherMailbox online")),
          "MHEARD shows the last beacon text");
}

// Lost-UA recovery: we send SABM, the peer accepts but its UA is lost on the
// air, and the peer's prompt I-frame arrives while we still think we're
// connecting. We must adopt the link, deliver the data, and ack — not ignore it
// or reply DM. (Regression for the live 2026-06-03 W6RAY-3 session: connect went
// live but no data ever transferred.)
static void testLostUaAdoptionOnIFrame()
{
    Ax25Connection conn;
    conn.setLocalAddress(call("N0AAA"));

    QVector<QByteArray> tx;
    bool connected = false;
    QByteArray rx;
    QObject::connect(&conn, &Ax25Connection::sendFrame,
                     [&](const QByteArray& f) { tx.append(f); });
    QObject::connect(&conn, &Ax25Connection::connected,
                     [&](const Address&) { connected = true; });
    QObject::connect(&conn, &Ax25Connection::dataReceived,
                     [&](const QByteArray& d) { rx = d; });

    conn.connectTo(call("N0BBB"));
    CHECK(!connected, "not connected until the peer responds");

    // No UA arrives; the peer's prompt I-frame (NS=0) shows up instead.
    conn.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 0, 0, true,
                                      QByteArray("Welcome to N0BBB\r")));
    CHECK(connected, "adopted the link on the peer's I-frame (lost UA)");
    CHECK(conn.isConnected(), "state is Connected after adoption");
    CHECK(rx == QByteArray("Welcome to N0BBB\r"), "prompt data delivered, not DM'd");
    bool sawRR = false;
    bool sawDm = false;
    for (const QByteArray& f : tx) {
        auto d = Frame::decode(f);
        if (d && d->type == FrameType::RR && d->nr == 1)
            sawRR = true;
        if (d && d->type == FrameType::DM)
            sawDm = true;
    }
    CHECK(sawRR, "acked the adopted I-frame with RR NR=1");
    CHECK(!sawDm, "never sent DM in response to the prompt");
}

// Same recovery, but the peer's first post-connect frame is an RR poll (as seen
// live). We must adopt and answer the poll with an RR final, not keep SABMing.
static void testLostUaAdoptionOnRrPoll()
{
    Ax25Connection conn;
    conn.setLocalAddress(call("N0AAA"));

    QVector<QByteArray> tx;
    bool connected = false;
    QObject::connect(&conn, &Ax25Connection::sendFrame,
                     [&](const QByteArray& f) { tx.append(f); });
    QObject::connect(&conn, &Ax25Connection::connected,
                     [&](const Address&) { connected = true; });

    conn.connectTo(call("N0BBB"));
    tx.clear(); // drop the SABM; we care about the response to the poll

    // Peer polls us with RR command, P=1 (it already thinks we're connected).
    conn.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::RR,
                                      0, /*pf=*/true, /*cmd=*/true));
    CHECK(connected, "adopted the link on the peer's RR poll");
    bool sawRrFinal = false;
    bool sawSabm = false;
    for (const QByteArray& f : tx) {
        auto d = Frame::decode(f);
        if (d && d->type == FrameType::RR && d->pollFinal)
            sawRrFinal = true;
        if (d && d->type == FrameType::SABM)
            sawSabm = true;
    }
    CHECK(sawRrFinal, "answered the RR poll with an RR final");
    CHECK(!sawSabm, "did not retransmit SABM after adopting");
}

// Multi-frame reply (e.g. a long BBS help menu): the peer sends a window of
// I-frames in one burst. On a half-duplex link we must NOT key up to ack each
// unpolled frame mid-burst (that would deafen us to the rest of the window and
// stall the menu). We ack once — when the final, polled frame arrives.
// (Regression for the reported "first packet shows, then stalls".)
static void testMultiFrameDeferredAck()
{
    Ax25Connection conn;
    conn.setLocalAddress(call("N0AAA"));

    QVector<QByteArray> tx;
    QByteArray rx;
    QObject::connect(&conn, &Ax25Connection::sendFrame,
                     [&](const QByteArray& f) { tx.append(f); });
    QObject::connect(&conn, &Ax25Connection::dataReceived,
                     [&](const QByteArray& d) { rx += d; });

    // Establish the link (client connectTo + UA).
    conn.connectTo(call("N0BBB"));
    conn.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::UA,
                                      /*pf=*/true, /*cmd=*/false));
    tx.clear();

    auto countType = [&](FrameType t) {
        int n = 0;
        for (const QByteArray& f : tx) {
            auto d = Frame::decode(f);
            if (d && d->type == t)
                n++;
        }
        return n;
    };

    // Three-frame menu; only the last frame polls (P=1).
    conn.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 0, 0, /*pf=*/false,
                                      QByteArray("MENU line 1\r")));
    conn.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 1, 0, /*pf=*/false,
                                      QByteArray("MENU line 2\r")));
    CHECK(countType(FrameType::RR) == 0, "no ack keyed mid-burst (would deafen us)");

    conn.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 2, 0, /*pf=*/true,
                                      QByteArray("MENU line 3\r")));
    CHECK(rx == QByteArray("MENU line 1\rMENU line 2\rMENU line 3\r"),
          "all three menu frames delivered in order");
    CHECK(countType(FrameType::RR) == 1, "exactly one coalesced ack for the burst");

    bool finalAckOk = false;
    for (const QByteArray& f : tx) {
        auto d = Frame::decode(f);
        if (d && d->type == FrameType::RR && d->nr == 3 && d->pollFinal)
            finalAckOk = true;
    }
    CHECK(finalAckOk, "ack is RR NR=3 with F=1 (acks the whole window)");
}

// Root cause of the "stall while entering commands, far end keeps retrying, then
// disconnects us" report: when the peer REJ's an outbound I-frame, we must resend
// it from our store. The old code rewound V(S) and called pumpOutbound(), but the
// frame's payload was already consumed from the send buffer, so nothing was
// resent and the link silently desynced.
static void testRejTriggersResend()
{
    Ax25Connection conn;
    conn.setLocalAddress(call("N0AAA"));

    QVector<QByteArray> tx;
    QObject::connect(&conn, &Ax25Connection::sendFrame,
                     [&](const QByteArray& f) { tx.append(f); });

    conn.connectTo(call("N0BBB"));
    conn.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::UA,
                                      /*pf=*/true, /*cmd=*/false));
    tx.clear();

    auto countINs = [&](int ns) {
        int n = 0;
        for (const QByteArray& f : tx) {
            auto d = Frame::decode(f);
            if (d && d->type == FrameType::I && d->ns == ns)
                n++;
        }
        return n;
    };

    conn.sendData(QByteArray("HELP\r"));
    CHECK(countINs(0) == 1, "command goes out as I-frame N(S)=0");

    // Peer rejects, asking us to resend starting at N(S)=0.
    conn.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::REJ,
                                      /*nr=*/0, /*pf=*/true, /*cmd=*/true));
    CHECK(countINs(0) == 2, "REJ N(R)=0 retransmits the outstanding I-frame N(S)=0");
}

// On a half-duplex window=1 link, each outbound I-frame must poll (P=1) so the
// peer acks immediately instead of batching the ack and stalling us into a T1
// retransmit.
static void testOutboundFramePolls()
{
    Ax25Connection conn;
    conn.setLocalAddress(call("N0AAA"));

    QVector<QByteArray> tx;
    QObject::connect(&conn, &Ax25Connection::sendFrame,
                     [&](const QByteArray& f) { tx.append(f); });

    conn.connectTo(call("N0BBB"));
    conn.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::UA,
                                      /*pf=*/true, /*cmd=*/false));
    tx.clear();

    conn.sendData(QByteArray("X\r"));
    bool polled = false;
    for (const QByteArray& f : tx) {
        auto d = Frame::decode(f);
        if (d && d->type == FrameType::I && d->ns == 0)
            polled = d->pollFinal;
    }
    CHECK(polled, "single outbound I-frame sets P=1 (window=1)");
}

// Reject-exception: a run of out-of-sequence I-frames must produce exactly ONE
// REJ, not one per frame. The repeated-REJ storm was keeping us keyed on a
// half-duplex link and deaf to the retransmission we asked for, stalling the
// session (observed live with SJVBBS-1: missed NS=1, then a REJ-per-NS=2 storm).
static void testRejectExceptionSuppressesStorm()
{
    Ax25Connection conn;
    conn.setLocalAddress(call("N0AAA"));

    QVector<QByteArray> tx;
    QObject::connect(&conn, &Ax25Connection::sendFrame,
                     [&](const QByteArray& f) { tx.append(f); });

    conn.connectTo(call("N0BBB"));
    conn.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::UA,
                                      /*pf=*/true, /*cmd=*/false));
    tx.clear();

    auto countREJ = [&] {
        int n = 0;
        for (const QByteArray& f : tx) {
            auto d = Frame::decode(f);
            if (d && d->type == FrameType::REJ)
                n++;
        }
        return n;
    };

    // Expected N(S)=0, but a run of POLLED NS=2 retransmits arrives — exactly
    // the SJVBBS-1 pattern. We must still REJ only once and then stay silent;
    // answering each poll is what created the half-duplex phase-lock.
    for (int i = 0; i < 4; ++i)
        conn.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 2, 0,
                                          /*pf=*/true, QByteArray("x")));
    CHECK(countREJ() == 1, "a run of polled out-of-sequence frames yields exactly one REJ");

    // The awaited in-sequence frame clears the reject exception...
    conn.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 0, 0,
                                      /*pf=*/false, QByteArray("hi")));
    // ...so a fresh gap is allowed to REJ again.
    conn.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 3, 0,
                                      /*pf=*/false, QByteArray("y")));
    CHECK(countREJ() == 2, "a new gap after recovery REJs again");
}

// An N(R) that acknowledges frames we never sent must be ignored, not applied —
// applying it walks V(A) past V(S) around the mod-8 ring and corrupts the send
// window (the harness caught this as a phantom outstanding count).
static void testInvalidNrIgnored()
{
    Ax25Connection conn;
    conn.setLocalAddress(call("N0AAA"));

    conn.connectTo(call("N0BBB"));
    conn.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::UA,
                                      /*pf=*/true, /*cmd=*/false));
    // We have sent no I-frames: V(S)=V(A)=0, nothing outstanding.
    conn.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::RR,
                                      /*nr=*/3, /*pf=*/false, /*cmd=*/false));
    CHECK(conn.sendSeq() == 0, "V(S) unchanged by an out-of-range N(R)");
    CHECK(conn.unacked() == 0, "send window intact (no phantom outstanding frames)");
}

// CONV (back to converse) and STATUS (connection stats) command-mode commands.
static void testConvAndStatusCommands()
{
    TncTerminal client;
    client.setMyCall(QStringLiteral("N0AAA"));

    Ax25Connection bbs;
    bbs.setLocalAddress(call("N0BBB"));
    QObject::connect(&client, &TncTerminal::transmitFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw)) bbs.onFrameReceived(*f);
    });
    QObject::connect(&bbs, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        client.onAirFrame(raw);
    });

    QStringList out;
    QObject::connect(&client, &TncTerminal::output, [&](const QString& t) { out += t; });

    // CONV before connecting is rejected.
    client.submitLine(QStringLiteral("CONV"));
    CHECK(out.join(QString()).contains(QLatin1String("Not connected")),
          "CONV while idle reports not connected");

    // STATUS works any time and shows the key fields.
    out.clear();
    client.submitLine(QStringLiteral("STATUS"));
    const QString st = out.join(QString());
    CHECK(st.contains(QLatin1String("STATUS")) && st.contains(QLatin1String("Packets"))
              && st.contains(QLatin1String("Retries")),
          "STATUS prints the stats block");
    CHECK(st.contains(QLatin1String("N0AAA")), "STATUS shows our callsign");

    // Connect, drop to command mode, then CONV returns to converse.
    client.submitLine(QStringLiteral("C N0BBB"));
    CHECK(client.isConnected(), "connected for CONV test");
    client.submitLine(QStringLiteral("~")); // escape to command mode
    CHECK(client.mode() == TncTerminal::Mode::Command, "escaped to command mode");
    out.clear();
    client.submitLine(QStringLiteral("CONV"));
    CHECK(client.mode() == TncTerminal::Mode::Converse, "CONV returns to converse mode");
}

// New TNC parameter commands (FRACK, RETRY, PACLEN, TXDELAY, TXTAIL, MONITOR,
// ANSI, CHARSET, DISP, CLEAR) and requiresTxAuthorization().
static void testTncParameterCommands()
{
    TncTerminal client;
    client.setMyCall(QStringLiteral("KI6BCJ-7"));

    int configChanges = 0;
    int clearCalls = 0;
    QStringList out;
    QObject::connect(&client, &TncTerminal::configChanged, [&] { ++configChanges; });
    QObject::connect(&client, &TncTerminal::clearRequested, [&] { ++clearCalls; });
    QObject::connect(&client, &TncTerminal::output, [&](const QString& t) { out += t; });

    // Local commands do not require TX authorization; CONNECT/BYE/CONOK ON do.
    CHECK(!client.requiresTxAuthorization(QStringLiteral("DISP")), "DISP needs no TX auth");
    CHECK(!client.requiresTxAuthorization(QStringLiteral("HELP")), "HELP needs no TX auth");
    CHECK(!client.requiresTxAuthorization(QStringLiteral("TXD 60")), "TXD needs no TX auth");
    CHECK(!client.requiresTxAuthorization(QStringLiteral("CONOK")), "CONOK query needs no TX auth");
    CHECK(!client.requiresTxAuthorization(QStringLiteral("CONOK OFF")), "CONOK OFF needs no TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("CONOK ON")), "CONOK ON requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("CONOK 1")), "CONOK 1 requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("C KX9X-1")), "CONNECT requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("CONNECT KX9X-1")), "CONNECT full verb requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("BYE")), "BYE requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("B")), "B requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("D")), "D requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("DISC")), "DISC requires TX auth");
    CHECK(client.requiresTxAuthorization(QStringLiteral("DISCONNECT")), "DISCONNECT requires TX auth");

    client.submitLine(QStringLiteral("FRACK 12"));
    CHECK(client.retryOverrideSecs() == 12, "FRACK set retry override to 12s");
    client.submitLine(QStringLiteral("FRACK AUTO"));
    CHECK(client.retryOverrideSecs() == TncTerminal::kAutoTiming, "FRACK AUTO restored auto");

    client.submitLine(QStringLiteral("RETRY 10"));
    CHECK(client.maxRetries() == 10, "RETRY updated N2 to 10");

    client.submitLine(QStringLiteral("PACLEN 64"));
    CHECK(client.paclenOverride() == 64, "PACLEN updated to 64");
    client.submitLine(QStringLiteral("PACLEN 7")); // out of range (< 16)
    CHECK(client.paclenOverride() == 64, "out-of-range PACLEN rejected");

    client.submitLine(QStringLiteral("TXD 50"));
    CHECK(client.txDelayFlags() == 50, "TXD updated TXDELAY flags to 50");
    client.submitLine(QStringLiteral("TXTAIL 80"));
    CHECK(client.txTailMs() == 80, "TXTAIL updated to 80 ms");

    client.submitLine(QStringLiteral("MON ON"));
    CHECK(client.isMonitorEnabled(), "MON ON enabled monitor");
    client.submitLine(QStringLiteral("ANSI OFF"));
    CHECK(!client.isAnsiEnabled(), "ANSI OFF disabled ANSI");
    client.submitLine(QStringLiteral("ANSI ON"));
    CHECK(client.isAnsiEnabled(), "ANSI ON re-enabled ANSI");
    client.submitLine(QStringLiteral("CHARSET UTF8"));
    CHECK(client.charset() == AnsiTerminalBuffer::Charset::Utf8, "CHARSET switched to UTF8");
    client.submitLine(QStringLiteral("CHARSET LATIN1"));
    CHECK(client.charset() == AnsiTerminalBuffer::Charset::Latin1, "CHARSET switched to LATIN1");
    client.submitLine(QStringLiteral("CHARSET CP437"));
    CHECK(client.charset() == AnsiTerminalBuffer::Charset::Cp437, "CHARSET switched back to CP437");

    CHECK(configChanges >= 10, "parameter commands emitted configChanged");

    out.clear();
    client.submitLine(QStringLiteral("DISP"));
    const QString disp = out.join(QString());
    CHECK(disp.contains(QLatin1String("MYCALL")) && disp.contains(QLatin1String("KI6BCJ-7")),
          "DISP shows MYCALL");
    CHECK(disp.contains(QLatin1String("TXDELAY")) && disp.contains(QLatin1String("50")),
          "DISP shows TXDELAY override");
    CHECK(disp.contains(QLatin1String("CP437")), "DISP shows active charset");

    client.submitLine(QStringLiteral("CLEAR"));
    CHECK(clearCalls == 1, "CLEAR emitted clearRequested");
}

// Context-aware Tab completion for TNC verbs and heard callsigns.
static void testCompletion()
{
    HeardList heard;
    heard.record(Frame::makeUI(call("BEACON"), call("KX9X-1"), {}, QByteArray("BBS")));
    heard.record(Frame::makeUI(call("BEACON"), call("W7AET-10"), {}, QByteArray("PMS")));

    TncTerminal client;
    client.setHeardList(&heard);
    client.setLastPeerCall(QStringLiteral("K7BBS-1"));

    CHECK(client.completeInput(QStringLiteral("txd")) == QLatin1String("txdelay"),
          "verb completion preserves lowercase");
    CHECK(client.completeInput(QStringLiteral("c kx")) == QLatin1String("c kx9x-1"),
          "CONNECT callsign completion matches heard station and preserves case");
    CHECK(client.completeInput(QStringLiteral("C W7")) == QLatin1String("C W7AET-10"),
          "CONNECT callsign completion matches uppercase");
    CHECK(client.completeInput(QStringLiteral("C K7")) == QLatin1String("C K7BBS-1"),
          "CONNECT callsign completion falls back to last dialed call");
    CHECK(client.completeInput(QStringLiteral("charset c")) == QLatin1String("charset cp437"),
          "CHARSET completion suggests cp437");
    CHECK(client.completeInput(QStringLiteral("charset l")) == QLatin1String("charset latin1"),
          "CHARSET completion suggests latin1");
    CHECK(client.completeInput(QStringLiteral("conok o")) == QLatin1String("conok on"),
          "CONOK completion suggests on");
}

// IBM Code Page 437 decoding, ANSI-BBS SGR colors, cursor addressing, split
// escape sequences across AX.25 frames, bare CR vs CRLF, and 80-col wrapping.
static void testAnsiCp437Buffer()
{
    // CP437 byte mapping spot checks (box drawing & shading blocks).
    CHECK(AnsiTerminalBuffer::cp437ToUnicode(0xB0) == u'\u2591', "CP437 0xB0 -> light shade");
    CHECK(AnsiTerminalBuffer::cp437ToUnicode(0xB1) == u'\u2592', "CP437 0xB1 -> medium shade");
    CHECK(AnsiTerminalBuffer::cp437ToUnicode(0xB2) == u'\u2593', "CP437 0xB2 -> dark shade");
    CHECK(AnsiTerminalBuffer::cp437ToUnicode(0xDB) == u'\u2588', "CP437 0xDB -> full block");
    CHECK(AnsiTerminalBuffer::cp437ToUnicode(0xC9) == u'\u2554', "CP437 0xC9 -> double top-left");
    CHECK(AnsiTerminalBuffer::cp437ToUnicode(0xCD) == u'\u2550', "CP437 0xCD -> double horizontal");
    CHECK(AnsiTerminalBuffer::cp437ToUnicode(0xBB) == u'\u2557', "CP437 0xBB -> double top-right");

    AnsiTerminalBuffer buf(80, 24);
    // Feed a CP437 double box header with ANSI SGR split across two I-frames.
    buf.feedBytes(QByteArray("\x1B[1;36;44"));
    buf.feedBytes(QByteArray("m\xC9\xCD\xBB\x1B[0m\r\n"));

    const auto& row0 = buf.rowAt(buf.scrollbackSize());
    CHECK(row0[0].ch == u'\u2554' && row0[1].ch == u'\u2550' && row0[2].ch == u'\u2557',
          "split CSI + CP437 box glyphs rendered on row 0");
    CHECK(row0[0].fg == 6 && row0[0].bg == 4 && (row0[0].flags & AnsiTerminalBuffer::kFlagBold),
          "SGR bold cyan on blue parsed cleanly across frame split");
    CHECK(buf.cursorRow() == 1 && buf.cursorCol() == 0,
          "CRLF moved cursor cleanly to row 1 col 0 (no double-spacing)");

    // AX.25 bare CR moves to next line without overprinting.
    buf.feedBytes(QByteArray("Line 1\rLine 2\r"));
    CHECK(buf.extractText(buf.scrollbackSize() + 1, 0, buf.scrollbackSize() + 1, 10)
              == QLatin1String("Line 1"),
          "bare CR preserved Line 1");
    CHECK(buf.extractText(buf.scrollbackSize() + 2, 0, buf.scrollbackSize() + 2, 10)
              == QLatin1String("Line 2"),
          "bare CR advanced to Line 2");

    // 80-column deferred wrap: writing 80 chars + CRLF advances exactly 1 row.
    buf.clearAll();
    buf.feedBytes(QByteArray(80, 'A') + QByteArray("\r\nB"));
    CHECK(buf.cursorRow() == 1 && buf.cursorCol() == 1,
          "80-char line + CRLF did not insert blank row");
    CHECK(buf.rowAt(buf.scrollbackSize() + 1)[0].ch == u'B',
          "character after 80-col CRLF landed on row 1 col 0");

    // Cursor positioning (CUP) + save/restore (s/u) + erase line (K).
    buf.clearAll();
    buf.feedBytes(QByteArray("\x1B[3;5HHello\x1B[s\x1B[1;1HTop\x1B[u!"));
    CHECK(buf.extractText(buf.scrollbackSize() + 0, 0, buf.scrollbackSize() + 0, 5)
              == QLatin1String("Top"),
          "CUP moved cursor to row 1 col 1");
    CHECK(buf.extractText(buf.scrollbackSize() + 2, 4, buf.scrollbackSize() + 2, 10)
              == QLatin1String("Hello!"),
          "SCP/RCP restored cursor after Hello");

    // ESC[2J clears active screen while pushing content into scrollback.
    buf.feedBytes(QByteArray("\x1B[2JFresh"));
    CHECK(buf.scrollbackSize() >= 3, "ESC[2J preserved prior screen lines in scrollback");
    CHECK(buf.extractText(buf.scrollbackSize(), 0, buf.scrollbackSize(), 5)
              == QLatin1String("Fresh"),
          "ESC[2J homed cursor to row 0 col 0");

    // UTF-8 mode across split frames.
    buf.clearAll();
    buf.setCharset(AnsiTerminalBuffer::Charset::Utf8);
    // "—"(E2 80 94) split across two feeds.
    buf.feedBytes(QByteArray("\xE2\x80"));
    buf.feedBytes(QByteArray("\x94"));
    CHECK(buf.rowAt(buf.scrollbackSize())[0].ch == u'\u2014',
          "UTF-8 multi-byte codepoint reassembled across split feed");

    // Dynamic window-size resize preserves content and enforces >= 80 cols.
    buf.clearAll();
    buf.setCharset(AnsiTerminalBuffer::Charset::Cp437);
    buf.feedBytes(QByteArray("Wide window test"));
    buf.setSize(120, 30);
    CHECK(buf.cols() == 120 && buf.rows() == 30, "setSize expanded cols and rows");
    CHECK(buf.extractText(buf.scrollbackSize(), 0, buf.scrollbackSize(), 20)
              == QLatin1String("Wide window test"),
          "setSize preserved existing row text");
    buf.setSize(60, 20);
    CHECK(buf.cols() == 80 && buf.rows() == 20, "setSize clamped cols to 80 minimum");

    // Latin-1 charset preserves ISO-8859-1 bytes 1:1 (matching main's QString::fromLatin1).
    buf.clearAll();
    buf.setCharset(AnsiTerminalBuffer::Charset::Latin1);
    buf.feedBytes(QByteArray("Gr\xfc\xdf" "e aus M\xfc" "nchen, caf\xe9"));
    CHECK(buf.extractText(buf.scrollbackSize(), 0, buf.scrollbackSize(), 40)
              == QStringLiteral("Gr\u00fc\u00dfe aus M\u00fcnchen, caf\u00e9"),
          "Latin-1 charset renders ISO-8859-1 accented text accurately");

    // Local SGR formatting renders CP437 box borders with color while leaving
    // peer SGR attributes and in-flight split peer CSI intact.
    buf.clearAll();
    buf.setCharset(AnsiTerminalBuffer::Charset::Cp437);
    buf.feedBytes(QByteArray("\x1B[1;31"));
    buf.writeAnsiLocalText(QStringLiteral("\x1B[36m\u2554\u2550\u2557\x1B[0m\n"));
    const auto& localRow = buf.rowAt(buf.scrollbackSize());
    CHECK(localRow[0].ch == u'\u2554' && localRow[0].fg == 6,
          "writeAnsiLocalText applied cyan SGR to CP437 box glyph");
    buf.feedBytes(QByteArray("mX"));
    const auto& peerCell = buf.rowAt(buf.scrollbackSize() + 1)[0];
    CHECK(peerCell.ch == u'X' && peerCell.fg == 1
              && (peerCell.flags & AnsiTerminalBuffer::kFlagBold),
          "writeAnsiLocalText did not clobber in-flight peer split CSI params");
}

// #7850 + CONOK: idle terminal must ignore unsolicited inbound frames when
// CONOK is OFF (default), emit linkIdle() when a session ends, and accept
// inbound SABMs only when CONOK is explicitly ON with valid TX authority.
static void testConokAndIdleInboundGuard()
{
    TxCoordinator txCoord([](const TxCoordinator::Operation&, TxCoordinator::StopReason) {});
    const TxCoordinator::Producer producer = txCoord.registerProducer();
    const TxCoordinator::Request validRequest = producer.request();
    CHECK(validRequest.valid(), "test TxCoordinator::Request is valid");

    TncTerminal client;
    client.setMyCall(QStringLiteral("KI6BCJ-7"));
    client.setTransmitProgram(validRequest);
    CHECK(!client.isConokEnabled(), "CONOK defaults to OFF");

    Ax25Connection peer;
    peer.setLocalAddress(call("N0BBB-1"));

    int txFrames = 0;
    int validTxFrames = 0;
    int linkIdleCount = 0;
    bool forwardToPeer = true;
    QObject::connect(&client, &TncTerminal::transmitFrame,
                     [&](const QByteArray& raw, const TxCoordinator::Request& req) {
        ++txFrames;
        if (req.valid()) {
            ++validTxFrames;
        }
        if (forwardToPeer) {
            if (auto f = Frame::decode(raw)) {
                peer.onFrameReceived(*f);
            }
        }
    });
    QObject::connect(&peer, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        client.onAirFrame(raw);
    });
    QObject::connect(&client, &TncTerminal::linkIdle, [&] { ++linkIdleCount; });

    // Outbound connect + disconnect cycle works with CONOK OFF.
    client.submitLine(QStringLiteral("C N0BBB-1"));
    CHECK(client.isConnected(), "outbound connect completes with CONOK OFF");
    client.submitLine(QStringLiteral("~"));
    client.submitLine(QStringLiteral("BYE"));
    CHECK(!client.isConnected(), "outbound session disconnected cleanly");
    CHECK(linkIdleCount >= 1, "linkIdle emitted when session returned to Disconnected");

    // Now idle with CONOK OFF — even if transmit program was not yet cleared,
    // unsolicited inbound SABM, DISC, and I frames must produce zero TX and
    // must not enter Connected.
    forwardToPeer = false;
    txFrames = 0;
    validTxFrames = 0;
    const QByteArray inboundSabm =
        Frame::makeU(call("KI6BCJ-7"), call("W7CALL-1"), FrameType::SABM, true, true).encode();
    const QByteArray inboundDisc =
        Frame::makeU(call("KI6BCJ-7"), call("W7CALL-1"), FrameType::DISC, true, true).encode();
    const QByteArray inboundI =
        Frame::makeI(call("KI6BCJ-7"), call("W7CALL-1"), 0, 0, false, QByteArray("hi")).encode();
    client.onAirFrame(inboundSabm);
    client.onAirFrame(inboundDisc);
    client.onAirFrame(inboundI);
    CHECK(txFrames == 0 && validTxFrames == 0,
          "idle terminal with CONOK OFF emits zero transmitFrame on inbound SABM/DISC/I");
    CHECK(!client.isConnected(), "idle terminal with CONOK OFF stays Disconnected");

    // Validator rejection (e.g. PMS collision) blocks CONOK ON.
    client.setConokValidator([]() { return QStringLiteral("PMS collision"); });
    client.submitLine(QStringLiteral("CONOK ON"));
    CHECK(!client.isConokEnabled(), "CONOK validator blocks enabling on collision");
    client.setConokValidator({});

    // CONOK ON without a valid TX program still fails closed (Principle VI).
    client.setTransmitProgram({});
    client.submitLine(QStringLiteral("CONOK ON"));
    CHECK(client.isConokEnabled(), "CONOK ON accepted with valid MYCALL");
    client.onAirFrame(inboundSabm);
    CHECK(txFrames == 0 && !client.isConnected(),
          "CONOK ON fails closed without a valid TX program");

    // CONOK ON with valid TX program ignores stray DISC/I while idle,
    // and answers inbound SABM with UA to establish a peer-to-peer link.
    client.setTransmitProgram(validRequest);
    client.onAirFrame(inboundDisc);
    client.onAirFrame(inboundI);
    CHECK(txFrames == 0 && !client.isConnected(),
          "CONOK ON ignores stray DISC/I when Disconnected");

    QByteArray callerRx;
    Ax25Connection caller;
    caller.setLocalAddress(call("W7CALL-1"));
    QObject::connect(&caller, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        client.onAirFrame(raw);
    });
    QObject::connect(&caller, &Ax25Connection::dataReceived,
                     [&](const QByteArray& d) { callerRx += d; });
    QMetaObject::Connection routeToCaller = QObject::connect(
        &client, &TncTerminal::transmitFrame,
        [&](const QByteArray& raw, const TxCoordinator::Request&) {
            if (auto f = Frame::decode(raw)) {
                caller.onFrameReceived(*f);
            }
        });

    caller.connectTo(call("KI6BCJ-7"));
    CHECK(client.isConnected() && caller.isConnected(),
          "CONOK ON accepts inbound peer-to-peer AX.25 connect");
    CHECK(client.mode() == TncTerminal::Mode::Converse,
          "inbound connect enters Converse mode");
    CHECK(validTxFrames >= 1, "UA sent with valid TX request");

    // Symmetric charset encoding/decoding over the peer-to-peer link.
    client.submitLine(QStringLiteral("~"));
    client.submitLine(QStringLiteral("CHARSET LATIN1"));
    client.submitLine(QStringLiteral("CONV"));
    client.submitLine(QStringLiteral("caf\u00e9"));
    CHECK(callerRx == QByteArray("caf\xe9\r"),
          "outgoing converse text encoded with active LATIN1 charset");

    QStringList rxOut;
    QObject::connect(&client, &TncTerminal::output, [&](const QString& t) { rxOut += t; });
    caller.sendData(QByteArray("M\xfcnchen\r"));
    CHECK(rxOut.join(QString()).contains(QStringLiteral("M\u00fcnchen")),
          "inbound output() stream decoded with active LATIN1 charset");

    QObject::disconnect(routeToCaller);
}

// Plain-text monitor framing must never carry HTML markup or entities, and
// crafted AX.25 callsigns with control bytes must be rejected at decode.
static void testMonitorPlainAndControlByteCallsignRejected()
{
    TncTerminal client;
    client.setMonitorEnabled(true);
    QStringList local;
    QObject::connect(&client, &TncTerminal::localOutput,
                     [&](const QString& text, TncTerminal::OutputKind) { local += text; });

    client.onMonitorFrame(QStringLiteral("12:34:56  RX  N0CALL-1 > APRS  hello"));
    const QString joined = local.join(QString());
    CHECK(joined.contains(QLatin1String("N0CALL-1 > APRS")), "monitor frame emitted");
    CHECK(!joined.contains(QLatin1Char('<')) && !joined.contains(QLatin1String("&nbsp;")),
          "monitor output contains no HTML markup or entities");

    // Craft a frame with ESC (0x1B) in the source callsign.
    QByteArray raw = Frame::makeUI(call("APRS"), call("N0CALL"), {}, QByteArray("hi")).encode();
    raw[7] = static_cast<char>(0x1B << 1);
    CHECK(!Frame::decode(raw).has_value(),
          "AX.25 address decoder rejects control characters in callsign");
}

// Verify HELP, DISP, MHEARD, and STATUS produce exact 78-col CP437 tables
// with zero raw ANSI escapes leaking into plain output().
static void testDiagnosticTablesAlignment()
{
    HeardList heard;
    heard.record(Frame::makeUI(call("BEACON"), call("KX9X-1"), {},
                               QByteArray("AetherMailbox 145.050 — type B to exit")));

    TncTerminal client;
    client.setMyCall(QStringLiteral("KI6BCJ-7"));
    client.setHeardList(&heard);

    auto verifyTable = [&](const QString& cmd) {
        QString plain;
        QString styled;
        QMetaObject::Connection c1 = QObject::connect(
            &client, &TncTerminal::output, [&](const QString& t) { plain += t; });
        QMetaObject::Connection c2 = QObject::connect(
            &client, &TncTerminal::localOutput,
            [&](const QString& t, TncTerminal::OutputKind) { styled += t; });

        client.submitLine(cmd);
        QObject::disconnect(c1);
        QObject::disconnect(c2);

        CHECK(!plain.contains(QLatin1Char('\x1B')), "plain output has no raw ESC bytes");
        CHECK(styled.contains(QLatin1Char('\x1B')), "styled localOutput carries ANSI SGR");
        const QStringList lines = plain.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        CHECK(lines.size() >= 4, "diagnostic table has multiple box rows");
        bool all78 = true;
        for (const QString& line : lines) {
            if (line.size() != 78) {
                std::fprintf(stderr, "  [%s] bad row width %d: %s\n",
                             cmd.toUtf8().constData(), int(line.size()),
                             line.toUtf8().constData());
                all78 = false;
            }
        }
        CHECK(all78, "every CP437 table row is exactly 78 columns wide");
        CHECK(lines.first().startsWith(QChar(0x2554)) && lines.first().endsWith(QChar(0x2557)),
              "table starts with CP437 double top border");
        CHECK(lines.last().startsWith(QChar(0x255A)) && lines.last().endsWith(QChar(0x255D)),
              "table ends with CP437 double bottom border");
    };

    verifyTable(QStringLiteral("HELP"));
    verifyTable(QStringLiteral("DISP"));
    verifyTable(QStringLiteral("MHEARD"));
    verifyTable(QStringLiteral("STATUS"));
}

// Destroying a terminal with session logging active must flush and close the
// log file without emitting output(): parent widgets delete child views before
// child QObjects in QWidget::~QWidget().
static void testDestructorStopsLoggingWithoutEmittingOutput()
{
    QTemporaryDir tempDir;
    CHECK(tempDir.isValid(), "temporary log directory created");
    if (!tempDir.isValid()) {
        return;
    }

    QStringList dtorOutput;
    {
        TncTerminal client;
        client.setLogDirectory(tempDir.path());
        client.setLogging(true);
        CHECK(client.isLogging(), "session logging started");

        QObject::connect(&client, &TncTerminal::output,
                         [&](const QString& text) { dtorOutput.append(text); });
    }

    CHECK(dtorOutput.isEmpty(), "destructor closes log without emitting output");

    const QStringList files = QDir(tempDir.path()).entryList(
        {QStringLiteral("terminal-*.log")}, QDir::Files);
    CHECK(files.size() == 1, "one session log file written");
    if (!files.isEmpty()) {
        QFile logFile(QDir(tempDir.path()).filePath(files.first()));
        CHECK(logFile.open(QIODevice::ReadOnly | QIODevice::Text),
              "session log file readable after destructor");
        const QString contents = QString::fromUtf8(logFile.readAll());
        CHECK(contents.contains(QLatin1String("Session logging stopped")),
              "destructor still flushes closing footer to log file");
    }

    // Explicit setLogging(false) outside destruction still emits output.
    QStringList explicitOutput;
    TncTerminal client;
    client.setLogDirectory(tempDir.path());
    QObject::connect(&client, &TncTerminal::output,
                     [&](const QString& text) { explicitOutput.append(text); });
    client.setLogging(true);
    explicitOutput.clear();
    client.setLogging(false);
    CHECK(explicitOutput.join(QString()).contains(QLatin1String("Session logging stopped")),
          "explicit setLogging(false) still emits output");
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    testConvAndStatusCommands();
    testConnectConverseDisconnect();
    testConnectRefusedDm();
    testCommandGuards();
    testConnectViaDigipeater();
    testMheard();
    testLostUaAdoptionOnIFrame();
    testLostUaAdoptionOnRrPoll();
    testMultiFrameDeferredAck();
    testRejTriggersResend();
    testOutboundFramePolls();
    testRejectExceptionSuppressesStorm();
    testInvalidNrIgnored();
    testTncParameterCommands();
    testCompletion();
    testAnsiCp437Buffer();
    testConokAndIdleInboundGuard();
    testMonitorPlainAndControlByteCallsignRejected();
    testDiagnosticTablesAlignment();
    testDestructorStopsLoggingWithoutEmittingOutput();

    if (g_failures == 0)
        std::fprintf(stderr, "tnc_terminal_test: all checks passed\n");
    else
        std::fprintf(stderr, "tnc_terminal_test: %d FAILURE(S)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
