// Tests for the AX.25 airtime model (Ax25LinkTiming.h) and the link-liveness
// behaviour it feeds in Ax25Connection: the idle-link poll (T3), bounded REJ
// recovery, retry-budget-only-on-progress, and the SABME refusal that lets an
// AX.25 v2.2 caller fall back to v2.0 immediately.
//
// The airtime half is pure arithmetic. The liveness half drives a bare
// Ax25Connection over a simulated air channel, same style as tnc_terminal_test.

#include "TestEventLoop.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25Connection.h"
#include "core/tnc/Ax25LinkTiming.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <algorithm>
#include <cstdio>

using namespace AetherSDR;
using AetherSDR::ax25::Address;
using AetherSDR::ax25::Frame;
using AetherSDR::ax25::FrameType;
using AetherSDR::ax25::LinkTimingProfile;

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

// Spin the event loop until `predicate` holds or the deadline passes. Needed
// only by the T3 test, which is inherently about the passage of time. The
// waiting itself is tests/TestEventLoop.h. (#4693)
template <typename Predicate>
bool spinUntil(Predicate predicate, int timeoutMs)
{
    return AetherTest::waitFor(predicate, timeoutMs);
}

LinkTimingProfile hf300()
{
    return LinkTimingProfile::forBaud(300); // 80 preamble flags
}

LinkTimingProfile vhf1200()
{
    return LinkTimingProfile::forBaud(1200); // 64 preamble flags
}

} // namespace

// ---------------------------------------------------------------------------
// The airtime model
// ---------------------------------------------------------------------------

static void testFrameAirtime()
{
    // HF 300, paclen 64 (80 preamble + 8 postamble flags = 88 flags):
    // 82 on-air bytes * 8 * 1.02 = 669 bits, plus 88 * 8 = 704 bits -> ~4577 ms.
    const int hfFrame = ax25::frameAirtimeMs(hf300(), 64);
    CHECK(hfFrame > 4450 && hfFrame < 4700, "HF 300 paclen-64 I-frame is ~4.58 s on the air");

    // A supervisory frame (no info field, no PID) is 17 bytes but still pays
    // the full preamble — which is why the preamble dominates the HF budget.
    const int hfAck = ax25::frameAirtimeMs(hf300(), -1);
    CHECK(hfAck > 2700 && hfAck < 2920, "HF 300 supervisory frame is ~2.81 s on the air");
    CHECK(hfAck > ax25::frameAirtimeMs(hf300(), 64) / 2,
          "on HF the preamble dominates: an empty ack costs more than half a full frame");

    // Same frame at 1200 baud is four times quicker.
    const int vhfFrame = ax25::frameAirtimeMs(vhf1200(), 128);
    CHECK(vhfFrame > 1400 && vhfFrame < 1550, "VHF 1200 paclen-128 I-frame is ~1.47 s");

    // Digipeater hops add 7 address bytes each.
    LinkTimingProfile viaTwo = vhf1200();
    viaTwo.digiHops = 2;
    CHECK(ax25::frameAirtimeMs(viaTwo, 128) > vhfFrame,
          "digipeater hops lengthen the frame");

    // Degenerate input must not divide by zero.
    LinkTimingProfile broken;
    broken.baud = 0;
    CHECK(ax25::frameAirtimeMs(broken, 64) == 0, "zero baud yields zero airtime, not a crash");
}

static void testRecommendedT1()
{
    // The validation case: the model must reproduce, from first principles, the
    // empirically-tuned 6 s that has worked on 2 m for a year. If this drifts
    // far from ~4.6 s the model has stopped describing reality.
    const int vhfT1 = ax25::recommendedT1Ms(vhf1200(), 128);
    CHECK(vhfT1 > 4000 && vhfT1 < 6000,
          "VHF 1200 T1 lands near the empirically-good 6 s (~4.6 s)");

    // And the case that motivated all of this.
    const int hfT1 = ax25::recommendedT1Ms(hf300(), 64);
    CHECK(hfT1 > 11000 && hfT1 < 14000, "HF 300 paclen-64 T1 is ~12.6 s");

    // THE REGRESSION GUARD. The shipped default was a fixed 6000 ms. At 300
    // baud that is shorter than the time it takes to transmit one paclen-128
    // I-frame, so T1 expired before we had even stopped keying — every frame
    // retransmitted and every HF link died at N2. Any future change that lets a
    // profile's T1 fall below its own one-way frame time must fail here.
    CHECK(ax25::frameAirtimeMs(hf300(), 128) > 6000,
          "a paclen-128 HF frame takes longer to send than the old fixed 6 s T1");
    CHECK(ax25::recommendedT1Ms(hf300(), 128) > ax25::frameAirtimeMs(hf300(), 128),
          "T1 always exceeds the time to transmit the frame it is timing");
    CHECK(ax25::recommendedT1Ms(hf300(), 128) >= ax25::roundTripMs(hf300(), 128),
          "T1 always exceeds the modelled round trip");

    // Bigger frames need proportionally more time.
    CHECK(ax25::recommendedT1Ms(hf300(), 128) > ax25::recommendedT1Ms(hf300(), 64),
          "T1 grows with paclen");
    // And slower links need more than faster ones.
    CHECK(ax25::recommendedT1Ms(hf300(), 128) > ax25::recommendedT1Ms(vhf1200(), 128),
          "T1 grows as baud falls");
}

static void testDerivedTimersAndPaclen()
{
    CHECK(ax25::recommendedPaclen(300) == 64, "HF halves paclen — a 128-byte frame is 4 s of air");
    CHECK(ax25::recommendedPaclen(1200) == 128, "VHF keeps the efficient 128-byte frame");

    const int t1 = ax25::recommendedT1Ms(hf300(), 64);
    CHECK(ax25::recommendedT2Ms(t1, 300) < t1,
          "T2 must be shorter than T1 or we retransmit before ever sending the ack");
    CHECK(ax25::recommendedT3Ms(t1) > t1,
          "T3 must be longer than T1 — polling while frames are in flight is pointless");
    CHECK(ax25::recommendedT3Ms(t1) >= ax25::kAx25MinT3Ms
              && ax25::recommendedT3Ms(t1) <= ax25::kAx25MaxT3Ms,
          "T3 stays inside its clamp");

    // A pathological profile must still yield usable timers.
    LinkTimingProfile slow = LinkTimingProfile::forBaud(45);
    CHECK(ax25::recommendedT1Ms(slow, 256) <= ax25::kAx25MaxT1Ms, "T1 is clamped at the top");
}

static void testProfileMatchesModulatorFraming()
{
    // The airtime model is only trustworthy if it reads the same preamble the
    // modulator actually transmits. forBaud() must pick the profile constants.
    CHECK(hf300().preambleFlags == ax25::kAx25Hf300PreambleFlags,
          "300 baud selects the HF preamble");
    CHECK(vhf1200().preambleFlags == ax25::kAx25Vhf1200PreambleFlags,
          "1200 baud selects the VHF preamble");
    CHECK(ax25::kAx25Hf300PreambleFlags > ax25::kAx25Vhf1200PreambleFlags,
          "HF uses the longer preamble");
}

// ---------------------------------------------------------------------------
// Link liveness
// ---------------------------------------------------------------------------

// A connected link with nothing outstanding must not sit "Connected" forever
// when the peer disappears: T3 polls it, and T1/N2 then declare it dead.
static void testIdlePollFiresOnSilentLink()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    link.setIdlePollMs(1000);

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            sent.append(*f);
    });

    // Peer connects, then goes silent forever.
    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    CHECK(link.isConnected(), "SABM brings the link up");
    CHECK(link.idlePollArmed(), "an idle connected link arms T3");

    sent.clear();
    const bool polled = spinUntil([&] { return link.stats().t3Polls > 0; }, 3000);
    CHECK(polled, "T3 fires on a link that has been silent");

    bool sawPoll = false;
    for (const Frame& f : sent) {
        if (f.type == FrameType::RR && f.pollFinal && f.command)
            sawPoll = true;
    }
    CHECK(sawPoll, "the idle check goes out as an RR command with P=1");
    CHECK(!link.idlePollArmed(), "T3 stands down once T1 is waiting on the poll");
}

// T3 is about idleness, not about being connected: while a frame is in flight
// T1 owns the link and T3 must stay out of the way.
static void testIdlePollDisarmedWhileBusy()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    link.setIdlePollMs(60000);
    QObject::connect(&link, &Ax25Connection::sendFrame, [](const QByteArray&) {});

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    CHECK(link.idlePollArmed(), "idle after connect");

    link.sendData(QByteArrayLiteral("hello\r"));
    CHECK(link.unacked() > 0, "the I-frame is outstanding");
    CHECK(!link.idlePollArmed(), "T3 disarms while an I-frame is in flight");

    // Acknowledge it; the link is idle again and T3 comes back.
    link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::RR, 1, true, false));
    CHECK(link.unacked() == 0, "the ack clears the window");
    CHECK(link.idlePollArmed(), "T3 re-arms once the link goes idle");
}

// A peer that REJs forever without ever accepting the retransmission used to
// reset our retry budget on every REJ: N2 was never reached and we retransmitted
// indefinitely, keying the radio on a link that would never recover.
static void testRejLoopIsBounded()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    link.setMaxRetries(4);

    int framesOut = 0;
    bool disconnected = false;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray&) { ++framesOut; });
    QObject::connect(&link, &Ax25Connection::disconnected,
                     [&](const Address&, bool) { disconnected = true; });

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    link.sendData(QByteArrayLiteral("data\r"));
    CHECK(link.unacked() == 1, "one I-frame in flight");

    // The peer rejects the same frame over and over, never acknowledging it.
    // N(R)=0 makes no progress, so the retry budget must not be replenished.
    for (int i = 0; i < 20 && !disconnected; ++i) {
        link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                          FrameType::REJ, 0, false, false));
    }

    CHECK(disconnected, "an endless REJ loop eventually fails the link instead of retransmitting forever");
    CHECK(link.stats().rejRecoveries <= 6,
          "REJ recovery is bounded by N2, not unbounded");
    CHECK(framesOut < 40, "we stop keying rather than retransmitting indefinitely");
}

