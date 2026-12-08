#include "core/backends/icom/IcomStream.h"

#include <QAbstractSocket>
#include <QLoggingCategory>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QTimer>
#include <QUdpSocket>

#include <algorithm>
#include <utility>

namespace AetherSDR::icom {

Q_LOGGING_CATEGORY(lcIcomStream, "aether.icom.stream")

namespace {

constexpr int kReorderTickMs = 20;

constexpr int kMaxReorderPackets = 64;

std::span<const std::uint8_t> asSpan(const QByteArray& b)
{
    return {reinterpret_cast<const std::uint8_t*>(b.constData()), static_cast<std::size_t>(b.size())};
}

}

IcomStream::IcomStream(QObject* parent) : QObject(parent) {}

IcomStream::~IcomStream() { stop(); }

bool IcomStream::start(const Config& config)
{
    if (!bindOnly(config))
        return false;
    beginHandshake();
    return true;
}

namespace {

const char* roleName(IcomStream::Role r)
{
    switch (r) {
    case IcomStream::Role::Control: return "control";
    case IcomStream::Role::Serial:  return "CI-V";
    case IcomStream::Role::Audio:   return "audio";
    }
    return "?";
}

}

bool IcomStream::bindOnly(const Config& config)
{
    stop();
    m_config = config;
    m_counters = Counters{};
    m_activityClock.start();
    m_lastRxAtMs = -1;
    m_lastTxAtMs = -1;
    m_lastPayloadAtMs = -1;
    m_lastPingReplyAtMs = -1;

    m_socket = new QUdpSocket(this);
    connect(m_socket, &QAbstractSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError) {
                ++m_counters.socketErrors;
                m_counters.lastSocketError = m_socket
                    ? m_socket->errorString() : QStringLiteral("socket unavailable");
                qCWarning(lcIcomStream) << "UDP socket error on the"
                                        << roleName(m_config.role) << "stream:"
                                        << m_counters.lastSocketError;
            });
    if (!m_socket->bind(QHostAddress::AnyIPv4, config.localPort)) {
        if (m_counters.socketErrors == 0) {
            ++m_counters.socketErrors;
        }
        m_counters.lastSocketError = m_socket->errorString();
        emit failed(QStringLiteral("cannot bind local UDP port %1").arg(config.localPort));
        return false;
    }
    m_boundPort = m_socket->localPort();
    m_socket->connectToHost(config.host, config.remotePort);
    connect(m_socket, &QUdpSocket::readyRead, this, &IcomStream::onReadyRead);

    m_localSid = deriveLocalSessionId(QRandomGenerator::global()->generate() & 0xffff, m_boundPort);
    m_remoteSid = 0;
    m_gotRemoteSid = false;
    m_ready = false;
    m_txSeq = 1;
    m_pingSeq = 0;
    m_haveDelivered = false;
    m_gapPending = false;
    m_replay.clear();
    m_reorder.clear();
    m_reorderArrivals.clear();
    m_headSinceMs = -1;
    m_idleSince.start();
    return true;
}

