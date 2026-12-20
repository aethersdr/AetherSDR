// SPLIT on a radio with one receiver per pan (#7669). The Hermes-Lite 2 cannot
// add a second slice to a pan, but it can open a second receiver with its own
// pan and move transmit to it. The policy picks that route; SPLIT then opens
// the receiver, tunes it to the TX frequency, makes it the TX slice, and closes
// its pan again when split ends. Pure policy, plus a source pin on the
// MainWindow wiring, which no test target links. No radio, no sockets.

#include "gui/SplitEntryPolicy.h"

#include <QByteArray>
#include <QFile>
#include <QString>

#include <cstdio>

using namespace AetherSDR;
using SplitEntryPolicy::Inputs;
using SplitEntryPolicy::Refusal;
using SplitEntryPolicy::Route;

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    failures += ok ? 0 : 1;
}

// A Flex: independent slices on a pan.
Inputs flex()
{
    Inputs in;
    in.connected = true;
    in.canTransmit = true;
    in.canCreateSlices = true;
    in.canCreatePan = true;
    in.slices = 1;
    in.maxSlices = 4;
    in.rxSliceExists = true;
    return in;
}

// An HL2 as Hl2Backend::capabilities() declares it: no slice creation, native
// pan creation, split on a new receiver declared, maxSlices the receiver ceiling.
Inputs hl2()
{
    Inputs in = flex();
    in.canCreateSlices = false;
    in.canSplitOnNewReceiver = true;
    return in;
}

// An Icom (IC-7610/7851/7760): the same slice and pan shape as an HL2, but its
// backend does not declare split on a new receiver.
Inputs icom()
{
    Inputs in = hl2();
    in.canSplitOnNewReceiver = false;
    return in;
}

bool is(SplitEntryPolicy::Decision d, Route route, Refusal refusal)
{
    return d.route == route && d.refusal == refusal;
}

QByteArray body(const QByteArray& code, const QByteArray& signature)
{
    const qsizetype at = code.indexOf(signature);
    return at < 0 ? QByteArray() : code.mid(at, code.indexOf("\n}\n", at) - at);
}

QByteArray readSource(const char* path, bool& ok)
{
    QFile file(QStringLiteral(AETHER_SOURCE_DIR) + QLatin1Char('/') + QLatin1String(path));
    ok = ok && file.open(QIODevice::ReadOnly);
    return file.readAll();
}

} // namespace

