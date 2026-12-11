#include "core/backends/icom/IcomStream.h"

#include <QAbstractSocket>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QTimer>
#include <QUdpSocket>
#include <QVariant>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <utility>

#ifdef Q_OS_MACOS
#include <sys/socket.h>
#endif

namespace AetherSDR::icom {

Q_LOGGING_CATEGORY(lcIcomStream, "aether.icom.stream")

namespace {

// How often the reorder buffer is examined. Well below kReorderHoldMs so a gap
// is noticed with time left to actually repair it.
constexpr int kReorderTickMs = 20;
// Retain at most one bounded receive lap while a missing packet is repaired.
constexpr int kMaxReorderPackets = 64;
constexpr int kMaxDatagramsPerLap = 64;
constexpr int kMinReceiveBufferBytes = 256 * 1024;
constexpr quint16 kRestartFarBehindThreshold = 64;

std::span<const std::uint8_t> asSpan(const QByteArray& b)
{
    return {reinterpret_cast<const std::uint8_t*>(b.constData()),
            static_cast<std::size_t>(b.size())};
}

// The three RS-BA1 streams fail independently and for different reasons, so a
// failure that does not say which one failed sends the operator to the wrong
// setting. Logged as a bare int() elsewhere in this file; a name costs nothing.
const char* roleName(IcomStream::Role r)
{
    switch (r) {
    case IcomStream::Role::Control: return "control";
    case IcomStream::Role::Serial:  return "CI-V";
    case IcomStream::Role::Audio:   return "audio";
    }
    return "?";
}

bool isFatalNetworkSocketError(QAbstractSocket::SocketError error) noexcept
{
    switch (error) {
    case QAbstractSocket::NetworkError:
    case QAbstractSocket::SocketAddressNotAvailableError:
    case QAbstractSocket::HostNotFoundError:
    case QAbstractSocket::SocketAccessError:
        return true;
    default:
        return false;
    }
}

bool isFatalNetworkErrno(int err) noexcept
{
#ifdef EADDRNOTAVAIL
    if (err == EADDRNOTAVAIL) {
        return true;
    }
#endif
#ifdef ENETUNREACH
    if (err == ENETUNREACH) {
        return true;
    }
#endif
#ifdef EHOSTUNREACH
    if (err == EHOSTUNREACH) {
        return true;
    }
#endif
#ifdef ENETDOWN
    if (err == ENETDOWN) {
        return true;
    }
#endif
#ifdef EHOSTDOWN
    if (err == EHOSTDOWN) {
        return true;
    }
#endif
    return false;
}

void configureUdpSocketOptions(QUdpSocket& socket)
{
    const QVariant currentBuf = socket.socketOption(QAbstractSocket::ReceiveBufferSizeSocketOption);
    if (!currentBuf.isValid() || currentBuf.toInt() < kMinReceiveBufferBytes) {
        socket.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption,
                               kMinReceiveBufferBytes);
    }

#ifdef Q_OS_MACOS
    const qintptr descriptor = socket.socketDescriptor();
    if (descriptor >= 0) {
        const int fd = static_cast<int>(descriptor);
        int serviceType = NET_SERVICE_TYPE_VO;
        ::setsockopt(fd, SOL_SOCKET, SO_NET_SERVICE_TYPE, &serviceType, sizeof(serviceType));
        int noSigPipe = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
        int rcvBuf = 0;
        socklen_t rcvLen = sizeof(rcvBuf);
        if (::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvBuf, &rcvLen) != 0
            || rcvBuf < kMinReceiveBufferBytes) {
            int want = kMinReceiveBufferBytes;
            ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &want, sizeof(want));
        }
    }
#endif
}

}  // namespace

IcomStream::IcomStream(QObject* parent) : QObject(parent) {}

IcomStream::~IcomStream() { stop(); }

bool IcomStream::start(const Config& config)
{
    if (!bindOnly(config)) {
        return false;
    }
    beginHandshake();
    return true;
}

