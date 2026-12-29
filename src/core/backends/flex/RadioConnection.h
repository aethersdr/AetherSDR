#pragma once

#include "CommandParser.h"
#include "FlexCommandSession.h"
#include "core/RadioDiscovery.h"
#include "core/backends/IndependentTxControl.h"
#include "core/backends/SessionCommandGuard.h"

#include <QObject>
#include <QTcpSocket>
#include <QByteArray>
#include <QString>
#include <QHostAddress>
#include <QElapsedTimer>
#include <QTimer>
#include <functional>
#include <atomic>

namespace AetherSDR {

class FlexPttWireSession;

enum class ConnectionState {
    Disconnected,
    Connecting,
    Connected,
    Error
};

// TCP connection to a FlexRadio. Designed to live on a worker thread (#502).
// Call init() after moveToThread() to create the socket and timer.
class RadioConnection : public QObject {
    Q_OBJECT
    friend class TxOperationIntegrationTestAccess;
    friend class RadioConnectionSessionTestAccess;
    friend class SessionControlTestAccess;
    friend class TuneOutputControlTestAccess;
    friend class LanUdpKeepaliveTestAccess;
    friend class RadioAdministrationTestAccess;
    std::function<void(quint32, const QString&)> m_commandSinkForTest;

public:
    explicit RadioConnection(QObject* parent = nullptr);
    ~RadioConnection() override;

    ConnectionState state() const       { return m_state.load(); }
    quint32 clientHandle() const        { return m_handle; }
    bool isSyntheticDemo() const        { return m_syntheticDemo; }  // RFC #4288
    bool isConnected() const            { return m_state.load() == ConnectionState::Connected; }
    bool independentPttSupported() const;
    bool independentPttReady() const;
    QHostAddress radioAddress() const   { return m_radioAddr; }
    QHostAddress localAddress() const   { return m_localAddr; }
    quint16      localTcpPort() const   { return m_localPort; }
    RadioBindMode bindMode() const      { return m_bindMode; }
    QHostAddress explicitLocalBindAddress() const { return m_explicitBindAddr; }
    QHostAddress sessionLocalBindAddress() const  { return m_sessionBindAddr; }

    using ResponseCallback = std::function<void(int resultCode, const QString& body)>;

public slots:
    void init();  // Create socket + timer on the worker thread
    void connectToRadio(const RadioInfo& info);
    void connectToHost(const QHostAddress& address,
                       quint16 port = 4992,
                       RadioBindMode bindMode = RadioBindMode::Auto,
                       const QHostAddress& explicitBindAddr = {},
                       const QHostAddress& sessionBindAddr = {});
    void disconnectFromRadio();
    // Send sequenced teardown commands, wait for radio responses, then close.
    void gracefulDisconnect(quint32 handle,
                            const QString& rxStreamId,
                            quint32 streamRemoveSeq,
                            quint32 keepaliveStopSeq);
    // Transport-thread writes use the backend session's sequence allocator.
    void writeCommand(quint32 seq, const QString& command);
    FlexCommandSession::WriteResult writeTxCommand(quint32 seq, const QString& command,
        const TxCoordinator::Operation& operation, bool keying);
    FlexCommandSession::WriteResult dispatchCommand(quint32 seq, const QString& command);
    quint64 commandSessionGeneration() const { return m_sessionGeneration.load(); }
    // The status epoch lines are tagged with (FlexStatusIngress). Set on this
    // thread just before a session's connect, so every line of that session
    // carries it.
    void setLineEpoch(quint64 epoch) { m_lineEpoch.store(epoch); }
    quint64 lineEpoch() const { return m_lineEpoch.load(); }
    // The one admission rule for session and administration writes: the
    // caller's session is current and this transport is the one it opened.
    bool sessionWriteAdmitted(quint64 generation, const SessionCommandGuard& guard) const
    { return guard.current() && generation == m_sessionGeneration && isConnected(); }
    bool writeSessionCommand(quint32 seq, const QString& command,
                             quint64 generation, const SessionCommandGuard& guard);
    bool writeAdministrationCommand(quint32 seq, const QString& command,
        quint64 generation, const SessionCommandGuard& guard);
    void writeIndependentPtt(quint32 seq, const TxCoordinator::Command& command);
    void stopIndependentPtt(quint32 seq, const TxCoordinator::Operation& operation,
                            const TxCoordinator::StopRequest& request);