int main()
{
    using SplitEntryPolicy::decide;

    // ── The policy ──────────────────────────────────────────────────────────
    check(is(decide(flex()), Route::SliceOnSamePan, Refusal::None),
          "Flex: split adds a TX slice on the RX slice's pan, as before");
    check(is(decide(hl2()), Route::ReceiverOnNewPan, Refusal::None),
          "HL2: split opens a second receiver on its own pan");

    check(is(decide(icom()), Route::Refused, Refusal::Unsupported),
          "Icom shape without the declaration: split is unsupported, as before #7669");
    {
        Inputs in = icom();
        in.slices = 4;
        in.txMoveRefusedWhileKeyed = true;
        check(is(decide(in), Route::Refused, Refusal::Unsupported),
              "Icom shape: 'cannot split' wins over every later refusal");
    }
    {
        Inputs in = flex();
        in.canSplitOnNewReceiver = false;
        check(is(decide(in), Route::SliceOnSamePan, Refusal::None),
              "Flex route does not depend on the declaration");
    }
    {
        Inputs in = hl2();
        in.slices = 4;
        check(is(decide(in), Route::Refused, Refusal::NoFreeSlice),
              "HL2 with every receiver in use: 'no free slice', not 'cannot split'");
    }
    {
        Inputs in = hl2();
        in.canTransmit = false;
        check(is(decide(in), Route::Refused, Refusal::Unsupported),
              "HL2 that may not transmit: split is unsupported");
    }
    {
        Inputs in = hl2();
        in.canCreatePan = false;
        check(is(decide(in), Route::Refused, Refusal::Unsupported),
              "one receiver per pan and no pan creation: split is unsupported");
    }
    {
        Inputs in = hl2();
        in.txMoveRefusedWhileKeyed = true;
        check(is(decide(in), Route::Refused, Refusal::TransmitKeyed),
              "HL2 keyed: refused before a receiver is opened (#7553)");
    }
    {
        Inputs in = flex();
        in.canCreatePan = false;
        check(is(decide(in), Route::SliceOnSamePan, Refusal::None),
              "Flex route does not depend on pan creation");
    }
    {
        Inputs in = hl2();
        in.connected = false;
        check(is(decide(in), Route::Refused, Refusal::Unsupported), "disconnected: unsupported");
    }
    {
        Inputs in = hl2();
        in.splitActive = true;
        check(is(decide(in), Route::Refused, Refusal::AlreadyActive), "split running: refused");
    }
    {
        Inputs in = hl2();
        in.rxSliceExists = false;
        check(is(decide(in), Route::Refused, Refusal::NoSlice), "no RX slice: refused");
    }

    // ── The MainWindow wiring, read as text ─────────────────────────────────
    bool ok = true;
    const QByteArray wiring = readSource("src/gui/MainWindow_Wiring.cpp", ok);
    const QByteArray mainWindow = readSource("src/gui/MainWindow.cpp", ok);
    const QByteArray hl2Backend = readSource("src/core/backends/hl2/Hl2Backend.cpp", ok);
    const QByteArray icomBackend = readSource("src/core/backends/icom/IcomCivBackend.cpp", ok);
    check(ok, "MainWindow and backend sources are readable");

    const QByteArray enter = body(wiring, "void MainWindow::enterSplit(");
    const QByteArray blocker = body(wiring, "QString MainWindow::splitEntryBlocker(");
    const QByteArray onNewPan = body(wiring, "void MainWindow::enterSplitOnNewReceiver(");
    const QByteArray decision = body(wiring, "SplitEntryPolicy::Decision splitEntryDecision(");
    check(decision.contains("SplitEntryPolicy::decide(") && enter.contains("splitEntryDecision(")
              && blocker.contains("splitEntryDecision("),
          "enterSplit() and splitEntryBlocker() ask the same policy");
    check(decision.contains("in.canSplitOnNewReceiver = ")
              && decision.contains("SplitOnNewReceiver::Supported"),
          "the policy's declaration input is read from the pan lifecycle record");
    check(hl2Backend.contains("splitOnNewReceiver = PanLifecycleControl::SplitOnNewReceiver::Supported"),
          "Hl2Backend declares split on a new receiver");
    check(!icomBackend.contains("SplitOnNewReceiver::Supported"),
          "IcomCivBackend does not declare split on a new receiver");
    check(enter.contains("Route::ReceiverOnNewPan") && enter.contains("enterSplitOnNewReceiver("),
          "enterSplit() takes the receiver route when the policy says so");
    check(onNewPan.contains("createPanadapter()") && onNewPan.contains("setTxSlice(true)")
              && onNewPan.contains("applyTuneRequest(") && onNewPan.contains("m_splitCreatedPan"),
          "the receiver route opens a pan, tunes its slice, moves TX and remembers the pan");

    const QByteArray disable = body(mainWindow, "void MainWindow::disableSplit(");
    check(disable.contains("closeSplitCreatedPan()"), "ending split closes the pan split opened");
    check(disable.indexOf("keyedTxSliceChangeRefused(") >= 0
              && disable.indexOf("keyedTxSliceChangeRefused(") < disable.indexOf("m_splitActive = false"),
          "a split on its own TX receiver does not end while keyed (#7553)");
    const QByteArray closePan = body(mainWindow, "void MainWindow::closeSplitPan(");
    check(closePan.contains("removePanadapter(") && closePan.contains("keyedTxPanCloseRefused("),
          "the created pan is closed through the model, never while it is the keyed TX pan");
    check(disable.indexOf("setTxSlice(true)") >= 0
              && disable.indexOf("setTxSlice(true)") < disable.indexOf("closeSplitCreatedPan()"),
          "TX moves back to the RX slice before the TX pan closes");
    const QByteArray resolve = body(mainWindow, "void MainWindow::resolveSplitPairs(");
    check(resolve.contains("m_splitTxSliceId") && resolve.contains("m_splitRxSliceId"),
          "a split whose TX slice is on another pan is still a pair (badges, SWAP, Split Up)");

    // The slice-removed teardown closes the created pan too.
    const qsizetype removed = wiring.indexOf("// If the split TX slice was closed, disable split");
    const QByteArray teardown = removed < 0 ? QByteArray() : wiring.mid(removed, 3000);
    const qsizetype txBranch = teardown.indexOf("if (!txRemoved && createdPan)");
    const qsizetype deferred = teardown.indexOf("QTimer::singleShot(0, this, [this, createdPan]");
    const qsizetype closes = teardown.indexOf("closeSplitPan(createdPan)");
    check(teardown.contains("std::exchange(m_splitCreatedPan, {})") && txBranch >= 0,
          "a split torn down by its TX slice closing only forgets the pan, which is going now");
    check(txBranch >= 0 && deferred > txBranch && closes > deferred,
          "a split torn down by its RX slice closing closes the pan split opened, a turn later");
    // Synchronously, the backend's sliceRemoved runs before its panRemoved, so
    // the closing pan still counts and the model's last-pan refusal is missed.
    check(!teardown.left(teardown.indexOf("updateSplitState()")).contains("closeSplitCreatedPan()"),
          "the slice-removed teardown never closes the pan synchronously");
    const qsizetype sliceGone = hl2Backend.indexOf("emit sliceRemoved(removedUi);");
    check(sliceGone >= 0 && hl2Backend.indexOf("emit panRemoved(removedPanId);") > sliceGone,
          "Hl2Backend retires the slice before the pan, the order the deferral answers");
    check(body(mainWindow, "void MainWindow::closeSplitPan(").contains("m_radioModel.panadapter(pan->panId()) != pan"),
          "the deferred close skips a pan that is no longer the one split opened");

    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "OK", failures,
                failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