bool IcomStream::bindOnly(const Config& config)
{
    stop();
    m_config = config;
    {
        QMutexLocker lock(&m_countersMutex);
        m_counters = Counters{};
        m_activityClock.start();
        m_lastRxAtMs = -1;
        m_lastAcceptedRxAtMs = -1;
        m_lastTxAtMs = -1;
        m_lastPayloadAtMs = -1;
        m_lastPingReplyAtMs = -1;
    }
    m_hasLocalAddressFailure.store(false, std::memory_order_release);
    m_failedEmitted = false;
    m_inWrite = false;
    m_inControlOpWait = false;
    m_lastWriteSocketError = QAbstractSocket::UnknownSocketError;
    m_sendFailureStreak = 0;
    m_sendFailureFirstMs = -1;
    {
        QMutexLocker lock(&m_countersMutex);
        m_fallbackRttMs = -1;
        m_fallbackJitterMs = 0;
    }

    QHostAddress bindAddress(QHostAddress::AnyIPv4);
    if (config.requireExplicitLocalBind) {
        if (config.localBindAddress.isNull()
            || config.localBindAddress.protocol() != QAbstractSocket::IPv4Protocol
            || config.localBindAddress == QHostAddress::AnyIPv4) {
            const QString reason = QStringLiteral(
                "explicit IPv4 local bind address is required for the %1 stream")
                .arg(QLatin1String(roleName(config.role)));
            emit failed(reason);
            return false;
        }
        bindAddress = config.localBindAddress;
    } else if (!config.localBindAddress.isNull()) {
        if (config.localBindAddress.protocol() != QAbstractSocket::IPv4Protocol) {
            const QString reason = QStringLiteral(
                "local bind address %1 is not IPv4 for the %2 stream")
                .arg(config.localBindAddress.toString(), QLatin1String(roleName(config.role)));
            emit failed(reason);
            return false;
        }
        bindAddress = config.localBindAddress;
    }

    m_socket = new QUdpSocket(this);
    connect(m_socket, &QAbstractSocket::errorOccurred, this, &IcomStream::handleSocketError);

    if (!m_socket->bind(bindAddress, config.localPort)) {
        {
            QMutexLocker lock(&m_countersMutex);
            if (m_counters.socketErrors == 0) {
                ++m_counters.socketErrors;
            }
            m_counters.lastSocketError = m_socket->errorString();
        }
        emit failed(QStringLiteral("cannot bind local UDP %1:%2")
                        .arg(bindAddress.toString()).arg(config.localPort));
        return false;
    }

    configureUdpSocketOptions(*m_socket);
    m_boundPort = m_socket->localPort();
    // connectToHost fixes the peer so writeDatagram/write both go to the radio
    // and, more usefully, makes the kernel drop datagrams from anywhere else.
    m_socket->connectToHost(config.host, config.remotePort);
    connect(m_socket, &QUdpSocket::readyRead, this, &IcomStream::onReadyRead);

    // A random high half rather than kappanhang's local-IP derivation: the ID
    // is opaque to the radio, and deriving it from the address puts the host's
    // LAN address into a payload that also carries an obfuscated password.
    m_localSid = deriveLocalSessionId(QRandomGenerator::global()->generate() & 0xffff, m_boundPort);
    m_remoteSid = 0;
    m_gotRemoteSid = false;
    m_ready.store(false, std::memory_order_release);
    m_linkHealthy.store(false, std::memory_order_release);
    // ONE, NOT ZERO — and this is not cosmetic.
    //
    // The radio treats a tracked sequence of 0 as one BEFORE the start of the
    // space, infers a wrap, and concludes it has missed the entire preceding
    // window. Observed against a real radio: it answered our login with a
    // stream of retransmit requests for 0xff81..0xffff and never processed the
    // login itself, so the session hung after a handshake that had visibly
    // succeeded. kappanhang sets sendSeq = 1 in pkt0.init() for the same reason.
    m_txSeq = 1;
    m_pingSeq = 0;
    m_pingSlots = {};
    m_pingSlotCursor = 0;
    m_rttEwmaMs = -1.0;
    m_jitterEwmaMs = -1.0;
    m_prevRttSampleMs = -1;
    m_haveDelivered = false;
    m_restartCandidate.reset();
    m_gapPending = false;
    m_replay.clear();
    m_replayOrder.clear();
    m_reorder.clear();
    m_reorderArrivals.clear();
    m_retxState.clear();
    m_headSinceMs = -1;
    m_idleSince.start();
    return true;
}

void IcomStream::beginHandshake()
{
    if (!m_socket) {
        return;
    }

    // Retry, don't just wait: over WiFi the radio may be mid-wake, off-channel or
    // still tearing down an earlier client's session. One second apart, because
    // the case covered is a briefly busy radio, not a lossy link.
    m_handshakeAttempts = 0;
    if (!m_handshakeTimer) {
        m_handshakeTimer = new QTimer(this);
        m_handshakeTimer->setInterval(kHandshakeRetryMs);
        connect(m_handshakeTimer, &QTimer::timeout, this, [this] {
            if (m_ready.load(std::memory_order_acquire)) {
                m_handshakeTimer->stop();
                return;
            }
            if (++m_handshakeAttempts >= kHandshakeAttempts) {
                m_handshakeTimer->stop();
                const QString stream = QString::fromLatin1(roleName(m_config.role));
                qCWarning(lcIcomStream).noquote() << QStringLiteral(
                    "%1:%2 (%3 stream, %4 attempts): radio is not answering RS-BA1 on that port.")
                    .arg(m_config.host.toString()).arg(m_config.remotePort).arg(stream)
                    .arg(kHandshakeAttempts);
                m_failedEmitted = true;
                m_linkHealthy.store(false, std::memory_order_release);
                if (m_config.role == Role::Control) {
                    emit failed(tr("No response from %1. Check the radio’s power and network connection.")
                                    .arg(m_config.host.toString()));
                } else {
                    emit failed(tr("The radio connected, but its %1 stream didn’t start. "
                                   "Check port %2 in the radio’s network settings.")
                                    .arg(stream).arg(m_config.remotePort));
                }
                return;
            }
            // Name the target address and port on every retry line. Stays INF: a retry is
            // not a failure; IcomSession::fail logs the terminal failure at qCWarning.
            qCInfo(lcIcomStream)
                << "no IAmHere from"
                << QStringLiteral("%1:%2").arg(m_config.host.toString())
                                          .arg(m_config.remotePort)
                << "on the" << roleName(m_config.role) << "stream — retrying"
                << "AreYouThere, attempt" << (m_handshakeAttempts + 1)
                << "of" << kHandshakeAttempts;
            sendRawTwice(buildAreYouThere(m_localSid));
        });
    }
    sendRawTwice(buildAreYouThere(m_localSid));
    m_handshakeTimer->start();
}

void IcomStream::stop()
{
    if (m_socket && m_gotRemoteSid && !m_hasLocalAddressFailure.load(std::memory_order_acquire)) {
        // Best-effort: a radio that never hears a disconnect holds the session
        // until it times out, and the operator cannot reconnect meanwhile.
        const auto bye = buildDisconnect(m_localSid, m_remoteSid);
        m_socket->write(reinterpret_cast<const char*>(bye.data()),
                        static_cast<qint64>(bye.size()));
        m_socket->write(reinterpret_cast<const char*>(bye.data()),
                        static_cast<qint64>(bye.size()));
        m_socket->flush();
    }
    for (QTimer** t : {&m_handshakeTimer, &m_idleTimer, &m_pingTimer, &m_reorderTimer}) {
        if (*t) {
            (*t)->stop();
            (*t)->deleteLater();
            *t = nullptr;
        }
    }
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->close();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    m_inControlOpWait = false;
    m_ready.store(false, std::memory_order_release);
    m_linkHealthy.store(false, std::memory_order_release);
    m_gotRemoteSid = false;
    m_restartCandidate.reset();
    m_retxState.clear();
    m_reorder.clear();
    m_reorderArrivals.clear();
    m_headSinceMs = -1;
    m_gapPending = false;
}