// A peer repeating an acknowledgement that acknowledges nothing new proves
// nothing about progress and must not hold us below N2 forever.
static void testStaleAckDoesNotRefillRetryBudget()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    QObject::connect(&link, &Ax25Connection::sendFrame, [](const QByteArray&) {});

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    link.sendData(QByteArrayLiteral("data\r"));

    // An unpolled RR with N(R)=0 acknowledges nothing (V(A) is already 0).
    const int before = link.retries();
    for (int i = 0; i < 5; ++i) {
        link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                          FrameType::RR, 0, false, false));
    }
    CHECK(link.retries() == before, "a stale unpolled RR does not touch the retry counter");
    CHECK(link.unacked() == 1, "and does not acknowledge the outstanding frame");

    // A real acknowledgement does clear it.
    link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::RR, 1, false, false));
    CHECK(link.unacked() == 0, "N(R)=1 acknowledges the frame");
    CHECK(link.retries() == 0, "real progress clears the retry counter");
}

// AX.25 v2.2 callers open with SABME. Silence made them burn their whole retry
// budget before falling back to SABM; a prompt DM makes them fall back at once.
static void testSabmeRefusedWithDm()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            sent.append(*f);
    });

    Frame sabme = Frame::makeU(call("N0PMS-1"), call("K7ABC"), FrameType::SABME, true, true);
    // Round-trip it through the wire format so we also prove 0x6F decodes.
    auto decoded = Frame::decode(sabme.encode());
    CHECK(decoded.has_value(), "SABME encodes and decodes");
    CHECK(decoded && decoded->type == FrameType::SABME, "0x6F is recognised as SABME");

    link.onFrameReceived(*decoded);
    CHECK(sent.size() == 1, "SABME draws exactly one reply");
    CHECK(!sent.isEmpty() && sent.first().type == FrameType::DM,
          "we answer DM so the caller retries as v2.0 SABM instead of timing out");
    CHECK(!link.isConnected(), "we do not accept a mod-128 session");

    // ...and the v2.0 retry that follows is accepted normally.
    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    CHECK(link.isConnected(), "the SABM fallback connects");
}

// The round-trip instrumentation is what makes a mis-sized T1 diagnosable at
// all, so its Karn exclusion has to actually hold.
static void testRttSamplingExcludesRetransmits()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    QObject::connect(&link, &Ax25Connection::sendFrame, [](const QByteArray&) {});

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    CHECK(link.stats().rttSamples == 0, "no samples before any exchange");

    link.sendData(QByteArrayLiteral("one\r"));
    link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::RR, 1, true, false));
    CHECK(link.stats().rttSamples == 1, "a cleanly acknowledged frame yields one RTT sample");

    // A frame that had to be REJ-retransmitted is ambiguous: its ack could be
    // answering either copy, so it must not be sampled.
    link.sendData(QByteArrayLiteral("two\r"));
    link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::REJ, 1, false, false));
    link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::RR, 2, true, false));
    CHECK(link.stats().rttSamples == 1,
          "a retransmitted frame contributes no RTT sample (Karn's algorithm)");
}

// BYE must be able to STOP a teardown, not restart it. disconnect() used to
// reset the retry budget on every call, so a second BYE handed the DISC
// retransmissions a fresh N2 — pressing it repeatedly kept the radio keying
// indefinitely. Found on the air 2026-07-31.
static void testSecondDisconnectDropsTheLink()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));

    QVector<Frame> sent;
    bool disconnected = false;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            sent.append(*f);
    });
    QObject::connect(&link, &Ax25Connection::disconnected,
                     [&](const Address&, bool) { disconnected = true; });

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    CHECK(link.isConnected(), "connected");

    // First BYE: the polite teardown, one DISC on the air.
    sent.clear();
    link.disconnect();
    CHECK(link.state() == Ax25Connection::State::Disconnecting, "first disconnect starts teardown");
    CHECK(sent.size() == 1 && sent.first().type == FrameType::DISC, "first BYE sends DISC");

    // Second BYE while the peer has not answered: stop, do not re-arm.
    sent.clear();
    link.disconnect();
    CHECK(disconnected, "second BYE drops the link instead of retrying");
    CHECK(link.state() == Ax25Connection::State::Disconnected, "link is down");
    CHECK(sent.isEmpty(), "the forced drop transmits nothing — BYE must stop the radio, not key it");

    // And a third is harmless.
    link.disconnect();
    CHECK(sent.isEmpty(), "disconnecting an idle link is a no-op");
}

// reset() is the "the radio interface went away" path (the modem being switched
// off). It must tear the session down without putting anything on the air.
static void testResetDropsSilently()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            sent.append(*f);
    });

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    link.sendData(QByteArrayLiteral("data\r"));
    CHECK(link.unacked() == 1, "a frame is in flight");

    sent.clear();
    link.reset();
    CHECK(link.state() == Ax25Connection::State::Disconnected, "reset drops the link");
    CHECK(sent.isEmpty(), "reset transmits nothing");
    CHECK(!link.idlePollArmed(), "and leaves no timer armed");
}

// THE deadlock. A lost acknowledgement must not be able to kill a link on which
// every frame is being received perfectly. Reproduces the on-air failure of
// 2026-07-31: the far end decoded all nine retransmissions at conf ~1.0 and
// deliberately answered none of them, because N(S) != V(R) put a *duplicate*
// into the out-of-sequence branch, where the reject exception then silenced it.
static void testLostAckIsRecoveredNotDeadlocked()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));

    QVector<Frame> sent;
    QByteArray received;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            sent.append(*f);
    });
    QObject::connect(&link, &Ax25Connection::dataReceived,
                     [&](const QByteArray& d) { received += d; });

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));

    // Peer's first I-frame, polled. We accept it and acknowledge.
    sent.clear();
    link.onFrameReceived(Frame::makeI(call("N0PMS-1"), call("K7ABC"), /*ns=*/0, /*nr=*/0,
                                      /*pf=*/true, QByteArrayLiteral("greeting")));
    CHECK(received == QByteArrayLiteral("greeting"), "first copy delivers its data");
    CHECK(link.recvSeq() == 1, "V(R) advanced");
    auto acks = [&] {
        int n = 0;
        for (const Frame& f : sent)
            if (f.type == FrameType::RR && f.nr == 1) ++n;
        return n;
    };
    CHECK(acks() == 1, "we acknowledge it");

    // That RR is lost on the air. The peer retransmits the SAME frame four
    // times, exactly as T1 tells it to. Every one must draw a fresh ack.
    for (int attempt = 0; attempt < 4; ++attempt) {
        sent.clear();
        link.onFrameReceived(Frame::makeI(call("N0PMS-1"), call("K7ABC"), /*ns=*/0, /*nr=*/0,
                                          /*pf=*/true, QByteArrayLiteral("greeting")));
        CHECK(acks() == 1,
              "a retransmitted frame is re-acknowledged, not answered with silence");
    }

    CHECK(received == QByteArrayLiteral("greeting"),
          "the duplicate payload is delivered exactly once");
    CHECK(link.stats().iDuplicate == 4, "duplicates are counted as such");
    CHECK(link.stats().iDropped == 0, "a duplicate is not a sequence gap");
    CHECK(link.isConnected(), "the link survives a lost acknowledgement");
}

// The reject exception must still hold for a REAL gap — that behaviour exists
// because answering every polled retransmit made a half-duplex link thrash.
static void testRealGapStillUsesRejectException()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            sent.append(*f);
    });

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));

    // V(R) is 0; the peer's frame 0 was lost and it sends 1, 2, 3 — a real gap.
    // With no negotiated SREJ the peer must resend the whole burst.
    QByteArray delivered;
    QObject::connect(&link, &Ax25Connection::dataReceived,
                     [&](const QByteArray& d) { delivered += d; });
    sent.clear();
    int rejCount = 0;
    for (int ns = 1; ns <= 3; ++ns) {
        link.onFrameReceived(Frame::makeI(call("N0PMS-1"), call("K7ABC"), ns, 0,
                                          /*pf=*/true, QByteArray::number(ns)));
    }
    for (const Frame& f : sent) {
        if (f.type == FrameType::REJ) {
            ++rejCount;
        }
    }
    CHECK(rejCount == 1, "exactly one REJ per gap, not one per frame");
    CHECK(link.stats().iBuffered == 0 && link.stats().iDropped == 3,
          "go-back-N discards every out-of-order payload");
    CHECK(link.stats().iDuplicate == 0, "and are not mistaken for duplicates");

    // None of those discarded copies may drain as new data.
    link.onFrameReceived(Frame::makeI(call("N0PMS-1"), call("K7ABC"), 0, 0,
                                      /*pf=*/true, QByteArray("0")));
    CHECK(delivered == QByteArray("0") && link.recvSeq() == 1,
          "a REJ peer must retransmit the later frames");
}

