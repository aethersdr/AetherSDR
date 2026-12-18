#pragma once

// MFJ-998 IntelliTuner rear DB-9 serial protocol (factory firmware 1208),
// as decoded from passive captures at VE3NSV, 2026-12-15. Nothing here comes
// from MFJ documentation; every rule below was observed on the air.
//
// Link: 4800 8N1. The tuner sleeps between overs and talks only while awake:
//
//   FA                       wake (RF arrived, or a byte was received)
//   FB                       sleep (~98 ms after the last byte it received
//                            when there is no RF; at RF off otherwise)
//   FF f1 f0 r1 r0 fl        status record: 16-bit forward and reflected
//                            counts, flags byte. Sent at wake (it then
//                            describes the PREVIOUS over), when a flag
//                            changes mid-over (a live reading of the current
//                            carrier), and as all zeros at RF off.
//   FE FE b1 b2 b3 b4 ck FD  frame; b1+b2+b3+b4+ck = 0 mod 256. The
//                            checksum byte can itself be FD.
//
// Frames seen: 06 01 01 00 tune started by AUTO, 06 01 00 00 tune started by
// command/button, 06 00 00 10 tune finished, 01 00 00 00 function 01 ack,
// 00 01 cc 00 error cc (01 unknown function, 02 bad byte 2, 03 bad data,
// 05 bad checksum).
//
// Flags: bit 0 antenna 2, bit 2 StickyTune, active low (not SWR OK, as it
// was first read: owner's tests 2026-12-18), bit 3 always set, bit 4 tuning
// network in circuit (clear = bypass: 1C in, 0C after 05 00), bit 5 SEMI
// mode (set by 21 14 01, cleared by 21 14 00).
//
// Commands this code can build, and nothing else:
//   FE FE 06 01 01 00 F8 FD  tune request (confirmed twice, 2026-12-15)
//   FE FE 10 41 00 00 AF FD  read C: reply 10 41 hh ll, BCD pF, high byte
//                            first (01 86 = 186 pF, 2026-12-15)
//   FE FE 10 42 00 00 AE FD  read L: reply 10 42 hh ll, BCD 0.01 uH
//                            (00 85 = 0.85 uH)
//   FE FE 11 03 00 00 EC FD  read antenna: reply 11 03 aa 00, aa 0 = ANT 1,
//                            else ANT 2 (W9MDB)
//   FE FE 11 06 00 00 E9 FD  read amp relay: reply 11 06 rr 00, rr 1 = on
//   FE FE 11 14 00 00 DB FD  read tuning mode (read-back after a set only;
//                            11 / 21 pairs as for 03 and 06 - not W9MDB's)
//   FE FE 11 00 00 00 EF FD  read C steps: reply 11 00 hh ll, BCD count of
//                            15.5 pF steps (41 = 635 pF)
//   FE FE 11 01 00 00 EE FD  read L steps: reply 11 01 hh ll, BCD count of
//                            0.095 uH steps (5 = 0.47 uH)
//   FE FE 11 02 00 00 ED FD  read capacitor side: reply 11 02 ss 00,
//                            00 transmitter side, 01 antenna side
//                            (these three: owner's tests, 2026-12-18)
// Writes. All work with no RF unless noted; on the air the connection sends
// the relay moves only at 20 W or less.
//   02 00 hh ll  C up by hhll steps (BCD), relative   02 01 hh ll  C down
//                reply 02 0d hh ll = the new C step count. 15.5 pF a step.
//   03 00 hh ll  L up by hhll steps (BCD), relative   03 01 hh ll  L down
//                reply 03 0d hh ll = the new L step count. 0.095 uH a step.
//   04 00 00 00  toggles the capacitor side (transmitter <-> antenna); reply
//                04 00 ss 00 = the new side
//   05 00 00 00  BYPASS: C and L to 0, flags 1C -> 0C. Echoed. There is no
//                "un-bypass": RESTORE is C and L stepped up from 0 to saved
//                step counts, and 04 00 once if the side differs.
//   (02, 03, 04, 05: owner's tests 2026-12-18. They are relative or
//   toggles: never sent twice for one request - a lost reply and a second
//   send would move twice. The position is read back instead.)
// Not built: 21 00 / 21 01 (set C / set L: echoed and not carried out with
// no RF), 22 01 (error 01), 05 01, 07 00, 07 01 (answer, do nothing seen),
// 21 0D (bank recall: depends on frequency), 06 00 00 00, and function 33
// (bootloader) never.
// Front-panel keys (TUNE, L / C up / down) send only status records, never
// frames. On the air about one command in ten got no reply (2026-12-16).
//   21 03 aa 00  antenna (aa = antenna - 1)
//   21 06 rr 00  amp relay (rr 1 = on)
//   21 14 mm 00  tuning mode (mm 1 = semi-auto, W9MDB; 0 = auto, inferred)
//   30 00 00 00  store the current setting in memory (W9MDB sends it after
//                a tune that ends under SWR 2.0)
//   21 16 b3 b4  auto-status (power telemetry); only 00 02, 10 01 and
//                30 05 have been tried, see autoStatusCommand
// The reads and writes are from W9MDB's AmpAutoTunerUtil; functions 02, 10
// and 11 exist on the 998 (error 02 to an invalid byte 2), 34 does not.
// Every frame goes the same way: a 00 byte wakes the tuner (FA ~4.5 ms
// later), the frame 5 ms after FA, then its reply. On the air too: the
// tuner is already awake, but without the 00 the first command of every
// transmission got no reply and was not carried out (2026-12-18, three of
// three; every later one answered). There the frame goes 10 ms after the
// 00, and an FA while awake is the answer to that 00, not a new over.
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