void IcomStream::sendRaw(std::span<const std::uint8_t> packet)
{
    if (m_testWriter) {
        m_testWriter(packet);
        return;
    }
    if (!m_socket) {
        return;
    }
    m_lastWriteSocketError = QAbstractSocket::UnknownSocketError;
    m_inWrite = true;
    errno = 0;
    const qint64 n = m_socket->write(reinterpret_cast<const char*>(packet.data()),
                                     static_cast<qint64>(packet.size()));
    const int savedErrno = errno;
    m_inWrite = false;

    const qint64 nowMs = clockElapsedMs();
    if (n > 0) {
        m_sendFailureStreak = 0;
        m_sendFailureFirstMs = -1;
        QMutexLocker lock(&m_countersMutex);
        m_counters.txBytes += static_cast<quint64>(n);
        ++m_counters.txPackets;
        m_lastTxAtMs = nowMs;
    } else if (n < 0) {
        const QAbstractSocket::SocketError sockErr = m_lastWriteSocketError != QAbstractSocket::UnknownSocketError
            ? m_lastWriteSocketError
            : (m_socket ? m_socket->error() : QAbstractSocket::UnknownSocketError);
        const bool fatalNet = isFatalNetworkErrno(savedErrno) || isFatalNetworkSocketError(sockErr);
        const QString detail = m_socket ? m_socket->errorString() : QStringLiteral("UDP write failed");
        recordSendFailureAt(nowMs, fatalNet, detail);
    }
}

void IcomStream::flush()
{
    // sendRaw() only WRITES into QAbstractSocket's buffer. Without this the
    // bytes sit there until the event loop next runs — which is exactly what a
    // blocking wait prevents. See IcomSession::stop().
    if (m_socket) {
        m_socket->flush();
    }
}

void IcomStream::sendRawTwice(std::span<const std::uint8_t> packet)
{
    sendRaw(packet);
    sendRaw(packet);
}

void IcomStream::sendPingNow()
{
    if (!m_ready.load(std::memory_order_acquire)) {
        return;
    }
    sendPingAt(clockElapsedMs());
}

void IcomStream::setFallbackRtt(int rttMs, int jitterMs) noexcept
{
    if (rttMs < 0) {
        return;
    }
    QMutexLocker lock(&m_countersMutex);
    m_fallbackRttMs = rttMs;
    m_fallbackJitterMs = std::max(0, jitterMs);
}

void IcomStream::handleSocketError(QAbstractSocket::SocketError error)
{
    // waitForReadyRead() emits SocketTimeoutError on every poll timeout; UDP
    // has no kernel read-timeout fault, so suppress it here.
    if (error == QAbstractSocket::SocketTimeoutError) {
        return;
    }
    QString errStr;
    {
        QMutexLocker lock(&m_countersMutex);
        ++m_counters.socketErrors;
        errStr = m_socket ? m_socket->errorString()
                          : QStringLiteral("socket unavailable");
        m_counters.lastSocketError = errStr;
    }
    qCWarning(lcIcomStream) << "UDP socket error on the"
                            << roleName(m_config.role) << "stream:" << errStr;
    if (m_inWrite) {
        m_lastWriteSocketError = error;
    } else if (isFatalNetworkSocketError(error)) {
        recordSendFailureAt(clockElapsedMs(), true, errStr);
    }
}

qint64 IcomStream::lastAcceptedRxAtMs() const noexcept
{
    QMutexLocker lock(&m_countersMutex);
    return m_lastAcceptedRxAtMs;
}

qint64 IcomStream::clockElapsedMs() const noexcept
{
    QMutexLocker lock(&m_countersMutex);
    return m_activityClock.isValid() ? m_activityClock.elapsed() : 0;
}

void IcomStream::inspectControlOpWaitDatagram(const QByteArray& buf, std::uint8_t expectedOp,
                                              quint16 expectedInnerSeq, bool& matched,
                                              bool& succeeded)
{
    matched = false;
    succeeded = false;
    const auto pkt = asSpan(buf);
    if (pkt.size() < kHeaderSize) {
        return;
    }
    const Header h = parseHeader(pkt);
    if (m_gotRemoteSid && m_remoteSid != 0 && m_localSid != 0
        && (h.sentId != m_remoteSid || h.rcvdId != m_localSid)) {
        return;
    }
    if (isPing(pkt)) {
        if (auto p = parsePing(pkt); p && !p->isReply) {
            sendRaw(buildPingReply(m_localSid, m_remoteSid, *p));
        }
        return;
    }
    if (h.type == static_cast<quint16>(PacketType::Retransmit)) {
        handleRetransmitRequest(pkt);
        return;
    }
    if (h.type == static_cast<quint16>(PacketType::Disconnect)
        && expectedOp == static_cast<std::uint8_t>(AuthKind::Deauth)) {
        matched = true;
        succeeded = true;
        return;
    }
    const ControlOpReply reply = parseControlOpReply(pkt);
    if (reply.valid && reply.op == expectedOp && reply.innerSeq == expectedInnerSeq) {
        matched = true;
        succeeded = (reply.status == 0);
    }
}

