#include "core/tnc/AgwpeServer.h"

#include "core/LogManager.h"
#include "core/tnc/Ax25Connection.h"

#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtEndian>

#include <utility>

namespace AetherSDR {

using ax25::Address;
using ax25::FrameType;

namespace {

constexpr int kDrainTickMs = 500;
// Upper bound on waiting for queued data to drain before honouring a host
// disconnect. Pat's own flush gives up after a minute; 300 baud HF can need
// longer for a full window, so allow ten minutes before dropping the data.
constexpr int kMaxDrainTicks = (10 * 60 * 1000) / kDrainTickMs;
constexpr int kMaxDigis = 7; // AX.25 allows 8 via addresses; AGWPE 'v' up to 7

QString norm(const QString& call) { return call.trimmed().toUpper(); }

} // namespace

AgwpeServer::AgwpeServer(QObject* parent)
    : QObject(parent)
    , m_link(new Ax25Connection(this))
    , m_drainTimer(new QTimer(this))
{
    m_drainTimer->setInterval(kDrainTickMs);
    connect(m_drainTimer, &QTimer::timeout, this, &AgwpeServer::onDrainTick);

    connect(m_link, &Ax25Connection::sendFrame, this, &AgwpeServer::onLinkSendFrame);
    connect(m_link, &Ax25Connection::connected, this, &AgwpeServer::onLinkConnected);
    connect(m_link, &Ax25Connection::disconnected, this, &AgwpeServer::onLinkDisconnected);
    connect(m_link, &Ax25Connection::connectFailed, this, &AgwpeServer::onLinkConnectFailed);
    connect(m_link, &Ax25Connection::dataReceived, this, &AgwpeServer::onLinkData);
    connect(m_link, &Ax25Connection::activity, this, [](const QString& line) {
        qCDebug(lcAx25).noquote() << "AGWPE link:" << line;
    });
}

AgwpeServer::~AgwpeServer()
{
    // Silent teardown: nothing may be keyed from a destructor.
    m_link->blockSignals(true);
    m_link->reset();
}

bool AgwpeServer::start(quint16 port)
{
    stop();
    m_server = new QTcpServer(this);
    // Loopback only: the host program runs on this machine. A LAN listener is
    // a separate decision (it lets anything on the network key the radio).
    if (!m_server->listen(QHostAddress::LocalHost, port)) {
        m_lastError = m_server->errorString();
        delete m_server;
        m_server = nullptr;
        emit activity(QStringLiteral("AGWPE server failed to listen on 127.0.0.1:%1: %2")
            .arg(port).arg(m_lastError));
        emit stateChanged();
        return false;
    }
    m_port = port;
    m_lastError.clear();
    connect(m_server, &QTcpServer::newConnection, this, &AgwpeServer::onNewConnection);
    emit activity(QStringLiteral("AGWPE server listening on 127.0.0.1:%1.").arg(port));
    emit stateChanged();
    return true;
}

void AgwpeServer::stop()
{
    if (m_client)
        dropClient(QStringLiteral("server stopped"));
    if (m_server) {
        m_server->close();
        m_server->deleteLater();
        m_server = nullptr;
        emit activity(QStringLiteral("AGWPE server stopped."));
    }
    emit stateChanged();
}

bool AgwpeServer::isListening() const
{
    return m_server && m_server->isListening();
}

void AgwpeServer::setLinkProfile(const ax25::LinkTimingProfile& profile)
{
    m_link->setLinkProfile(profile);
    m_link->setPaclen(m_paclenOverride > 0 ? m_paclenOverride
                                           : ax25::recommendedPaclen(profile.baud));
    m_link->applyRecommendedTimers();
}

void AgwpeServer::setPaclenOverride(int bytes)
{
    m_paclenOverride = qMax(0, bytes);
    setLinkProfile(m_link->linkProfile());
}

void AgwpeServer::setExternalTxPacing(std::function<bool()> channelBusy)
{
    m_link->setExternalTxPacing(true);
    m_link->setDeferUnpolledReject(true);
    m_link->setChannelBusyProvider(std::move(channelBusy));
}

void AgwpeServer::notifyTxStarted(const QByteArray& rawNoFcs) { m_link->notifyTxStarted(rawNoFcs); }
void AgwpeServer::notifyTxCompleted(const QByteArray& rawNoFcs) { m_link->notifyTxCompleted(rawNoFcs); }
void AgwpeServer::notifyTxDropped(const QByteArray& rawNoFcs) { m_link->notifyTxDropped(rawNoFcs); }

void AgwpeServer::setTransmitAllowed(bool allowed)
{
    if (m_transmitAllowed == allowed)
        return;
    m_transmitAllowed = allowed;
    if (!allowed) {
        m_drainTimer->stop();
        m_disconnectPending = false;
        // reset() is silent: nothing may be keyed once transmit is withdrawn.
        // disconnected() still fires and reports 'd' to the host.
        if (m_link->state() != Ax25Connection::State::Disconnected)
            m_link->reset();
    }
    emit stateChanged();
}

bool AgwpeServer::sessionActive() const
{
    return m_sessionOpen || m_link->state() != Ax25Connection::State::Disconnected;
}

QString AgwpeServer::statusSummary() const
{
    if (!isListening())
        return QStringLiteral("AGWPE: off");
    if (!m_client)
        return QStringLiteral("AGWPE: listening on 127.0.0.1:%1, no client").arg(m_port);
    switch (m_link->state()) {
    case Ax25Connection::State::Connecting:
        return QStringLiteral("AGWPE: connecting to %1").arg(m_remote.toString());
    case Ax25Connection::State::Connected:
        return QStringLiteral("AGWPE: connected %1 <-> %2, %3 frame(s) outstanding")
            .arg(m_local.toString(), m_remote.toString()).arg(outstandingFrames());
    case Ax25Connection::State::Disconnecting:
        return QStringLiteral("AGWPE: disconnecting from %1").arg(m_remote.toString());
    case Ax25Connection::State::Disconnected:
        break;
    }
    QStringList calls(m_registered.cbegin(), m_registered.cend());
    calls.sort();
    QStringList notes;
    for (const QString& c : std::as_const(calls)) {
        const auto addr = Address::parse(c);
        if (!addr)
            continue;
        if (const QString owner = inboundOwnerReason(*addr); !owner.isEmpty())
            notes << QStringLiteral("inbound to %1 answered by %2").arg(c, owner);
    }
    if (const QString busy = otherSessionReason(); !busy.isEmpty())
        notes << QStringLiteral("busy: %1").arg(busy);
    return QStringLiteral("AGWPE: client connected%1%2")
        .arg(calls.isEmpty() ? QString() : QStringLiteral(" as ") + calls.join(QLatin1Char(',')),
             notes.isEmpty() ? QString()
                             : QStringLiteral(" (") + notes.join(QStringLiteral("; "))
                                   + QLatin1Char(')'));
}

bool AgwpeServer::claimsFrame(const ax25::Frame& frame) const
{
    if (!m_client)
        return false;
    if (sessionActive())
        return frame.dest == m_local && frame.src == m_remote;
    if (!m_transmitAllowed || !gateReason().isEmpty())
        return false; // cannot answer, so leave inbound calls to others
    // Idle: only a connect request to a callsign the host registered. SABME is
    // claimed too so the link can answer DM and make a v2.2 caller fall back.
    if ((frame.type != FrameType::SABM && frame.type != FrameType::SABME)
        || !m_registered.contains(norm(frame.dest.toString()))) {
        return false;
    }
    // Leave the call to the Terminal or Mailbox while they have a session, and
    // to whichever of them answers this callsign (one responder per callsign).
    return otherSessionReason().isEmpty() && inboundOwnerReason(frame.dest).isEmpty();
}

void AgwpeServer::onAirFrame(const QByteArray& rawNoFcs)
{
    const auto frame = ax25::Frame::decode(rawNoFcs);
    if (!frame || !claimsFrame(*frame))
        return;
    if (!sessionActive()) {
        m_link->setLocalAddress(frame->dest); // answer the inbound call as dialed
        m_sessionChannel.reset();             // taken when the UA is keyed
    }
    m_link->onFrameReceived(*frame);
}

// ---- host side --------------------------------------------------------------

void AgwpeServer::onNewConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket* socket = m_server->nextPendingConnection();
        if (m_client) {
            emit activity(QStringLiteral("AGWPE: refused a second client (%1); one at a time.")
                .arg(socket->peerAddress().toString()));
            socket->abort();
            socket->deleteLater();
            continue;
        }
        socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
        m_client = socket;
        m_decoder.reset();
        m_registered.clear();
        connect(socket, &QTcpSocket::readyRead, this, &AgwpeServer::onReadyRead);
        connect(socket, &QTcpSocket::disconnected, this, &AgwpeServer::onClientGone);
        const QString peer = QStringLiteral("%1:%2")
            .arg(socket->peerAddress().toString()).arg(socket->peerPort());
        emit activity(QStringLiteral("AGWPE client connected: %1.").arg(peer));
        emit clientConnected(peer);
        emit stateChanged();
    }
}