private:
    QByteArray buf_;
};

// Flags byte
inline bool flagAntenna2(quint8 f)
{
    return f & 0x01;
}
// Bit 2 is StickyTune, active low (2026-12-18).
inline bool flagStickyTuneOn(quint8 f)
{
    return !(f & 0x04);
}
inline bool flagNetworkIn(quint8 f)
{
    return f & 0x10;
}

// Forward and reflected are packed BCD in tenths of a watt, high byte first
// (W9MDB's MFJ-928 driver; every record captured from this MFJ-998, 37
// distinct bytes, is valid BCD - FF 81 10 = 811.0 W, FF 03 27 = 32.7 W).
// The earlier power-law curve was BCD read as binary. Returns -1 when a
// nibble is over 9 (not BCD).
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
    CSide };

// Auto-status (power telemetry), 21 16 b3 b4 / read 11 16. Tested on this
// 998 (firmware 1208) 2026-12-15, probe r5: each setting was echoed and read
// back; with RF the tuner then sends an FF record every b4 x 100 ms
// (00 02 -> 200 ms, 10 01 -> 100 ms, 30 05 -> 500 ms), none without RF and
// none after FB. The tuner was found at 00 00 (records only at wake / flag
// change / RF off). b3's meaning is unknown. The default is 00 02: 5 a second.
inline constexpr quint8 kTelemetryB3 = 0x00, kTelemetryB4 = 0x02;
QByteArray autoStatusCommand(quint8 b3, quint8 b4);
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
// CSideToggle and Bypass are part of BYPASS / RESTORE (the connection).
enum class Control { CUp,
    CDown,
    LUp,
    LDown,
    CSideToggle,
    Bypass,
    Antenna,
    AmpRelay,
    TuningMode,
    StoreMemory };
// True for the relative moves and toggles: never resent.
bool isRelative(Control c);
QByteArray controlCommand(Control c, int value);
// The read that shows what a write did; false for StoreMemory and Bypass.
bool readbackFor(Control c, Query* q);
// The value a read reply carries (pF, 0.01 uH, antenna 1/2, relay 0/1,
// mode byte, step count, side 0/1); -1 when it is not that reply or not BCD.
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
    QString tuneBy;  // "auto" / "command"
    qint64 tuneStartMs = 0;
    qint64 lastTuneMs = 0;  // duration of the last completed tune
    QString lastTuneResult;  // "finished" / "interrupted" / "failed: ..."
    double lastTuneSwr = 0;  // SWR in the tune-finished frame (BCD tenths), 0 = none
    qint64 lastTuneEndMs = 0;
    int tunesCompleted = 0;
    bool flagsKnown = false;
    quint8 flags = 0;
    Reading live;  // mid-over status record (current carrier)
    Reading lastOver;  // key-down record: the previous over
    bool keydownRecord = false;  // the last record was that key-down record
    int lastError = -1;  // last 00 01 cc 00 code
    int capPf = -1;  // read with 10 41 (-1 = not read yet)
    double indUh = -1;  // read with 10 42
    int antennaSel = 0;  // read with 11 03 (1 / 2, 0 = not read)
    int ampRelay = -1;  // read with 11 06 (1 on, 0 off, -1 not read)
    int tuningMode = -1;  // read with 11 14 (raw byte, -1 not read)
    int autoStatus = -1;  // read with 11 16: b3 << 8 | b4 (-1 not read)
    int cSteps = -1;  // read with 11 00, or the reply to a C step
    int lSteps = -1;  // read with 11 01, or the reply to an L step
    int cSide = -1;  // read with 11 02, or the reply to 04 00 (0 TX, 1 ANT)
    qint64 lcAtMs = 0;  // when the last of these replies came
    QString lastFrame;  // hex of the last frame of any kind
};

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

private:
    Status st_;
    bool expectKeydown_ = false;
    bool polling_ = false;
};

// The tuner snapshot (without connection fields), as the applet reads it.
QJsonObject toJson(const Status& st, qint64 nowMs);

}  // namespace Mfj998
}  // namespace AetherSDR