bool IcomStream::waitForControlOpReply(AuthKind expectedKind, quint16 expectedInnerSeq, int timeoutMs)
{
    if (!hasControlOpWaitTransport() || !m_ready.load(std::memory_order_acquire)
        || m_hasLocalAddressFailure.load(std::memory_order_acquire) || timeoutMs <= 0) {
        return false;
    }
    // Suppress onReadyRead() while waiting synchronously so waitForReadyRead()'s
    // synchronous readyRead signal cannot steal replies or forward teardown
    // notifications to IcomSession::onControlPayload().
    m_inControlOpWait = true;
    const auto resetWait = qScopeGuard([this] { m_inControlOpWait = false; });

    QElapsedTimer deadline;
    deadline.start();
    const std::uint8_t expectedOp = static_cast<std::uint8_t>(expectedKind);

    if (m_testReader) {
        while (deadline.elapsed() < timeoutMs) {
            const int remaining = std::max(1, timeoutMs - static_cast<int>(deadline.elapsed()));
            const auto next = m_testReader(std::min(remaining, 50));
            if (!next.has_value()) {
                return false;
            }
            if (next->isEmpty()) {
                continue;
            }
            bool matched = false;
            bool succeeded = false;
            inspectControlOpWaitDatagram(*next, expectedOp, expectedInnerSeq, matched, succeeded);
            if (matched) {
                return succeeded;
            }
        }
        return false;
    }

    int rttMs = 0;
    int jitterMs = 0;
    effectiveRttJitter(rttMs, jitterMs);
    const int probeAtMs = std::max(100, rttMs + 40);
    bool sentProbeIdle = false;

    const auto drainPending = [&](bool& matched, bool& succeeded) {
        int drained = 0;
        while (m_socket && m_socket->hasPendingDatagrams() && drained < kMaxDatagramsPerLap) {
            ++drained;
            QByteArray buf;
            buf.resize(static_cast<qsizetype>(m_socket->pendingDatagramSize()));
            const qint64 n = m_socket->readDatagram(buf.data(), buf.size());
            if (n <= 0) {
                continue;
            }
            buf.resize(static_cast<qsizetype>(n));
            inspectControlOpWaitDatagram(buf, expectedOp, expectedInnerSeq, matched, succeeded);
            if (matched) {
                return;
            }
        }
    };

    while (m_socket && deadline.elapsed() < timeoutMs) {
        bool matched = false;
        bool succeeded = false;
        if (m_socket->hasPendingDatagrams()) {
            drainPending(matched, succeeded);
            if (matched) {
                return succeeded;
            }
        }
        const int remaining = std::max(1, timeoutMs - static_cast<int>(deadline.elapsed()));
        if (m_socket->waitForReadyRead(std::min(remaining, 50))) {
            drainPending(matched, succeeded);
            if (matched) {
                return succeeded;
            }
        } else if (!sentProbeIdle && deadline.elapsed() >= probeAtMs) {
            sentProbeIdle = true;
            sendTrackedImpl(buildIdle(m_localSid, m_remoteSid, 0), false);
            flush();
        }
    }
    return false;
}

void IcomStream::recordSendFailureAt(qint64 nowMs, bool isFatalNetworkError, const QString& detail)
{
    if (!m_ready.load(std::memory_order_acquire) || !isFatalNetworkError || m_failedEmitted) {
        return;
    }
    if (m_sendFailureStreak == 0) {
        m_sendFailureFirstMs = nowMs;
    }
    ++m_sendFailureStreak;
    if (m_sendFailureStreak >= kLocalAddressFailureMinCount
        && (nowMs - m_sendFailureFirstMs) >= kLocalAddressFailureMinSpanMs) {
        m_hasLocalAddressFailure.store(true, std::memory_order_release);
        m_failedEmitted = true;
        m_linkHealthy.store(false, std::memory_order_release);
        const QString reason = QStringLiteral("local network address lost on the %1 stream (%2)")
            .arg(QLatin1String(roleName(m_config.role)), detail);
        qCWarning(lcIcomStream) << reason;
        emit localAddressLost(reason);
        emit failed(reason);
    }
}

void IcomStream::retain(quint16 seq, const std::vector<std::uint8_t>& packet,
                        const std::optional<TxCoordinator::Context>& context,
                        const std::optional<TxCoordinator::Command>& command,
                        std::function<bool()> replayAllowed)
{
    // Evict FIFO BY INSERTION, not by key: m_replay is keyed by sequence, and after
    // m_txSeq wraps past 0xFFFF the lowest key is the FRESHEST packet. Evicting it
    // would answer retransmit requests with an Idle — a silently dropped CI-V
    // command or audio frame (~every 11 min of audio TX). Same wrap hazard as
    // onReorderTick().
    if (!m_replay.contains(seq)) {
        m_replayOrder.push_back(seq);
    }
    m_replay.insert(seq, ReplayPacket{packet, context, command, std::move(replayAllowed)});
    while (m_replay.size() > kReplayDepth && !m_replayOrder.empty()) {
        m_replay.remove(m_replayOrder.front());
        m_replayOrder.pop_front();
    }
}

void IcomStream::sendTracked(std::vector<std::uint8_t> packet, std::function<bool()> replayAllowed)
{
    sendTrackedImpl(std::move(packet), true, {}, {}, std::move(replayAllowed));
}

void IcomStream::sendTrackedTxAudio(std::vector<std::uint8_t> packet, const TxCoordinator::Context& context)
{
    sendTrackedImpl(std::move(packet), true, context);
}

void IcomStream::sendTrackedTxCommand(std::vector<std::uint8_t> packet, const TxCoordinator::Command& command)
{
    sendTrackedImpl(std::move(packet), true, {}, command);
}

void IcomStream::sendTrackedImpl(std::vector<std::uint8_t> packet, bool isPayload,
                                 std::optional<TxCoordinator::Context> context,
                                 std::optional<TxCoordinator::Command> command,
                                 std::function<bool()> replayAllowed)
{
    // Created before dispatch guards so an entered writer leaves before the
    // owner learns that its queue has consumed this command.
    const auto consumed = qScopeGuard([command] {
        if (command) {
            command->completion.finish();
        }
    });
    TxCoordinator::Dispatch dispatch;
    TxCoordinator::Dispatch commandDispatch;
    if (command) {
        commandDispatch = command->beginDispatch(TxCoordinator::monotonicMs());
        if (!commandDispatch) {
            return;
        }
    }
    if (context) {
        dispatch = context->beginDispatch(TxCoordinator::monotonicMs());
        if (!dispatch) {
            return;
        }
    }
    if (packet.size() < kHeaderSize) {
        return;
    }
    const std::size_t replayGroup = command ? static_cast<std::size_t>(command->replayGroup) : 0;
    const bool replaceable = replayGroup > 0 && replayGroup < m_replayCommandGeneration.size();
    if (replaceable) {
        ++m_replayCommandGeneration[replayGroup];
        if (!command->keying) {
            ++m_replayCleanupGeneration[replayGroup];
        }
        // FIFO delivery is unchanged. Only retained retries are superseded:
        // replaying an old unkey after a newer key must not stop its producer,
        // and replaying old key/text after cleanup must not restart it.
        // CW text appends within a batch; a new chunk supersedes only a prior
        // abort, while an abort supersedes every older chunk in that group.
        for (ReplayPacket& retained : m_replay) {
            if (retained.command && retained.command->replayGroup == command->replayGroup
                && (command->replayGroup != TxCoordinator::Command::ReplayGroup::CwText
                    || !command->keying || !retained.command->keying)) {
                retained.superseded = true;
            }
        }
    }
    const quint64 commandGeneration = m_replayCommandGeneration[replaceable ? replayGroup : 0];
    const quint64 cleanupGeneration = m_replayCleanupGeneration[replaceable ? replayGroup : 0];
    const quint16 seq = m_txSeq++;
    // Stamp the header sequence here rather than trusting the caller: the
    // replay buffer is keyed by it, and a caller-allocated sequence could name
    // a packet this stream cannot reproduce — which presents as a retransmit
    // request that can never be satisfied and a stream stalled behind it.
    packet[0x06] = static_cast<std::uint8_t>(seq & 0xff);
    packet[0x07] = static_cast<std::uint8_t>((seq >> 8) & 0xff);
    sendRaw(packet);
    retain(seq, packet, context, command, std::move(replayAllowed));
    if (replaceable) {
        // An injected terminal writer (or nested loop) may have delivered a
        // newer command before this older write returned and was retained.
        const bool cwAppend = command->replayGroup == TxCoordinator::Command::ReplayGroup::CwText
            && command->keying;
        m_replay[seq].superseded = cwAppend
            ? cleanupGeneration != m_replayCleanupGeneration[replayGroup]
            : commandGeneration != m_replayCommandGeneration[replayGroup];
    }
    // Only PAYLOAD resets the quiet clock. Letting the keepalive reset it would
    // make the stream permanently believe it had just sent something real, so
    // the relaxation to a 1 s cadence would never engage.
    if (isPayload) {
        m_idleSince.restart();
    }
}

