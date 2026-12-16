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
//    at 20 W or less and store memory; never while tuning.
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
    // "range") when it does not.
    bool requestControl(Mfj998::Control c, int value, QString* reason);
    // BYPASS (on): save the L / C in use, set L 0 and C 0. RESTORE (off): set
    // the saved L / C back. Receive only. Extra reasons: "lcunknown" (L / C
    // not read yet), "nosaved" (nothing to restore).
    bool requestBypass(bool on, QString* reason);
    // The rig's TX status: no read is started while it transmits.
    void setTransmitting(bool on) { m_transmitting = on; }
    // Forward power on the line in watts (the RF-KIT's reading, the amp being
    // ahead of the tuner). L / C may be changed on the air only at or under
    // kHotMaxWatts, read within the last kHotPowerFreshMs.
    void setLinePower(double watts, double refWatts = -1);
    static constexpr double kHotMaxWatts = 20.0;  // MFJ-998 manual: manual tuning under 20 W
    static constexpr qint64 kHotPowerFreshMs = 1000;

    // Power telemetry (auto-status, 21 16 b3 b4). Only the three settings
    // tested on the tuner (2026-12-15) are accepted: 0x0002 (A, 200 ms),
    // 0x1001 (B, 100 ms), 0x3005 (C, 500 ms). b4 is the interval in 100 ms
    // steps; b3 is not known. Written in receive only, read back; kept until
    // changed (0x0002 again after a restart). Reasons as requestControl, plus
    // "untested" for any other value.
    bool requestTelemetry(int config, QString* reason);
    static bool telemetryTested(int config) { return config == 0x0002 || config == 0x1001 || config == 0x3005; }
    // The setting kept on the tuner, before the port opens (the saved choice).
    // Untested values are ignored. With control writes allowed, the read
    // cycle writes it when the tuner reads otherwise; with them off nothing
    // is written and the tuner's own setting is used as found.
    void setTelemetryTarget(int config)
    {
        if (telemetryTested(config)) {
            m_telemetryTarget = config;
        }
    }
    int telemetryTarget() const { return m_telemetryTarget; }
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
    int m_telemetryTarget = 0x0002;  // the auto-status setting kept on the tuner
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
        bool hot = false;  // L / C on the air (20 W or less): no wake byte while the tuner is awake
        int expect = -1;  // readback: the value the write asked for (-1 = report only)
        int before = -1;  // readback: the value before the write
        Mfj998::Query query = Mfj998::Query::Capacitance;
        QString label;
    };
    QVector<Op> m_pollQueue;
    QVector<Op> controlOps(Mfj998::Control c, int value, bool hot) const;
    void enqueue(const QVector<Op>& ops);
    int m_bypassL = -1, m_bypassC = -1;  // L (0.01 uH) / C (pF) saved by BYPASS
    bool m_controlAllowed = false;
    QJsonObject m_lastCommand;
    void commandResult(const QString& label, const QString& result, bool ok);
    static Op readOp(Mfj998::Query q);
    qint64 m_lastRxMs = -100000;
    int m_pollFailures = 0;
    qint64 m_lastTuneRequestMs = 0;
    QElapsedTimer m_clock;
    Mfj998::Decoder m_decoder;
    Mfj998::Tracker m_tracker;
};

}  // namespace AetherSDR
