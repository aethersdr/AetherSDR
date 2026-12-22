#pragma once

// MFJ-998 IntelliTuner on a serial port (rear DB-9, 4800 8N1).
// Single-threaded: in AetherSDR it lives on the ExtControllers thread and
// the GUI reaches it only through Mfj998Link (queued calls and signals).
// Listens to what the tuner reports by itself and publishes it as a
// snapshot. It writes only:
//  - the tune request (Mfj998::tuneCommand), when allowed by the operator,
//    the tuner is awake (RF on the line) and not already tuning. Sent once;
//    it never keys the radio;
//  - the reads (Mfj998::queryCommand) when reads are enabled: 2 s after the
//    port opens, half a second after each over or tune ends, and every
//    60 s, only while the tuner sleeps, the rig is not transmitting and the
//    line has been quiet. One wake for the round (00, FA, the frame 5 ms
//    after FA and 30 ms after the 00 at the earliest), each further frame
//    5 ms after the previous reply; the next wake only 50 ms after the
//    tuner's FB. Anything unexpected ends the round. While RF is on the
//    line and the tuner is not tuning, the SWR (10 40) is read right after
//    a fresh power report, at most once a second (00, the frame 30 ms
//    later);
//  - the writes (Mfj998::controlCommand) when control is allowed, each
//    followed by the read that shows what it did. Receive only, except L / C
//    steps under 20 W and store memory; never while tuning. In receive
//    a command follows the reply on the line in the same wake; on the air
//    the power is checked again just before the frame. No write is ever
//    sent twice by this code: an uncertain outcome is read back;
//  - BYPASS and RESTORE (receive only): see requestBypass / requestRestore.
// See Mfj998Protocol.h.

#include "Mfj998Protocol.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVector>

class QIODevice;
class QTimer;

namespace AetherSDR {

class Mfj998Connection : public QObject {
    Q_OBJECT
public:
    explicit Mfj998Connection(QObject* parent = nullptr);
    ~Mfj998Connection() override;

    void open(const QString& portName);
    // Tests: use an already-open device in place of a serial port (no
    // socket or pty). The connection takes ownership; nothing reopens it.
    void openDevice(QIODevice* device, const QString& name);
    void close();
    bool isOpen() const;
    // "COM12 (4800 8N1)", or the port and why it is not open.
    QString description() const;
    // Always 4800 8N1 (Mfj998::kBaud): the tuner's default and the only
    // speed the integration handoff tested.
    int baudRate() const { return Mfj998::kBaud; }
    QString portName() const { return m_portName; }

    void setTuneAllowed(bool on) { m_tuneAllowed = on; }
    bool tuneAllowed() const { return m_tuneAllowed; }
    void setReadsEnabled(bool on);
    void setControlAllowed(bool on) { m_controlAllowed = on; }
    bool controlAllowed() const { return m_controlAllowed; }
    // Queues one write and its read-back. Returns false with a reason
    // ("nocontrol", "offline", "rf", "transmitting", "tuning", "busy",
    // "range", "power", "powerunknown") when it does not. The step controls
    // move one step (value is ignored). CSideToggle (04 00) is receive only.
    // BypassToggle is refused here ("range"): see requestBypass.
    bool requestControl(Mfj998::Control c, int value, QString* reason);
    // The control's name in the log and on the applet's last-command line.
    static QString controlLabel(Mfj998::Control c, int value);
    // Logs a refused request and emits refused().
    void reportRefusal(const QString& what, const QString& reason);