void IcomStream::onReadyRead()
{
    if (m_inControlOpWait) {
        return;
    }
    int drained = 0;
    while (m_socket && m_socket->hasPendingDatagrams() && drained < kMaxDatagramsPerLap) {
        ++drained;
        QByteArray buf;
        buf.resize(static_cast<qsizetype>(m_socket->pendingDatagramSize()));
        const qint64 n = m_socket->readDatagram(buf.data(), buf.size());
        if (n <= 0) {
            continue;
        }
        buf.resize(static_cast<qsizetype>(n));
        const qint64 nowMs = clockElapsedMs();
        {
            QMutexLocker lock(&m_countersMutex);
            m_counters.rxBytes += static_cast<quint64>(n);
            ++m_counters.rxPackets;
            m_lastRxAtMs = nowMs;
        }
        // EVERY inbound datagram, before any dispatch. On first contact with
        // real hardware the failure was a step that produced no reply at all,
        // and no amount of logging at the dispatch sites can distinguish "the
        // radio said nothing" from "we ignored what it said".
        if (lcIcomStream().isDebugEnabled() && !isPing(asSpan(buf))) {
            if (m_config.role == Role::Control) {
                const auto redacted = redactControlPacketForLog(asSpan(buf));
                const QByteArray preview(reinterpret_cast<const char*>(redacted.data()),
                                         static_cast<qsizetype>(std::min<std::size_t>(redacted.size(), 64)));
                qCDebug(lcIcomStream) << "role" << roleName(m_config.role) << "RX" << buf.size()
                                      << "bytes:" << preview.toHex(' ');
            } else {
                qCDebug(lcIcomStream) << "role" << roleName(m_config.role) << "RX" << buf.size()
                                      << "bytes:" << buf.left(64).toHex(' ');
            }
        }
        handleDatagramAt(buf, nowMs);
    }
    if (m_socket && m_socket->hasPendingDatagrams()) {
        QTimer::singleShot(0, this, &IcomStream::onReadyRead);
    }
}

void IcomStream::handleDatagram(const QByteArray& datagram)
{
    handleDatagramAt(datagram, clockElapsedMs());
}

void IcomStream::handleDatagramAt(const QByteArray& datagram, qint64 nowMs)
{
    const auto pkt = asSpan(datagram);
    if (pkt.size() < kHeaderSize) {
        return;
    }

    const Header h = parseHeader(pkt);

    if (!m_gotRemoteSid) {
        if (isPing(pkt)) {
            if (auto p = parsePing(pkt)) {
                handlePingAt(*p, nowMs);
            }
            return;
        }
        quint32 remote = 0;
        if (parseIAmHere(pkt, remote)) {
            m_remoteSid = remote;
            m_gotRemoteSid = true;
            qCInfo(lcIcomStream) << roleName(m_config.role) << "got i-am-here, remote sid"
                                 << Qt::hex << remote;
            sendRawTwice(buildAreYouReady(m_localSid, m_remoteSid));
        }
        return;
    }

    if (m_remoteSid != 0 && m_localSid != 0
        && (h.sentId != m_remoteSid || h.rcvdId != m_localSid)) {
        return;
    }

    if (isPing(pkt)) {
        if (m_ready.load(std::memory_order_acquire)) {
            QMutexLocker lock(&m_countersMutex);
            m_lastAcceptedRxAtMs = nowMs;
        }
        if (auto p = parsePing(pkt)) {
            handlePingAt(*p, nowMs);
        }
        return;
    }

    if (!m_ready.load(std::memory_order_acquire)) {
        if (isIAmReady(pkt)) {
            m_ready.store(true, std::memory_order_release);
            m_linkHealthy.store(true, std::memory_order_release);
            {
                QMutexLocker lock(&m_countersMutex);
                if (!m_activityClock.isValid()) {
                    m_activityClock.start();
                }
                m_lastAcceptedRxAtMs = nowMs;
            }
            if (m_handshakeTimer) {
                m_handshakeTimer->stop();
            }
            qCInfo(lcIcomStream) << roleName(m_config.role) << "handshake complete on local port"
                                 << m_boundPort;

            // No periodic idles on the audio stream (kappanhang: "this stream does not use
            // periodic pkt0 idle packets"). Our idles are tracked and consume sequence
            // numbers and replay slots, competing with ~100 audio packets/s; the pkt7 ping
            // holds the stream open.
            if (m_config.role != Role::Audio) {
                m_idleTimer = new QTimer(this);
                connect(m_idleTimer, &QTimer::timeout, this, &IcomStream::onIdleTick);
                m_idleTimer->start(kIdleIntervalMs);
            }

            m_pingTimer = new QTimer(this);
            connect(m_pingTimer, &QTimer::timeout, this, &IcomStream::onPingTick);
            m_pingTimer->start(kPingIntervalMs);
            sendPingAt(nowMs);

            if (m_config.role != Role::Control) {
                m_reorderTimer = new QTimer(this);
                connect(m_reorderTimer, &QTimer::timeout, this, &IcomStream::onReorderTick);
                m_reorderTimer->start(kReorderTickMs);
            }
            emit ready();
        }
        return;
    }

    // Refresh per-stream receive liveness on any accepted current-session packet
    // of types 0..7 excluding handshake discovery (3, 4).
    if (h.type <= static_cast<quint16>(PacketType::Ping)
        && h.type != static_cast<quint16>(PacketType::AreYouThere)
        && h.type != static_cast<quint16>(PacketType::IAmHere)) {
        QMutexLocker lock(&m_countersMutex);
        m_lastAcceptedRxAtMs = nowMs;
    }

    if (h.type == static_cast<quint16>(PacketType::Retransmit)) {
        handleRetransmitRequest(pkt);
        return;
    }
    if (h.type == static_cast<quint16>(PacketType::Disconnect)) {
        if (!m_failedEmitted) {
            m_failedEmitted = true;
            m_linkHealthy.store(false, std::memory_order_release);
            emit failed(QStringLiteral("the radio closed the session"));
        }
        return;
    }
    if (h.type != static_cast<quint16>(PacketType::Idle)) {
        return;
    }

    // A bare 16-byte idle is a keepalive, not payload — but it still occupies a
    // sequence number, so the reorder buffer has to see it or every keepalive
    // reads as a gap.
    if (m_config.role == Role::Control) {
        if (pkt.size() > kHeaderSize) {
            deliver(datagram);
        }
        return;
    }
    queueForReorderAt(h.seq, datagram, nowMs);
}

