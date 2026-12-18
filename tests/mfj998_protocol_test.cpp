// MFJ-998 serial codec tests. Every byte sequence below is copied from a real
// capture at VE3NSV (2026-12-15), including the way the bytes were split
// across serial reads.

#include "core/Mfj998Protocol.h"

#include <QByteArray>
#include <QJsonObject>

#include <cmath>
#include <cstdio>

using namespace AetherSDR::Mfj998;

namespace {

int g_failed = 0;

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) {
        ++g_failed;
    }
}

QByteArray hex(const char* h)
{
    return QByteArray::fromHex(QByteArray(h).replace(' ', ""));
}

bool near(double a, double b, double tol)
{
    return std::fabs(a - b) <= tol;
}

void testSplitStream()
{
    // station3 12:57 UTC: key-down record, then RF-off record split over two reads.
    Decoder d;
    auto a = d.feed(hex("FA FF 80 60 00 11 1C"));
    auto b = d.feed(hex("FF 00 00"));
    auto c = d.feed(hex("00 00 1C FB"));
    report("split: wake + key-down record in one read",
        a.size() == 2 && a[0].kind == EventKind::Wake && a[1].kind == EventKind::Record
            && a[1].fwd == 32864 && a[1].ref == 17 && a[1].flags == 0x1C);
    report("split: partial record waits", b.isEmpty());
    report("split: completed zero record then sleep",
        c.size() == 2 && c[0].kind == EventKind::Record && c[0].fwd == 0 && c[1].kind == EventKind::Sleep);
}

void testFrames()
{
    Decoder d;
    // 13:28:13 UTC: "tune finished" arrived as 7 bytes, then FD alone.
    auto a = d.feed(hex("FE FE 06 00 00 10 EA"));
    auto b = d.feed(hex("FD"));
    report("frame split before FD waits", a.isEmpty());
    report("tune finished frame", b.size() == 1 && b[0].kind == EventKind::Frame && frameName(b[0].bytes) == "tune finished, SWR 1.0");
    // C3 probe 09:15 local: error 02, whose checksum byte is FD.
    auto c = d.feed(hex("FA FE FE 00 01 02 00 FD FD FB"));
    report("checksum FD frame parsed whole",
        c.size() == 3 && c[1].kind == EventKind::Frame && c[1].bytes.size() == 8
            && frameName(c[1].bytes) == "error 02" && c[2].kind == EventKind::Sleep);
    // C1: error 05 (checksum byte FA must not be read as a wake).
    auto e = d.feed(hex("FE FE 00 01 05 00 FA FD"));
    report("checksum FA inside frame", e.size() == 1 && frameName(e[0].bytes) == "error 05");
    report("tune command bytes", tuneCommand() == hex("FE FE 06 01 01 00 F8 FD") && frameChecksumOk(tuneCommand()));
    report("AUTO tune start name", frameName(hex("FE FE 06 01 01 00 F8 FD")) == "tune started by AUTO");
}

void testGarbage()
{
    Decoder d;
    auto a = d.feed(hex("12 FE 34"));
    report("stray bytes reported", a.size() == 3 && a[0].kind == EventKind::Stray && a[1].kind == EventKind::Stray && a[2].kind == EventKind::Stray);
    QByteArray junk = hex("FE FE");
    junk.append(QByteArray(45, '\x11'));
    auto b = d.feed(junk);
    report("unterminated frame dropped", !b.isEmpty() && b[0].kind == EventKind::BadFrame);
}

