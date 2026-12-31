#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTcpSocket>
#include <QTimer>

#include <functional>

#ifdef HAVE_SERIALPORT
#include <QSerialPort>
#endif

#include "LpMeterProtocol.h"

namespace AetherSDR {

// Transport for a TelePost LP-100A RF wattmeter, a standalone RS-232 peripheral
// (not an IRadioBackend); design: docs/architecture/lp-100a-wattmeter-design.md.
// The ASCII records are identical over a COM port or raw ser2net TCP, so one
// LpMeter::ResponseParser serves either; one transport at a time. Measured
// differences from its peers:
//   1. The meter never pushes; it answers 'P', so this class owns a poll loop.
//   2. The wire is often SHARED (Node-RED, TelePost VCP via ser2net), so polling
//      is gated by LpMeter::PollGate: ride along, or poll when quiet.
//   3. Connected != working: the meter can wedge with TCP healthy.
//      dataFlowingChanged() reports it without dropping the link, so the applet
//      tile stays up.
class LpMeterConnection : public QObject {
    Q_OBJECT

public:
    explicit LpMeterConnection(QObject* parent = nullptr);

    bool isConnected() const { return m_connected; }

    // Whether a reconnect attempt is currently counting down. Exposed so the
    // timer's LIFECYCLE is observable -- disabling auto-reconnect must cancel
    // a pending retry, and that is otherwise invisible from outside.
    bool reconnectPending() const { return m_reconnectTimer.isActive(); }
    QString description() const;  // "COM4" or "192.168.1.7:2000", for status display
    // "SERIAL" / "NETWORK" for the applet's compact source label — derived
    // from the LIVE transport, never the persisted ConnectionMode setting
    // (same divergence rationale as AcomConnection::sourceLabel(): switching
    // the Radio Setup mode combo persists the setting without disconnecting,
    // so a serial link that later auto-reconnects would be mislabelled).
    QString sourceLabel() const;

#ifdef HAVE_SERIALPORT
    // Fixed 115200 8N1, no handshake — mandated by the meter's own spec, not
    // user-configurable. Firmware before 1.2.0.0 used 38400 and before 1.0.3
    // used 19200 without dBm or SWR; neither is supported, and an older unit
    // simply produces records the parser rejects rather than misreading them.
    void connectSerial(const QString& portName);
#endif
    // Network mode assumes a RAW TCP proxy (ser2net `connection type: raw`,
    // or a Lantronix/Digi device server — the manual itself blesses this
    // route). The proxy's connect banner, if any, is discarded by the
    // parser's resync rather than needing special handling here.
    void connectNetwork(const QString& host, quint16 port);

    // A meter plugged into a FlexRadio's USB port, reached through the radio's
    // passthrough cable (see LpMeter::CableSnapshot). This class stays free of
    // radio types: the owner supplies the hooks and forwards the cable's status
    // and data. An operator Connect is the go-ahead to set the cable to
    // passthrough 115200 8N1; it is left that way on disconnect. The link
    // follows the radio's cable status, so no reconnect timer is used. Only an
    // operator Connect changes a cable that is neither CAT nor passthrough;
    // startup, a replug or a radio reconnect refuses it instead.
    struct RadioCableHooks {
        std::function<LpMeter::CableSnapshot(const QString& serial)> snapshot;
        // Each returns false when the radio session refused the request.
        std::function<bool(const QString& serial, const LpMeter::CableChange& change)> configure;
        std::function<bool(const QString& serial, const QByteArray& bytes)> write;
    };
    void setRadioCableHooks(RadioCableHooks hooks);
    // The radio's view of a cable through the snapshot hook; unknown without it.
    LpMeter::CableSnapshot radioCableSnapshot(const QString& serial) const
    {
        return m_radioHooks.snapshot ? m_radioHooks.snapshot(serial) : LpMeter::CableSnapshot{};
    }
    enum class RadioCableIntent { Operator, Saved };
    void connectRadioCable(const QString& serial,
                           RadioCableIntent intent = RadioCableIntent::Operator);
    // The radio's current view of a cable; other serials are ignored. Send an
    // unknown snapshot when the cable is removed or the radio disconnects.
    void onRadioCableStatus(const QString& serial, const LpMeter::CableSnapshot& cable);
    void onRadioCableData(const QString& serial, const QByteArray& bytes);

    void disconnect();