void IcomStream::handlePingAt(const Ping& ping, qint64 nowMs)
{
    if (!ping.isReply) {
        sendRaw(buildPingReply(m_localSid, m_remoteSid, ping));
        return;
    }
    for (PingSlot& slot : m_pingSlots) {
        if (slot.valid && slot.seq == ping.seq && slot.stamp == ping.stamp) {
            slot.valid = false;
            const int sampleMs = static_cast<int>(std::max<qint64>(0, nowMs - slot.sentAtMs));
            QMutexLocker lock(&m_countersMutex);
            if (m_rttEwmaMs < 0.0) {
                m_rttEwmaMs = static_cast<double>(sampleMs);
                m_jitterEwmaMs = 0.0;
            } else {
                m_rttEwmaMs = (7.0 * m_rttEwmaMs + static_cast<double>(sampleMs)) / 8.0;
                const double delta = std::abs(static_cast<double>(sampleMs - m_prevRttSampleMs));
                m_jitterEwmaMs += (delta - m_jitterEwmaMs) / 16.0;
            }
            m_prevRttSampleMs = sampleMs;
            m_counters.rttMs = static_cast<int>(std::lround(m_rttEwmaMs));
            m_counters.jitterMs = static_cast<int>(std::lround(m_jitterEwmaMs));
            m_lastPingReplyAtMs = nowMs;
            return;
        }
    }
}

void IcomStream::handleRetransmitRequest(std::span<const std::uint8_t> pkt)
{
    int handled = 0;
    for (const SeqRange& r : parseRetransmitRequest(pkt)) {
        quint16 s = r.first;
        const int run = r.count();
        for (int i = 0; i < run && handled < kMaxRetransmitSequences; ++i, ++s, ++handled) {
            auto it = m_replay.find(s);
            if (it == m_replay.end()) {
                // Cache miss: send 16B idle twice with the requested sequence so the
                // radio's reorder buffer unblocks even if one idle is lost.
                sendRawTwice(buildIdle(m_localSid, m_remoteSid, s));
                continue;
            }
            TxCoordinator::Dispatch dispatch;
            TxCoordinator::Dispatch commandDispatch;
            if (it->context) {
                dispatch = it->context->beginDispatch(TxCoordinator::monotonicMs());
            }
            if (!it->superseded && it->command) {
                commandDispatch = it->command->beginDispatch(TxCoordinator::monotonicMs());
            }
            if (!it->superseded && (!it->context || dispatch)
                && (!it->command || commandDispatch) && (!it->replayAllowed || it->replayAllowed())) {
                sendRaw(it->bytes);
                QMutexLocker lock(&m_countersMutex);
                ++m_counters.retransmitsServed;
            } else {
                // We no longer hold it. Sending an IDLE carrying the requested
                // sequence number is what unblocks the radio's own reorder
                // buffer — staying silent stalls it, because it is waiting for
                // that number specifically and has no way to learn it is gone.
                sendRaw(buildIdle(m_localSid, m_remoteSid, s));
            }
        }
        if (handled >= kMaxRetransmitSequences) {
            break;
        }
    }
}

void IcomStream::queueForReorder(quint16 seq, const QByteArray& packet)
{
    queueForReorderAt(seq, packet, clockElapsedMs());
}

void IcomStream::queueForReorderAt(quint16 seq, const QByteArray& packet, qint64 nowMs)
{
    if (!m_haveDelivered) {
        m_haveDelivered = true;
        m_lastDelivered = seq;
        m_restartCandidate.reset();
        deliver(packet);
        return;
    }
    // Late or duplicate. This is not an error — it is a retransmission that
    // arrived after we gave up, and delivering it would put audio out of order.
    if (compareSeq(seq, m_lastDelivered) <= 0) {
        const quint16 expected = static_cast<quint16>(m_lastDelivered + 1);
        const quint16 behind = static_cast<quint16>(expected - seq);
        if (behind > kRestartFarBehindThreshold) {
            if (m_restartCandidate.has_value()
                && static_cast<quint16>(*m_restartCandidate + 1) == seq) {
                qCInfo(lcIcomStream) << roleName(m_config.role)
                                     << "resyncing inbound sequence after consecutive far-behind packets at"
                                     << seq;
                m_reorder.clear();
                m_reorderArrivals.clear();
                m_retxState.clear();
                m_gapPending = false;
                m_headSinceMs = -1;
                m_restartCandidate.reset();
                m_lastDelivered = seq;
                deliver(packet);
                return;
            }
            m_restartCandidate = seq;
        } else {
            m_restartCandidate.reset();
        }
        return;
    }
    m_restartCandidate.reset();
    m_retxState.remove(seq);
    if (!m_reorder.contains(seq)) {
        m_reorder.insert(seq, packet);
        m_reorderArrivals.insert(seq, nowMs);
    }
    drainReorder(nowMs);
    while (m_reorder.size() > kMaxReorderPackets) {
        onReorderTickAt(nowMs, true);
    }
}