void testTracker()
{
    // 80 m AUTO tune, 13:27:33 - 13:28:21 UTC (times in ms).
    Decoder d;
    Tracker t;
    auto run = [&](const char* h, qint64 ms) { for (const Event &e : d.feed(hex(h))){ t.apply(e, ms);
} };
    run("FA FF 03 07 00 01 1C", 0);
    report("key-down record is the previous over",
        t.status().awake && t.status().lastOver.valid && t.status().lastOver.fwd == 775 && !t.status().live.valid);
    run("FE FE 06 01 01 00 F8 FD", 968);
    report("tuning by AUTO", t.status().tuning && t.status().tuneBy == "auto");
    run("FE FE 06 00 00 10 EA FD", 39484);
    report("tune finished, duration", !t.status().tuning && t.status().lastTuneResult == "finished" && t.status().lastTuneMs == 38516 && t.status().tunesCompleted == 1);
    run("FF 00 00 00 00 1C FB", 43484);
    report("asleep after RF off", !t.status().awake && !t.status().live.valid);

    // 12:49:51 UTC on 80 m: SWR-OK clears mid-over, a live reading of this carrier.
    run("FA FF 01 70 00 00 1C", 100000);
    run("FF 03 27 00 73 18", 100953);
    const Status& s = t.status();
    report("live reading kept apart from key-down", s.live.valid && s.live.fwd == 807 && s.live.ref == 115 && s.lastOver.fwd == 368);
    // Bit 2 is StickyTune, active low (owner's tests 2026-12-18), not SWR OK.
    report("bit 2 clear: StickyTune on", flagStickyTuneOn(s.flags) && flagNetworkIn(s.flags) && !flagAntenna2(s.flags));
    QJsonObject j = toJson(s, 101000);
    // BCD: 03 27 = 32.7 W, 00 73 = 7.3 W -> SWR 2.79 (the tuner's own SWR-OK bit is clear)
    report("json: live 32.7 W", near(j["live"].toObject()["watts"].toDouble(), 32.7, 0.001));
    report("json: live SWR 2.79", near(j["live"].toObject()["swr"].toDouble(), 2.79, 0.01));
    report("json: stickyTune, no swrOk", j["stickyTune"].toBool() && !j.contains("swrOk") && j["network"].toString() == "in");

    // RF drops while tuning: interrupted.
    run("FE FE 06 01 01 00 F8 FD", 101600);
    run("FF 00 00 00 00 1C FB", 105000);
    report("tune interrupted by RF off", !t.status().tuning && t.status().lastTuneResult == "interrupted");

    // No-value key-down (forward 1 count).
    run("FA FF 00 01 00 00 1C", 110000);
    report("no-value key-down flagged", t.status().lastOver.noValue && !toJson(t.status(), 110000)["lastOver"].toObject().contains("swr"));

    // Tune-finished frame carries the final SWR (BCD tenths); W9MDB's failure codes.
    run("FE FE 06 01 00 00 F9 FD", 120000);
    run("FE FE 06 00 00 15 E5 FD", 125000);
    report("tune finished with SWR 1.5", t.status().lastTuneResult == "finished" && near(t.status().lastTuneSwr, 1.5, 0.001) && t.status().tuneBy == "command");
    run("FE FE 06 01 00 00 F9 FD", 130000);
    run("FE FE 06 01 81 00 78 FD", 131000);
    report("tune failed: decrease power", !t.status().tuning && t.status().lastTuneResult == "failed: decrease power");
}

void testCurve()
{
    // BCD tenths of a watt: FF 81 10 00 11 = 811.0 W / 1.1 W (amp meter 730 W),
    // FF 02 87 = 28.7 W.
    report("bcd 0x8110 = 811.0 W", near(watts(0x8110), 811.0, 0.001));
    report("bcd 0x0287 = 28.7 W", near(watts(0x0287), 28.7, 0.001));
    report("not BCD -> -1", watts(0x00A0) < 0 && bcd2(0x1A, 0x00) == -1);
    report("SWR 811.0/1.1 ~1.08", near(swr(0x8110, 0x0011), 1.08, 0.01));
    report("no SWR without forward", swr(0x0001, 0x0000) == 0.0);
}