// A duplicate whose N(R) frees our send window must not leave queued data
// stranded. The duplicate handler acknowledged the repeat and returned without
// pumping, so with nothing outstanding and T1 stopped there was nothing left to
// start the next segment: the mailbox sat silent with 516 bytes queued for the
// full 126 s until T3 shook it loose. Observed live 2026-07-31 — "it just
// stopped sending".
static void testDuplicateDoesNotStrandQueuedData()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    link.setPaclen(64);

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            sent.append(*f);
    });

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));

    // A multi-segment reply: one frame goes out, the rest waits on the window.
    link.sendData(QByteArray(200, 'M'));
    CHECK(link.unacked() == 1, "window=1 puts one frame in flight");
    CHECK(link.sendQueueBytes() > 0, "the rest is queued");

    // The peer's I-frame arrives in sequence and is accepted.
    link.onFrameReceived(Frame::makeI(call("N0PMS-1"), call("K7ABC"), 0, 0,
                                      /*pf=*/true, QByteArrayLiteral("H\r")));

    // Now the SAME frame again — a duplicate, because its ack was lost — and
    // this time its N(R) acknowledges our outstanding segment.
    sent.clear();
    link.onFrameReceived(Frame::makeI(call("N0PMS-1"), call("K7ABC"), 0, /*nr=*/1,
                                      /*pf=*/true, QByteArrayLiteral("H\r")));

    CHECK(link.stats().iDuplicate >= 1, "the repeat is recognised as a duplicate");
    CHECK(link.unacked() == 1,
          "the freed window is immediately refilled from the queue, not left idle");
    bool sentData = false;
    for (const Frame& f : sent)
        if (f.type == FrameType::I) sentData = true;
    CHECK(sentData, "the next queued segment goes out on the duplicate's acknowledgement");
}

// The same guarantee, stated structurally: a connected link may never come to
// rest with the window free and data still queued.
static void testNeverIdleWithQueuedData()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    link.setPaclen(64);
    QObject::connect(&link, &Ax25Connection::sendFrame, [](const QByteArray&) {});

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    link.sendData(QByteArray(300, 'M')); // five segments at paclen 64

    // Walk the whole reply out, acknowledging one frame at a time the way a
    // half-duplex peer does. After every single exchange the invariant holds.
    for (int i = 0; i < 6 && link.isConnected(); ++i) {
        const bool queued = link.sendQueueBytes() > 0;
        if (queued) {
            CHECK(link.unacked() > 0,
                  "with data queued the link always has a frame in flight");
        }
        link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                          FrameType::RR, (i + 1) % 8, false, false));
    }
    CHECK(link.sendQueueBytes() == 0, "the whole reply drains");
}

// Pins the post-switch safety net specifically. It has to be reached through a
// branch that acknowledges but does NOT pump on its own, or the test passes with
// the net removed — the RR handler and the duplicate handler both pump, and the
// RNR handler cannot help because peer-busy blocks pumpOutbound() anyway.
//
// The out-of-sequence branch is the one: it calls ackUpTo() at the top of the
// I-frame case, then drops the frame and (at most once) sends a REJ, and
// deliberately returns without pumping. So a gap frame whose N(R) happens to
// acknowledge our outstanding segment leaves the window free with data queued,
// and only the net can restart us. Mutating the net to `if (false)` fails here.
static void testSafetyNetCoversBranchesThatDoNotPump()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    link.setPaclen(64);

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw))
            sent.append(*f);
    });

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    link.sendData(QByteArray(200, 'M')); // four segments at paclen 64
    CHECK(link.unacked() == 1, "one segment in flight");
    CHECK(link.sendQueueBytes() > 0, "more waiting");

    // A genuine gap — V(R) is 0 and the peer sends N(S)=2 — carrying N(R)=1,
    // which acknowledges the segment we have outstanding.
    sent.clear();
    link.onFrameReceived(Frame::makeI(call("N0PMS-1"), call("K7ABC"), /*ns=*/2, /*nr=*/1,
                                      /*pf=*/true, QByteArrayLiteral("gap")));
    CHECK(link.stats().iDropped == 1 && link.stats().iBuffered == 0,
          "unnegotiated gap payload is discarded even when N(R) advances");
    CHECK(link.stats().iDuplicate == 0, "and is not mistaken for a duplicate");

    CHECK(link.unacked() == 1,
          "the acknowledged window is refilled — the link must not come to rest "
          "with data queued just because the branch that freed it does not pump");
    bool sentData = false;
    for (const Frame& f : sent)
        if (f.type == FrameType::I) sentData = true;
    CHECK(sentData, "the next segment actually goes on the air");
}

// Pins "T1 re-arms only on a real acknowledgement". Mutating the guard back to
// an unconditional startT1() must fail here: a stream of stale RRs that
// acknowledge nothing would keep pushing the deadline out, so T1 would never
// expire and no retransmission would ever happen.
static void testStaleAcksDoNotPostponeT1()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0PMS-1"));
    link.setRetryTimeoutMs(1000); // keep the test short
    QObject::connect(&link, &Ax25Connection::sendFrame, [](const QByteArray&) {});

    link.onFrameReceived(Frame::makeU(call("N0PMS-1"), call("K7ABC"),
                                      FrameType::SABM, true, true));
    link.sendData(QByteArrayLiteral("data\r"));
    CHECK(link.unacked() == 1, "a frame is outstanding");

    // Feed a stale, unpolled RR every ~250 ms for 2 s — faster than the 1000 ms
    // T1, so anything that re-arms the timer keeps it permanently ahead of the
    // deadline. N(R)=0 acknowledges nothing (V(A) is already 0), so none of
    // these is progress.
    //
    // The assertion has to land INSIDE the feeding window: wait until after it
    // and T1 fires 1000 ms past the last stale ack either way, which is exactly
    // why the first version of this test passed with the guard mutated away.
    QDeadlineTimer feeding(2000);
    while (!feeding.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        link.onFrameReceived(Frame::makeS(call("N0PMS-1"), call("K7ABC"),
                                          FrameType::RR, 0, false, false));
    }

    CHECK(link.stats().t1Timeouts > 0,
          "T1 expires on schedule while stale acknowledgements keep arriving — a "
          "frame that acknowledges nothing must not postpone the deadline");
}

// ---------------------------------------------------------------------------
// Distant-link / digipeater / AX.25 v2.2 optimizations
// ---------------------------------------------------------------------------

static void testDigipeaterHopScaling()
{
    const LinkTimingProfile vhfDirect = vhf1200();
    LinkTimingProfile vhf1 = vhf1200();
    vhf1.digiHops = 1;
    LinkTimingProfile vhf2 = vhf1200();
    vhf2.digiHops = 2;

    const int rtt0 = ax25::roundTripMs(vhfDirect, 128);
    const int rtt1 = ax25::roundTripMs(vhf1, 128);
    const int rtt2 = ax25::roundTripMs(vhf2, 128);
    CHECK(rtt1 > rtt0 + 2000, "1 VHF digipeater hop adds full forward+return store-and-forward RTT");
    CHECK(rtt2 > rtt1 + 2000, "2 VHF digipeater hops add a second full store-and-forward RTT");
    CHECK(ax25::recommendedT1Ms(vhf1, 128) > 8000, "1-hop VHF T1 comfortably clears digipeated RTT");

    LinkTimingProfile hf1 = hf300();
    hf1.digiHops = 1;
    CHECK(ax25::roundTripMs(hf1, 64) > 15000, "1-hop HF 300 RTT exceeds 15 s");
    CHECK(ax25::recommendedT1Ms(hf1, 64) > 22000, "1-hop HF 300 T1 exceeds 22 s");

    // connectTo() automatically scales T1 for via.size() hops and restores on disconnect.
    Ax25Connection link;
    link.setLocalAddress(call("N0AAA"));
    link.setLinkProfile(vhf1200());
    link.setPaclen(128);
    link.applyRecommendedTimers();
    const int directT1 = link.retryTimeoutMs();
    QObject::connect(&link, &Ax25Connection::sendFrame, [](const QByteArray&) {});

    link.connectTo(call("N0BBB"), {call("WIDE1-1")});
    CHECK(link.retryTimeoutMs() > directT1 + 3000,
          "connectTo() via 1 digipeater automatically scales T1 for store-and-forward hops");
    link.reset();
    CHECK(link.retryTimeoutMs() == directT1, "reset() restores direct-link T1");
}

static void testInboundDigipeatedSabmReversesPath()
{
    Ax25Connection pms;
    pms.setLocalAddress(call("N0PMS-1"));
    pms.setLinkProfile(vhf1200());
    pms.setPaclen(128);
    pms.applyRecommendedTimers();
    const int directT1 = pms.retryTimeoutMs();

    QVector<Frame> sent;
    QObject::connect(&pms, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw)) {
            sent.append(*f);
        }
    });

    Frame sabm = Frame::makeU(call("N0PMS-1"), call("K7DIST"), FrameType::SABM, true, true);
    Address d1 = call("DIGI1-1");
    d1.hasBeenRepeated = true;
    Address d2 = call("DIGI2-2");
    d2.hasBeenRepeated = true;
    sabm.via = {d1, d2};

    pms.onFrameReceived(sabm);
    CHECK(pms.isConnected(), "inbound digipeated SABM connects");
    const int twoHopT1 = pms.retryTimeoutMs();
    pms.setLinkProfile(vhf1200());
    pms.applyRecommendedTimers();
    CHECK(pms.linkProfile().digiHops == 2 && pms.retryTimeoutMs() == twoHopT1,
          "refreshing an active profile preserves both digipeater hops and T1");
    CHECK(sent.size() == 1 && sent.first().type == FrameType::UA, "UA sent");
    CHECK(sent.first().via.size() == 2
              && sent.first().via.at(0) == call("DIGI2-2")
              && sent.first().via.at(1) == call("DIGI1-1")
              && !sent.first().via.at(0).hasBeenRepeated
              && !sent.first().via.at(1).hasBeenRepeated,
          "UA reverses inbound digipeater path and clears H-bits");
    CHECK(pms.retryTimeoutMs() > directT1 + 6000,
          "inbound 2-hop digipeated SABM scales T1 for 2 hops");
}