void IcomStream::effectiveRttJitter(int& rttMs, int& jitterMs) const noexcept
{
    QMutexLocker lock(&m_countersMutex);
    if (m_counters.rttMs >= 0) {
        rttMs = m_counters.rttMs;
        jitterMs = std::max(0, m_counters.jitterMs);
    } else if (m_fallbackRttMs >= 0) {
        rttMs = m_fallbackRttMs;
        jitterMs = m_fallbackJitterMs;
    } else {
        rttMs = 0;
        jitterMs = 0;
    }
}

int IcomStream::reorderDeadlineMs() const noexcept
{
    int rtt = 0;
    int jitter = 0;
    effectiveRttJitter(rtt, jitter);
    switch (m_config.role) {
    case Role::Audio:
        return std::clamp(rtt + 3 * jitter + 60, 120, 350);
    case Role::Serial:
        return std::clamp(2 * rtt + 4 * jitter + 80, 150, 900);
    case Role::Control:
        return kReorderHoldMs + std::clamp(rtt + 3 * jitter + 40, kReorderHoldMs, 300);
    }
    return std::clamp(rtt + 3 * jitter + 60, 120, 350);
}

int IcomStream::retxRetryIntervalMs() const noexcept
{
    int rtt = 0;
    int jitter = 0;
    effectiveRttJitter(rtt, jitter);
    return std::max(80, rtt + 2 * jitter);
}

int IcomStream::maxRetxRetries() const noexcept
{
    return m_config.role == Role::Audio ? 1 : 2;
}