void testReads()
{
    // The three reads as sent on 2026-12-15, and the replies the tuner gave.
    report("query C bytes", queryCommand(Query::Capacitance) == hex("FE FE 10 41 00 00 AF FD"));
    report("query L bytes", queryCommand(Query::Inductance) == hex("FE FE 10 42 00 00 AE FD"));
    report("query antenna bytes", queryCommand(Query::Antenna) == hex("FE FE 11 03 00 00 EC FD"));
    report("queries checksum", frameChecksumOk(queryCommand(Query::Capacitance)) && frameChecksumOk(queryCommand(Query::Inductance)) && frameChecksumOk(queryCommand(Query::Antenna)));
    const QByteArray c = hex("FE FE 10 41 01 86 28 FD"), l = hex("FE FE 10 42 00 85 29 FD"),
                     a = hex("FE FE 11 03 00 00 EC FD"), err = hex("FE FE 00 01 02 00 FD FD");
    report("reply matching", isReplyTo(c, Query::Capacitance) && !isReplyTo(c, Query::Inductance) && isReplyTo(l, Query::Inductance) && isReplyTo(a, Query::Antenna) && isReplyTo(err, Query::Inductance));
    report("names", frameName(c) == "C 186 pF" && frameName(l) == "L 0.85 uH" && frameName(a) == "antenna 1");

    // A read round: our wake byte's FA must not look like RF.
    Tracker t;
    Decoder d;
    t.setPolling(true);
    for (const QByteArray& rx : { hex("FA") + c + hex("FB"), hex("FA") + l + hex("FB"), hex("FA") + a + hex("FB") }) {
        for (const Event& e : d.feed(rx)) {
            t.apply(e, 5000);
            if (e.kind == EventKind::Wake) {
                report("polled FA is not RF", !t.status().awake);
            }
        }
    }
    t.setPolling(false);
    report("C/L/antenna read", t.status().capPf == 186 && near(t.status().indUh, 0.85, 1e-9) && t.status().antennaSel == 1 && !t.status().awake);
    const QJsonObject j = toJson(t.status(), 6000);
    const QJsonObject lc = j["lc"].toObject();
    report("json lc", lc["cPf"].toInt() == 186 && near(lc["lUh"].toDouble(), 0.85, 1e-9) && lc["antenna"].toInt() == 1 && lc["agoMs"].toDouble() == 1000 && j["antenna"].toInt() == 1 && !j.contains("network"));

    // RF arriving during a read: the record makes it awake.
    Tracker r;
    r.setPolling(true);
    Decoder d2;
    for (const Event& e : d2.feed(hex("FA FF 03 27 00 73 18"))) {
        r.apply(e, 1);
    }
    report("RF during a read wakes it", r.status().awake && r.status().lastOver.valid);

    // A no-power record during our own exchange keeps the last over shown.
    Tracker k;
    Decoder d3;
    for (const Event& e : d3.feed(hex("FA FF 92 00 05 30 1C FB"))) {
        k.apply(e, 1);  // an over: 920 W
    }
    k.setPolling(true);
    for (const Event& e : d3.feed(hex("FA FF 00 01 00 00 1C"))) {
        k.apply(e, 2);  // our wake, no power
    }
    report("no-power record while polling ignored", !k.status().awake && near(watts(k.status().lastOver.fwd), 920.0, 0.01));
    // ... but its flags are current: 0C after a bypass (2026-12-18).
    for (const Event& e : d3.feed(hex("FB FA FF 00 00 00 00 0C"))) {
        k.apply(e, 3);
    }
    report("polled record's flags kept", !flagNetworkIn(k.status().flags) && !k.status().awake && near(watts(k.status().lastOver.fwd), 920.0, 0.01));
    // An error is cleared by the next ordinary frame.
    for (const Event& e : d3.feed(hex("FE FE 00 01 01 00 FE FD"))) {
        k.apply(e, 3);
    }
    const bool errShown = k.status().lastError == 1;
    for (const Event& e : d3.feed(hex("FE FE 10 41 01 55 59 FD"))) {
        k.apply(e, 4);
    }
    report("error cleared by the next reply", errShown && k.status().lastError == -1);

    // Auto-status (probe r5, 2026-12-15): 21 16 00 02 echoed, 11 16 read back,
    // then an FF record every 200 ms while keyed.
    report("auto-status frame", autoStatusCommand(kTelemetryB3, kTelemetryB4) == hex("FE FE 21 16 00 02 C7 FD") && autoStatusCommand(0x10, 0x01) == hex("FE FE 21 16 10 01 B8 FD") && autoStatusCommand(0x30, 0x05) == hex("FE FE 21 16 30 05 94 FD"));
    report("auto-status read", queryCommand(Query::AutoStatus) == hex("FE FE 11 16 00 00 D9 FD") && replyValue(hex("FE FE 11 16 00 02 D7 FD"), Query::AutoStatus) == 0x0002 && replyValue(hex("FE FE 11 16 30 05 A4 FD"), Query::AutoStatus) == 0x3005 && frameName(hex("FE FE 11 16 00 02 D7 FD")) == "auto-status 00 02");
    Tracker s;
    Decoder d4;
    for (const Event& e : d4.feed(hex("FE FE 11 16 00 02 D7 FD"))) {
        s.apply(e, 1);
    }
    report("auto-status in json", toJson(s.status(), 2)["telemetryMs"].toInt() == 200);
    // The over from the capture: key-down record, then 7.7 W every 200 ms, zeros, FB.
    for (const Event& e : d4.feed(hex("FA FF 00 01 00 00 1C"))) {
        s.apply(e, 10);
    }
    for (int i = 0; i < 5; ++i) {
        for (const Event& e : d4.feed(hex("FF 00 77 00 00 1C"))) {
            s.apply(e, 210 + i * 200);
        }
    }
    const bool liveOk = s.status().live.valid && near(watts(s.status().live.fwd), 7.7, 0.01);
    for (const Event& e : d4.feed(hex("FF 00 00 00 00 1C FB"))) {
        s.apply(e, 1300);
    }
    // Update 3: on the air the 00 before a frame is answered FA. While
    // awake that FA is ours, not a new over: the live reading stays.
    Tracker o;
    Decoder d5;
    for (const Event& e : d5.feed(hex("FA FF 00 01 00 00 1C FF 00 77 00 00 1C"))) {
        o.apply(e, 10);
    }
    const bool liveBefore = o.status().live.valid;
    for (const Event& e : d5.feed(hex("FA"))) {
        o.apply(e, 20);
    }
    report("FA while awake is not a new over", liveBefore && o.status().awake && o.status().live.valid
           && near(watts(o.status().live.fwd), 7.7, 0.01));
    // 05 00 sends no record: the flags still say "in", but C 0 / L 0 is bypass.
    Tracker b;
    Decoder d6;
    for (const Event& e : d6.feed(hex("FA FF 00 00 00 00 1C FB FE FE 10 41 00 00 AF FD FE FE 10 42 00 00 AE FD"))) {
        b.apply(e, 30);
    }
    report("network bypass at C 0 / L 0 with stale flags", flagNetworkIn(b.status().flags)
           && toJson(b.status(), 40)["network"].toString() == "bypass");
    report("streamed over: live, then last over", liveOk && !s.status().live.valid && !s.status().awake && near(watts(s.status().lastOver.fwd), 7.7, 0.01));
}