void IcomStream::beginHandshake()
{
    if (!m_socket)
        return;

    m_handshakeAttempts = 0;
    if (!m_handshakeTimer) {
        m_handshakeTimer = new QTimer(this);
        m_handshakeTimer->setInterval(kHandshakeRetryMs);
        connect(m_handshakeTimer, &QTimer::timeout, this, [this] {
            if (m_ready) {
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
    if (m_socket && m_gotRemoteSid) {
        const auto bye = buildDisconnect(m_localSid, m_remoteSid);
        m_socket->write(reinterpret_cast<const char*>(bye.data()),
                        static_cast<qint64>(bye.size()));
        m_socket->write(reinterpret_cast<const char*>(bye.data()),
                        static_cast<qint64>(bye.size()));
        m_socket->flush();
    }
    for (QTimer** t : {&m_idleTimer, &m_pingTimer, &m_reorderTimer}) {
        if (*t) {
            (*t)->stop();
            (*t)->deleteLater();
            *t = nullptr;
        }
    }
    if (m_socket) {
        m_socket->close();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    m_ready = false;
    m_gotRemoteSid = false;
}

void IcomStream::sendRaw(std::span<const std::uint8_t> packet)
{
    if (m_testWriter) {
        m_testWriter(packet);
        return;
    }
    if (!m_socket)
        return;
    const qint64 n = m_socket->write(reinterpret_cast<const char*>(packet.data()),
                                     static_cast<qint64>(packet.size()));
    if (n > 0) {
        m_counters.txBytes += static_cast<quint64>(n);
        ++m_counters.txPackets;
        m_lastTxAtMs = m_activityClock.elapsed();
    }
}

void IcomStream::flush()
{
    if (m_socket)
        m_socket->flush();
}

void IcomStream::sendRawTwice(std::span<const std::uint8_t> packet)
{
    sendRaw(packet);
    sendRaw(packet);
}

void IcomStream::retain(quint16 seq, const std::vector<std::uint8_t>& packet,
                        const std::optional<TxCoordinator::Context>& context,
                        const std::optional<TxCoordinator::Command>& command,
                        std::function<bool()> replayAllowed)
{
    if (!m_replay.contains(seq))
        m_replayOrder.push_back(seq);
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
    if (packet.size() < kHeaderSize)
        return;
    const std::size_t replayGroup = command ? static_cast<std::size_t>(command->replayGroup) : 0;
    const bool replaceable = replayGroup > 0 && replayGroup < m_replayCommandGeneration.size();
    if (replaceable) {
        ++m_replayCommandGeneration[replayGroup];
        if (!command->keying) {
            ++m_replayCleanupGeneration[replayGroup];
        }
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
    packet[0x06] = static_cast<std::uint8_t>(seq & 0xff);
    packet[0x07] = static_cast<std::uint8_t>((seq >> 8) & 0xff);
    sendRaw(packet);
    retain(seq, packet, context, command, std::move(replayAllowed));
    if (replaceable) {
        const bool cwAppend = command->replayGroup == TxCoordinator::Command::ReplayGroup::CwText
            && command->keying;
        m_replay[seq].superseded = cwAppend
            ? cleanupGeneration != m_replayCleanupGeneration[replayGroup]
            : commandGeneration != m_replayCommandGeneration[replayGroup];
    }
    if (isPayload)
        m_idleSince.restart();
}

void IcomStream::onReadyRead()
{
    while (m_socket && m_socket->hasPendingDatagrams()) {
        QByteArray buf;
        buf.resize(static_cast<qsizetype>(m_socket->pendingDatagramSize()));
        const qint64 n = m_socket->readDatagram(buf.data(), buf.size());
        if (n <= 0)
            continue;
        buf.resize(static_cast<qsizetype>(n));
        m_counters.rxBytes += static_cast<quint64>(n);
        ++m_counters.rxPackets;
        m_lastRxAtMs = m_activityClock.elapsed();
        if (!isPing(asSpan(buf))) {
            qCDebug(lcIcomStream) << "role" << roleName(m_config.role) << "RX" << buf.size()
                                  << "bytes:" << buf.left(64).toHex(' ');
        }
        handleDatagram(buf);
    }
}

void IcomStream::handleDatagram(const QByteArray& datagram)
{
    const auto pkt = asSpan(datagram);
    if (pkt.size() < kHeaderSize)
        return;

    if (isPing(pkt)) {
        if (auto p = parsePing(pkt)) {
            if (!p->isReply) {
                sendRaw(buildPingReply(m_localSid, m_remoteSid, *p));
            } else if (m_pingSentAt.isValid()) {
                const int rtt = static_cast<int>(m_pingSentAt.elapsed());
                m_counters.rttMs = m_counters.rttMs < 0 ? rtt : (m_counters.rttMs + rtt) / 2;
                m_lastPingReplyAtMs = m_activityClock.elapsed();
            }
        }
        return;
    }

    const Header h = parseHeader(pkt);

    if (!m_gotRemoteSid) {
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

    if (!m_ready) {
        if (isIAmReady(pkt)) {
            m_ready = true;
            if (m_handshakeTimer)
                m_handshakeTimer->stop();
            qCInfo(lcIcomStream) << roleName(m_config.role) << "handshake complete on local port"
                                 << m_boundPort;

            if (m_config.role != Role::Audio) {
                m_idleTimer = new QTimer(this);
                connect(m_idleTimer, &QTimer::timeout, this, &IcomStream::onIdleTick);
                m_idleTimer->start(kIdleIntervalMs);
            }

            m_pingTimer = new QTimer(this);
            connect(m_pingTimer, &QTimer::timeout, this, &IcomStream::onPingTick);
            m_pingTimer->start(kPingIntervalMs);

            if (m_config.role != Role::Control) {
                m_reorderTimer = new QTimer(this);
                connect(m_reorderTimer, &QTimer::timeout, this, &IcomStream::onReorderTick);
                m_reorderTimer->start(kReorderTickMs);
            }
            emit ready();
        }
        return;
    }

    if (h.type == static_cast<quint16>(PacketType::Retransmit)) {
        handleRetransmitRequest(pkt);
        return;
    }
    if (h.type == static_cast<quint16>(PacketType::Disconnect)) {
        emit failed(QStringLiteral("the radio closed the session"));
        return;
    }
    if (h.type != static_cast<quint16>(PacketType::Idle))
        return;

    if (m_config.role == Role::Control) {
        if (pkt.size() > kHeaderSize)
            deliver(datagram);
        return;
    }
    queueForReorder(h.seq, datagram);
}

void IcomStream::handleRetransmitRequest(std::span<const std::uint8_t> pkt)
{
    for (const SeqRange& r : parseRetransmitRequest(pkt)) {
        quint16 s = r.first;
        for (int i = 0; i < r.count() && i <= kMaxRetransmitRun; ++i, ++s) {
            auto it = m_replay.find(s);
            TxCoordinator::Dispatch dispatch;
            TxCoordinator::Dispatch commandDispatch;
            if (it != m_replay.end() && it->context) {
                dispatch = it->context->beginDispatch(TxCoordinator::monotonicMs());
            }
            if (it != m_replay.end() && !it->superseded && it->command) {
                commandDispatch = it->command->beginDispatch(TxCoordinator::monotonicMs());
            }
            if (it != m_replay.end() && !it->superseded && (!it->context || dispatch)
                && (!it->command || commandDispatch) && (!it->replayAllowed || it->replayAllowed())) {
                sendRaw(it->bytes);
                ++m_counters.retransmitsServed;
            } else {
                sendRaw(buildIdle(m_localSid, m_remoteSid, s));
            }
        }
    }
}

void IcomStream::queueForReorder(quint16 seq, const QByteArray& packet)
{
    queueForReorderAt(seq, packet, m_activityClock.elapsed());
}

void IcomStream::queueForReorderAt(quint16 seq, const QByteArray& packet, qint64 nowMs)
{
    if (!m_haveDelivered) {
        m_haveDelivered = true;
        m_lastDelivered = seq;
        deliver(packet);
        return;
    }
    if (compareSeq(seq, m_lastDelivered) <= 0)
        return;
    if (!m_reorder.contains(seq)) {
        m_reorder.insert(seq, packet);
        m_reorderArrivals.insert(seq, nowMs);
    }
    drainReorder(nowMs);
    while (m_reorder.size() > kMaxReorderPackets) {
        onReorderTickAt(nowMs, true);
    }
}

void IcomStream::drainReorder(qint64 nowMs)
{
    for (;;) {
        const quint16 next = static_cast<quint16>(m_lastDelivered + 1);
        auto it = m_reorder.find(next);
        if (it == m_reorder.end())
            break;
        const QByteArray packet = *it;
        m_reorder.erase(it);
        m_reorderArrivals.remove(next);
        m_lastDelivered = next;
        deliver(packet);
    }
    const quint16 next = static_cast<quint16>(m_lastDelivered + 1);
    if (m_reorder.isEmpty()) {
        m_gapPending = false;
        m_headSinceMs = -1;
    } else if (!m_gapPending || m_waitingFor != next) {
        quint16 nearest = m_reorder.firstKey();
        m_headSinceMs = nowMs;
        for (auto it = m_reorder.constBegin(); it != m_reorder.constEnd(); ++it) {
            m_headSinceMs = std::min(m_headSinceMs, m_reorderArrivals.value(it.key(), nowMs));
            if (static_cast<quint16>(it.key() - next) < static_cast<quint16>(nearest - next)) {
                nearest = it.key();
            }
        }
        m_waitingFor = next;
        m_gapPending = true;
        requestMissing(next, static_cast<quint16>(nearest - next));
    }
}

void IcomStream::requestMissing(quint16 first, int count)
{
    for (int i = 0; i < std::min(count, kMaxRetransmitRun); ++i) {
        sendRaw(buildRetransmitRequest(m_localSid, m_remoteSid,
                                       static_cast<quint16>(first + i)));
        ++m_counters.retransmitsAsked;
    }
}

void IcomStream::onReorderTick()
{
    onReorderTickAt(m_activityClock.elapsed());
}

void IcomStream::onReorderTickAt(qint64 nowMs, bool force)
{
    if (m_reorder.isEmpty() || m_headSinceMs < 0)
        return;

    const qint64 waited = nowMs - m_headSinceMs;
    if (!force && waited < kReorderHoldMs)
        return;

    const quint16 missing = static_cast<quint16>(m_lastDelivered + 1);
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

    const int replayMs = std::clamp(m_counters.rttMs + 40, kReorderHoldMs, 300);
    if (!force && waited < kReorderHoldMs + replayMs) {
        requestMissing(missing, gap);
        return;
    }

    m_counters.rxLost += static_cast<quint64>(gap);
    emit packetsLost(gap);
    m_lastDelivered = static_cast<quint16>(haveUpTo - 1);
    m_gapPending = false;
    drainReorder(nowMs);
}

void IcomStream::deliver(const QByteArray& packet)
{
    if (packet.size() > static_cast<qsizetype>(kHeaderSize)) {
        m_lastPayloadAtMs = m_activityClock.elapsed();
    }
    emit payloadReady(packet);
}

IcomStream::Counters IcomStream::counters() const
{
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
    const bool quiet = m_idleSince.elapsed() > kIdleRelaxedAfterMs;
    const int want = quiet ? kIdleRelaxedIntervalMs : kIdleIntervalMs;
    if (m_idleTimer && m_idleTimer->interval() != want)
        m_idleTimer->setInterval(want);

    sendTrackedImpl(buildIdle(m_localSid, m_remoteSid, 0), false);
}

void IcomStream::onPingTick()
{
    std::array<std::uint8_t, 4> stamp{};
    const quint32 v = QRandomGenerator::global()->generate();
    stamp[0] = static_cast<std::uint8_t>(v & 0xff);
    stamp[1] = static_cast<std::uint8_t>((v >> 8) & 0xff);
    stamp[2] = static_cast<std::uint8_t>((v >> 16) & 0xff);
    stamp[3] = static_cast<std::uint8_t>((v >> 24) & 0xff);
    m_pingSentAt.start();
    sendRaw(buildPingRequest(m_localSid, m_remoteSid, m_pingSeq++, stamp));
}

}