    // BYPASS (receive only), with the tuner's native toggle (05 01): reads
    // the network (10 43), C, L, the capacitor side and the antenna - the
    // snapshot - sends 05 01 once, and checks the network, C, L and side
    // again. Refused ("alreadybypassed") when the network already reads
    // bypassed: nothing is sent.
    bool requestBypass(QString* reason);
    // RESTORE (receive only): only while the snapshot of this session's own
    // BYPASS is still valid - a tune, the network read or reported engaged
    // (a settings write, memory recall, the front panel), an antenna change,
    // an unreadable power report or a reconnection end that
    // ("restoreinvalid"; "nosnapshot" when there is none). RF alone does
    // not: it only blocks commands while it is on. A RESTORE stopped before
    // its toggle went keeps RESTORE available. Checks
    // the network still reads bypassed and the antenna is the same, sends
    // 05 01 once and compares the network, C, L and side with the snapshot.
    // A mismatch is reported; nothing is corrected by itself.
    bool requestRestore(QString* reason);
    bool restoreAvailable() const { return m_snap.valid && m_snap.eligible; }
    // The rig's TX status: no read is started while it transmits.
    void setTransmitting(bool on) { m_transmitting = on; }
    // The radio's own TUNE carrier. On the air an L / C step is allowed only
    // while it is on (RFC #8030 condition 1): the tuner's power reading is
    // smoothed, so on SSB or CW the relays could switch above 20 W.
    void setRadioTune(bool on);
    // On the air (MFJ-998 manual, Version 1G). Manual tuning "must only be
    // attempted under low power (less than 20 watts)": an L / C step needs the
    // tuner's own power report from the last kHotPowerFreshMs under
    // kHotMaxWatts, and none at kHotMaxWatts or more in the last
    // kPeakWindowMs. TUNE needs "at least five watts" and at most "100 watts
    // with foldback", and the tuner's Amplifier Bypass Control on (it takes
    // an in-line amplifier off-line while tuning). STORE: "Settings with SWR
    // greater than 3.0 will not be stored." The tuner is the only power
    // source: no amplifier or other device is read.
    static constexpr double kHotMaxWatts = 20.0;  // MFJ-998 manual: manual tuning under 20 W
    static constexpr double kTuneMinWatts = 5.0;    // manual: at least five watts to tune
    static constexpr double kTuneMaxWatts = 100.0;  // manual: 100 W while tuning, with foldback
    static constexpr qint64 kPeakWindowMs = 1200;
    static constexpr qint64 kHotPowerFreshMs = 1000;

    // Sends FE FE 06 01 01 00 F8 FD once, never again by itself. Returns false with a reason
    // (tuneReadiness(), or "busy") when it does not.
    bool requestTune(QString* reason);
    // "" when the MFJ-998 manual's TUNE conditions hold: the radio's TUNE
    // carrier at 5 - 100 W by the tuner's own fresh reading and its Amplifier Bypass Control on;
    // else disabled, offline, norf, tuning, tuneradio (not the
    // radio's own TUNE carrier), powerunknown,
    // tunelow, tunehigh, notsteady (no steady carrier: SSB voice), ampunknown
    // or ampbypassoff.
    const char* tuneReadiness() const;

    // The current snapshot: decoded state plus connection fields.
    QJsonObject snapshot() const;

signals:
    void connected();
    void disconnected();
    void statusChanged(const QJsonObject& snapshot);
    void connectionFailed(const QString& errorString);
    // A request refused (Mfj998Link's asynchronous requests): the reason code.
    void refused(const QString& reason);

private:
    void onReadyRead();
    void tryOpen();
    void portOpened();  // logging, signals and polling once m_port is open
    void publish();
    void schedulePoll(int ms);
    void startPoll();
    void pollStep();  // next wake for the query at the head
    void pollTimeout();
    void endPoll(const char* why);  // nullptr = finished normally

    enum class PollState { Idle,
        WaitWake,
        WaitReply,
        WaitSleep,
        Gap };

