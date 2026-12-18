#pragma once

// MFJ-998 IntelliTuner on a serial port (rear DB-9, 4800 8N1). Listens to
// what the tuner reports by itself and publishes it as a snapshot. It writes
// only:
//  - the tune request (Mfj998::tuneCommand), when allowed by the operator,
//    the tuner is awake (RF on the line) and not already tuning. It never
//    keys the radio;
//  - the reads (Mfj998::queryCommand) when reads are enabled: 2 s after the
//    port opens, 3 s after each over or tune ends, and every 60 s, only
//    while the tuner sleeps, the rig is not transmitting and the line has
//    been quiet for 1.5 s. Each read is its own wake (00, FA, frame 5 ms
//    later, reply, FB); anything unexpected ends the round;
//  - the writes (Mfj998::controlCommand) when control is allowed, each
//    followed by the read that shows what it did. Receive only, except L / C
//    steps at 20 W or less and store memory; never while tuning. Step,
//    toggle and bypass writes are relative: never sent twice;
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
    void close();
    bool isOpen() const;
    // "COM12 (4800 8N1)", or the port and why it is not open.
    QString description() const;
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
    // Bypass is refused here ("range"): see requestBypass.
    bool requestControl(Mfj998::Control c, int value, QString* reason);

    // BYPASS (receive only): reads C steps, L steps and the capacitor side,
    // saves them (savedMatchChanged), sends 05 00 00 00 and checks C 0 / L 0
    // and flag bit 4 clear, all in one wake. A finished tune forgets the
    // saved match (savedMatchChanged with -1). Refused ("nothingtosave") when C and L already
    // read 0, so a good saved match is never overwritten with zeros.
    bool requestBypass(QString* reason);
    // RESTORE (receive only, only from C 0 / L 0): steps C and L up by the
    // saved counts, toggles the side once if it differs, and checks all
    // three. Refused with "nosaved" or "notbypassed" (relative steps from
    // anywhere but 0 would land in the wrong place).
    bool requestRestore(QString* reason);
    // The match BYPASS saved, kept in the settings across restarts: step
    // counts and side (0 transmitter, 1 antenna); -1 = none.
    void setSavedMatch(int cSteps, int lSteps, int side);
    bool hasSavedMatch() const { return m_savedC >= 0 && m_savedL >= 0 && m_savedSide >= 0 && (m_savedC > 0 || m_savedL > 0); }
    // The rig's TX status: no read is started while it transmits.
    void setTransmitting(bool on) { m_transmitting = on; }
    // Forward power on the line in watts (the RF-KIT's reading, the amp being
    // ahead of the tuner). L / C may be changed on the air only at or under
    // kHotMaxWatts, read within the last kHotPowerFreshMs.
    void setLinePower(double watts, double refWatts = -1);
    static constexpr double kHotMaxWatts = 20.0;  // MFJ-998 manual: manual tuning under 20 W
    static constexpr qint64 kHotPowerFreshMs = 1000;

    // Power telemetry (auto-status, 21 16 00 02): a power record every
    // 200 ms while keyed. Fixed at 00 02, one of the three settings tried on
    // the tuner (2026-12-15). With control writes allowed, the read cycle
    // writes it when the tuner reads otherwise; with them off nothing is
    // written and the tuner's own setting is used as found.
    static constexpr int kTelemetry = 0x0002;
    // Diagnostic: every raw FF record logged with the RF-KIT's readings over
    // the same window, and every amp reading while the tuner is awake; the
    // applet shows the raw reading (no smoothing).
    void setDiagnostic(bool on);

    // Sends FE FE 06 01 01 00 F8 FD once. Returns false with a reason
    // ("disabled", "offline", "norf", "tuning", "busy") when it does not.
    bool requestTune(QString* reason);

    // The current snapshot: decoded state plus connection fields.
    QJsonObject snapshot() const;

signals:
    void connected();
    void disconnected();
    void statusChanged(const QJsonObject& snapshot);
    void connectionFailed(const QString& errorString);
    // BYPASS saved a match; the owner keeps it in the settings.
    void savedMatchChanged(int cSteps, int lSteps, int side);

