// MFJ-998 serial codec tests. The byte sequences are the tuner's own, split across
// serial reads as they arrived.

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
    // Key-down record, then RF-off record split over two reads.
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
    // "tune finished" arrives as 7 bytes, then FD alone.
    auto a = d.feed(hex("FE FE 06 00 00 10 EA"));
    auto b = d.feed(hex("FD"));
    report("frame split before FD waits", a.isEmpty());
    report("tune finished frame", b.size() == 1 && b[0].kind == EventKind::Frame && frameName(b[0].bytes) == "tune finished (result 00 10)");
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
    report("StickyTune start name", frameName(hex("FE FE 06 01 02 00 F7 FD")) == "tune started by StickyTune");
}

// Bytes that came late: the rest of the held part, or something new.
void testContinues()
{
    auto held = [](const char* part, const char* next) {
        Decoder d;
        d.feed(hex(part));
        return d.continues(hex(next));
    };
    report("continues: nothing held", !Decoder().continues(hex("00 1C")));
    report("continues: the rest of a record", held("FF 01 13", "00 04 1C") && held("FF", "01 13") && held("FF 01 13", "00 04 1C FB"));
    report("continues: a wake, sleep, record or frame is not a record's rest",
           !held("FF 01 13", "FA") && !held("FF 01 13", "FB") && !held("FF 01 13", "FF 01 13 00 04 1C") && !held("FF 01 13", "FE FE"));
    report("continues: the rest of a frame", held("FE", "FE 10 42 00 76 38 FD") && held("FE FE 10 42", "00 76 38 FD") && held("FE FE 10 42 00 76 38", "FD"));
    report("continues: a checksum FA is a frame's rest", held("FE FE 00 01 05 00", "FA FD"));
    report("continues: a wake is not a checksum", !held("FE FE 10 42 00 76", "FA") && !held("FE FE 10 42", "FA"));
    report("continues: a frame ends with FD", !held("FE FE 10 42 00 76 38", "FB"));
}

void testGarbage()
{
    Decoder d;
    auto a = d.feed(hex("12 FE 34"));
    report("stray bytes reported", a.size() == 3 && a[0].kind == EventKind::Stray && a[1].kind == EventKind::Stray && a[2].kind == EventKind::Stray);
    {
        // A stray FF must not swallow the frame or the record after it.
        Decoder f;
        auto x = f.feed(hex("FF FE FE 10 43 01 00 AC FD"));
        report("stray FF before a frame", x.size() == 2 && x[0].kind == EventKind::Stray && x[1].kind == EventKind::Frame
            && frameName(x[1].bytes).contains("network"));
        auto y = f.feed(hex("FF 00 FF 00 00 00 00 1C"));
        // (A record cut short: its FF and 00 go as stray, the next record whole.)
        report("stray FF before a record", y.size() == 3 && y[0].kind == EventKind::Stray && y[0].bytes.size() == 1
            && y[2].kind == EventKind::Record && y[2].flags == 0x1C);
        auto z = f.feed(hex("FF FB"));
        report("stray FF before FB", z.size() == 2 && z[0].kind == EventKind::Stray && z[1].kind == EventKind::Sleep);
    }
    QByteArray junk = hex("FE FE");
    junk.append(QByteArray(45, '\x11'));
    auto b = d.feed(junk);
    report("unterminated frame dropped", !b.isEmpty() && b[0].kind == EventKind::BadFrame);
}