void AgwpeServer::onReadyRead()
{
    if (!m_client)
        return;
    const QVector<agwpe::Frame> frames = m_decoder.feed(m_client->readAll());
    if (m_decoder.failed()) {
        dropClient(QStringLiteral("oversized or corrupt AGWPE frame"));
        return;
    }
    const QPointer<AgwpeServer> self(this);
    for (const agwpe::Frame& f : frames) {
        handleFrame(f);
        if (!self || !m_client)
            return;
    }
}

void AgwpeServer::onClientGone()
{
    dropClient(QStringLiteral("client disconnected"));
}

void AgwpeServer::dropClient(const QString& reason)
{
    if (!m_client)
        return;
    QTcpSocket* socket = m_client;
    m_client = nullptr;
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    m_registered.clear();
    m_decoder.reset();
    m_drainTimer->stop();
    m_disconnectPending = false;
    // The host is gone, and with it the only deliberate act that lets the port
    // key. Reset the link silently: no DISC goes out, nothing is keyed after the
    // client leaves, and the next client is never told "busy". The gateway
    // times the link out on its own.
    if (m_link->state() != Ax25Connection::State::Disconnected)
        m_link->reset();
    m_sessionOpen = false;
    m_sessionChannel.reset();
    emit activity(QStringLiteral("AGWPE client gone (%1).").arg(reason));
    emit clientDisconnected();
    emit stateChanged();
}