    // Solo poll interval, clamped to the PollGate bounds. Applies at once.
    void setPollIntervalMs(qint64 ms);
    qint64 pollIntervalMs() const { return m_gate.soloIntervalMs(); }

    // Disabling must also CANCEL a retry already armed. Flipping the flag
    // alone left a pending 5 s timer to fire and reconnect once after the
    // operator had switched the option off -- the callback never re-read the
    // flag. Caught by @rfoust in review of #5320.
    //
    // NOTE: AcomConnection, SpeConnection and VkampConnection all still have
    // the flag-only version, so this is a deliberate divergence from three
    // siblings rather than an oversight; they have the same defect and it is
    // theirs to fix, not this PR's. See the design note's divergences table.
    void setAutoReconnect(bool on);

    // Operator-configured gauge ceilings. The meter reports WHICH range is
    // active but never what that range's ceiling in watts is — see
    // LpMeter::RangeCeilings.
    // `source` distinguishes a stored-config load from a deliberate settings
    // edit; see LpMeter::RangeTracker::CeilingSource for why that matters.
    void setRangeCeilings(const LpMeter::RangeCeilings& ceilings,
                          LpMeter::RangeTracker::CeilingSource source,
                          std::optional<int> editedRange = std::nullopt);

    // What the meter can be told. It has only "next" commands without an
    // answer, so each step waits until a reading shows the change, and
    // lastReading() is the only place that says what is set.
    enum class Setting { PowerReading, SwrAlarm };
    // `value` as in the reading: peakHoldMode, alarmSetPoint. Ignored while no
    // readings arrive, and for the alarm while there is power: on its way it
    // passes through Off.
    void changeSetting(Setting setting, int value);
    bool isChangingSetting() const;
    // Like the meter's Mode button. No reading tells which screen it shows.
    void showNextScreen();
    bool seesPower() const { return m_dataFlowing && m_lastReading.powerW >= 1.0; }

    const LpMeter::Reading& lastReading() const { return m_lastReading; }

    // Gauge scale for the currently displayed range, following the meter with
    // the expand-now/contract-slowly hysteresis in LpMeter::RangeTracker.
    double gaugeCeilingW() const { return m_range.ceilingW(); }
    bool   gaugeCeilingAutoExpanded() const { return m_range.ceilingAutoExpanded(); }

    // True while another client's polling is suppressing ours. Surfaced so
    // the applet can explain an update rate it does not control — otherwise
    // riding along behind a slow foreign poller looks like a bug.
    bool isRidingAlong() const { return m_gate.isRidingAlong(); }
    qint64 foreignIntervalMs() const { return m_gate.foreignIntervalMs(); }

    // False while the link is up but no valid record has arrived recently.
    bool isDataFlowing() const { return m_dataFlowing; }

signals:
    void connected();
    void disconnected();
    void connectionFailed(const QString& errorString);
    void readingUpdated(const AetherSDR::LpMeter::Reading& reading);
    // Emitted when the gauge scale changes, so the GUI re-applies ranges
    // rather than recomputing them per reading.
    void gaugeCeilingChanged(double ceilingW, bool autoExpanded);
    // Link is up but the meter has gone quiet, or has started talking again.
    void dataFlowingChanged(bool flowing);
    // The meter did not follow changeSetting(), or showNextScreen() could not be
    // sent.
    void settingNotChanged();

private slots:
    void onReadyRead();

private:
    friend class LpMeterConnectionTest;
    friend class LpMeterConnectionClockTest;
    friend class LpMeterSettingsDialogTest;

    enum class Mode { None, Serial, Network, Radio };

    void prepareConnection(Mode mode, const QString& endpoint, quint16 port = 0);
    void onTransportUp();
    void onTransportDown();
    void onTransportError(const QString& errorString);
    void onReading(const LpMeter::Reading& reading);
    void teardownDevice();
    void armReconnect();
    void pollTick();
    void setDataFlowing(bool flowing);
    void ingest(const QByteArray& chunk);
    bool writePoll();
    bool writeCommand(char command);
    struct Steps;
    // True when this tick went to a command instead of a poll.
    bool sendPendingCommand(qint64 now);
    bool sendStep(Steps& steps, int current, qint64 now);
    static void followReading(Steps& steps, int current, qint64 atMs);
    void forgetSettings();
    void evaluateRadioCable(const LpMeter::CableSnapshot& cable);
    void failRadioCable(const QString& reason);
    // Monotonic: every PollGate and RangeTracker decision is a difference of
    // two of these, and a wall-clock step backward would freeze them (#6803).
    qint64 nowMs() const;