static void testAdaptiveT1AndBackoff()
{
    // Pure arithmetic backoff + jitter bounds.
    const int b0 = ax25::backoffT1Ms(5000, 0, 0.0, false);
    const int b1 = ax25::backoffT1Ms(5000, 1, 0.0, false);
    const int b2 = ax25::backoffT1Ms(5000, 2, 0.0, false);
    const int b4 = ax25::backoffT1Ms(5000, 4, 0.0, false);
    const int b8 = ax25::backoffT1Ms(5000, 8, 0.0, false);
    CHECK(b0 == 5000, "retry 0 is 1.0x");
    CHECK(b1 == 7500, "retry 1 is 1.5x");
    CHECK(b2 == 10000, "retry 2 is 2.0x");
    CHECK(b4 == 15000 && b8 == 15000, "backoff caps cleanly at 3.0x");
    CHECK(ax25::backoffT1Ms(5000, 1, -1.0, false) == 6750 && ax25::backoffT1Ms(5000, 1, 1.0, false) == 8250,
          "jitter spans +/-10%");

    CHECK(ax25::backoffT1Ms(5000, 1, 0.0, true) == 5750
              && ax25::backoffT1Ms(5000, 8, 0.0, true) == 7500
              && ax25::backoffT1Ms(1000, 1, 0.0, true) == 1150,
          "direct VHF uses a smaller backoff and keeps a manual 1 s base");

    // Live connection backoff on retries (HF 300 uses 1.5x..3.0x QSB backoff).
    Ax25Connection link;
    link.setLocalAddress(call("N0AAA"));
    link.setLinkProfile(hf300());
    link.setRetryTimeoutMs(1000);
    link.setDeterministicJitterForTest(0.0);
    QObject::connect(&link, &Ax25Connection::sendFrame, [](const QByteArray&) {});

    link.connectTo(call("N0BBB"));
    CHECK(link.effectiveT1Ms() == 1000, "initial T1 equals base");
    const bool retried = spinUntil([&] { return link.retries() >= 1; }, 2500);
    CHECK(retried, "first T1 timeout fires");
    CHECK(link.effectiveT1Ms() == 1500, "HF effective T1 backs off to 1.5x on retry 1");

    // Direct VHF 1200 uses gentler backoff (+15% per retry, capped at 1.5x) so
    // interactive BBS sessions never stall for 15-18 s between retries.
    Ax25Connection vhfLink;
    vhfLink.setLocalAddress(call("KI6BCJ-7"));
    vhfLink.setLinkProfile(vhf1200());
    vhfLink.setRetryTimeoutMs(1000);
    vhfLink.setDeterministicJitterForTest(0.0);
    QObject::connect(&vhfLink, &Ax25Connection::sendFrame, [](const QByteArray&) {});
    vhfLink.connectTo(call("SJVBBS-1"));
    const bool vhfRetried = spinUntil([&] { return vhfLink.retries() >= 1; }, 2500);
    CHECK(vhfRetried, "VHF first T1 timeout fires");
    CHECK(vhfLink.effectiveT1Ms() == 1150,
          "direct VHF 1200 backs off gently to 1.15x on retry 1 (not 1.5x)");
}

static void testDeferredUnpolledRejViaT2()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0AAA"));
    link.setDeferUnpolledReject(true);
    link.setAckDelayMs(250);

    QVector<Frame> sent;
    QByteArray rx;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw)) {
            sent.append(*f);
        }
    });
    QObject::connect(&link, &Ax25Connection::dataReceived,
                     [&](const QByteArray& d) { rx += d; });

    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::SABM, true, true));
    sent.clear();

    // 4-frame burst: frame 0 lost, 1 (P=0), 2 (P=0), 3 (P=1).
    link.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 1, 0, false, QByteArray("B")));
    link.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 2, 0, false, QByteArray("C")));
    CHECK(sent.isEmpty(), "no REJ keyed mid-burst on unpolled P=0 gap frames");

    link.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 3, 0, true, QByteArray("D")));
    CHECK(sent.size() == 1 && sent.first().type == FrameType::REJ
              && sent.first().nr == 0 && sent.first().pollFinal,
          "polled end-of-burst frame emits single REJ(N(R)=0, F=1)");

    // REJ requests go-back-N. The peer resends the entire burst.
    for (int i = 0; i < 4; ++i) {
        link.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), i, 0,
                                          i == 3, QByteArray(1, static_cast<char>('A' + i))));
    }
    CHECK(rx == QByteArray("ABCD"), "go-back-N delivers each payload exactly once");
    CHECK(link.recvSeq() == 4, "V(R) advances to 4");

    // Unpolled burst ending without P=1: T2 fires and emits deferred REJ.
    sent.clear();
    link.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 5, 0, false, QByteArray("F")));
    CHECK(sent.isEmpty(), "unpolled gap defers REJ to T2");
    const bool t2Rej = spinUntil([&] { return link.stats().rejSent >= 2; }, 1500);
    CHECK(t2Rej, "T2 timeout emits the deferred REJ once burst goes idle");
}

static void testReplayAcrossWrapAndNegotiatedWindow()
{
    const auto local = call("N0AAA");
    const auto peer = call("N0BBB");
    Ax25Connection link;
    link.setLocalAddress(local);
    QByteArray stream;
    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::dataReceived,
                     [&](const QByteArray& bytes) { stream.append(bytes); });
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (const auto f = Frame::decode(raw)) { sent.append(*f); }
    });
    const auto open = [&] {
        link.reset();
        link.onFrameReceived(Frame::makeU(local, peer, FrameType::SABM, true, true));
        stream.clear();
        sent.clear();
    };
    const auto receive = [&](int ns, char byte, bool poll = false) {
        link.onFrameReceived(Frame::makeI(local, peer, ns, 0, poll, QByteArray(1, byte)));
    };
    const auto negotiate = [&](int window) {
        ax25::XidParams params;
        params.srejSupported = true;
        params.rxWindow = window;
        auto xid = Frame::makeU(local, peer, FrameType::XID, true, true);
        xid.info = ax25::encodeXidInfo(params);
        link.onFrameReceived(xid);
        sent.clear();
    };
    open();
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < 5; ++i) {
            receive(i, static_cast<char>('a' + i), i == 4);
        }
    }
    receive(5, 'F');
    receive(6, 'G');
    receive(7, 'H');
    receive(0, 'I', true);
    CHECK(stream == "abcdeFGHI" && link.recvSeq() == 1,
          "a lost RR and replay of 0..4 cannot substitute old 0 for new 0 after wrap");
    CHECK(link.stats().iBuffered == 0, "no reorder retention before XID");

    open();
    negotiate(4);
    receive(1, 'B');
    receive(2, 'C');
    receive(3, 'D', true);
    CHECK(stream.isEmpty() && link.stats().iBuffered == 3 && !sent.isEmpty()
              && sent.first().type == FrameType::SREJ && sent.first().nr == 0,
          "negotiated SREJ retains the three successors and requests the missing frame");
    receive(0, 'A', true);
    CHECK(stream == "ABCD" && link.recvSeq() == 4, "the contiguous receive window drains in order");
    sent.clear();
    receive(2, 'C');
    CHECK(sent.isEmpty(), "an unpolled duplicate does not interrupt the retransmitted burst");
    receive(3, 'D', true);
    CHECK(stream == "ABCD" && sent.size() == 1 && sent.first().type == FrameType::RR
              && sent.first().pollFinal && sent.first().nr == 4, "one final RR for duplicate burst");

    open();
    negotiate(2);
    receive(2, 'x', true);
    receive(0, 'A');
    receive(1, 'B');
    receive(2, 'C', true);
    CHECK(stream == "ABC" && link.stats().iBuffered == 0, "V(R)+k is outside the negotiated window");
    open();
    negotiate(7);
    receive(4, 'x');
    CHECK(link.stats().iBuffered == 0, "modulo-8 never retains the ambiguous half-ring slot");
}

static void testBusyClearRetryBudget()
{
    const auto local = call("N0AAA");
    const auto peer = call("N0BBB");
    for (bool final : {false, true}) {
        Ax25Connection link;
        link.setLocalAddress(local);
        link.setMaxRetries(2);
        link.setPaclen(16);
        int sent = 0;
        QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
            if (const auto f = Frame::decode(raw); f && f->type == FrameType::I) { ++sent; }
        });
        link.onFrameReceived(Frame::makeU(local, peer, FrameType::SABM, true, true));
        link.sendData(QByteArray(32, 'A'));
        const auto toggle = [&](int nr) {
            link.onFrameReceived(Frame::makeS(local, peer, FrameType::RNR, nr, final, false));
            link.onFrameReceived(Frame::makeS(local, peer, FrameType::RR, nr, final, false));
        };
        toggle(0);
        toggle(0);
        CHECK(link.isConnected() && sent == 3, "first I-frame has two busy-clear retries");
        link.onFrameReceived(Frame::makeS(local, peer, FrameType::RR, 1, true, false));
        toggle(1);
        toggle(1);
        CHECK(link.isConnected() && sent == 6, "real progress replenishes the recovery budget");
        toggle(1);
        CHECK(!link.isConnected() && sent == 6, "RNR/RR cycles cannot bypass N2, even with F=1");
    }
}