void AgwpeServer::send(const agwpe::Frame& f)
{
    if (!m_client)
        return;
    // One write per frame; see agwpe::encode().
    m_client->write(agwpe::encode(f));
}

void AgwpeServer::handleFrame(const agwpe::Frame& f)
{
    switch (f.kind) {
    case 'R': { // version: two little-endian uint16 pairs (major, 0, minor, 0)
        QByteArray v(8, '\0');
        qToLittleEndian<quint16>(2005, v.data());
        qToLittleEndian<quint16>(127, v.data() + 4);
        send({0, 'R', 0, {}, {}, v});
        break;
    }
    case 'G': // port information
        send({0, 'G', 0, {}, {}, QByteArrayLiteral("1;Port1 AetherModem AX.25;") + '\0'});
        break;
    case 'g': { // port capabilities; byte 6 is MAXFRAME, which Pat flow-controls on
        QByteArray caps(12, '\0');
        caps[1] = static_cast<char>(0xFF); // not in auto-update mode
        caps[4] = 63;                      // persist
        caps[5] = 10;                      // slot time
        caps[6] = 1;                       // MAXFRAME: k=1 on a half-duplex link
        caps[7] = sessionActive() ? 1 : 0;
        send({f.port, 'g', 0, {}, {}, caps});
        break;
    }
    case 'X': { // register callsign
        const auto addr = Address::parse(f.from);
        const bool ok = addr.has_value() && addr->isValid();
        if (ok) {
            m_registered.insert(norm(addr->toString()));
            m_hostPort = f.port;
        }
        send({f.port, 'X', 0, f.from, {}, QByteArray(1, ok ? '\x01' : '\x00')});
        emit activity(QStringLiteral("AGWPE: %1 %2 on port %3.")
            .arg(ok ? QStringLiteral("registered") : QStringLiteral("rejected callsign"),
                 f.from).arg(f.port));
        if (ok) {
            if (const QString owner = inboundOwnerReason(*addr); !owner.isEmpty()) {
                emit activity(QStringLiteral(
                    "AGWPE: inbound connects to %1 are answered by %2, not by this client; "
                    "it can still dial out as %1.").arg(addr->toString(), owner));
            }
        }
        emit stateChanged();
        break;
    }
    case 'x':
        m_registered.remove(norm(f.from));
        emit stateChanged();
        break;
    case 'C':
        handleConnect(f, false);
        break;
    case 'v':
        handleConnect(f, true);
        break;
    case 'D':
        if (m_link->isConnected() && !m_disconnectPending
            && norm(f.to) == norm(m_remote.toString())) {
            m_link->sendData(f.data);
            emit stateChanged();
        } else {
            qCDebug(lcAx25).noquote() << "AGWPE: dropped" << f.data.size()
                                      << "data bytes for" << f.to << "(no such session)";
        }
        break;
    case 'd':
        handleDisconnect(f);
        break;
    case 'Y': // outstanding frames on this connection; echo the addresses
        send({m_hostPort, 'Y', 0, f.from, f.to, agwpe::u32le(outstandingFrames())});
        break;
    case 'y': // outstanding frames on the port
        send({f.port, 'y', 0, {}, {}, agwpe::u32le(outstandingFrames())});
        break;
    case 'M':
        handleUnproto(f);
        break;
    case 'P': // login: no authentication on a loopback listener
    case 'm': // monitor on/off
    case 'k': // raw frames on/off
        break;
    default:
        qCDebug(lcAx25).noquote()
            << QStringLiteral("AGWPE: unsupported frame kind '%1' ignored").arg(QChar(f.kind));
        break;
    }
}