    QIODevice*    m_device{nullptr};
    QTcpSocket    m_socket;
#ifdef HAVE_SERIALPORT
    QSerialPort*  m_serialPort{nullptr};
#endif

    LpMeter::ResponseParser m_parser;
    LpMeter::PollGate       m_gate;
    LpMeter::RangeTracker   m_range;
    LpMeter::RangeCeilings  m_ceilings;
    LpMeter::Reading        m_lastReading;

    Mode      m_mode{Mode::None};
    QString   m_lastSerialPort;
    QString   m_lastHost;
    quint16   m_lastPort{0};
    QString   m_lastRadioSerial;

    RadioCableHooks m_radioHooks;
    // Walking the cable to passthrough 115200 8N1. Set by an operator connect
    // and by the cable (re)appearing; cleared once ready, on failure, and when
    // a ready cable is changed away by someone else.
    bool m_radioWanted{false};
    bool m_radioConfiguring{false};
    bool m_radioCablePresent{false};
    // This configure cycle began with an operator Connect on a present cable,
    // so it may change a cable of another type.
    bool m_radioMayRetype{false};
    // The link dropped and is waiting to resume on its own (auto-reconnect),
    // not on an operator Connect; turning auto-reconnect off cancels it.
    bool m_radioResumeAutomatic{false};
    std::optional<LpMeter::CableChange> m_lastCableChange;
    // The radio must confirm each change by status within this window.
    QTimer m_cableConfigureTimer;

    bool m_connected{false};
    bool m_autoReconnect{false};
    bool m_deliberateDisconnect{false};
    bool m_dataFlowing{false};
    bool m_dataFlowStateKnown{false};

    QElapsedTimer m_clock;
    QTimer m_pollTimer;
    QTimer m_reconnectTimer;
    // Link-alive-but-meter-quiet watchdog. Restarted by every valid record.
    QTimer m_dataWatchdog;
    // Reports the poll gate's state only once it has held still. The gate can
    // legitimately flap for the first second of a connect while the foreign
    // cadence is still unknown, and logging each transition made an ordinary
    // startup read like a fault. Restarted by every transition; logs whatever
    // the state is when it finally fires.
    QTimer m_gateSettleTimer;

    // Latched so a permanently malformed stream logs once on the transition
    // into failure rather than at the ~10 Hz record rate — the same reason
    // AcomConnection latches its own decode warning, except that this
    // protocol has no checksum, so this warning is the only signal an
    // operator will ever get that the bytes are arriving but unusable.
    bool m_bytesWithoutRecords{false};
    qint64 m_lastRecordMs{-1};
    qint64 m_transportUpMs{-1};
    // When bytes first arrived after this connect. Needed because "no record
    // yet" is normal for the first moments of a link — the ser2net banner
    // arrives before any record — so the warning must be about a DURATION of
    // fruitless bytes, not about the first chunk.
    qint64 m_firstBytesMs{-1};
    // When the transport last accepted a poll byte, for the dim warning.
    qint64 m_lastPollMs{-1};
    // On the way to a setting: the value asked for, or -1, and its steps.
    struct Steps {
        char   command;
        int    count;             // of its values
        int    wanted{-1};
        int    sent{0};
        int    before{-1};        // -1: no step is waiting for its effect
        qint64 atMs{-1};
    };
    Steps m_powerSteps{LpMeter::kPeakAvgCommand, LpMeter::kPeakHoldModeCount};
    Steps m_alarmSteps{LpMeter::kAlarmCommand, LpMeter::kAlarmSetPointCount};
    int   m_screensToGo{0};
    bool  m_pollDue{false};       // the last tick went to a command
    // Start of the silence a logged dim reported, or -1 when none is open.
    // Survives reconnects to the same endpoint; changing the target clears it.
    qint64 m_silenceSinceMs{-1};
    // "Seen" is the gate's current state; "reported" is the last state
    // actually logged. Keeping them apart is what makes a flap that returns
    // to where it started produce no log at all.
    bool m_ridingAlongSeen{false};
    bool m_ridingAlongReported{false};
    bool m_gateStateReported{false};
};

}  // namespace AetherSDR