int IcomStream::livenessTimeoutMs() const noexcept
{
    int rtt = 0;
    int jitter = 0;
    effectiveRttJitter(rtt, jitter);
    return std::clamp(10 * rtt + 15'000, 20'000, 30'000);
}

void IcomStream::drainReorder(qint64 nowMs)
{
    for (;;) {
        const quint16 next = static_cast<quint16>(m_lastDelivered + 1);
        auto it = m_reorder.find(next);
        if (it == m_reorder.end()) {
            break;
        }
        const QByteArray packet = *it;
        m_reorder.erase(it);
        m_reorderArrivals.remove(next);
        m_retxState.remove(next);
        m_lastDelivered = next;
        deliver(packet);
    }
    const quint16 next = static_cast<quint16>(m_lastDelivered + 1);
    if (m_reorder.isEmpty()) {
        m_gapPending = false;
        m_headSinceMs = -1;
        m_retxState.clear();
        return;
    }
    if (!m_gapPending || m_waitingFor != next) {
        m_headSinceMs = nowMs;
        for (auto it = m_reorder.constBegin(); it != m_reorder.constEnd(); ++it) {
            m_headSinceMs = std::min(m_headSinceMs, m_reorderArrivals.value(it.key(), nowMs));
        }
        m_waitingFor = next;
        m_gapPending = true;
    }
    requestDueRetransmits(nowMs);
}

void IcomStream::requestDueRetransmits(qint64 nowMs)
{
    if (m_reorder.isEmpty()) {
        return;
    }
    const quint16 next = static_cast<quint16>(m_lastDelivered + 1);
    std::vector<quint16> heldKeys;
    heldKeys.reserve(static_cast<std::size_t>(m_reorder.size()));
    for (auto it = m_reorder.constBegin(); it != m_reorder.constEnd(); ++it) {
        heldKeys.push_back(it.key());
    }
    std::sort(heldKeys.begin(), heldKeys.end(), [next](quint16 a, quint16 b) {
        return static_cast<quint16>(a - next) < static_cast<quint16>(b - next);
    });

    const int retryInterval = retxRetryIntervalMs();
    const int maxRetries = maxRetxRetries();
    quint16 cursor = next;
    int scanned = 0;

    // Ask for each missing sequence in a bounded gap (1..kMaxRetransmitRun)
    // using 16-byte single-seq type-1 packets sent twice on initial detection,
    // matching Icom radios' client->radio ARQ expectations, then retry once
    // after retryInterval if still missing.
    for (const quint16 held : heldKeys) {
        const int holeLen = static_cast<int>(static_cast<quint16>(held - cursor));
        if (holeLen > 0 && holeLen <= kMaxRetransmitRun) {
            for (int i = 0; i < holeLen && scanned < kMaxRetransmitSequences; ++i, ++scanned) {
                const quint16 missingSeq = static_cast<quint16>(cursor + i);
                auto it = m_retxState.find(missingSeq);
                if (it == m_retxState.end()) {
                    m_retxState.insert(missingSeq, RetxState{nowMs, 0});
                    const auto req = buildRetransmitRequest(m_localSid, m_remoteSid, missingSeq);
                    if (m_config.role == Role::Control) {
                        sendRaw(req);
                    } else {
                        sendRawTwice(req);
                    }
                    QMutexLocker lock(&m_countersMutex);
                    ++m_counters.retransmitsAsked;
                } else if (it->retries < maxRetries
                           && (nowMs - it->lastSentAtMs) >= retryInterval) {
                    it->lastSentAtMs = nowMs;
                    ++it->retries;
                    sendRaw(buildRetransmitRequest(m_localSid, m_remoteSid, missingSeq));
                    QMutexLocker lock(&m_countersMutex);
                    ++m_counters.retransmitsAsked;
                }
            }
        }
        if (scanned >= kMaxRetransmitSequences) {
            break;
        }
        cursor = static_cast<quint16>(held + 1);
    }
}

void IcomStream::onReorderTick()
{
    onReorderTickAt(clockElapsedMs());
}

void IcomStream::onReorderTickAt(qint64 nowMs, bool force)
{
    if (m_reorder.isEmpty() || m_headSinceMs < 0) {
        return;
    }

    const qint64 waited = nowMs - m_headSinceMs;
    const int deadlineMs = reorderDeadlineMs();
    if (!force && waited < deadlineMs) {
        requestDueRetransmits(nowMs);
        return;
    }

    const quint16 missing = static_cast<quint16>(m_lastDelivered + 1);
    // NOT m_reorder.firstKey(). QMap orders by numeric key, and the sequence
    // space WRAPS at 0xFFFF — so at a rollover the lowest key is the newest
    // packet, not the oldest, and the gap would compute as ~65000 and skip the
    // whole buffer. Scan for the smallest forward distance instead; the buffer
    // is bounded by the gap, so this is a handful of entries.
    quint16 haveUpTo = missing;
    quint16 bestDistance = 0xFFFF;
    for (auto it = m_reorder.constBegin(); it != m_reorder.constEnd(); ++it) {
        const quint16 distance = static_cast<quint16>(it.key() - missing);
        if (distance < bestDistance) {
            bestDistance = distance;
            haveUpTo = it.key();
        }
    }
    const int gap = static_cast<int>(bestDistance);

    // Give up and skip forward. A permanent stall is worse than a hole: on
    // audio it is silence forever, and on the serial stream it is a radio that
    // appears to have stopped answering. Expire only the oldest hole and let
    // drainReorder deliver its contiguous successors while preserving younger
    // holes' full replay deadlines.
    for (int i = 0; i < gap; ++i) {
        m_retxState.remove(static_cast<quint16>(missing + i));
    }
    {
        QMutexLocker lock(&m_countersMutex);
        m_counters.rxLost += static_cast<quint64>(gap);
    }
    emit packetsLost(gap);
    m_lastDelivered = static_cast<quint16>(haveUpTo - 1);
    m_gapPending = false;
    drainReorder(nowMs);
}

void IcomStream::deliver(const QByteArray& packet)
{
    if (packet.size() > static_cast<qsizetype>(kHeaderSize)) {
        QMutexLocker lock(&m_countersMutex);
        m_lastPayloadAtMs = m_activityClock.isValid() ? m_activityClock.elapsed() : 0;
    }
    emit payloadReady(packet);
}

IcomStream::Counters IcomStream::counters() const
{
    QMutexLocker lock(&m_countersMutex);
    Counters out = m_counters;
    if (!m_activityClock.isValid()) {
        return out;
    }
    const qint64 now = m_activityClock.elapsed();
    const auto age = [now](qint64 atMs) {
        return atMs >= 0 ? std::max<qint64>(0, now - atMs) : -1;
    };
    out.lastRxAgeMs = age(m_lastRxAtMs);
    out.lastTxAgeMs = age(m_lastTxAtMs);
    out.lastPayloadAgeMs = age(m_lastPayloadAtMs);
    out.lastPingReplyAgeMs = age(m_lastPingReplyAtMs);
    return out;
}

void IcomStream::onIdleTick()
{
    // The radio drops a stream that goes quiet. Relax to 1 s once nothing real
    // has been sent for a second — the difference between 10 and 1 wakeups a
    // second on an idle link, which matters on a battery-powered host.
    const bool quiet = m_idleSince.elapsed() > kIdleRelaxedAfterMs;
    const int want = quiet ? kIdleRelaxedIntervalMs : kIdleIntervalMs;
    if (m_idleTimer && m_idleTimer->interval() != want) {
        m_idleTimer->setInterval(want);
    }

    // Idles are TRACKED: they consume a sequence number, and the radio will ask
    // us to replay one exactly as it would a data packet. But they are NOT
    // payload, so they must not reset the quiet clock the relaxation reads.
    sendTrackedImpl(buildIdle(m_localSid, m_remoteSid, 0), false);
}

void IcomStream::checkLivenessAt(qint64 nowMs)
{
    if (!m_ready.load(std::memory_order_acquire) || m_failedEmitted) {
        return;
    }
    qint64 lastAccepted = -1;
    {
        QMutexLocker lock(&m_countersMutex);
        lastAccepted = m_lastAcceptedRxAtMs;
    }
    if (lastAccepted < 0) {
        return;
    }
    const qint64 silentMs = nowMs - lastAccepted;
    if (silentMs >= livenessTimeoutMs()) {
        m_failedEmitted = true;
        m_linkHealthy.store(false, std::memory_order_release);
        const QString reason = QStringLiteral(
            "the %1 stream stopped responding (no packets for %2 s)")
            .arg(QLatin1String(roleName(m_config.role)))
            .arg(silentMs / 1000);
        qCWarning(lcIcomStream) << reason;
        emit failed(reason);
    }
}

void IcomStream::sendPingAt(qint64 nowMs)
{
    std::array<std::uint8_t, 4> stamp{};
    const quint32 v = QRandomGenerator::global()->generate();
    stamp[0] = static_cast<std::uint8_t>(v & 0xff);
    stamp[1] = static_cast<std::uint8_t>((v >> 8) & 0xff);
    stamp[2] = static_cast<std::uint8_t>((v >> 16) & 0xff);
    stamp[3] = static_cast<std::uint8_t>((v >> 24) & 0xff);
    const quint16 seq = m_pingSeq++;
    m_pingSlots[m_pingSlotCursor] = PingSlot{seq, stamp, nowMs, true};
    m_pingSlotCursor = (m_pingSlotCursor + 1) % kPingTrackerSlots;
    sendRaw(buildPingRequest(m_localSid, m_remoteSid, seq, stamp));
}

void IcomStream::onPingTick()
{
    const qint64 nowMs = clockElapsedMs();
    checkLivenessAt(nowMs);
    if (m_failedEmitted) {
        return;
    }
    sendPingAt(nowMs);
}
}  // namespace AetherSDR::icom