void AgwpeServer::handleConnect(const agwpe::Frame& f, bool viaDigis)
{
    const auto from = Address::parse(f.from);
    const auto to = Address::parse(f.to);
    auto refuse = [&](const QString& why) {
        emit activity(QStringLiteral("AGWPE: connect %1 -> %2 refused: %3").arg(f.from, f.to, why));
        // Pat shows this text as the dial error, so it carries the reason.
        send({m_hostPort, 'd', 0, f.to, f.from,
              QStringLiteral("*** DISCONNECTED From Station %1 (%2)\r").arg(f.to, why).toLatin1()});
    };
    if (!from || !to || !from->isValid() || !to->isValid()) {
        refuse(QStringLiteral("bad callsign"));
        return;
    }
    if (!m_transmitAllowed) {
        refuse(QStringLiteral("transmit not allowed: \"Allow transmit\" is off in AetherSDR"));
        return;
    }
    // Before connectRequested, so a refused connect changes nothing on the
    // radio (auto setup runs from that signal).
    if (const QString why = gateReason(); !why.isEmpty()) {
        refuse(QStringLiteral("transmit not allowed: %1").arg(why));
        return;
    }
    if (sessionActive()) {
        refuse(QStringLiteral("busy with %1").arg(m_remote.toString()));
        return;
    }
    // The Terminal and the Mailbox share this modem and slice: a dial now
    // would change the baud rate and mode under their live link.
    if (const QString why = otherSessionReason(); !why.isEmpty()) {
        refuse(QStringLiteral("busy: %1").arg(why));
        return;
    }
    QVector<Address> via;
    if (viaDigis) {
        const int count = f.data.isEmpty() ? 0 : static_cast<quint8>(f.data.at(0));
        if (count < 1 || count > kMaxDigis || f.data.size() < 1 + count * agwpe::kCallBytes) {
            refuse(QStringLiteral("bad digipeater list"));
            return;
        }
        for (int i = 0; i < count; ++i) {
            QByteArray field = f.data.mid(1 + i * agwpe::kCallBytes, agwpe::kCallBytes);
            const int nul = field.indexOf('\0');
            if (nul >= 0)
                field.truncate(nul);
            const auto hop = Address::parse(QString::fromLatin1(field));
            if (!hop || !hop->isValid()) {
                refuse(QStringLiteral("bad digipeater %1").arg(QString::fromLatin1(field)));
                return;
            }
            via.append(*hop);
        }
    }
    m_local = *from;
    m_remote = *to;
    m_outbound = true;
    m_sessionOpen = true;
    m_sessionChannel.reset(); // taken when the first SABM is keyed, after auto setup
    m_disconnectReported = false;
    m_disconnectPending = false;
    m_link->setLocalAddress(m_local);
    QStringList path;
    for (const Address& hop : via)
        path << hop.toString();
    emit activity(QStringLiteral("AGWPE: connecting %1 -> %2%3")
        .arg(m_local.toString(), m_remote.toString(),
             path.isEmpty() ? QString() : QStringLiteral(" via ") + path.join(QLatin1Char(','))));
    emit connectRequested(m_remote.toString());
    m_link->connectTo(m_remote, via);
    emit stateChanged();
}