void testTracker()
{
    // An 80 m AUTO tune (times in ms).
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
    report("last tune started by AUTO", t.status().lastTuneBy == "auto"
           && toJson(t.status(), 39485)["lastTune"].toObject()["by"].toString() == "auto");
    run("FF 00 00 00 00 1C FB", 43484);
    report("asleep after RF off", !t.status().awake && !t.status().live.valid);

    // RF whose FA was taken for the answer to our own wake byte.
    t.setPolling(true);
    run("FA FF 00 00 00 00 1C", 50000);
    t.setPolling(false);
    run("FF 00 95 00 00 1C", 50200);
    report("power reported while thought asleep: awake, a live reading", t.status().awake && t.status().live.valid && t.status().live.fwd == 149);
    run("FF 00 00 00 00 1C FB", 50400);

    // 80 m: a flag bit clears mid-over; a live reading of this carrier.
    run("FA FF 01 70 00 00 1C", 100000);
    run("FF 03 27 00 73 18", 100953);
    const Status& s = t.status();
    report("live reading kept apart from key-down", s.live.valid && s.live.fwd == 807 && s.live.ref == 115 && s.lastOver.fwd == 368);
    // Flags 18: bit 2 clear, bit 3 set - provisional amplifier indications
    // (protocol reference §7), not StickyTune; network in, ANT 1.
    report("flags 18: amp bits raw, network in", !flagAmpBit2(s.flags) && flagAmpBit3(s.flags) && flagNetworkIn(s.flags) && !flagAntenna2(s.flags));
    QJsonObject j = toJson(s, 101000);
    // BCD: 03 27 = 32.7 W, 00 73 = 7.3 W -> SWR 2.79 (the tuner's own SWR-OK bit is clear)
    report("json: live 32.7 W", near(j["live"].toObject()["watts"].toDouble(), 32.7, 0.001));
    report("json: live SWR 2.79", near(j["live"].toObject()["swr"].toDouble(), 2.79, 0.01));
    report("json: no StickyTune from the flags; amp bits; network from bit 4",
           !j.contains("stickyTune") && !j.contains("swrOk") && j["network"].toString() == "in"
           && !j["ampFlags"].toObject()["bit2"].toBool() && j["ampFlags"].toObject()["bit3"].toBool());

    // RF drops while tuning: interrupted.
    run("FE FE 06 01 01 00 F8 FD", 101600);
    run("FF 00 00 00 00 1C FB", 105000);
    report("tune interrupted by RF off", !t.status().tuning && t.status().lastTuneResult == "interrupted");

    // No-value key-down (forward 1 count).
    run("FA FF 00 01 00 00 1C", 110000);
    report("no-value key-down flagged", t.status().lastOver.noValue && !toJson(t.status(), 110000)["lastOver"].toObject().contains("swr"));

    // The tune-finished bytes are kept raw and read as the final SWR (seen in
    // use, not documented). A refusal is kept raw too.
    run("FE FE 06 01 00 00 F9 FD", 120000);
    run("FE FE 06 00 00 15 E5 FD", 125000);
    report("tune finished, result kept raw", t.status().lastTuneResult == "finished" && t.status().lastTuneRaw == "00 15"
           && t.status().tuneBy == "command" && toJson(t.status(), 125001)["lastTune"].toObject()["raw"].toString() == "00 15"
           && toJson(t.status(), 125001)["lastTune"].toObject()["swr"].toDouble() == 1.5);
    run("FE FE 06 01 00 00 F9 FD", 130000);
    run("FE FE 06 01 81 00 78 FD", 131000);
    report("tune refused, raw kept", !t.status().tuning && t.status().lastTuneResult == "failed" && t.status().lastTuneRaw == "81 00");
    // A start that answers AetherSDR's own TUNE request.
    run("FE FE 06 01 01 00 F8 FD", 140000);
    t.markTuneByHost();
    report("tuning by AetherSDR", t.status().tuning && t.status().tuneBy == "aethersdr"
           && toJson(t.status(), 140001)["tuneBy"].toString() == "aethersdr");
    run("FE FE 06 00 00 10 EA FD", 142000);
    report("last tune by AetherSDR", t.status().lastTuneBy == "aethersdr");
    // A finish with no start seen: the source is not known.
    run("FE FE 06 00 00 10 EA FD", 150000);
    report("finish without a start: source unknown", t.status().lastTuneBy.isEmpty()
           && !toJson(t.status(), 150001)["lastTune"].toObject().contains("by"));
}

void testCurve()
{
    // BCD tenths of a watt: FF 81 10 00 11 = 811.0 W / 1.1 W (amp meter 730 W),
    // FF 02 87 = 28.7 W.
    report("bcd 0x8110 = 811.0 W", near(watts(0x8110), 811.0, 0.001));
    report("bcd 0x0287 = 28.7 W", near(watts(0x0287), 28.7, 0.001));
    report("not BCD -> -1", watts(0x00A0) < 0 && bcd2(0x1A, 0x00) == -1);
    report("1000 W and over: A4 39 = 1439 W, A0 05 = 1005 W", near(watts(0xA439), 1439.0, 1e-9) && near(watts(0xA005), 1005.0, 1e-9));
    report("top of scale: A6 00 = 1600 W", near(watts(0xA600), 1600.0, 1e-9));
    report("9970 = 997.0 W just below", near(watts(0x9970), 997.0, 1e-9));
    report("B0 00 / AA 00 / A0 0A not valid", watts(0xB000) < 0 && watts(0xAA00) < 0 && watts(0xA00A) < 0);
    report("SWR 811.0/1.1 ~1.08", near(swr(0x8110, 0x0011), 1.08, 0.01));
    report("no SWR without forward", swr(0x0001, 0x0000) == 0.0);
}

