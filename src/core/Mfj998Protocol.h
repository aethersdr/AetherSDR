#pragma once

// MFJ-998 IntelliTuner rear DB-9 serial protocol (factory firmware 1208),
// as decoded from captures at VE3NSV, 2026-12-15 to 2026-12-20 ("MFJ-998
// serial protocol reference", field edition 1.0), with the frame format and
// part of the command table from W9MDB's AmpAutoTunerUtil (public domain).
// MFJ publishes no serial protocol; the on-air limits come from its manual.
// docs/architecture/mfj998-tuner-design.md gives the source of each command.
//
// Link: 4800 8N1 (the tuner's default; its speed setting, 11 15, is never
// read or written). The tuner sleeps between overs and talks only while awake:
//
//   FA                       wake (RF arrived, or a byte was received)
//   FB                       sleep (~98 ms after the last byte it received
//                            when there is no RF; at RF off otherwise)
//   FF f1 f0 r1 r0 fl        status record: forward and reflected power,
//                            packed BCD tenths of a watt, and a flags byte.
//   FE FE b1 b2 b3 b4 ck FD  frame; b1+b2+b3+b4+ck = 0 mod 256. The
//                            checksum byte can itself be FD.
//
// Flags: bit 0 ANT 2; bit 4 network engaged (clear = bypass or C 0 / L 0,
// verified against 10 43); bit 5 SEMI. Bit 3 follows the amplifier relay
// setting (11 06): clear, it refuses TUNE and AUTO (ampRelayOff); set, it
// allows nothing by itself. Bit 2 is provisional (probably the live amplifier
// permission): shown raw, never used as an interlock.
// Bit 2 is NOT StickyTune; that is read with 11 05.
//
// Frames received: 06 01 01 00 tune started by AUTO, 06 01 00 00 tune
// started by command / button, 06 00 b3 b4 tune finished (b3 b4 kept raw:
// the final SWR in BCD tenths, by observation; not documented by MFJ), 06 01 8x yy tune refused
// (kept raw), 00 01 cc 00 error cc (01 unknown function, 02 unknown
// selector, 03 bad data, 05 bad checksum).
//
// Reads this code builds (fn sel 00 00; the reply repeats fn sel):
//   10 40  SWR, BCD tenths; live only while RF is on the line
//   10 41  C, BCD pF            10 42  L, BCD 0.01 uH
//   10 43  network: 00 00 bypass (or C 0 / L 0), 01 00 engaged
//   11 00  C relay steps (BCD)  11 01  L relay steps (BCD)
//   11 02  capacitor side: 00 transmitter, 01 antenna
//   11 03  antenna: 00 ANT 1, 01 ANT 2
//   11 05  StickyTune: 00 00 off, 01 00 on
//   11 06  amplifier relay      11 14  mode: 00 AUTO, 01 SEMI
//   11 16  auto-status (power records while keyed)
//   11 80  last measured frequency: the reply's selector is 80, 81 or 82
//          and its low nibble is the ten-thousands digit of kHz
//          (11 81 42 25 = 14 225 kHz); 0 = nothing measured yet
// Writes this code builds, and nothing else:
//   02 00 / 02 01 hh ll   C up / down by hhll steps (BCD, relative)
//   03 00 / 03 01 hh ll   L up / down by hhll steps (BCD, relative)
//   04 00 00 00           capacitor side toggle; reply 04 00 ss 00
//   05 01 00 00           native bypass toggle: reply 05 01 00 00 =
//                         bypassed, 05 01 01 00 = engaged again with the
//                         match in use before (2026-12-18 capture). Sent
//                         once per operator press, never twice in a row by
//                         itself.
//   21 03 aa 00  antenna (aa = antenna - 1)      21 06 rr 00  amp relay
//   21 14 mm 00  mode (1 = SEMI)                 30 00 00 00  store
//   06 01 01 00  tune request (needs RF)
// Toggles, steps, tune and store are never sent again by this code when an
// answer is missing: a lost reply after the move would make a second move.
// The reads that follow show what happened.
// Never built: function 31 (stopped the tuner answering until a power
// cycle) and 33 (bootloader), 42 4C, 05 00, 07 xx, 21 00 / 21 01, 21 02,
// 21 0D (memory recall, depends on frequency), 21 15 (serial speed) and
// 21 16 (power-report rate).
//
// Every request goes after a wake byte: idle, 00, FA, the frame 5 ms
// later (30 ms after the 00 at the earliest); on the air the tuner is
// already awake and the frame goes 30 ms after the 00 (without it the first
// command of a transmission was lost),
// and an FA while awake is the answer to that 00, not a new over.
//
// Pure codec: Qt Core only, so tests/mfj998_protocol_test.cpp links it alone.

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace AetherSDR {
namespace Mfj998 {

enum class EventKind { Wake,
    Sleep,
    Record,
    Frame,
    BadFrame,
    Stray };

struct Event {
    EventKind kind = EventKind::Stray;
    QByteArray bytes;  // exactly as received
    quint16 fwd = 0;  // Record only
    quint16 ref = 0;
    quint8 flags = 0;
};

// Streaming parser: bytes may arrive split anywhere.
class Decoder {
public:
    QVector<Event> feed(const QByteArray& data);
    void reset() { buf_.clear(); }
    bool pending() const { return !buf_.isEmpty(); }  // part of a frame or record held

private:
    QByteArray buf_;
};

// Flags byte
inline bool flagAntenna2(quint8 f)
{
    return f & 0x01;
}
// Bit 2 provisional, bit 3 the amplifier relay setting (see the header).
inline bool flagAmpBit2(quint8 f)
{
    return f & 0x04;
}
inline bool flagAmpBit3(quint8 f)
{
    return f & 0x08;
}
inline bool flagSemi(quint8 f)
{
    return f & 0x20;
}
inline bool flagNetworkIn(quint8 f)
{
    return f & 0x10;
}

// Forward and reflected are packed BCD in tenths of a watt, high byte first
// (W9MDB's MFJ-928 driver; every record captured from this MFJ-998, 37
// distinct bytes, is valid BCD - FF 81 10 = 811.0 W, FF 03 27 = 32.7 W).
// The earlier power-law curve was BCD read as binary. From 1000 W the
// tuner sends whole watts with the leading 1 as A in the high nibble
// (A4 39 = 1439 W; A6 00 = 1600 W, its top of scale). bcd2 returns -1 when
// a nibble is over 9; watts returns -1 when the reading is neither form.
int bcd2(quint8 hi, quint8 lo);
double watts(quint16 raw);
// SWR from forward / reflected watts. 0 when not computable.
double swrFromWatts(double fwdW, double refW);
double swr(quint16 fwd, quint16 ref);

bool frameChecksumOk(const QByteArray& frame);  // FE FE ... FD
QString frameName(const QByteArray& frame);  // "" when unknown

// Start a tune. The tuner tunes only with RF present.
QByteArray tuneCommand();

// The read-only queries (see the header comment).
enum class Query { Capacitance,
    Inductance,
    Antenna,
    AmpRelay,
    TuningMode,
    AutoStatus,
    CSteps,
    LSteps,
    CSide,
    NetworkState,  // 10 43
    Swr,  // 10 40
    StickyTune,  // 11 05
    Frequency,  // 11 80
    SerialSpeed };  // 11 15: the tuner's serial-speed setting, index 00-04

// Power reports (auto-status), read 11 16: with RF the tuner sends an FF
// record every b4 x 100 ms (00 02 -> 200 ms, 10 01 -> 100 ms, 30 05 ->
// 500 ms). Read only: the rate is the operator's front-panel setting (200 ms
// recommended by the integration handoff), and no write builder exists for
// 21 16 - any settings write takes the tuner out of bypass.

// The serial speed: 4800 8N1 only (the tuner's default, and the only speed
// the integration handoff tested). The tuner's speed setting (11 15, index
// 00-04) is never read or written; its reply is only named if one is seen.
inline constexpr int kBaud = 4800;
inline constexpr int kTunerBauds[] = { 4800, 9600, 19200, 38400, 57600 };
inline int baudForIndex(int i)
{
    return i >= 0 && i < 5 ? kTunerBauds[i] : -1;
}

// Wake timing. The frame goes no sooner than kWakeToFrameMs after the wake
// byte 00 (the guided RF tests that answered 404 of 405 reads used a ~31 ms
// median), and when the tuner answers FA, no sooner than kFaToFrameMs after it.
// Integration handoff (tested on the station): FA within ~350 ms of the 00;
// the frame 30-80 ms after the 00 (later, wake again); the reply within
// ~850 ms.
inline constexpr int kWakeToFrameMs = 30;
inline constexpr int kFaToFrameMs = 5;
inline constexpr int kFrameLatestMs = 80;
inline constexpr int kFaWaitMs = 350;
inline constexpr int kReplyMs = 850;
QByteArray queryCommand(Query q);

// Step counts the step commands and RESTORE accept (BCD on the wire). 255:
// set L over 255 steps got error 03, and 255 C steps is 3950 pF.
inline constexpr int kStepMax = 255;

// L is a count of 0.095 uH steps (the smallest coil on the schematic:
// .095 .095 .19 .38 .76 1.52 3.04 6.08 12.16 uH). Every L read so far is
// steps x 9.5 hundredths, truncated (0.85 = 9, 0.95 = 10, 2.37 = 25,
// 3.13 = 33). Set L (21 01) takes the step count in BCD: on 2026-12-15
// 21 01 01 05 (105 steps) was answered 21 01 00 33 and L read 3.13 uH
// (33 steps - clamped, probably by the LC limit), 21 01 03 03 and 03 23
// (over 255 steps) got error 03.
inline int lSteps(int hundredths)
{
    return int(hundredths / 9.5 + 0.5);
}
inline int lHundredths(int steps)
{
    return int(steps * 9.5);
}

// The writes (see the header comment). value: a step count (1 to
// kStepMax) for the step controls, 1 / 2 for Antenna, 0 / 1 for AmpRelay and
// TuningMode (1 = semi), unused otherwise. Empty when value is out of range.
// BypassToggle (05 01) is BYPASS / RESTORE in the connection.
enum class Control { CUp,
    CDown,
    LUp,
    LDown,
    CSideToggle,
    BypassToggle,
    Antenna,
    AmpRelay,
    TuningMode,
    StickyTune,
    StoreMemory };
// True for the relative moves and toggles: never resent.
bool isRelative(Control c);
QByteArray controlCommand(Control c, int value);
// The read that shows what a write did; false for StoreMemory.
bool readbackFor(Control c, Query* q);
// The value a read reply carries (pF, 0.01 uH, antenna 1/2, relay 0/1,
// mode byte, step count, side 0/1, network 0/1, SWR tenths, StickyTune 0/1,
// frequency kHz); -1 when it is not that reply, not BCD or not a known value.
int replyValue(const QByteArray& frame, Query q);
QByteArray frame4(quint8 b1, quint8 b2, quint8 b3, quint8 b4);
// True when frame is the reply to q: its function / sub-function, or an
// error frame (00 01 cc 00).
bool isReplyTo(const QByteArray& frame, Query q);

struct Reading {
    bool valid = false;
    quint16 fwd = 0, ref = 0;
    quint8 flags = 0;
    bool noValue = false;  // forward 0.1-0.2 W, nothing reflected: no RF (noise floor)
    qint64 atMs = 0;
};

struct Status {
    bool awake = false;  // RF present (or woken by a byte)
    bool tuning = false;
    QString tuneBy;  // who started the tune in progress: "auto" (06 01 01 00, seen), "command" (06 01 00 00,
                     // reported: front panel or a command), "sticky" (06 01 02 00, unconfirmed) or
                     // "aethersdr" (a start answering AetherSDR's own request; markTuneByHost)
    QString lastTuneBy;  // the same for the last tune that ended; "" when its start was not seen
    qint64 tuneStartMs = 0;
    qint64 lastTuneMs = 0;  // duration of the last completed tune
    QString lastTuneResult;  // "finished" / "interrupted" / "failed: ..."
    int lastTuneSwrTenths = -1;  // of a finished tune; -1 when not BCD
    QString lastTuneRaw;  // b3 b4 of the 06 00 / 06 01 8x frame, as received ("00 10")
    qint64 lastTuneEndMs = 0;
    bool lastTuneEarlier = false;  // a new over began since that tune
    // The match that tune found: the first reads after it (-1 not read yet).
    int tunedCapPf = -1, tunedCSide = -1;
    double tunedIndUh = -1;
    int tunesCompleted = 0;
    bool flagsKnown = false;
    quint8 flags = 0;
    qint64 flagsAtMs = 0;
    Reading live;  // mid-over status record (current carrier)
    Reading lastOver;  // key-down record: the previous over
    bool keydownRecord = false;  // the last record was that key-down record
    int lastError = -1;  // last 00 01 cc 00 code
    int capPf = -1;  // read with 10 41 (-1 = not read yet)
    double indUh = -1;  // read with 10 42
    int antennaSel = 0;  // read with 11 03 (1 / 2, 0 = not read)
    int ampRelay = -1;  // read with 11 06 (1 on, 0 off, -1 not read)
    qint64 ampRelayAtMs = 0;
    int tuningMode = -1;  // read with 11 14 (raw byte, -1 not read)
    qint64 tuningModeAtMs = 0;
    int autoStatus = -1;  // read with 11 16: b3 << 8 | b4 (-1 not read)
    int cSteps = -1;  // read with 11 00, or the reply to a C step
    int lSteps = -1;  // read with 11 01, or the reply to an L step
    int cSide = -1;  // read with 11 02, or the reply to 04 00 (0 TX, 1 ANT)
    qint64 lcAtMs = 0;  // when the last of these replies came
    int network = -1;  // 1 engaged, 0 bypass: 10 43, flag bit 4 or the 05 01 reply
    qint64 networkAtMs = 0;
    int stickyTune = -1;  // read with 11 05 (1 on, 0 off)
    int swrTenths = -1;  // read with 10 40 while RF is on the line
    qint64 swrAtMs = 0;
    int freqKhz = -1;  // read with 11 80 (0 = nothing measured yet)
    qint64 freqAtMs = 0;
    QString lastFrame;  // hex of the last frame of any kind
};

// The amplifier relay (Amplifier Bypass Control) is off: read off, or flag
// bit 3 clear in a report no older than that read (switched off at the front
// panel). False when neither says so: ampRelay -1 is still "not read".
inline bool ampRelayOff(const Status& st)
{
    return st.ampRelay == 0 || (st.flagsKnown && !flagAmpBit3(st.flags) && st.flagsAtMs > st.ampRelayAtMs);
}

// The settings as shown: the last read, or the flag bit of a later report
// (changed at the front panel). A setting never read stays unknown.
inline int ampRelayNow(const Status& st)
{
    return st.ampRelay >= 0 && st.flagsKnown && st.flagsAtMs > st.ampRelayAtMs ? (flagAmpBit3(st.flags) ? 1 : 0) : st.ampRelay;
}
inline int tuningModeNow(const Status& st)
{
    return st.tuningMode >= 0 && st.flagsKnown && st.flagsAtMs > st.tuningModeAtMs ? (flagSemi(st.flags) ? 1 : 0) : st.tuningMode;
}

// The tuner is no longer on the match its last tune found: a recalled match,
// a step or a bypass.
inline bool matchChangedSinceTune(const Status& st)
{
    return (st.tunedCapPf >= 0 && st.capPf != st.tunedCapPf) || (st.tunedIndUh >= 0 && st.indUh != st.tunedIndUh)
        || (st.tunedCSide >= 0 && st.cSide != st.tunedCSide) || (st.network == 0 && st.networkAtMs > st.lastTuneEndMs);
}

// Folds decoder events into a Status. Timestamps are the caller's clock.
class Tracker {
public:
    void apply(const Event& e, qint64 nowMs);
    const Status& status() const { return st_; }
    void reset()
    {
        st_ = Status();
        expectKeydown_ = false;
        polling_ = false;
    }
    // While a read is in flight the FA it causes is not RF: it must not
    // mark the tuner awake or make the next record the previous over.
    void setPolling(bool on) { polling_ = on; }
    // A tune start (or refusal) that answers AetherSDR's own TUNE request.
    // A new over began: the last tune's result is from an earlier one.
    void markTuneEarlier() { st_.lastTuneEarlier = true; }
    void markTuneByHost()
    {
        if (st_.tuning) {
            st_.tuneBy = QStringLiteral("aethersdr");
        } else {
            st_.lastTuneBy = QStringLiteral("aethersdr");
        }
    }

private:
    Status st_;
    bool expectKeydown_ = false;
    bool polling_ = false;
};

// The tuner snapshot (without connection fields), as the applet reads it.
QJsonObject toJson(const Status& st, qint64 nowMs);

}  // namespace Mfj998
}  // namespace AetherSDR
