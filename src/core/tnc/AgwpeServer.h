#pragma once

#include "core/tnc/AgwpeFraming.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25LinkTiming.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>

#include <functional>

class QTcpServer;
class QTcpSocket;
class QTimer;

namespace AetherSDR {

class Ax25Connection;

// AGWPE-over-TCP TNC: lets a host program that drives packet through an AGWPE
// TNC (Pat, the Winlink client, is the target) run connected-mode AX.25 over
// AetherModem without an external bridge. The host never sees AX.25 frames:
// it asks for a connection, exchanges byte data, and polls how many frames are
// still outstanding; this class runs the link itself on an Ax25Connection, so
// the T1/T2/T3 timers are sized from AetherModem's real airtime.
//
// Proof-of-concept scope:
//   * one host client at a time, loopback-only listener;
//   * one AX.25 session at a time (one radio, half duplex);
//   * outbound connects ('C', and 'v' via digipeaters), inbound connects to a
//     registered callsign (Pat's listen mode), connected data, disconnect, the
//     outstanding-frame queries Pat uses for flow control and flush, and
//     unproto UI frames ('M', Pat's beacon).
//
// RF-agnostic like TncTerminal/PmsMailbox: feed decoded frames to onAirFrame()
// (only those claimsFrame() accepts) and key what transmitFrame() emits.
class AgwpeServer : public QObject {
    Q_OBJECT

public:
    explicit AgwpeServer(QObject* parent = nullptr);
    ~AgwpeServer() override;

    static constexpr quint16 kDefaultPort = 8000; // AGWPE convention

    // Listen on 127.0.0.1:port. Returns false (see lastError()) on failure.
    bool start(quint16 port);
    void stop();
    bool isListening() const;
    quint16 port() const { return m_port; }
    QString lastError() const { return m_lastError; }
    bool hasClient() const { return m_client != nullptr; }

    // Air interface the link runs over; re-derives paclen and T1/T2/T3.
    void setLinkProfile(const ax25::LinkTimingProfile& profile);
    // Operator overrides applied after the profile (0 = keep the derived value).
    void setPaclenOverride(int bytes);

    // Whether the host may cause transmissions. While false the server refuses
    // connects (with a reason the host shows), drops UI frames, does not answer
    // inbound connects, and drops a live session WITHOUT keying (no DISC).
    void setTransmitAllowed(bool allowed);
    bool transmitAllowed() const { return m_transmitAllowed; }

    // A second transmit condition supplied by the owner (the radio side): it
    // returns why the host may not key right now, or an empty string when it
    // may. Checked on every connect, UI frame, inbound connect and outgoing
    // link frame. While it blocks, connects are refused with the reason, UI
    // frames are dropped, inbound connects are left alone, and a live session
    // is dropped WITHOUT keying. No gate means no extra condition.
    using TransmitGate = std::function<QString()>;
    void setTransmitGate(TransmitGate gate) { m_gate = std::move(gate); }

    const Ax25Connection* link() const { return m_link; }
    bool sessionActive() const;
    QString statusSummary() const;

    // Whether a decoded frame belongs to this server's session (or is an
    // inbound connect to a callsign the host registered). The caller must feed
    // a claimed frame here and NOT to the terminal or mailbox: an idle data
    // link answers stray I-frames with DM, which tears down the session.
    bool claimsFrame(const ax25::Frame& frame) const;

public slots:
    void onAirFrame(const QByteArray& rawNoFcs);

signals:
    // A raw AX.25 frame (address..info, no FCS) to key on the air. The owner
    // attaches transmit authority; the server holds none.
    void transmitFrame(const QByteArray& rawNoFcs);
    // A host client connected / went away. The owner creates and invalidates
    // that client's transmit authority on these.
    void clientConnected(const QString& peer);
    void clientDisconnected();
    // The host asked to connect to `peer`; the modem RX tap must be running.
    void connectRequested(const QString& peer);
    void stateChanged();
    void activity(const QString& message);

private:
    void onNewConnection();
    void onReadyRead();
    void onClientGone();
    void dropClient(const QString& reason);

    void handleFrame(const agwpe::Frame& f);
    void handleConnect(const agwpe::Frame& f, bool viaDigis);
    void handleDisconnect(const agwpe::Frame& f);
    void handleUnproto(const agwpe::Frame& f);
    void send(const agwpe::Frame& f);
    void sendDisconnected(const QString& text);

    QString gateReason() const { return m_gate ? m_gate() : QString(); }
    void onLinkSendFrame(const QByteArray& rawNoFcs);
    void abortSession(const QString& why); // silent: never keys

    void onLinkConnected(const ax25::Address& peer);
    void onLinkDisconnected(const ax25::Address& peer, bool byPeer);
    void onLinkConnectFailed(const ax25::Address& peer, const QString& reason);
    void onLinkData(const QByteArray& data);
    void onDrainTick();

    // Frames the host has handed us that the peer has not acknowledged:
    // in flight plus still queued (rounded up to whole I-frames).
    quint32 outstandingFrames() const;

    QTcpServer* m_server{nullptr};
    QPointer<QTcpSocket> m_client;
    agwpe::Decoder m_decoder;
    quint16 m_port{kDefaultPort};
    QString m_lastError;

    quint8 m_hostPort{0};          // AGWPE radio port the host registered on
    QSet<QString> m_registered;    // upper-case "CALL-SSID"

    Ax25Connection* m_link{nullptr};
    ax25::Address m_local;         // session's local address
    ax25::Address m_remote;        // session peer
    bool m_outbound{false};        // the host dialed (vs. an inbound connect)
    bool m_sessionOpen{false};     // a session exists from the host's view
    bool m_disconnectReported{false};
    bool m_disconnectPending{false}; // host sent 'd' while data still queued
    QTimer* m_drainTimer{nullptr};
    int m_drainTicks{0};
    int m_paclenOverride{0};
    bool m_transmitAllowed{true};
    TransmitGate m_gate;
    bool m_abortQueued{false};
};

} // namespace AetherSDR