    // Demo fault harness (RFC #4288 #4): push a raw synthetic status line into
    // the normal receive path (parse → lineReceived), exactly as the connect
    // sequence does. Lets SimBackend inject faults that AE decodes as if the radio
    // sent them (e.g. "slice 0 … removed"). Only acts while in synthetic-demo mode.
    // A slot so SimBackend can invoke it queued onto this worker thread.
    void injectFaultStatus(const QString& line);

signals:
    void administrationCommandWritten(quint64 ticket, bool written);
    void independentPttStopped(const AetherSDR::TxStopEvidence& evidence);
    void stateChanged(ConnectionState state);
    void connected();
    void disconnected();
    void errorOccurred(const QString& message);
    // Every parsed line, once, tagged with its status epoch (setLineEpoch()).
    // FlexStatusIngress is its only subscriber.
    void lineReceived(const AetherSDR::ParsedMessage& line, quint64 epoch);
    void pingRttMeasured(int ms);
    // Demo mode: the user tuned the (synthetic) slice VFO. MainWindow's
    // wireBackendSeam() forwards this to SimBackend::setSliceFrequency so the
    // birdie demodulates against it (pitch shifts, zero-beats). (RFC #4288)
    void demoVfoChanged(double vfoMhz);
    // Demo mode: the user changed the slice mode (USB/LSB/…). Forwarded to
    // SimBackend::setSliceMode so the birdie demod picks the right sideband.
    void demoModeChanged(const QString& mode);
    // Demo radio-side DSP toggles → forwarded to SimBackend, which models them
    // audibly on the mixer the operator actually hears. (RFC #4288)
    void demoAnfChanged(bool on);
    void demoNbChanged(bool on);
    void versionReceived(const QString& version);
    // Emitted when a response (R-line) is received from the radio.
    // Callers register callbacks keyed by seq in their own maps. (#502)
    void commandResponse(quint32 seq, int resultCode, const QString& body);

private slots:
    void onSocketConnected();
    void onSocketDisconnected();
    void onSocketError(QAbstractSocket::SocketError error);
    void onReadyRead();
    void onHeartbeat();

private:
    void resetSocket();
    void resetSessionState();
    void processLine(const QString& line);
    void setState(ConnectionState s);
    bool writeSocketCommand(quint32 seq, const QString& command);
    FlexCommandSession::WriteResult writeSocketCommandResult(quint32 seq, const QString& command);
    std::unique_ptr<FlexPttWireSession> m_independentPtt;
    QTimer* m_independentPttTimer{nullptr};
    void updateIndependentPttTimer();

    // Demo mode (RFC #4288, Stage 2): when the connect target is the synthetic
    // demo radio, RadioConnection plays the radio's part locally instead of
    // dialing a socket — it assigns a handle, emits connected/versionReceived,
    // answers every writeCommand with an OK response, and (Stage 3) emits the
    // display-pan status. This keeps the whole RadioModel connect flow unchanged;
    // the only cost is these small demo branches in the wire class.
    void startSyntheticDemoConnect();
    void emitSyntheticStatus(const QString& line);
    static bool isDemoTarget(const RadioInfo& info);
    bool sendCommandAndWait(quint32 seq, const QString& command, int timeoutMs);
    void writeDisconnectMarker();
    int  kernelRttMs() const;   // read smoothed RTT from kernel TCP_INFO

    QTcpSocket*  m_socket{nullptr};
    QByteArray   m_readBuffer;
    // Bumped by resetSessionState() at every session edge. Deferred work
    // captures it so a timer armed in one session cannot fire into the next
    // (the synthetic-demo handshake). Only the connection thread mutates it;
    // the model thread reads it for admission and captures it to fence queued
    // commands.
    std::atomic<quint64> m_sessionGeneration{0};
    std::atomic<quint64> m_lineEpoch{0};
    QTimer*      m_heartbeat{nullptr};

    std::atomic<ConnectionState> m_state{ConnectionState::Disconnected};
    std::atomic<quint32> m_handle{0};
    // Current transport's prologue only; never inherited from model/discovery
    // metadata. Rejected remains terminal until resetSessionState().
    enum class PttProtocol { Unknown, Supported, Rejected };
    std::atomic<PttProtocol> m_pttProtocol{PttProtocol::Unknown};
    // Written on the connection thread, read from the GUI and network threads
    // (PanadapterStream::start, isSyntheticDemo callers) — so it needs the same
    // treatment as its m_state/m_handle siblings above, which are atomic for
    // exactly this reason.
    std::atomic<bool> m_syntheticDemo{false};   // true while connected to the demo radio
    quint32 m_lastPingSeq{0};
    QElapsedTimer m_pingStopwatch;  // fallback when kernel TCP_INFO unavailable

    QHostAddress m_radioAddr;   // cached for cross-thread reads
    QHostAddress m_localAddr;
    quint16      m_localPort{0};
    RadioBindMode m_bindMode{RadioBindMode::Auto};
    QHostAddress m_explicitBindAddr;
    QHostAddress m_sessionBindAddr;

    // Callbacks removed — responses emitted via commandResponse signal (#502)
};

} // namespace AetherSDR