void testControls()
{
    // Step commands (owner's tests on the 998, 2026-12-18): BCD step counts,
    // relative. 03 0d is L (02 02 / 02 03 answer error 02).
    report("C up / down one step", controlCommand(Control::CUp, 1) == hex("FE FE 02 00 00 01 FD FD") && controlCommand(Control::CDown, 1) == hex("FE FE 02 01 00 01 FC FD"));
    report("L up / down one step", controlCommand(Control::LUp, 1) == hex("FE FE 03 00 00 01 FC FD") && controlCommand(Control::LDown, 1) == hex("FE FE 03 01 00 01 FB FD"));
    report("C up 41 steps (restore run)", controlCommand(Control::CUp, 41) == hex("FE FE 02 00 00 41 BD FD"));
    report("L up 5 steps (restore run)", controlCommand(Control::LUp, 5) == hex("FE FE 03 00 00 05 F8 FD"));
    report("steps 0 / over 255 are empty", controlCommand(Control::CUp, 0).isEmpty() && controlCommand(Control::LUp, 256).isEmpty() && !controlCommand(Control::LUp, 255).isEmpty());
    report("capacitor side toggle", controlCommand(Control::CSideToggle, 0) == hex("FE FE 04 00 00 00 FC FD"));
    report("bypass", controlCommand(Control::Bypass, 0) == hex("FE FE 05 00 00 00 FB FD"));
    report("relative writes", isRelative(Control::CUp) && isRelative(Control::LDown) && isRelative(Control::CSideToggle) && isRelative(Control::Bypass) && !isRelative(Control::StoreMemory) && !isRelative(Control::Antenna));
    report("L steps <-> reads", lSteps(313) == 33 && lHundredths(33) == 313 && lHundredths(25) == 237 && lHundredths(9) == 85 && lHundredths(5) == 47 && lSteps(lHundredths(255)) == 255);
    report("antenna 2", controlCommand(Control::Antenna, 2) == hex("FE FE 21 03 01 00 DB FD"));
    report("amp relay on", controlCommand(Control::AmpRelay, 1) == hex("FE FE 21 06 01 00 D8 FD"));
    report("semi-auto", controlCommand(Control::TuningMode, 1) == hex("FE FE 21 14 01 00 CA FD"));
    report("store memory", controlCommand(Control::StoreMemory, 0) == hex("FE FE 30 00 00 00 D0 FD"));
    report("out of range is empty", controlCommand(Control::Antenna, 3).isEmpty() && controlCommand(Control::AmpRelay, 2).isEmpty());
    bool allOk = true;
    for (Control c : { Control::CUp, Control::CDown, Control::LUp, Control::LDown, Control::CSideToggle,
             Control::Bypass, Control::Antenna, Control::AmpRelay, Control::TuningMode, Control::StoreMemory }) {
        const QByteArray f = controlCommand(c, 1);
        allOk = allOk && !f.isEmpty() && frameChecksumOk(f);
    }
    report("every write checksums", allOk);
    // Nothing else can be built: no set C / set L (21 00 / 21 01), no 05 01,
    // no 07, no 33.
    bool onlyKnown = true;
    for (Control c : { Control::CUp, Control::CDown, Control::LUp, Control::LDown, Control::CSideToggle,
             Control::Bypass, Control::Antenna, Control::AmpRelay, Control::TuningMode, Control::StoreMemory }) {
        const QByteArray f = controlCommand(c, 1);
        const quint8 b1 = quint8(f[2]), b2 = quint8(f[3]);
        onlyKnown = onlyKnown && b1 != 0x33 && b1 != 0x07 && !(b1 == 0x05 && b2 != 0x00) && !(b1 == 0x21 && b2 <= 0x01);
    }
    report("only the confirmed frames", onlyKnown);
    report("amp relay read bytes", queryCommand(Query::AmpRelay) == hex("FE FE 11 06 00 00 E9 FD"));
    report("step and side reads", queryCommand(Query::CSteps) == hex("FE FE 11 00 00 00 EF FD") && queryCommand(Query::LSteps) == hex("FE FE 11 01 00 00 EE FD") && queryCommand(Query::CSide) == hex("FE FE 11 02 00 00 ED FD"));
    Query q;
    report("read-backs", readbackFor(Control::CUp, &q) && q == Query::Capacitance && readbackFor(Control::LUp, &q) && q == Query::Inductance && readbackFor(Control::CSideToggle, &q) && q == Query::CSide && !readbackFor(Control::StoreMemory, &q) && !readbackFor(Control::Bypass, &q));
    report("reply values", replyValue(hex("FE FE 10 41 01 86 28 FD"), Query::Capacitance) == 186 && replyValue(hex("FE FE 10 42 00 85 29 FD"), Query::Inductance) == 85 && replyValue(hex("FE FE 11 06 01 00 E8 FD"), Query::AmpRelay) == 1 && replyValue(hex("FE FE 10 41 01 86 28 FD"), Query::Inductance) == -1);
    report("step and side reply values", replyValue(hex("FE FE 11 00 00 41 AE FD"), Query::CSteps) == 41 && replyValue(hex("FE FE 11 01 00 05 E9 FD"), Query::LSteps) == 5 && replyValue(hex("FE FE 11 02 01 00 EC FD"), Query::CSide) == 1);

    // The tracker keeps step counts and side from reads and step replies.
    Tracker t;
    Decoder d;
    for (const Event& e : d.feed(hex("FE FE 11 00 00 41 AE FD FE FE 11 01 00 05 E9 FD FE FE 11 02 01 00 EC FD"))) {
        t.apply(e, 1);
    }
    const bool readOk = t.status().cSteps == 41 && t.status().lSteps == 5 && t.status().cSide == 1;
    for (const Event& e : d.feed(hex("FE FE 02 00 00 42 BC FD FE FE 04 00 00 00 FC FD"))) {
        t.apply(e, 2);
    }
    report("tracker: steps and side", readOk && t.status().cSteps == 42 && t.status().cSide == 0);
    const QJsonObject lc = toJson(t.status(), 3)["lc"].toObject();
    report("json: steps and side", lc["cSteps"].toInt() == 42 && lc["lSteps"].toInt() == 5 && lc["cSide"].toString() == "transmitter");
    report("frame names", frameName(hex("FE FE 05 00 00 00 FB FD")) == "bypass" && frameName(hex("FE FE 11 00 00 41 AE FD")) == "C steps 41" && frameName(hex("FE FE 02 00 00 42 BC FD")) == "C up: 42 steps" && frameName(hex("FE FE 04 00 01 00 FB FD")) == "capacitor side toggled: antenna");
}

}  // namespace

int main()
{
    testSplitStream();
    testFrames();
    testGarbage();
    testTracker();
    testCurve();
    testReads();
    testControls();
    std::printf("%s\n", g_failed ? "FAILED" : "ALL PASSED");
    return g_failed ? 1 : 0;
}