void testReads()
{
    // Reads and the tuner's replies.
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
    // ... but its flags are current: 0C after a bypass.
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

    // Auto-status (11 16): read only; 00 02 = a report every 200 ms while keyed.
    report("auto-status read", queryCommand(Query::AutoStatus) == hex("FE FE 11 16 00 00 D9 FD") && replyValue(hex("FE FE 11 16 00 02 D7 FD"), Query::AutoStatus) == 0x0002 && replyValue(hex("FE FE 11 16 30 05 A4 FD"), Query::AutoStatus) == 0x3005 && frameName(hex("FE FE 11 16 00 02 D7 FD")) == "auto-status 00 02");
    Tracker s;
    Decoder d4;
    for (const Event& e : d4.feed(hex("FE FE 11 16 00 02 D7 FD"))) {
        s.apply(e, 1);
    }
    report("auto-status in json", toJson(s.status(), 2)["telemetryMs"].toInt() == 200);
    // An over: key-down record, then 7.7 W every 200 ms, zeros, FB.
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
    // Network: 10 43 and flag bit 4, whichever came last.
    Tracker b;
    Decoder d6;
    for (const Event& e : d6.feed(hex("FA FF 00 00 00 00 1C FB FE FE 10 43 00 00 AD FD"))) {
        b.apply(e, 30);
    }
    const bool byRead = toJson(b.status(), 40)["network"].toString() == "bypass";
    for (const Event& e : d6.feed(hex("FA FF 00 00 00 00 1C FB"))) {
        b.apply(e, 50);
    }
    report("network: 10 43, then flag bit 4", byRead && toJson(b.status(), 60)["network"].toString() == "in");
    report("streamed over: live, then last over", liveOk && !s.status().live.valid && !s.status().awake && near(watts(s.status().lastOver.fwd), 7.7, 0.01));
}