void AgwpeServer::handleDisconnect(const agwpe::Frame& f)
{
    if (!sessionActive()) {
        // Nothing to tear down; the host still waits for a 'd' to complete.
        send({m_hostPort, 'd', 0, f.to, f.from,
              QStringLiteral("*** DISCONNECTED From Station %1\r").arg(f.to).toLatin1()});
        return;
    }
    switch (m_link->state()) {
    case Ax25Connection::State::Connecting:
        m_link->reset(); // cancel the dial; disconnected() reports 'd'
        break;
    case Ax25Connection::State::Connected:
        // Ax25Connection::disconnect() discards unsent data, so let the queue
        // drain first: the host's flush may have timed out on a slow link.
        if (outstandingFrames() > 0) {
            m_disconnectPending = true;
            m_drainTicks = 0;
            m_drainTimer->start();
            emit activity(QStringLiteral("AGWPE: disconnect requested; draining %1 frame(s) first.")
                .arg(outstandingFrames()));
        } else {
            m_link->disconnect();
        }
        break;
    case Ax25Connection::State::Disconnecting:
        break;
    case Ax25Connection::State::Disconnected:
        // Session open from the host's view only; close it.
        onLinkDisconnected(m_remote, false);
        break;
    }
}

void AgwpeServer::handleUnproto(const agwpe::Frame& f)
{
    if (!m_transmitAllowed) {
        emit activity(QStringLiteral("AGWPE: UI frame from %1 dropped (transmit not armed).")
            .arg(f.from));
        return;
    }
    if (const QString why = gateReason(); !why.isEmpty()) {
        emit activity(QStringLiteral("AGWPE: UI frame from %1 dropped (transmit not allowed: %2).")
            .arg(f.from, why));
        return;
    }
    const auto from = Address::parse(f.from);
    const auto to = Address::parse(f.to);
    if (!from || !to || !from->isValid() || !to->isValid())
        return;
    // A beacon is a line of text. The decoder accepts up to 64 KiB, which
    // would be minutes of key-down at 1200 baud and half an hour at 300.
    if (f.data.size() > kMaxUiBytes) {
        emit activity(QStringLiteral("AGWPE: UI frame from %1 dropped (%2 bytes; the limit is %3).")
            .arg(f.from).arg(f.data.size()).arg(kMaxUiBytes));
        return;
    }
    // Pat (wl2k-go <= 1.0.2) sends PID 0 on 'M'; an I/UI frame without layer 3
    // is 0xF0.
    const quint8 pid = f.pid ? f.pid : 0xF0;
    const ax25::Frame ui = ax25::Frame::makeUI(*to, *from, {}, f.data, pid);
    emit activity(QStringLiteral("AGWPE: UI %1>%2 (%3 bytes)")
        .arg(from->toString(), to->toString()).arg(f.data.size()));
    emit transmitFrame(ui.encode());
}

void AgwpeServer::onLinkSendFrame(const QByteArray& rawNoFcs)
{
    QString why = gateReason();
    if (!why.isEmpty()) {
        why = QStringLiteral("transmit not allowed: %1").arg(why);
    } else if (!m_sessionChannel) {
        // The session's first frame: from here on the channel must not change.
        // The snapshot relies on slice setters updating the model at once.
        // Only the RTL-SDR confirms controls instead (ReceiveControlPolicy::
        // Confirmed), and it cannot transmit; a transmitting backend that did
        // would need this to wait for auto setup's confirmed mode.
        if (m_channel)
            m_sessionChannel = m_channel();
    } else {
        why = channelChangeReason();
    }
    if (why.isEmpty()) {
        emit transmitFrame(rawNoFcs);
        return;
    }
    // The radio side withdrew permission mid-session (for example the TX slice
    // moved off the attached slice), or the slice was retuned. Key nothing, and
    // drop the link from a fresh stack frame: this runs inside Ax25Connection's
    // own emit.
    emit activity(QStringLiteral("AGWPE: frame not keyed (%1).").arg(why));
    queueAbort(why);
}

void AgwpeServer::queueAbort(const QString& why)
{
    if (m_abortQueued)
        return;
    m_abortQueued = true;
    QTimer::singleShot(0, this, [this, why] {
        m_abortQueued = false;
        abortSession(why);
    });
}

QString AgwpeServer::channelChangeReason() const
{
    if (!m_sessionChannel || !m_channel)
        return {};
    return agwpe::channelChangeReason(*m_sessionChannel, m_channel());
}

void AgwpeServer::channelChanged()
{
    if (!sessionActive())
        return;
    // The TX slice moving away is checked here too, not only before the next
    // frame: the modem's TX path would otherwise take TX back to this slice.
    if (const QString gate = gateReason(); !gate.isEmpty()) {
        abortSession(QStringLiteral("transmit not allowed: %1").arg(gate));
        return;
    }
    if (const QString why = channelChangeReason(); !why.isEmpty())
        abortSession(why);
}