static void testNegotiatedTransmitLimits()
{
    const auto local = call("N0AAA");
    const auto peer = call("N0BBB");
    Ax25Connection link;
    link.setLocalAddress(local);
    link.setWindow(4);
    link.setPaclen(128);
    link.onFrameReceived(Frame::makeU(local, peer, FrameType::SABM, true, true));
    ax25::XidParams limits;
    limits.rxPaclenBytes = 32;
    limits.rxWindow = 1;
    auto xid = Frame::makeU(local, peer, FrameType::XID, true, true);
    xid.info = ax25::encodeXidInfo(limits);
    link.onFrameReceived(xid);
    int packets = 0;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (const auto f = Frame::decode(raw); f && f->type == FrameType::I) {
            ++packets;
            CHECK(f->info.size() == 32, "negotiated receive size bounds each outgoing frame");
        }
    });
    link.sendData(QByteArray(32 * 10, 'P'));
    for (int i = 1; i <= 10; ++i) {
        CHECK(link.unacked() == 1, "peer receive window limits outstanding frames");
        if (i == 6) {
            link.setAdaptivePaclenEnabled(false);
            link.setPaclen(128);
        }
        link.onFrameReceived(Frame::makeS(local, peer, FrameType::RR, i % 8, true, false));
    }
    CHECK(packets == 10 && link.unacked() == 0 && link.effectivePaclen() == 32,
          "clean ACK growth and manual refresh both retain the negotiated size");
    link.reset();
    CHECK(link.effectivePaclen() == 128, "disconnect clears session limits");
}

static void testDeepRouteAndPacing()
{
    const auto local = call("N0AAA");
    const auto peer = call("N0BBB");
    Ax25Connection link;
    link.setLocalAddress(local);
    link.setLinkProfile(hf300());
    link.setPaclen(64);
    link.applyRecommendedTimers();
    auto open = Frame::makeU(local, peer, FrameType::SABM, true, true);
    open.via = {call("DIGI1"), call("DIGI2"), call("DIGI3"), call("DIGI4"), call("DIGI5")};
    for (auto& hop : open.via) { hop.hasBeenRepeated = true; }
    link.onFrameReceived(open);
    CHECK(link.expectedRoundTripMs() * 1.15 > ax25::kAx25MaxT1Ms, "route exceeds timer cap");
    link.sendData("HF");
    link.onFrameReceived(Frame::makeS(local, peer, FrameType::RR, 1, true, false));
    CHECK(link.stats().rttSamples == 1 && link.retryTimeoutMs() == ax25::kAx25MaxT1Ms,
          "first ACK on five-hop HF clamps the model floor before adapting T1");

    link.reset();
    link.setExternalTxPacing(true);
    link.setRetryTimeoutMs(1000);
    QByteArray current;
    QObject::connect(&link, &Ax25Connection::sendFrame,
                     [&](const QByteArray& raw) { current = raw; });
    link.onFrameReceived(Frame::makeU(local, peer, FrameType::SABM, true, true));
    link.sendData("RTT");
    link.notifyTxStarted(current);
    link.notifyTxCompleted(current);
    AetherTest::pumpFor(80);
    link.notifyTxStarted(Frame::makeS(peer, local, FrameType::RR, 0, false, false).encode());
    link.onFrameReceived(Frame::makeS(local, peer, FrameType::RR, 1, true, false));
    CHECK(link.stats().rttLastMs >= 70, "an unrelated key-up cannot shorten the measured RTT");
    CHECK(link.smoothedRttMs() == link.stats().rttLastMs
              && link.rttVarianceMs() == 0.25 * link.smoothedRttMs(),
          "a fresh link seeds RTTVAR with a quarter of its first clean sample");
    link.onFrameReceived(Frame::makeS(local, peer, FrameType::RNR, 1, false, false));
    link.sendData("queued");
    CHECK(spinUntil([&] { return link.stats().t1Timeouts > 0; }, 2300),
          "busy peer is polled on T1 without waiting for a stale TX completion");
}

static void testPeerIsolationAndStateGuards()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0AAA"));
    QVector<Frame> sent;
    QByteArray rx;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw)) {
            sent.append(*f);
        }
    });
    QObject::connect(&link, &Ax25Connection::dataReceived,
                     [&](const QByteArray& d) { rx += d; });

    // While Connecting to N0BBB, a SABM from third-party N9INTR must get DM, not hijack.
    link.connectTo(call("N0BBB"));
    sent.clear();
    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N9INTR"), FrameType::SABM, true, true));
    CHECK(link.state() == Ax25Connection::State::Connecting
              && link.remoteAddress() == call("N0BBB"),
          "third-party SABM does not hijack Connecting state");
    CHECK(sent.size() == 1 && sent.first().type == FrameType::DM
              && sent.first().dest == call("N9INTR"),
          "third-party SABM answered with DM");

    // Stale I-frame with N(R) != 0 must NOT falsely adopt during Connecting.
    link.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), 5, 3, true, QByteArray("stale")));
    CHECK(link.state() == Ax25Connection::State::Connecting,
          "lost-UA adoption rejects stale frame with N(R) != 0");

    // Connect cleanly to N0BBB.
    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::UA, true, false));
    CHECK(link.isConnected(), "connected to N0BBB");
    link.sendData(QByteArray("hello\r"));
    sent.clear();

    // Third-party DM, FRMR, RR, and I must not disrupt N0BBB session.
    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N9INTR"), FrameType::DM, false, false));
    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N9INTR"), FrameType::FRMR, false, false));
    link.onFrameReceived(Frame::makeS(call("N0AAA"), call("N9INTR"), FrameType::RR, 1, true, false));
    link.onFrameReceived(Frame::makeI(call("N0AAA"), call("N9INTR"), 0, 1, true, QByteArray("evil")));
    CHECK(link.isConnected(), "third-party DM/FRMR/RR/I cannot drop active session");
    CHECK(link.unacked() == 1, "third-party RR/I cannot acknowledge our peer's window");
    CHECK(rx.isEmpty(), "third-party I-frame payload is never delivered");
}

static void testRnrBusyPollingAndTimerRecovery()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0AAA"));
    link.setRetryTimeoutMs(1000);
    link.setDeterministicJitterForTest(0.0);

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw)) {
            sent.append(*f);
        }
    });

    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::SABM, true, true));
    link.sendData(QByteArray("frame0\r"));
    sent.clear();

    // Peer sends RNR(N(R)=0): frame 0 still unacked, peer is busy.
    link.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::RNR, 0, false, false));
    const bool rnrPolled = spinUntil([&] { return !sent.isEmpty(); }, 2500);
    CHECK(rnrPolled, "T1 fires while peer is busy (RNR)");
    CHECK(!sent.isEmpty() && sent.first().type == FrameType::RR && sent.first().pollFinal
              && sent.first().command,
          "RNR T1 timeout sends RR(P=1) enquiry, never blasts I-frames at busy peer");
    CHECK(link.stats().iResent == 0, "zero I-frames sent while peer busy");

    // Peer clears RNR with RR(N(R)=1, F=1) -> window clears cleanly.
    link.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::RR, 1, true, false));
    CHECK(link.unacked() == 0, "clearing RR acknowledges frame 0");

    // Now test AX.25 v2.2 Timer Recovery saving a lost RR ack on a bulky (>= 64 B)
    // I-frame without resending the whole payload.
    const QByteArray bulkyPayload(80, 'X');
    link.sendData(bulkyPayload);
    sent.clear();
    const bool trPolled = spinUntil([&] { return link.stats().timerRecoveryPolls >= 1; }, 2500);
    CHECK(trPolled, "first T1 timeout on bulky I-frame enters Timer Recovery with RR(P=1) probe");
    CHECK(link.stats().iResent == 0, "Timer Recovery probe avoids immediately resending bulky I-frame");
    CHECK(!sent.isEmpty() && sent.first().type == FrameType::RR && sent.first().pollFinal,
          "Timer Recovery emits RR(P=1)");

    // Peer already had frame 1 and answers RR(N(R)=2, F=1) -> done with 0 I-frame resends!
    link.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::RR, 2, true, false));
    CHECK(link.unacked() == 0 && link.stats().iResent == 0,
          "lost-RR recovered via short RR(P=1) probe with zero I-frame retransmissions");

    // Short single commands (< 64 B, e.g. "r 20326\r") retransmit directly with
    // P=1 on T1 expiry instead of wasting a full round on an RR(P=1) probe.
    const quint32 probesBeforeShort = link.stats().timerRecoveryPolls;
    link.sendData(QByteArray("r 20326\r"));
    sent.clear();
    const bool shortResent = spinUntil([&] { return link.stats().iResent >= 1; }, 2500);
    CHECK(shortResent, "short command (<64 B) retransmits I-frame directly on first T1 expiry");
    CHECK(link.stats().timerRecoveryPolls == probesBeforeShort,
          "short command does not waste a retry round on RR(P=1) Timer Recovery probe");
    CHECK(!sent.isEmpty() && sent.first().type == FrameType::I && sent.first().pollFinal,
          "direct short-command retransmit carries P=1");
    link.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::RR, 3, true, false));
    CHECK(link.unacked() == 0, "short command acked cleanly");

    // RNR with empty send window (outstanding==0) + newly queued sendData() must still
    // poll on T1 rather than freezing for T3 (60-300 s).
    sent.clear();
    link.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::RNR, 3, false, false));
    link.sendData(QByteArray("queued-while-busy\r"));
    CHECK(link.unacked() == 0 && link.sendQueueBytes() > 0, "data held while peer busy");
    const bool busyQueuedPolled = spinUntil([&] {
        for (const Frame& f : sent) {
            if (f.type == FrameType::RR && f.pollFinal && f.command) {
                return true;
            }
        }
        return false;
    }, 2500);
    CHECK(busyQueuedPolled, "RNR with empty window + queued data polls RR(P=1) on T1");
}