void testControls()
{
    // Step commands: BCD step counts,
    // relative. 03 0d is L (02 02 / 02 03 answer error 02).
    report("C up / down one step", controlCommand(Control::CUp, 1) == hex("FE FE 02 00 00 01 FD FD") && controlCommand(Control::CDown, 1) == hex("FE FE 02 01 00 01 FC FD"));
    report("L up / down one step", controlCommand(Control::LUp, 1) == hex("FE FE 03 00 00 01 FC FD") && controlCommand(Control::LDown, 1) == hex("FE FE 03 01 00 01 FB FD"));
    report("C up 41 steps (restore run)", controlCommand(Control::CUp, 41) == hex("FE FE 02 00 00 41 BD FD"));
    report("L up 5 steps (restore run)", controlCommand(Control::LUp, 5) == hex("FE FE 03 00 00 05 F8 FD"));
    report("steps 0 / over 255 are empty", controlCommand(Control::CUp, 0).isEmpty() && controlCommand(Control::LUp, 256).isEmpty() && !controlCommand(Control::LUp, 255).isEmpty());
    report("capacitor side toggle", controlCommand(Control::CSideToggle, 0) == hex("FE FE 04 00 00 00 FC FD"));
    report("bypass toggle (05 01, captured 2026-12-18)", controlCommand(Control::BypassToggle, 0) == hex("FE FE 05 01 00 00 FA FD"));
    report("relative writes", isRelative(Control::CUp) && isRelative(Control::LDown) && isRelative(Control::CSideToggle) && isRelative(Control::BypassToggle) && !isRelative(Control::StoreMemory) && !isRelative(Control::Antenna));
    report("L steps <-> reads", lSteps(313) == 33 && lHundredths(33) == 313 && lHundredths(25) == 237 && lHundredths(9) == 85 && lHundredths(5) == 47 && lSteps(lHundredths(255)) == 255);
    report("antenna 2", controlCommand(Control::Antenna, 2) == hex("FE FE 21 03 01 00 DB FD"));
    report("amp relay on", controlCommand(Control::AmpRelay, 1) == hex("FE FE 21 06 01 00 D8 FD"));
    report("semi-auto", controlCommand(Control::TuningMode, 1) == hex("FE FE 21 14 01 00 CA FD"));
    report("StickyTune on / off", controlCommand(Control::StickyTune, 1) == hex("FE FE 21 05 01 00 D9 FD")
           && controlCommand(Control::StickyTune, 0) == hex("FE FE 21 05 00 00 DA FD") && controlCommand(Control::StickyTune, 2).isEmpty());
    report("store memory", controlCommand(Control::StoreMemory, 0) == hex("FE FE 30 00 00 00 D0 FD"));
    report("out of range is empty", controlCommand(Control::Antenna, 3).isEmpty() && controlCommand(Control::AmpRelay, 2).isEmpty());
    bool allOk = true;
    for (Control c : { Control::CUp, Control::CDown, Control::LUp, Control::LDown, Control::CSideToggle,
             Control::BypassToggle, Control::Antenna, Control::AmpRelay, Control::TuningMode,
             Control::StickyTune, Control::StoreMemory }) {
        const QByteArray f = controlCommand(c, 1);
        allOk = allOk && !f.isEmpty() && frameChecksumOk(f);
    }
    report("every write checksums", allOk);
    // Nothing else can be built: no set C / set L (21 00 / 21 01), no 05 00,
    // no 07, no 21 02 / 21 0D (recall), never 31 or 33.
    bool onlyKnown = true;
    for (Control c : { Control::CUp, Control::CDown, Control::LUp, Control::LDown, Control::CSideToggle,
             Control::BypassToggle, Control::Antenna, Control::AmpRelay, Control::TuningMode,
             Control::StickyTune, Control::StoreMemory }) {
        const QByteArray f = controlCommand(c, 1);
        const quint8 b1 = quint8(f[2]), b2 = quint8(f[3]);
        onlyKnown = onlyKnown && b1 != 0x31 && b1 != 0x33 && b1 != 0x07 && !(b1 == 0x05 && b2 != 0x01)
            && !(b1 == 0x21 && (b2 <= 0x02 || b2 == 0x0D));
    }
    report("only the confirmed frames", onlyKnown);
    report("amp relay read bytes", queryCommand(Query::AmpRelay) == hex("FE FE 11 06 00 00 E9 FD"));
    report("step and side reads", queryCommand(Query::CSteps) == hex("FE FE 11 00 00 00 EF FD") && queryCommand(Query::LSteps) == hex("FE FE 11 01 00 00 EE FD") && queryCommand(Query::CSide) == hex("FE FE 11 02 00 00 ED FD"));
    Query q;
    report("read-backs", readbackFor(Control::CUp, &q) && q == Query::Capacitance && readbackFor(Control::LUp, &q) && q == Query::Inductance && readbackFor(Control::CSideToggle, &q) && q == Query::CSide && !readbackFor(Control::StoreMemory, &q) && readbackFor(Control::BypassToggle, &q) && q == Query::NetworkState);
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
    report("frame names", frameName(hex("FE FE 05 01 00 00 FA FD")) == "bypass toggle: bypassed" && frameName(hex("FE FE 05 01 01 00 F9 FD")) == "bypass toggle: engaged" && frameName(hex("FE FE 11 00 00 41 AE FD")) == "C steps 41" && frameName(hex("FE FE 02 00 00 42 BC FD")) == "C up: 42 steps" && frameName(hex("FE FE 04 00 01 00 FB FD")) == "capacitor side toggled: antenna");
}