private:
    void onReadyRead();
    void tryOpen();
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
    int m_telemetryTries = 0;  // auto-status writes this connection (at most 3)
    bool m_telemetryBlockLogged = false;  // "not written, control off" logged once per connection
    bool m_diag = false;
    struct AmpWindow {
        int n = 0;
        double sum = 0, sumSqrt = 0, max = 0, last = -1;
        qint64 lastAtMs = -1;
    };
    AmpWindow m_ampWin;  // RF-KIT readings since the last FF record (diagnostic)
    qint64 m_diagPrevRecMs = -1;
    double m_linePowerW = -1;
    qint64 m_linePowerAtMs = -1;
    struct OverStats {
        int n = 0;
        double sum = 0, max = 0, refMax = 0, ampMax = -1;
        qint64 startMs = 0;
    };
    OverStats m_over;
    OverStats m_lastOverStats;  // the last over that had readings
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
    bool powerNow(double* w) const;  // the tuner's reading if fresh, else the amp's
    QTimer* m_pollTimer = nullptr;  // when the next round starts
    QTimer* m_periodicTimer = nullptr;  // every 60 s
    QTimer* m_stepTimer = nullptr;  // timeouts and gaps inside a round
    PollState m_pollState = PollState::Idle;
    struct Op {
        QByteArray frame;
        quint8 fn = 0, sub = 0;
        bool write = false;
        bool readback = false;  // the read that checks the write before it
        bool sent = false;  // the frame has gone out
        bool resent = false;  // sent a second time after no reply (on the air, store only)
        bool relative = false;  // a step, toggle or bypass: never sent twice
        int replyMs = 600;  // how long a write waits for its reply
        int seq = 0;  // part of BYPASS (1) or RESTORE (2): seqRead decides what follows
        int stage = 0;
        // BYPASS: follows the previous reply in the same wake, 5 ms after it
        // (one wake for all six frames: ~150 ms, against ~2 s one wake each).
        // Only reads and 05 00, so a frame with no answer in 200 ms may go
        // once more (chainRetried).
        bool chain = false;
        bool chainRetried = false;
        bool afterNoReply = false;  // read-back of a write that got no reply
        bool hot = false;  // L / C on the air (20 W or less): no wake byte while the tuner is awake
        int expect = -1;  // readback: the value the write asked for (-1 = report only)
        int before = -1;  // readback: the value before the write
        Mfj998::Query query = Mfj998::Query::Capacitance;
        QString label;
    };
    QVector<Op> m_pollQueue;
    enum { kSeqBypass = 1, kSeqRestore = 2 };
    struct SeqState {
        int c = -1, l = -1, side = -1, cPf = -1, lHund = -1;
    };
    SeqState m_seq;  // what the sequence has read so far
    int m_savedC = -1, m_savedL = -1, m_savedSide = -1;
    bool seqActive() const;
    Op seqRead(Mfj998::Query q, int seq, int stage, bool chain = false) const;
    void sendOnAir(const QByteArray& frame);  // 00, then the frame 10 ms later
    void sendChained();  // the head op, in the wake the previous reply came in
    bool m_pollAwake = false;  // during a round: FA seen since the last FB
    int m_tunesSeen = 0;  // tunes completed: a new tune forgets the saved match
    Op seqWrite(Mfj998::Control c, int value, int seq, int stage) const;
    void seqReply(const Op& op, int value);  // a sequence read's value
    void seqFail(const Op& op, const QString& why);
    static QString seqLabel(int seq);
    static QString matchText(int c, int l, int side);
    QVector<Op> controlOps(Mfj998::Control c, int value, bool hot) const;
    void enqueue(const QVector<Op>& ops);
    bool m_controlAllowed = false;
    QJsonObject m_lastCommand;
    void commandResult(const QString& label, const QString& result, bool ok);
    static Op readOp(Mfj998::Query q);
    qint64 m_lastRxMs = -100000;
    int m_pollFailures = 0;
    qint64 m_lastTuneRequestMs = 0;
    bool m_tuneAnswered = false;  // a 06 frame since the last tune request
    bool m_rfRecordLogged = false;  // "record during a command" logged for the op on the line
    QElapsedTimer m_clock;
    Mfj998::Decoder m_decoder;
    Mfj998::Tracker m_tracker;
};

}  // namespace AetherSDR
