// Channel access for the modem's transmit queue, and the KISS parameters a
// client may set for its own frames. Pure logic: no sockets, audio or radio.

#include "core/tnc/CsmaGate.h"
#include "core/tnc/KissFraming.h"

#include <cstdio>
#include <vector>

using namespace AetherSDR;
using Action = CsmaGate::Action;

static int g_failures = 0;

static void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    g_failures += ok ? 0 : 1;
}

static CsmaGate::Params noDraw()
{
    CsmaGate::Params p;
    p.draw = false;
    return p;
}

static void testNeverKeysIntoACarrier()
{
    CsmaGate gate(1);
    const CsmaGate::Params p = noDraw();
    bool waited = true;
    qint64 now = 0;
    while (now < CsmaGate::kMaxBusyMs) {
        const auto d = gate.evaluate(now, true, p);
        waited = waited && d.action == Action::Wait && d.waitMs > 0;
        // Other frames joining the queue ask again early. That must not add time.
        waited = waited && gate.evaluate(now, true, p).action == Action::Wait;
        now += d.waitMs;
    }
    check(waited, "a frame waits out a busy channel for 60 s");
    check(now == CsmaGate::kMaxBusyMs
              && gate.evaluate(now, true, p).action == Action::Drop,
          "the frame is dropped at 60 s, not sent");
    gate.finishFrame();
    check(gate.evaluate(now, true, p).action == Action::Wait,
          "the next frame gets its own 60 s");
}

static void testGapAfterTheChannelClears()
{
    CsmaGate gate(1);
    CsmaGate::Params p = noDraw();
    p.dwaitMs = 200;
    gate.evaluate(1000, true, p);
    const auto first = gate.evaluate(1100, false, p);
    check(first.action == Action::Wait && first.waitMs == 200, "a gap follows a busy channel");
    check(gate.evaluate(1299, false, p).action == Action::Wait, "the gap runs its full length");
    check(gate.evaluate(1300, false, p).action == Action::Key, "the frame keys after the gap");
    gate.finishFrame();
    gate.noteFrameReceived(5000);
    check(gate.evaluate(5100, false, p).waitMs == 100, "a received frame starts the same gap");
    gate.evaluate(5150, true, p);
    check(gate.evaluate(5250, false, p).action == Action::Wait,
          "a channel that turns busy during the gap starts a new one");
}

static void testPersistence()
{
    int keyedAtOnce = 0;
    for (quint32 seed = 0; seed < 4000; ++seed) {
        CsmaGate gate(seed);
        keyedAtOnce += gate.evaluate(0, false, {}).action == Action::Key ? 1 : 0;
    }
    check(keyedAtOnce > 850 && keyedAtOnce < 1150,
          "an idle channel still draws: about 1 frame in 4 keys in the first slot");

    CsmaGate::Params always;
    always.persistence = 255;
    CsmaGate::Params never;
    never.persistence = -1;
    CsmaGate gate(1);
    check(gate.evaluate(0, false, always).action == Action::Key, "P=255 keys at once");
    gate.finishFrame();
    int deferrals = 0;
    qint64 now = 0;
    for (;;) {
        const auto d = gate.evaluate(now, false, never);
        if (d.action == Action::Key) { break; }
        ++deferrals;
        // A frame queued mid-slot asks again. It must not use up another draw.
        if (gate.evaluate(now + 10, false, never).waitMs != d.waitMs - 10) { deferrals = -1000; }
        now += d.waitMs;
    }
    check(deferrals == CsmaGate::kMaxDeferrals, "a frame defers once per slot, up to the limit");

    CsmaGate digi(1);
    check(digi.evaluate(0, false, noDraw()).action == Action::Key, "a digipeat never draws");

    CsmaGate a;
    CsmaGate b;
    bool differ = false;
    for (int i = 0; i < 200 && !differ; ++i) {
        differ = a.evaluate(0, false, {}).action != b.evaluate(0, false, {}).action;
        a.finishFrame();
        b.finishFrame();
    }
    check(differ, "two freshly started stations draw differently");
}

static void testKissParameters()
{
    kiss::TxParameters p;
    check(!p.txDelayMs && !p.txTailMs && !p.slotTimeMs && !p.persistence && !p.fullDuplex,
          "a new client starts with the modem's own settings");
    check(p.apply(kiss::kCmdTxDelay, QByteArray(1, 30)) && p.txDelayMs == 300
              && p.apply(kiss::kCmdPersistence, QByteArray(1, '\xC8')) && p.persistence == 200
              && p.apply(kiss::kCmdSlotTime, QByteArray(1, 5)) && p.slotTimeMs == 50
              && p.apply(kiss::kCmdTxTail, QByteArray(1, 7)) && p.txTailMs == 70
              && p.apply(kiss::kCmdFullDuplex, QByteArray(1, 1)) && p.fullDuplex,
          "each KISS parameter is stored in its own field");
    check(p.apply(kiss::kCmdSlotTime, QByteArray(1, 0)) && p.slotTimeMs == 10
              && p.apply(kiss::kCmdTxTail, QByteArray(1, '\xFF')) && p.txTailMs == 500,
          "slot time and tail stay within usable limits");
    const kiss::TxParameters before = p;
    check(!p.apply(kiss::kCmdTxDelay, {}) && !p.apply(kiss::kCmdSetHardware, QByteArray(1, 1))
              && p.txDelayMs == before.txDelayMs,
          "an empty or unrelated command changes nothing");
}

int main()
{
    testNeverKeysIntoACarrier();
    testGapAfterTheChannelClears();
    testPersistence();
    testKissParameters();
    return g_failures == 0 ? 0 : 1;
}