    QIODevice* m_port = nullptr;  // a QSerialPort when built with Qt SerialPort
    QTimer* m_reopenTimer = nullptr;
    QTimer* m_tickTimer = nullptr;  // keeps the tune clock moving on the applet
    QString m_portName;
    QString m_lastError;
    bool m_tuneAllowed = false;
    bool m_readsEnabled = true;
    bool m_transmitting = false;
    bool m_radioTune = false;
    struct OverStats {
        int n = 0;
        double sum = 0, max = 0, refMax = 0;
        int swrTenths = -1;  // the last 10 40 read during the over
        qint64 startMs = 0;
    };
    OverStats m_over;
    OverStats m_lastOverStats;  // the last over that had readings
    // STORE: the tuner's SWR reading counts only for the setting it
    // measured. When the network last changed (a step, a toggle, a tune, a
    // settings write, a recall, an antenna or engaged change), and when this
    // over's last 10 40 reading came.
    qint64 m_networkChangedMs = 0;
    qint64 m_lcAirReadDueMs = -1;  // when C, L and the side are read on the air after a tune (-1: not owed)
    qint64 m_matchSinceMs = 0;  // a tune finished or the network engaged: C and L read before are old
    qint64 m_overSwrAtMs = -1;
    static constexpr int kStoreMaxSwrTenths = 30;  // manual: over SWR 3.0 is not stored
    // On SSB the tuner sleeps ~100 ms into every pause between words. A gap
    // under kOverHoldMs is the same over: one log line, and the applet keeps
    // RF and the last reading (rfHeld) instead of flickering to IDLE. The
    // tracker's own awake stays raw: tune, the 20 W gate and the wake byte
    // go by it.
    static constexpr int kOverHoldMs = 1500;
    QTimer* m_overEndTimer = nullptr;
    bool m_overOpen = false;
    qint64 m_overLastMs = 0;  // when the tuner last went to sleep in this over
    Mfj998::Reading m_heldLive;  // the over's last reading with power
    void endOver();
    double m_tunerPowerW = -1;  // the tuner's own forward power (auto-status records)
    qint64 m_tunerPowerAtMs = -1;
    bool powerNow(double* w) const;  // the tuner's own reading, if fresh
    qint64 m_highPowerAtMs = -1;  // the last report at kHotMaxWatts or more
    // "" when the carrier is fit for an L / C step; else the refusal reason
    // (powerunknown, power).
    const char* carrierCheck() const;
    QTimer* m_pollTimer = nullptr;  // when the next round starts
    QTimer* m_periodicTimer = nullptr;  // every 60 s
    QTimer* m_stepTimer = nullptr;  // timeouts and gaps inside a round
    PollState m_pollState = PollState::Idle;
    // A refresh asked for while a read pass or a command was on the line
    // (a flag change, a front-panel key): it runs once that work ends.
    bool m_refreshOwed = false;
    struct Op {
        QByteArray frame;
        quint8 fn = 0, sub = 0;
        bool write = false;
        bool readback = false;  // the read that checks the write before it
        bool sent = false;  // the frame has gone out
        bool relative = false;  // a step or toggle (never sent twice; no write is)
        int replyMs = 600;  // how long a write waits for its reply
        int seq = 0;  // part of BYPASS (1) or RESTORE (2): seqRead decides what follows
        int stage = 0;
        // In receive (every op but the on-air ones): follows the previous
        // reply in the same wake, 5 ms after it (~150 ms for BYPASS, against
        // ~2 s one wake each). A read with no reply in 850 ms goes again
        // after a fresh wake of its own, at most twice (retries). A write is
        // never sent again.
        bool chain = false;
        int retries = 0;
        int windowMisses = 0;  // wakes whose 30-80 ms window passed unsent
        bool airRead = false;  // a read while RF is on the line: never sent again, gives way to a command
        bool afterNoReply = false;  // read-back of a write that got no reply
        bool hot = false;  // sent on the air: its own 00 first, no FA awaited
        int zeroRefreshes = 0;  // 10 43 reads put before this write to refresh the 0 W evidence
        qint64 zeroCheckStartMs = -1;  // when the first of them was queued (m_clock)
        int expect = -1;  // readback: the value the write asked for (-1 = report only)
        int before = -1;  // readback: the value before the write
        Mfj998::Query query = Mfj998::Query::Capacitance;
        QString label;
    };
    QVector<Op> m_pollQueue;
    enum { kSeqBypass = 1, kSeqRestore = 2 };
    struct SeqState {
        int net = -1, cPf = -1, lHund = -1, side = -1, antenna = -1;
        int toggleReply = -1;  // the 05 01 reply's state (0 bypassed, 1 engaged)
        bool toggleNoReply = false;
    };
    SeqState m_seq;  // what the sequence has read so far
    // The state BYPASS captured before its toggle. Kept for diagnostics;
    // RESTORE only while eligible.
    struct BypassSnapshot {
        bool valid = false;
        int cPf = -1, lHund = -1, side = -1, antenna = -1;
        quint8 flags = 0;
        qint64 atMs = 0;
        bool eligible = false;
        QString blockedBy;  // why RESTORE is no longer possible
    };
    BypassSnapshot m_snap;
    void invalidateRestore(const QString& why);
    void noteSent(const Op& op);  // RESTORE's toggle uses the snapshot up
    static QString lcText(int cPf, int lHund, int side);
    bool seqActive() const;
    Op seqRead(Mfj998::Query q, int seq, int stage, bool chain = false) const;
    void sendOnAir(const QByteArray& frame);  // 00, then the frame 30 ms later (the tune request)
    void sendInWindow(quint32 gen);  // the head op's frame, 30-80 ms after its 00, on a quiet line
    void sendTuneFrame(const QByteArray& frame);  // the tune request, the same window
    bool lineBusy() const;  // bytes still arriving (or part of a frame held)
    static int replyWaitMs(const Op& op);
    static QString opName(const Op& op);
    void noteLate(qint64 dueMs);  // logs a frame the event loop sent late
    void waitForSleep();  // after a reply: the tuner's FB, or a quiet line
    quint32 m_sendGen = 0;  // a scheduled frame goes only if this is unchanged
    qint64 m_lastSleepMs = -1;  // the last FB (m_clock)
    qint64 m_sleepWaitStartMs = 0;
    int m_wakeTries = 0;  // wakes with no FA for the op at the head
    int m_lateFrames = 0;
    // The next wake waits this long after an FB (5 of 5 good at 50 ms on the
    // tuner, 2026-12-18); 300 ms between background reads.
    static constexpr int kAfterSleepMs = 50;
    static constexpr int kLateMs = 25;  // a frame this late is logged
    static constexpr int kQuietMs = 10;
    static constexpr int kStalePartMs = 30;  // a partial record or frame older than this is dropped  // no frame within this of the last byte received
    static constexpr int kLcAfterTuneMs = 300;  // from the tune's end to reading C and L on the air
    static constexpr int kReadRetries = 2;  // a read is sent at most three times
    static constexpr int kWindowMisses = 3;  // wakes whose window passes before the op is dropped
    static constexpr int kChainQuietMaxMs = 40;  // a chained frame waits this long for a quiet line
    qint64 m_lastReplyMs = 0;  // when the last reply ended (m_clock)
    void sendChained();  // the head op, in the wake the previous reply came in
    bool m_pollAwake = false;  // during a round: FA seen since the last FB
    qint64 m_wakeSentMs = 0;   // when the last wake byte 00 went (m_clock)
    qint64 m_swrReadAtMs = -1;  // the last on-air SWR read (m_clock); one a second at most
    void readSwrOnAir();
    void readOnAir(const QVector<Mfj998::Query>& queries);
    void dropAirReads();  // for an operator's command; the read on the line finishes
    Op seqWrite(Mfj998::Control c, int value, int seq, int stage) const;
    void seqReply(const Op& op, int value);  // a sequence read's value
    void seqFail(const Op& op, const QString& why);
    static QString seqLabel(int seq);
    QVector<Op> controlOps(Mfj998::Control c, int value, bool hot) const;
    void enqueue(const QVector<Op>& ops);
    bool m_controlAllowed = false;
    QJsonObject m_lastCommand;
    void commandResult(const QString& label, const QString& result, bool ok);
    void dropPendingCommand();  // disconnected: a command still "sending" has no result
    // The tuner would store the bypass as a match: the network bit reads
    // bypassed, or C and L read 0. C and L are not read on the air, so a 0 / 0
    // read before a tune or before the network engaged does not count.
    bool storeWouldSaveBypass() const;
    static Op readOp(Mfj998::Query q);
    // An L / C step on the air: the 20 W limit applies to it (a read,
    // STORE and the read-backs move no relay).
    static bool relayMove(const Op& op) { return op.hot && op.write && (op.fn == 0x02 || op.fn == 0x03); }
    // Integration handoff rule 1: a command in receive goes only with a 0 W
    // report from the tuner under kZeroFreshMs old and no RF report in the
    // last kIdleNoRfMs. The tuner does not send a report on every exchange
    // (104 of 500 network reads were followed by one in the native logs),
    // and AetherSDR does not read all the time while idle as the native app
    // does. So if the 0 W report is over kZeroRefreshMs old, 10 43 reads go
    // first, each after a wake of its own, until a report comes - for up to
    // kZeroCheckMs and kZeroRefreshes reads (operator's choice, 2026-12-21;
    // the handoff's app, polling constantly, reads twice at most). Reads
    // only. One 0 W report among RF reports (SSB, 2026-12-20 wfweb log) is
    // not idle: the no-RF window decides.
    enum class Gate { Ok, Refresh, Rf, Stale };
    Gate idleGate();  // for the op at the head, before it is sent
    static constexpr qint64 kZeroFreshMs = 1500;
    static constexpr qint64 kZeroRefreshMs = 900;
    static constexpr qint64 kIdleNoRfMs = 1200;
    static constexpr int kZeroRefreshes = 8;
    static constexpr qint64 kZeroCheckMs = 2000;
    // Handoff rule 6, operator's form (2026-12-21): a command sent with no
    // reply is never sent again; its read-back decides what it did (the
    // network for BYPASS / RESTORE, the step count for L / C, ...). Read-
    // backs of an unanswered command go again, each after a wake of its
    // own, for up to kVerifyMs. If the state still cannot be read, the keys
    // are held ("stateunknown") and the setting is read every
    // kRecoverEveryMs until a read gives it; then they come back by
    // themselves. No unlock key.
    void beginVerify(const Op& write);  // a command with a read-back has gone out
    void endVerify();  // its read-back answered
    void stateUnknown(const QString& why);
    void recoverState();
    bool m_verifyPending = false;
    qint64 m_verifySentMs = 0;
    Mfj998::Query m_verifyQuery = Mfj998::Query::NetworkState;
    QString m_verifyLabel;
    bool m_verifyToggle = false;  // the BYPASS / RESTORE toggle
    QString m_unknownWhy;  // non-empty: keys held until m_verifyQuery reads
    QTimer* m_recoverTimer = nullptr;
    static constexpr qint64 kVerifyMs = 3000;
    static constexpr int kRecoverEveryMs = 3000;
    int m_lastFlags = -1;  // the last report's flags byte (handoff rule 8)
    qint64 m_zeroAtMs = -1;  // the last 0 W report (m_clock); -1 none / not readable
    qint64 m_lastRfMs = -1;  // the last report with power (m_clock)
    qint64 m_lastRxMs = -100000;
    int m_pollFailures = 0;
    qint64 m_lastTuneRequestMs = 0;
    bool m_tuneAnswered = false;  // a 06 frame since the last tune request
    bool m_tunePending = false;  // a tune request waiting for its 06 01
    bool m_rfRecordLogged = false;  // "record during a command" logged for the op on the line
    QElapsedTimer m_clock;
    Mfj998::Decoder m_decoder;
    Mfj998::Tracker m_tracker;
};

}  // namespace AetherSDR
