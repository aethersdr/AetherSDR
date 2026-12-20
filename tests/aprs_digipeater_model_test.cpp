// Injected frames and a socket-free queue; no DSP, peer, or radio.
#include "models/AprsDigipeaterModel.h"
#include <QCoreApplication>
#include <cstdio>
using namespace AetherSDR;
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    int failures = 0;
    const auto check = [&](bool pass, const char* reason) {
        if (!pass) { std::fprintf(stderr, "FAIL: %s\n", reason); ++failures; }
    };
    AprsDigipeaterModel model;
    const auto frame = ax25::Frame::makeUI(*ax25::Address::parse("APRS"),
        *ax25::Address::parse("K1ABC-9"), {*ax25::Address::parse("WIDE1-1")}, ">test");
    check(!model.isEnabled(), "starts disarmed");
    model.setBaud(1200);
    model.setEnabled(true);
    check(!model.isEnabled(), "invalid callsign refuses arming");
    model.setMyAddress(*ax25::Address::parse("N0CALL-7"));
    model.setBaud(300);
    model.setEnabled(true);
    check(!model.isEnabled(), "HF refuses arming");
    model.receiveFrame(frame.encode());
    check(model.isEmpty(), "disarmed RX does not enqueue");
    model.setBaud(1200);
    model.setEnabled(true);
    model.receiveFrame(frame.encode());
    check(model.size() == 1, "armed fill-in enqueues");
    model.enqueue("terminal");
    model.setManualPosition(35.0, -78.0, true);
    model.setBeaconEnabled(true);
    check(model.sendBeaconNow(), "armed beacon is generated");
    check(model.size() == 3, "beacon shares queue");
    int disarms = 0;
    QObject::connect(&model, &AprsDigipeaterModel::disarmed, [&] { ++disarms; });
    model.setEnabled(false);
    check(disarms == 1, "disarm notifies active TX consumer");
    check(model.size() == 1, "disarm removes repeats and beacons only");
    const auto other = model.dequeue();
    check(other.raw == "terminal" && !other.digi, "unrelated producer preserved");
    check(!model.beaconEnabled() && !model.sendBeaconNow(), "disarm stops beacon");
    kiss::TxParameters client;
    client.fullDuplex = true;
    client.txDelayMs = 500;
    model.enqueue("from client", false, {}, client);
    model.enqueue("from operator");
    check(model.head().raw == "from client" && model.head().kiss.fullDuplex
              && model.dequeue().kiss.txDelayMs == 500,
          "a KISS client's parameters travel with its own frame");
    const auto own = model.dequeue();
    check(own.raw == "from operator" && !own.kiss.fullDuplex && !own.kiss.txDelayMs,
          "the operator's next frame keeps the modem's settings");
    using Action = CsmaGate::Action;
    client = {};
    client.persistence = 255;
    model.setEnabled(true);
    model.enqueue("repeat", true);
    check(model.checkChannel(0, true).action == Action::Wait
              && model.checkChannel(59999, true).action == Action::Wait, "a repeat waits out a busy channel");
    model.enqueue("ours", false, {}, client);
    model.setEnabled(false);
    check(model.checkChannel(60000, true).action == Action::Wait,
          "a frame behind a purged one gets its own 60 s");
    check(model.checkChannel(120000, true).action == Action::Drop, "and is dropped after them");
    check(model.checkChannel(120100, false).waitMs == 100, "VHF leaves 100 ms after a busy channel");
    model.dequeue();
    client.fullDuplex = true;
    model.enqueue("duplex", false, {}, client);
    model.enqueue("next");
    check(model.checkChannel(130000, true).action == Action::Key, "full duplex skips the channel check");
    model.dequeue();
    check(model.checkChannel(130000, true).action == Action::Wait,
          "the frame after a full-duplex one still listens first");
    model.dequeue();
    model.enqueue("stale digi", true);
    check(model.isEmpty(), "late digi delivery refused");
    model.setEnabled(true);
    QByteArray discarded;
    QObject::connect(&model, &AprsDigipeaterModel::discarded,
                     [&](const QByteArray& raw) { discarded += raw; });
    for (int i = 0; i < 70; ++i) {
        model.enqueue(QByteArray::number(i), i % 2 == 0);
    }
    check(model.size() == 64, "all producers share capacity bound");
    check(model.dequeue().raw == "6", "overflow discards oldest");
    check(discarded == "012345", "each discarded frame is reported");
    model.setBaud(300);
    check(!model.isEnabled() && disarms == 3, "profile switch disarms");
    while (!model.isEmpty()) {
        check(!model.dequeue().digi, "profile switch purges only digi");
    }
    model.setBaud(1200);
    check(!model.isEnabled(), "returning to VHF does not rearm");
    model.setEnabled(true);
    model.setMyAddress(*ax25::Address::parse("N0CALL-8"));
    check(!model.isEnabled(), "identity change disarms");

    // Stale unpolled RR response coalescing: a newer RR(P/F) or I-frame for the
    // same (src, dst) supersedes an older un-transmitted RR response.
    model.clear();
    ax25::Frame rr2;
    rr2.src = *ax25::Address::parse("KI6BCJ-7");
    rr2.dest = *ax25::Address::parse("SJVBBS-1");
    rr2.type = ax25::FrameType::RR;
    rr2.command = false;
    rr2.pollFinal = false;
    rr2.nr = 2;
    ax25::Frame rr3 = rr2;
    rr3.pollFinal = true;
    rr3.nr = 3;
    model.enqueue(rr2.encode(), false);
    model.enqueue(rr3.encode(), false);
    check(model.size() == 1, "newer RR(P/F) coalesces stale unpolled RR");
    const auto coalesced = ax25::Frame::decode(model.dequeue().raw);
    check(coalesced && coalesced->nr == 3 && coalesced->pollFinal,
          "coalesced queue keeps newest RR(NR=3, P/F)");

    return failures ? 1 : 0;
}