static void testExternalTxPacingReArmsT1()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0AAA"));
    link.setRetryTimeoutMs(1000);
    link.setDeterministicJitterForTest(0.0);
    link.setExternalTxPacing(true);
    QByteArray pending;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        pending = raw;
    });

    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::SABM, true, true));
    link.sendData(QByteArray("paced\r"));

    // An unrelated manual transmission has no queued frame identity.
    link.notifyTxStarted({});
    link.notifyTxCompleted({});
    // Hold in simulated CSMA/FIFO queue for 1200 ms (> 1000 ms T1): T1 must NOT fire early!
    QDeadlineTimer fifoHold(1200);
    while (!fifoHold.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    CHECK(link.stats().t1Timeouts == 0,
          "external TX pacing prevents premature T1 expiry while frame waits in FIFO/CSMA");

    // Radio keys and completes TX -> T1 now arms cleanly and expires ~1000 ms later.
    link.notifyTxStarted(pending);
    link.notifyTxCompleted(pending);
    const bool expiredAfterTx = spinUntil([&] { return link.stats().t1Timeouts >= 1; }, 2200);
    CHECK(expiredAfterTx, "notifyTxCompleted() re-arms T1 so timeout fires on schedule after TX");
}

static void testSrejXidAndTestFrames()
{
    // Wire round-trip for SREJ, XID (with params), and TEST.
    ax25::XidParams xp;
    xp.srejSupported = true;
    xp.rxPaclenBytes = 64;
    xp.rxWindow = 4;
    xp.t1Ms = 8000;
    xp.n2Retries = 12;
    const QByteArray xidBytes = ax25::encodeXidInfo(xp);
    // External wire fixtures, independent of the encoder under test. Figure
    // 4.6 advertises both REJ methods and modulo 128 in 86 A8 02.
    const auto example = ax25::decodeXidInfo(QByteArray::fromHex("8280000902020020030386a802"));
    CHECK(example && example->rejSupported && example->srejSupported
              && example->mod128 && !example->mod8 && example->halfDuplex,
          "AX.25 figure 4.6 optional functions have the specified octet order");
    CHECK(xidBytes.mid(4) == QByteArray::fromHex("02022100030386a4020602020008010409021f400a010c"),
          "half-duplex ABM, REJ/SREJ, mod-8, TEST, FCS and size fields match wire bytes");
    CHECK(!ax25::decodeXidInfo(QByteArray::fromHex("82800004030286a4")),
          "a truncated optional-functions field cannot negotiate SREJ");
    CHECK(!ax25::decodeXidInfo(QByteArray::fromHex("8280000103")),
          "a dangling XID parameter identifier is rejected");
    const auto decodedXp = ax25::decodeXidInfo(xidBytes);
    CHECK(decodedXp.has_value() && decodedXp->srejSupported
              && decodedXp->rxPaclenBytes == 64 && decodedXp->rxWindow == 4
              && decodedXp->t1Ms == 8000 && decodedXp->n2Retries == 12,
          "XID parameters encode and decode round-trip cleanly");

    Frame srej = Frame::makeS(call("N0BBB"), call("N0AAA"), FrameType::SREJ, 3, true, false);
    const auto decSrej = Frame::decode(srej.encode());
    CHECK(decSrej.has_value() && decSrej->type == FrameType::SREJ
              && decSrej->nr == 3 && decSrej->pollFinal,
          "SREJ encodes and decodes cleanly");

    // Connected link: XID negotiates SREJ; inbound SREJ retransmits ONLY single requested frame!
    Ax25Connection link;
    link.setLocalAddress(call("N0AAA"));
    link.setWindow(4);
    link.setPaclen(16);

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw)) {
            sent.append(*f);
        }
    });

    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::SABM, true, true));
    sent.clear();

    // Inbound XID command enables SREJ and draws XID response.
    Frame xidCmd = Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::XID, true, true);
    xidCmd.info = xidBytes;
    link.onFrameReceived(xidCmd);
    CHECK(link.srejNegotiated(), "inbound XID with SREJ enables SREJ negotiation");
    CHECK(sent.size() == 1 && sent.first().type == FrameType::XID && !sent.first().command,
          "XID command answered with XID response");

    // Send 3 frames (NS=0, 1, 2); peer sends SREJ(N(R)=1, F=1) -> ONLY NS=1 resent, NS=0 acked!
    sent.clear();
    link.sendData(QByteArray(48, 'Z')); // 3 x 16B frames: NS=0, 1, 2
    CHECK(link.unacked() == 3, "window=4 puts 3 frames in flight");
    sent.clear();

    link.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::SREJ, 1, true, false));
    CHECK(sent.size() == 1 && sent.first().type == FrameType::I && sent.first().ns == 1,
          "inbound SREJ(N(R)=1) retransmits ONLY frame 1, not the whole window");
    CHECK(link.unacked() == 2, "SREJ(F=1, N(R)=1) also acknowledges frame 0");

    // Inbound TEST command echoes TEST response with same payload.
    sent.clear();
    Frame testCmd = Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::TEST, true, true);
    testCmd.info = QByteArray("ECHO-123");
    link.onFrameReceived(testCmd);
    CHECK(sent.size() == 1 && sent.first().type == FrameType::TEST
              && !sent.first().command && sent.first().info == QByteArray("ECHO-123"),
          "TEST command echoed with identical payload");
}

static void testAdaptivePaclenAndV1Handling()
{
    Ax25Connection link;
    link.setLocalAddress(call("N0AAA"));
    link.setPaclen(128);
    link.setRetryTimeoutMs(1000);
    link.setDeterministicJitterForTest(0.0);

    QVector<Frame> sent;
    QObject::connect(&link, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        if (auto f = Frame::decode(raw)) {
            sent.append(*f);
        }
    });

    link.onFrameReceived(Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::SABM, true, true));
    link.sendData(QByteArray(256, 'A'));
    CHECK(link.effectivePaclen() == 128, "starts at configured paclen");

    // Wait for 2 T1 retries -> AIMD halves effectivePaclen to 64.
    const bool twoRetries = spinUntil([&] { return link.retries() >= 2; }, 4500);
    CHECK(twoRetries, "reached 2 retries");
    CHECK(link.effectivePaclen() == 64, "adaptive PACLEN halves from 128 to 64 after 2 retries");

    // AX.25 v1.x RR(P/F=1) with both C-bits=0 while T1 is active must NOT echo spurious RR(F=1).
    sent.clear();
    Frame v1Rr = Frame::makeS(call("N0AAA"), call("N0BBB"), FrameType::RR, 1, true, true);
    v1Rr.isV1 = true;
    link.onFrameReceived(v1Rr);
    int rrEchoes = 0;
    for (const Frame& f : sent) {
        if (f.type == FrameType::RR) {
            ++rrEchoes;
        }
    }
    CHECK(rrEchoes == 0, "AX.25 v1.x RR(F=1) while T1 active does not trigger spurious RR echo");
}

// Discrete-event half-duplex RF simulation: 1-hop digipeater (RTT ~6.2 s),
// 45% channel FER, and a 35-second deep QSB fade mid-transfer.
// This fixed-seed arithmetic check contrasts a 4.6 s timeout (shorter
// than the simulated RTT) with hop scaling, jittered backoff and N2=10.
// It exercises neither the state machine nor the RF decoder.
static void testDistantLossyDigipeatedFadeSimulation()
{
    struct SimResult {
        bool completed{false};
        int txFrames{0};
        int t1Expiries{0};
        qint64 totalTimeMs{0};
    };

    auto runSim = [](bool optimized) -> SimResult {
        LinkTimingProfile prof = vhf1200();
        prof.digiHops = optimized ? 1 : 0;
        const int baseT1 = optimized ? ax25::recommendedT1Ms(prof, 128) : 4600;
        const int n2 = optimized ? ax25::kAx25DefaultRetries : 8;
        const int actualRttMs = 6200; // 1-hop digipeated VHF RTT
        const int fadeStartMs = 25000;
        const int fadeEndMs = 60000;  // 35 s deep QSB blackout

        quint32 rng = 0x12345678u;
        auto nextFloat = [&]() -> double {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            return static_cast<double>(rng & 0xFFFFu) / 65535.0;
        };

        SimResult res;
        qint64 nowMs = 0;
        int framesRemaining = 5; // 5 x 128B = 640B transfer
        int retries = 0;
        bool failed = false;

        while (framesRemaining > 0 && !failed) {
            const int curT1 = optimized
                ? ax25::backoffT1Ms(baseT1, retries, nextFloat() * 2.0 - 1.0, false)
                : baseT1;
            ++res.txFrames;

            const bool inFade = (nowMs >= fadeStartMs && nowMs < fadeEndMs);
            const bool replyInFade = ((nowMs + actualRttMs) >= fadeStartMs
                                      && (nowMs + actualRttMs) < fadeEndMs);
            // If T1 < actualRttMs, we time out & collide with the in-flight digi reply!
            const bool prematureTimeout = (curT1 < actualRttMs);
            // 45% FER on the round-trip when not in fade.
            const bool channelOk = !inFade && !replyInFade && (nextFloat() >= 0.45);

            if (!prematureTimeout && channelOk) {
                nowMs += actualRttMs;
                --framesRemaining;
                retries = 0;
            } else {
                nowMs += curT1;
                ++res.t1Expiries;
                if (++retries > n2) {
                    failed = true;
                }
            }
        }
        res.completed = !failed && framesRemaining == 0;
        res.totalTimeMs = nowMs;
        return res;
    };

    const SimResult baseline = runSim(false);
    const SimResult optimized = runSim(true);
    std::fprintf(stderr,
        "  [sim] 1-hop digi + 45%% FER + 35s QSB fade: "
        "baseline=%s (tx=%d t1=%d t=%llds) vs optimized=%s (tx=%d t1=%d t=%llds)\n",
        baseline.completed ? "OK" : "DROPPED", baseline.txFrames, baseline.t1Expiries,
        static_cast<long long>(baseline.totalTimeMs / 1000),
        optimized.completed ? "OK" : "DROPPED", optimized.txFrames, optimized.t1Expiries,
        static_cast<long long>(optimized.totalTimeMs / 1000));

    CHECK(!baseline.completed,
          "baseline static 4.6 s T1 drops on 1-hop digipeated path + 35 s QSB fade");
    CHECK(optimized.completed,
          "optimized digi-scaled T1 + backoff + N2 survives 1-hop path, 45% FER, and 35 s QSB fade");
}

