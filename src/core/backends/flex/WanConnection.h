#pragma once
#include "core/backends/SessionCommandGuard.h"

#include "core/backends/RemoteRadioAccount.h"
#include "CommandParser.h"
#include "FlexCommandSession.h"

#include <QObject>
#include <QSslSocket>
#include <QByteArray>
#include <QElapsedTimer>
#include <QString>
#include <QHostAddress>
#include <QTimer>
#include <QVector>
#include <functional>
#include <atomic>

namespace AetherSDR {

// Pinned-cert cache management for the Pinned Certificates settings UI
// (#2951 / GHSA-wfx7-w6p8-4jr2). Backs the same store WanConnection
// uses for TOFU pin enforcement; defined in WanConnection.cpp so the
// JSON shape stays in one place.
namespace WanCertCache {
    QVector<PinnedCertInfo> listPinnedCerts();
    void forgetPinnedCert(const QString& host);
    void forgetAllPinnedCerts();
}

// Manages a TLS connection to a FlexRadio over the internet (SmartLink).
// Speaks the same V/H/R/S/M protocol as RadioConnection but over TLS,
// with an initial "wan validate handle=<h>" handshake.
//
// Emits the same signals as RadioConnection so RadioModel can use either.
class WanConnection : public QObject {
    Q_OBJECT
    friend class FlexWanSessionTestAccess;

public:
    explicit WanConnection(QObject* parent = nullptr);
    ~WanConnection() override;

    bool isConnected() const    { return m_connected; }
    bool isSocketIdle() const   { return m_socket.state() == QAbstractSocket::UnconnectedState; }
    quint32 clientHandle() const { return m_handle; }
    QHostAddress radioAddress() const { return m_socket.peerAddress(); }
    quint16 localTcpPort() const { return m_socket.localPort(); }

    // Connect via TLS to radio's public IP with WAN handle auth
    void connectToRadio(const QString& host, quint16 tlsPort,
                        const QString& wanHandle);
    void disconnectFromRadio();
    void abortConnection();

    using ResponseCallback = std::function<void(int resultCode, const QString& body)>;
    // Admission can reject synchronously through the callback and return zero.
    quint32 sendCommand(const QString& command,
                        ResponseCallback callback = nullptr);
    quint64 commandSessionGeneration() const { return m_sessionGeneration; }
    FlexCommandSession& commands() { return m_commands; }
    // The status epoch lines are tagged with (FlexStatusIngress::bindLive()).
    void setLineEpoch(quint64 epoch) { m_lineEpoch = epoch; }
    quint64 lineEpoch() const { return m_lineEpoch; }
    void forgetSessionReply(quint32 sequence, quint64 generation)
    { m_commands.forget(generation, sequence); }
    // The one admission rule for session and administration writes: the
    // caller's session is current and this transport is the one it opened.
    bool sessionWriteAdmitted(quint64 generation, const SessionCommandGuard& guard) const
    { return guard.current() && generation == m_sessionGeneration && isConnected(); }
    quint32 sendSessionCommand(const QString& command, quint64 generation,
                               const SessionCommandGuard& guard, ResponseCallback callback = {});
    quint32 sendAdministrationCommand(const QString& command, quint64 generation,
        const SessionCommandGuard& guard, ResponseCallback callback);

    // Phase 2 of GHSA-wfx7-w6p8-4jr2 (#2951): operator decides whether
    // to accept a new cert presented during a mismatch.  Connection is
    // paused — wan validate has NOT been sent — until one of these
    // methods is called by the UI in response to certFingerprintMismatch.
    //
    //   accept → overwrite the stored pin with the presented fingerprint
    //            and resume the WAN handshake.
    //   reject → tear the TLS session down and surface an error to the
    //            caller; the radio never sees an authenticated session.
    void acceptPresentedCert();
    void rejectPresentedCert();

signals:
    void connected();
    void disconnected();
    void errorOccurred(const QString& message);
    // The attempt ended over the radio's certificate: none was presented, its pin
    // could not be saved, or the operator rejected it. Emitted instead of
    // errorOccurred: the operator must act before another attempt.
    void certificateRefused(const QString& reason);
    // Every parsed line, once, tagged with its status epoch (setLineEpoch()).
    // FlexStatusIngress is its only subscriber.
    void lineReceived(const AetherSDR::ParsedMessage& line, quint64 epoch);
    void versionReceived(const QString& version);
    void pingRttMeasured(int ms);

    // Phase 2 of GHSA-wfx7-w6p8-4jr2 (#2951). Fired when onTlsConnected
    // detects a fingerprint mismatch against the stored pin. The UI is
    // expected to prompt the operator and respond with accept/reject.
    // While waiting for the response no wan validate is sent — an
    // attacker on a hostile path never sees an authenticated session.
    void certFingerprintMismatch(const QString& host,
                                 const QString& expectedHex,
                                 const QString& presentedHex);

private slots:
    void onTlsConnected();
    void onTlsDisconnected();
    void onSslErrors(const QList<QSslError>& errors);
    void onSocketError(QAbstractSocket::SocketError error);
    void onReadyRead();
    void onHeartbeat();

private:
    friend class WanConnectionTestAccess;
    friend class FlexCommandTestAccess;
    friend class SessionControlTestAccess;
    friend class RadioAdministrationTestAccess;

    void processLine(const QString& line);

    QSslSocket m_socket;
    void resetSessionState();   // drop everything scoped to one TLS session

    QByteArray m_readBuffer;
    QTimer     m_heartbeat;
    QString    m_wanHandle;

    bool    m_connected{false};
    quint64 m_sessionGeneration{0};
    quint64 m_lineEpoch{0};
    bool    m_validated{false};  // wan validate sent
    quint32 m_handle{0};
    quint32 m_lastPingSeq{0};
    QElapsedTimer m_pingStopwatch;

    // TOFU cert pin (GHSA-wfx7-w6p8-4jr2). Captured on first connect
    // to a given host; subsequent connects enforce on mismatch via the
    // certFingerprintMismatch signal + accept/reject methods (phase 2).
    QString m_host;
    QString m_expectedFingerprintHex;
    QString m_presentedFingerprintHex;  // pending on mismatch, awaiting UI decision
    bool    m_awaitingCertDecision{false};
    // Send wan validate once the pin decision lands (and at the end of
    // the normal first-use / match path too). Factored out so the
    // mismatch-accept path lands at exactly the same handshake step
    // the no-prompt paths use.
    void sendWanValidate();
    void checkPeerFingerprint(const QString& fpHex);
    void refuseCertificate(const QString& reason);

    FlexCommandSession m_commands;
};

} // namespace AetherSDR