void AgwpeServer::abortSession(const QString& why)
{
    if (!sessionActive())
        return;
    m_drainTimer->stop();
    m_disconnectPending = false;
    m_sessionChannel.reset();
    emit activity(QStringLiteral("AGWPE: dropping the link to %1 without keying: %2.")
        .arg(m_remote.toString(), why));
    // Report the reason first; the 'd' that reset() triggers is then a no-op.
    sendDisconnected(QStringLiteral("*** DISCONNECTED From Station %1 (%2)\r")
        .arg(m_remote.toString(), why));
    if (m_link->state() != Ax25Connection::State::Disconnected)
        m_link->reset(); // silent: no DISC
    else
        onLinkDisconnected(m_remote, false);
    emit sessionDropped();
}

void AgwpeServer::sendDisconnected(const QString& text)
{
    if (m_disconnectReported || !m_sessionOpen)
        return;
    m_disconnectReported = true;
    send({m_hostPort, 'd', 0, m_remote.toString(), m_local.toString(), text.toLatin1()});
}

// ---- link side --------------------------------------------------------------

void AgwpeServer::onLinkConnected(const Address& peer)
{
    if (!m_sessionOpen) { // inbound connect to a registered callsign
        m_local = m_link->localAddress();
        m_remote = peer;
        m_outbound = false;
        m_sessionOpen = true;
        m_disconnectReported = false;
        m_disconnectPending = false;
    }
    const QString text = m_outbound
        ? QStringLiteral("*** CONNECTED With Station %1\r").arg(peer.toString())
        : QStringLiteral("*** CONNECTED To Station %1\r").arg(peer.toString());
    send({m_hostPort, 'C', 0, peer.toString(), m_local.toString(), text.toLatin1()});
    emit activity(QStringLiteral("AGWPE: connected %1 <-> %2 (%3).")
        .arg(m_local.toString(), peer.toString(),
             m_outbound ? QStringLiteral("outbound") : QStringLiteral("inbound")));
    emit stateChanged();
}

void AgwpeServer::onLinkConnectFailed(const Address& peer, const QString& reason)
{
    sendDisconnected(reason.contains(QStringLiteral("DM"))
        ? QStringLiteral("*** DISCONNECTED From Station %1\r").arg(peer.toString())
        : QStringLiteral("*** DISCONNECTED RETRYOUT With %1\r").arg(peer.toString()));
    emit activity(QStringLiteral("AGWPE: connect to %1 failed: %2").arg(peer.toString(), reason));
}

void AgwpeServer::onLinkDisconnected(const Address& peer, bool byPeer)
{
    sendDisconnected(QStringLiteral("*** DISCONNECTED From Station %1\r").arg(peer.toString()));
    m_sessionOpen = false;
    m_sessionChannel.reset();
    m_disconnectPending = false;
    m_drainTimer->stop();
    emit activity(QStringLiteral("AGWPE: disconnected from %1 (%2).")
        .arg(peer.toString(), byPeer ? QStringLiteral("by peer") : QStringLiteral("local")));
    emit stateChanged();
}

void AgwpeServer::onLinkData(const QByteArray& data)
{
    if (!m_sessionOpen)
        return;
    // At most kMaxHostDataBytes per 'D' frame: Pat's reader panics if a single
    // 'D' frame is larger than its read buffer, and nothing on the receive
    // side limits a peer's I-frame to that.
    for (qsizetype at = 0; at < data.size(); at += kMaxHostDataBytes) {
        send({m_hostPort, 'D', 0xF0, m_remote.toString(), m_local.toString(),
              data.mid(at, kMaxHostDataBytes)});
    }
}

void AgwpeServer::onDrainTick()
{
    if (!m_disconnectPending || !m_link->isConnected()) {
        m_drainTimer->stop();
        m_disconnectPending = false;
        return;
    }
    if (outstandingFrames() == 0 || ++m_drainTicks >= kMaxDrainTicks) {
        m_drainTimer->stop();
        m_disconnectPending = false;
        m_link->disconnect();
    }
}

quint32 AgwpeServer::outstandingFrames() const
{
    if (!m_link->isConnected())
        return 0;
    const int paclen = qMax(1, m_link->paclen());
    const int queued = (m_link->sendQueueBytes() + paclen - 1) / paclen;
    return static_cast<quint32>(m_link->unacked() + queued);
}

} // namespace AetherSDR