void testBurstGuardT2AndFrameMatchedTxPacing()
{
    // 1. Baud-aware T2 burst guard stays above a full 256 B BPQ I-frame while <= T1/2.
    CHECK(ax25::recommendedT2Ms(4502, 1200) == 2200,
          "VHF 1200 T2 floor covers a full 256-byte peer I-frame (2200 ms)");
    CHECK(ax25::recommendedT2Ms(3667, 1200) == 1833,
          "adapted VHF T2 caps at T1/2 while staying above BPQ ~1.5 s burst gap");
    CHECK(ax25::recommendedT2Ms(12600, 300) == 4500,
          "HF 300 T2 floor stays at 4500 ms");

    // 2. T2 defers while channelBusyProvider reports peer still mid-frame.
    Ax25Connection link;
    link.setLocalAddress(call("KI6BCJ-7"));
    link.setAckDelayMs(200);
    bool channelBusy = true;
    link.setChannelBusyProvider([&] { return channelBusy; });

    QVector<QByteArray> rawSent;
    QObject::connect(&link, &Ax25Connection::sendFrame,
                     [&](const QByteArray& raw) { rawSent.append(raw); });

    link.connectTo(call("SJVBBS-1"));
    rawSent.clear();
    Frame ua;
    ua.dest = call("KI6BCJ-7");
    ua.src = call("SJVBBS-1");
    ua.type = FrameType::UA;
    ua.command = false;
    ua.pollFinal = true;
    link.onFrameReceived(ua);

    Frame i1;
    i1.dest = call("KI6BCJ-7");
    i1.src = call("SJVBBS-1");
    i1.type = FrameType::I;
    i1.command = true;
    i1.ns = 0;
    i1.nr = 0;
    i1.pollFinal = false;
    i1.info = "chunk1";
    link.onFrameReceived(i1);

    // Wait 350 ms (> T2=200 ms) while channelBusy=true: T2 must defer, 0 RRs sent.
    QDeadlineTimer busyHold(350);
    while (!busyHold.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    CHECK(rawSent.isEmpty(),
          "T2 defers RR while channelBusyProvider reports peer still mid-burst");

    // Channel clears: deferred T2 fires within ~400 ms.
    channelBusy = false;
    const bool t2FiredAfterClear = spinUntil([&] { return rawSent.size() == 1; }, 600);
    CHECK(t2FiredAfterClear,
          "deferred T2 emits coalesced RR once channelBusy clears");

    // 3. Frame-matched notifyTxCompleted: earlier RR completing must NOT clear
    //    m_t1PendingTx for a later I-frame still waiting in the TX FIFO.
    Ax25Connection paced;
    paced.setLocalAddress(call("KI6BCJ-7"));
    paced.setExternalTxPacing(true);
    paced.setRetryTimeoutMs(1000);
    paced.setAdaptiveT1Enabled(false);

    QVector<QByteArray> pacedRaw;
    QObject::connect(&paced, &Ax25Connection::sendFrame,
                     [&](const QByteArray& raw) { pacedRaw.append(raw); });

    paced.connectTo(call("SJVBBS-1"));
    const QByteArray sabmRaw = pacedRaw.last();
    paced.notifyTxStarted(sabmRaw);
    paced.notifyTxCompleted(sabmRaw);
    paced.onFrameReceived(ua);
    pacedRaw.clear();

    // Receive polled I-frame -> queues RR response (TX #1).
    i1.pollFinal = true;
    paced.onFrameReceived(i1);
    CHECK(pacedRaw.size() == 1, "polled I-frame emits RR (TX #1)");
    const QByteArray rrRaw = pacedRaw.last();
    paced.notifyTxStarted(rrRaw);

    // Operator sends command I-frame (TX #2) while RR (TX #1) is still on air.
    paced.sendData(QByteArrayLiteral("?\r"));
    CHECK(pacedRaw.size() == 2, "sendData() queues I-frame (TX #2) behind active RR");
    const QByteArray iRaw = pacedRaw.last();

    // Earlier RR finishes TX: must NOT arm short T1 for the still-queued I-frame.
    paced.notifyTxCompleted(rrRaw);
    QDeadlineTimer wrongTxHold(1200);
    while (!wrongTxHold.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    CHECK(pacedRaw.size() == 2,
          "earlier RR notifyTxCompleted(rrRaw) does not prematurely expire T1 for queued I-frame");

    // Now the actual I-frame starts and completes TX -> T1 arms cleanly and fires after ~1 s.
    paced.notifyTxStarted(iRaw);
    paced.notifyTxCompleted(iRaw);
    const bool t1FiredAfterMatchingTx = spinUntil([&] { return pacedRaw.size() == 3; }, 2200);
    CHECK(t1FiredAfterMatchingTx,
          "matching notifyTxCompleted(iRaw) arms T1 accurately after I-frame finishes TX");
}

// A connected link that records what it sends. It calls itself N0AAA.
struct TestLink {
    Ax25Connection link;
    QVector<Frame> sent;
    QVector<QByteArray> raw;

    TestLink()
    {
        link.setLocalAddress(call("N0AAA"));
        link.setDeterministicJitterForTest(0.0);
        QObject::connect(&link, &Ax25Connection::sendFrame, [this](const QByteArray& bytes) {
            raw.append(bytes);
            if (auto f = Frame::decode(bytes)) {
                sent.append(*f);
            }
        });
    }
    void open(const char* peer = "N0BBB")
    {
        link.onFrameReceived(Frame::makeU(call("N0AAA"), call(peer), FrameType::SABM, true, true));
        sent.clear();
        raw.clear();
    }
    void receiveI(int ns, int nr, bool poll, const QByteArray& info = QByteArray("x"))
    {
        link.onFrameReceived(Frame::makeI(call("N0AAA"), call("N0BBB"), ns, nr, poll, info));
    }
    void receiveS(FrameType type, int nr, bool pollFinal, bool command)
    {
        link.onFrameReceived(Frame::makeS(call("N0AAA"), call("N0BBB"), type, nr, pollFinal, command));
    }
    void negotiate(int rxWindow = 7, int rxPaclen = 256)
    {
        ax25::XidParams params;
        params.rejSupported = true;
        params.srejSupported = true;
        params.mod8 = true;
        params.rxWindow = rxWindow;
        params.rxPaclenBytes = rxPaclen;
        Frame xid = Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::XID, true, true);
        xid.info = ax25::encodeXidInfo(params);
        link.onFrameReceived(xid);
    }
    int count(FrameType type) const
    {
        return static_cast<int>(std::count_if(sent.begin(), sent.end(),
                                              [type](const Frame& f) { return f.type == type; }));
    }
    // What T1 was armed with. It is the only timer running while a frame is out.
    int t1IntervalMs() const
    {
        for (const QTimer* timer : link.findChildren<QTimer*>()) {
            if (timer->isActive()) {
                return timer->interval();
            }
        }
        return -1;
    }
};

static void testLearnedT1StaysWithItsPeer()
{
    TestLink t;
    t.link.setLinkProfile(vhf1200());
    t.link.applyRecommendedTimers();
    const int modelled = t.link.retryTimeoutMs();
    t.open("N0BBB");
    t.link.sendData("hello");
    t.receiveS(FrameType::RR, 1, true, false);
    CHECK(t.link.retryTimeoutMs() != modelled, "the first session adapts T1 to its round trips");
    t.link.reset();
    t.open("N0CCC");
    CHECK(t.link.retryTimeoutMs() == modelled,
          "a second direct session starts from the modelled T1, not the last peer's");
}

static void testDeferredRejectSurvivesOtherTraffic()
{
    for (const bool selective : {false, true}) {
        const FrameType reject = selective ? FrameType::SREJ : FrameType::REJ;
        const auto gap = [&](TestLink& t) {
            t.link.setDeferUnpolledReject(true);
            t.link.setAckDelayMs(250);
            t.open();
            if (selective) { t.negotiate(); }
            t.receiveI(0, 0, false);
            t.receiveI(2, 0, false);
            t.sent.clear();
        };

        TestLink data;
        gap(data);
        data.link.sendData("ours");
        CHECK(data.count(FrameType::I) == 1 && data.count(reject) == 0, "our data goes first");
        CHECK(spinUntil([&] { return data.count(reject) == 1; }, 1500),
              "sending data leaves the deferred reject armed");

        TestLink duplicate;
        gap(duplicate);
        duplicate.receiveI(0, 0, true);
        CHECK(duplicate.sent.size() == 1 && duplicate.sent.first().type == reject
                  && duplicate.sent.first().pollFinal && duplicate.sent.first().nr == 1,
              "a polled duplicate is answered with the pending reject, F=1");

        for (const FrameType poll : {FrameType::RR, FrameType::RNR, FrameType::REJ}) {
            TestLink polled;
            gap(polled);
            polled.receiveS(poll, 0, true, true);
            CHECK(polled.sent.size() == 1 && polled.sent.first().type == reject
                      && polled.sent.first().pollFinal && polled.sent.first().nr == 1,
                  "a poll is answered with the pending reject, F=1");
            AetherTest::pumpFor(350);
            CHECK(polled.count(reject) == 1, "the reject is not sent a second time");
        }
    }
}

static void testDroppedFrameIsRetriedWithinN2()
{
    TestLink t;
    t.link.setExternalTxPacing(true);
    t.link.setRetryTimeoutMs(1000);
    t.link.setRetryBackoffEnabled(false);
    t.link.setMaxRetries(2);
    t.open();
    t.link.sendData("paced");
    CHECK(t.t1IntervalMs() > 60000,
          "T1 outlasts the 60 s a frame may wait for a busy channel");
    t.link.notifyTxDropped(QByteArray("not ours"));
    CHECK(t.t1IntervalMs() > 60000, "another sender's dropped frame changes nothing");
    for (int attempt = 1; attempt <= 2; ++attempt) {
        const int before = static_cast<int>(t.raw.size());
        t.link.notifyTxDropped(t.raw.last());
        CHECK(spinUntil([&] { return t.raw.size() > before; }, 1800),
              "a frame the channel gate dropped is retried after T1");
        CHECK(t.link.isConnected() && t.link.retries() == attempt, "each drop uses one retry");
    }
    t.link.notifyTxDropped(t.raw.last());
    CHECK(spinUntil([&] { return !t.link.isConnected(); }, 1800),
          "N2 ends a link whose frames keep being dropped");
}

static void testQueueAheadExtendsTheWatchdog()
{
    for (const auto report : {&Ax25Connection::notifyTxStarted, &Ax25Connection::notifyTxCompleted,
                              &Ax25Connection::notifyTxDropped}) {
        TestLink t;
        t.link.setExternalTxPacing(true);
        t.open();
        t.link.sendData("paced");
        const int armedMs = t.t1IntervalMs();
        for (QTimer* timer : t.link.findChildren<QTimer*>()) {
            if (timer->isActive()) { timer->start(5000); } // most of the wait has passed
        }
        (t.link.*report)(QByteArray("another sender's frame"));
        CHECK(armedMs > 60000 && t.t1IntervalMs() == armedMs,
              "a frame leaving the queue ahead of ours restarts our wait");
    }
}

static void testAcknowledgedCopyIsWithdrawn()
{
    TestLink t;
    t.link.setExternalTxPacing(true);
    t.open();
    t.link.sendData("first");
    const QByteArray first = t.raw.last();
    CHECK(!t.link.isAcknowledged(first), "an outstanding I-frame is still needed");
    t.receiveS(FrameType::RR, 1, false, false);
    t.link.sendData("second");
    CHECK(t.link.isAcknowledged(first), "its queued copy is useless once acknowledged");
    CHECK(!t.link.isAcknowledged(t.raw.last()), "the next I-frame is still needed");
    const QByteArray poll = Frame::makeS(call("N0BBB"), call("N0AAA"), FrameType::RR, 0, true, true).encode();
    const QByteArray other = Frame::makeI(call("N0CCC"), call("N0AAA"), 0, 0, true, "x").encode();
    CHECK(!t.link.isAcknowledged(poll) && !t.link.isAcknowledged(other),
          "polls and frames for other stations are left alone");
}

static void testKeyUpShortensTheQueuedWatchdog()
{
    TestLink t;
    t.link.setExternalTxPacing(true);
    t.link.setRetryTimeoutMs(1000);
    t.open();
    t.link.sendData("paced");
    t.link.notifyTxStarted(t.raw.last());
    CHECK(t.t1IntervalMs() == 1000 + t.link.expectedIFrameAirtimeMs() + 10000,
          "once a frame keys, T1 covers its airtime and no longer the wait");
}

static void testNegotiatedLimits()
{
    TestLink small;
    small.open();
    small.negotiate(7, 1);
    small.sent.clear();
    small.link.sendData(QByteArray(200, 'a'));
    CHECK(small.sent.size() == 1 && small.sent.first().info.size() == 16,
          "a peer advertising tiny packets still gets 16-byte ones");

    TestLink xid;
    xid.open();
    xid.negotiate(7);
    const auto reply = ax25::decodeXidInfo(xid.sent.first().info);
    CHECK(reply && reply->rxWindow == 4, "we advertise a selective-repeat window of 4");

    TestLink srej;
    srej.link.setMaxRetries(3);
    srej.open();
    srej.negotiate();
    srej.link.sendData("data");
    for (int i = 0; i < 10 && srej.link.isConnected(); ++i) {
        srej.receiveS(FrameType::SREJ, 0, false, false);
    }
    CHECK(!srej.link.isConnected() && srej.link.stats().iResent == 3,
          "a peer repeating SREJ gets N2 copies, then the link ends");
}

static void testBusyPeerPolling()
{
    TestLink t;
    t.link.setRetryTimeoutMs(1000);
    t.link.setRetryBackoffEnabled(false);
    t.open();
    t.receiveS(FrameType::RNR, 0, false, false);
    t.link.sendData("queued");
    t.receiveI(0, 0, true);
    t.sent.clear();
    CHECK(spinUntil([&] { return t.count(FrameType::RR) == 1 && t.sent.first().command; }, 1800),
          "a busy peer's own data leaves our busy poll running");

    TestLink stuck;
    stuck.link.setRetryTimeoutMs(1000);
    stuck.link.setRetryBackoffEnabled(false);
    stuck.link.setMaxRetries(1);
    stuck.open();
    stuck.receiveS(FrameType::RNR, 0, false, false);
    stuck.link.sendData("queued");
    for (int i = 0; i < 6 && stuck.link.isConnected(); ++i) {
        const int before = static_cast<int>(stuck.sent.size());
        if (!spinUntil([&] { return stuck.sent.size() > before; }, 1800)) { break; }
        stuck.receiveS(FrameType::RNR, 0, true, false);
    }
    CHECK(!stuck.link.isConnected(), "a peer that stays busy is not polled forever");
}

static void testT2FollowsTheBaudRate()
{
    // Every place that resizes T2 must pass the baud rate: the recommended
    // timers, a fresh route, and T1 adapting to a measured round trip.
    for (const LinkTimingProfile& profile : {hf300(), vhf1200()}) {
        TestLink t;
        t.link.setLinkProfile(profile);
        t.link.applyRecommendedTimers();
        CHECK(t.link.ackDelayMs() == ax25::recommendedT2Ms(t.link.retryTimeoutMs(), profile.baud),
              "the recommended T2 uses the link's baud rate");
        auto open = Frame::makeU(call("N0AAA"), call("N0BBB"), FrameType::SABM, true, true);
        open.via = {call("DIGI1")};
        open.via.first().hasBeenRepeated = true;
        t.link.onFrameReceived(open);
        CHECK(t.link.ackDelayMs() == ax25::recommendedT2Ms(t.link.retryTimeoutMs(), profile.baud),
              "T2 for a new route uses the link's baud rate");
        const int routed = t.link.retryTimeoutMs();
        t.link.sendData("x");
        t.receiveS(FrameType::RR, 1, true, false);
        CHECK(t.link.retryTimeoutMs() != routed
                  && t.link.ackDelayMs() == ax25::recommendedT2Ms(t.link.retryTimeoutMs(), profile.baud),
              "T2 after T1 adapts uses the link's baud rate");
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    testFrameAirtime();
    testRecommendedT1();
    testDerivedTimersAndPaclen();
    testProfileMatchesModulatorFraming();

    testIdlePollFiresOnSilentLink();
    testIdlePollDisarmedWhileBusy();
    testRejLoopIsBounded();
    testStaleAckDoesNotRefillRetryBudget();
    testSabmeRefusedWithDm();
    testRttSamplingExcludesRetransmits();
    testSecondDisconnectDropsTheLink();
    testResetDropsSilently();
    testLostAckIsRecoveredNotDeadlocked();
    testRealGapStillUsesRejectException();
    testDuplicateDoesNotStrandQueuedData();
    testNeverIdleWithQueuedData();
    testSafetyNetCoversBranchesThatDoNotPump();
    testStaleAcksDoNotPostponeT1();

    testDigipeaterHopScaling();
    testInboundDigipeatedSabmReversesPath();
    testAdaptiveT1AndBackoff();
    testDeferredUnpolledRejViaT2();
    testReplayAcrossWrapAndNegotiatedWindow();
    testBusyClearRetryBudget();
    testNegotiatedTransmitLimits();
    testDeepRouteAndPacing();
    testPeerIsolationAndStateGuards();
    testRnrBusyPollingAndTimerRecovery();
    testExternalTxPacingReArmsT1();
    testSrejXidAndTestFrames();
    testAdaptivePaclenAndV1Handling();
    testDistantLossyDigipeatedFadeSimulation();
    testBurstGuardT2AndFrameMatchedTxPacing();
    testLearnedT1StaysWithItsPeer();
    testDeferredRejectSurvivesOtherTraffic();
    testDroppedFrameIsRetriedWithinN2();
    testQueueAheadExtendsTheWatchdog();
    testAcknowledgedCopyIsWithdrawn();
    testKeyUpShortensTheQueuedWatchdog();
    testNegotiatedLimits();
    testBusyPeerPolling();
    testT2FollowsTheBaudRate();

    if (g_failures == 0)
        std::fprintf(stderr, "ax25_link_timing_test: all checks passed\n");
    else
        std::fprintf(stderr, "ax25_link_timing_test: %d FAILURE(S)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