// Every frame of the design note that this code builds or decodes.
void testReference()
{
    // Appendix A: the request fixtures for the reads this code sends.
    report("ref: read fixtures", queryCommand(Query::Swr) == hex("FE FE 10 40 00 00 B0 FD")
           && queryCommand(Query::Capacitance) == hex("FE FE 10 41 00 00 AF FD")
           && queryCommand(Query::Inductance) == hex("FE FE 10 42 00 00 AE FD")
           && queryCommand(Query::NetworkState) == hex("FE FE 10 43 00 00 AD FD")
           && queryCommand(Query::CSteps) == hex("FE FE 11 00 00 00 EF FD")
           && queryCommand(Query::LSteps) == hex("FE FE 11 01 00 00 EE FD")
           && queryCommand(Query::CSide) == hex("FE FE 11 02 00 00 ED FD")
           && queryCommand(Query::Antenna) == hex("FE FE 11 03 00 00 EC FD")
           && queryCommand(Query::StickyTune) == hex("FE FE 11 05 00 00 EA FD")
           && queryCommand(Query::AmpRelay) == hex("FE FE 11 06 00 00 E9 FD")
           && queryCommand(Query::TuningMode) == hex("FE FE 11 14 00 00 DB FD")
           && queryCommand(Query::AutoStatus) == hex("FE FE 11 16 00 00 D9 FD")
           && queryCommand(Query::Frequency) == hex("FE FE 11 80 00 00 6F FD")
           && queryCommand(Query::Firmware) == hex("FE FE 10 10 00 00 E0 FD")
           && queryCommand(Query::FirmwareBuild) == hex("FE FE 10 11 00 00 DF FD"));
    report("ref: firmware 1208, build 02.01", frameChecksumOk(hex("FE FE 10 10 12 08 C6 FD")) && frameChecksumOk(hex("FE FE 10 11 02 01 DC FD"))
           && replyValue(hex("FE FE 10 10 12 08 C6 FD"), Query::Firmware) == 1208
           && replyValue(hex("FE FE 10 11 02 01 DC FD"), Query::FirmwareBuild) == 201);
    report("ref: write fixtures", controlCommand(Control::CUp, 1) == hex("FE FE 02 00 00 01 FD FD")
           && controlCommand(Control::CDown, 1) == hex("FE FE 02 01 00 01 FC FD")
           && controlCommand(Control::LUp, 1) == hex("FE FE 03 00 00 01 FC FD")
           && controlCommand(Control::LDown, 1) == hex("FE FE 03 01 00 01 FB FD")
           && controlCommand(Control::CSideToggle, 0) == hex("FE FE 04 00 00 00 FC FD"));
    report("ref: a serial-speed frame is named", frameName(hex("FE FE 11 15 04 00 D6 FD")) == "serial speed 57600"
               && baudForIndex(0) == 4800 && baudForIndex(1) == 9600 && baudForIndex(5) == -1);
    report("ref: serial speed fixed at 4800", kBaud == 4800);
    report("ref: timing - FA in 350 ms, frame 30-80 ms after the wake (5 ms after FA), reply in 850 ms",
           kFaWaitMs == 350 && kWakeToFrameMs == 30 && kFrameLatestMs == 80 && kFaToFrameMs == 5 && kReplyMs == 850);
    {
        Decoder d;
        d.feed(hex("FF 00 79"));
        const bool held = d.pending();
        d.feed(hex("00 00 1C"));
        report("decoder: a record's head is held until its tail arrives (no frame goes over it)", held && !d.pending());
    }
    // Responses.
    report("ref: model response checksums", frameChecksumOk(hex("FE FE 10 00 09 98 4F FD")));
    report("ref: 186 pF, 2.37 uH", replyValue(hex("FE FE 10 41 01 86 28 FD"), Query::Capacitance) == 186
           && replyValue(hex("FE FE 10 42 02 37 75 FD"), Query::Inductance) == 237);
    report("ref: network engaged / bypassed", replyValue(hex("FE FE 10 43 01 00 AC FD"), Query::NetworkState) == 1
           && replyValue(frame4(0x10, 0x43, 0, 0), Query::NetworkState) == 0
           && replyValue(frame4(0x10, 0x43, 0x02, 0), Query::NetworkState) == -1);
    report("ref: SWR read 2.0", replyValue(frame4(0x10, 0x40, 0x00, 0x20), Query::Swr) == 20);
    // A status in byte 3 (82, seen after a 1600 W report) is not a value.
    report("range: the top of the C and L ranges is a value",
           replyValue(frame4(0x10, 0x41, 0x39, 0x26), Query::Capacitance) == 3926
           && replyValue(frame4(0x10, 0x42, 0x24, 0x28), Query::Inductance) == 2428
           && replyValue(frame4(0x10, 0x40, 0x79, 0x99), Query::Swr) == 7999);
    report("range: over the range is not a value",
           replyValue(frame4(0x10, 0x41, 0x82, 0x50), Query::Capacitance) == -1
           && replyValue(frame4(0x10, 0x41, 0x39, 0x27), Query::Capacitance) == -1
           && replyValue(frame4(0x10, 0x42, 0x24, 0x29), Query::Inductance) == -1
           && replyValue(frame4(0x10, 0x40, 0x82, 0x50), Query::Swr) == -1
           && isOutOfRange(frame4(0x10, 0x41, 0x82, 0x50)) && !isOutOfRange(frame4(0x10, 0x41, 0x01, 0x70))
           && !isOutOfRange(frame4(0x11, 0x11, 0x82, 0x70))
           && frameName(frame4(0x10, 0x41, 0x39, 0x27)) == "C (out of range)");
    {
        Tracker t;
        Event e;
        e.kind = EventKind::Frame;
        for (const QByteArray& f : { frame4(0x10, 0x41, 0x01, 0x70), frame4(0x10, 0x42, 0x00, 0x76), frame4(0x10, 0x40, 0x00, 0x14),
                 frame4(0x10, 0x41, 0x82, 0x50), frame4(0x10, 0x42, 0x82, 0x50), frame4(0x10, 0x40, 0x82, 0x50) }) {
            e.bytes = f;
            t.apply(e, 1000);
        }
        // TUNE pressed at the tuner with no RF, after a 11 16 read; then other headers.
        for (const QByteArray& f : { frame4(0x11, 0x03, 0x00, 0x00), frame4(0x11, 0x06, 0x00, 0x00), frame4(0x11, 0x16, 0x00, 0x02),
                 frame4(0x11, 0x16, 0x80, 0x00), frame4(0x11, 0x03, 0x80, 0x00), frame4(0x11, 0x06, 0x82, 0x00),
                 frame4(0x11, 0x02, 0x81, 0x00) }) {
            e.bytes = f;
            t.apply(e, 1000);
        }
        report("notice: not taken as the value of the register in its header",
               t.status().autoStatus == 0x0002 && t.status().antennaSel == 1 && t.status().ampRelay == 0 && t.status().cSide < 0
               && isNotice(frame4(0x11, 0x16, 0x80, 0x00)) && !isNotice(frame4(0x11, 0x16, 0x30, 0x05))
               && !isNotice(frame4(0x11, 0x81, 0x82, 0x50)) && !isNotice(frame4(0x06, 0x01, 0x80, 0x00))
               && replyValue(frame4(0x11, 0x03, 0x80, 0x00), Query::Antenna) == -1
               && replyValue(frame4(0x11, 0x81, 0x82, 0x50), Query::Frequency) == 18250
               && frameName(frame4(0x11, 0x16, 0x80, 0x00)) == "tuner notice 80 (increase power)"
               && frameName(frame4(0x10, 0x41, 0x82, 0x50)) == "tuner notice 82 (overload)");
        report("range: the tracker keeps the last good C, L and SWR",
               t.status().capPf == 170 && qFuzzyCompare(t.status().indUh, 0.76) && t.status().swrTenths == 14);
    }
    report("ref: StickyTune read", replyValue(frame4(0x11, 0x05, 0x01, 0x00), Query::StickyTune) == 1
           && replyValue(frame4(0x11, 0x05, 0x00, 0x00), Query::StickyTune) == 0);
    report("ref: error frames checksum", frameChecksumOk(hex("FE FE 00 01 01 00 FE FD")) && frameChecksumOk(hex("FE FE 00 01 02 00 FD FD"))
           && frameChecksumOk(hex("FE FE 00 01 03 00 FC FD")) && frameChecksumOk(hex("FE FE 00 01 05 00 FA FD")));

    // §6: the frequency replies, selector 80 / 81 / 82.
    const struct {
        const char* frame;
        int khz;
    } freq[] = { { "FE FE 11 80 37 33 05 FD", 3733 }, { "FE FE 11 80 72 55 A8 FD", 7255 },
        { "FE FE 11 81 42 25 07 FD", 14225 }, { "FE FE 11 82 12 50 0B FD", 21250 },
        { "FE FE 11 82 49 50 D4 FD", 24950 }, { "FE FE 11 82 84 00 E9 FD", 28400 } };
    bool freqOk = true;
    for (const auto& f : freq) {
        const QByteArray b = hex(f.frame);
        freqOk = freqOk && frameChecksumOk(b) && isReplyTo(b, Query::Frequency) && replyValue(b, Query::Frequency) == f.khz;
    }
    report("ref: six frequency replies", freqOk);
    Tracker ft;
    Decoder fd;
    for (const Event& e : fd.feed(hex("FE FE 11 81 42 25 07 FD"))) {
        ft.apply(e, 10);
    }
    report("ref: frequency in json", toJson(ft.status(), 20)["frequency"].toObject()["kHz"].toInt() == 14225
           && frameName(hex("FE FE 11 81 42 25 07 FD")) == "last measured 14.225 MHz");

    // The bypass toggle's exchange.
    report("ref: toggle request", controlCommand(Control::BypassToggle, 0) == hex("FE FE 05 01 00 00 FA FD"));
    Tracker tt;
    Decoder td;
    for (const Event& e : td.feed(hex("FA FF 00 00 00 00 1C FE FE 10 41 01 24 8A FD FE FE 10 42 02 37 75 FD"))) {
        tt.apply(e, 100);
    }
    const bool before = tt.status().network == 1 && tt.status().capPf == 124 && near(tt.status().indUh, 2.37, 1e-9);
    for (const Event& e : td.feed(hex("FE FE 05 01 00 00 FA FD"))) {
        tt.apply(e, 200);
    }
    const bool bypassed = tt.status().network == 0 && tt.status().capPf == 0 && tt.status().indUh == 0.0
        && toJson(tt.status(), 201)["network"].toString() == "bypass";
    for (const Event& e : td.feed(hex("FE FE 05 01 01 00 F9 FD"))) {
        tt.apply(e, 300);
    }
    report("ref: toggle replies: bypassed, then engaged", before && bypassed && tt.status().network == 1
           && toJson(tt.status(), 301)["network"].toString() == "in");

    // §7: status records.
    const Event r1 = Decoder().feed(hex("FF 00 95 00 00 1C")).value(0);
    const Event r2 = Decoder().feed(hex("FF 78 60 01 68 1C")).value(0);
    const Event r3 = Decoder().feed(hex("FF 00 71 00 50 18")).value(0);
    const Event r4 = Decoder().feed(hex("FF 00 00 00 00 0C")).value(0);
    const QVector<Event> rk = Decoder().feed(hex("FF A4 39 01 80 1C FF A6 00 02 10 1C"));
    report("record over 1000 W decoded whole: 1439 W / 18.0 W, then 1600 W",
           rk.size() == 2 && rk[0].kind == EventKind::Record && near(watts(rk[0].fwd), 1439.0, 1e-9)
           && near(watts(rk[0].ref), 18.0, 1e-9) && near(watts(rk[1].fwd), 1600.0, 1e-9));
    report("ref: 9.5 W / 0 W", near(watts(r1.fwd), 9.5, 1e-9) && watts(r1.ref) == 0.0);
    report("ref: 786.0 W / 16.8 W, SWR about 1.34", near(watts(r2.fwd), 786.0, 1e-9) && near(watts(r2.ref), 16.8, 1e-9)
           && near(swr(r2.fwd, r2.ref), 1.34, 0.01));
    report("ref: flags 18 = network in, bit 2 clear, bit 3 set", near(watts(r3.fwd), 7.1, 1e-9) && near(watts(r3.ref), 5.0, 1e-9)
           && flagNetworkIn(r3.flags) && !flagAmpBit2(r3.flags) && flagAmpBit3(r3.flags));
    report("ref: flags 0C = network out, no SWR", !flagNetworkIn(r4.flags) && swr(r4.fwd, r4.ref) == 0.0);

    // Tune notifications at 28.400 MHz (1.173 s apart).
    Tracker nt;
    Decoder nd;
    for (const Event& e : nd.feed(hex("FA FE FE 06 01 01 00 F8 FD"))) {
        nt.apply(e, 0);
    }
    const bool started = nt.status().tuning && nt.status().tuneBy == "auto";
    for (const Event& e : nd.feed(hex("FE FE 06 00 00 10 EA FD"))) {
        nt.apply(e, 1173);
    }
    report("ref: AUTO tune start and completion, raw result", started && !nt.status().tuning
           && nt.status().lastTuneMs == 1173 && nt.status().lastTuneRaw == "00 10");
    for (const Event& e : nd.feed(hex("FE FE 06 01 80 05 74 FD"))) {
        nt.apply(e, 2000);
    }
    report("ref: tune refusal keeps yy", nt.status().lastTuneResult == "failed" && nt.status().lastTuneRaw == "80 05");
}

}  // namespace

int main()
{
    testSplitStream();
    testFrames();
    testContinues();
    testGarbage();
    testTracker();
    testCurve();
    testReads();
    testControls();
    testReference();
    std::printf("%s\n", g_failed ? "FAILED" : "ALL PASSED");
    return g_failed ? 1 : 0;
}
