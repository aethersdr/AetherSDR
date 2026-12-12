#include "core/backends/icom/IcomSession.h"
#include "core/backends/icom/IcomModels.h"

#include <QAbstractSocket>
#include <QDateTime>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QMutexLocker>
#include <QPointer>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QThread>
#include <QTimer>
#include <QUdpSocket>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace AetherSDR::icom {

// The RS-BA1 handshake is a multi-step chain with no error packet for most of
// its failure modes — a radio that refuses at any step simply stops answering.
// Without these lines the whole sequence is a black box that either works or
// silently does not, which is exactly what happened on first contact with real
// hardware. Off by default; enable with QT_LOGGING_RULES="aether.icom*=true".
Q_LOGGING_CATEGORY(lcIcom, "aether.icom.session")

namespace {

// The radio consumes one 20 ms frame at a time; this timer is the wire clock.
// Drain by ELAPSED TIME, bounded by kTxPumpMaxFramesPerTick: a late tick sends
// the frames it owes so backlog can't ratchet into TxPacketizer's 250 ms
// drop-oldest cap, while the modem's lead buffer never leaves as a burst.
constexpr int kTxPumpMs = 20;
constexpr qint64 kTxPumpMaxFramesPerTick = 3;

// A partial CI-V frame older than this is abandoned. Without it, one truncated
// frame swallows every subsequent byte and the radio appears to stop answering
// while the link is demonstrably fine.
constexpr int kCivFrameTimeoutMs = 100;
// Re-send the CI-V data-stream open until a non-scope CI-V frame arrives
// (~10 s total budget at 250 ms x 40 attempts).
constexpr int kCivOpenRetryMs = 250;
constexpr int kCivOpenMaxAttempts = 40;
constexpr int kSleepWatchIntervalMs = 1000;
constexpr int kTempCleanupHandshakeTimeoutMs = 1500;
constexpr int kTempCleanupOpTimeoutMs = 1500;

std::span<const std::uint8_t> asSpan(const QByteArray& b)
{
    return {reinterpret_cast<const std::uint8_t*>(b.constData()),
            static_cast<std::size_t>(b.size())};
}

bool waitTempControlReply(QUdpSocket& sock, quint32 localSid, quint32 remoteSid,
                          AuthKind expectedKind, quint16 expectedInnerSeq,
                          const std::vector<std::uint8_t>& sentPacket, quint16 outerSeq,
                          int timeoutMs)
{
    QElapsedTimer deadline;
    deadline.start();
    const std::uint8_t expectedOp = static_cast<std::uint8_t>(expectedKind);

    while (deadline.elapsed() < timeoutMs) {
        const int remaining = std::max(1, timeoutMs - static_cast<int>(deadline.elapsed()));
        if (!sock.hasPendingDatagrams() && !sock.waitForReadyRead(std::min(remaining, 50))) {
            continue;
        }
        while (sock.hasPendingDatagrams()) {
            QByteArray buf;
            buf.resize(static_cast<qsizetype>(sock.pendingDatagramSize()));
            const qint64 n = sock.readDatagram(buf.data(), buf.size());
            if (n <= 0) {
                continue;
            }
            buf.resize(static_cast<qsizetype>(n));
            const auto pkt = asSpan(buf);
            if (pkt.size() < kHeaderSize) {
                continue;
            }
            const Header h = parseHeader(pkt);
            if (h.sentId != remoteSid || h.rcvdId != localSid) {
                continue;
            }
            if (isPing(pkt)) {
                if (auto p = parsePing(pkt); p && !p->isReply) {
                    const auto reply = buildPingReply(localSid, remoteSid, *p);
                    sock.write(reinterpret_cast<const char*>(reply.data()),
                               static_cast<qint64>(reply.size()));
                }
                continue;
            }
            if (h.type == static_cast<quint16>(PacketType::Retransmit)) {
                for (const SeqRange& r : parseRetransmitRequest(pkt)) {
                    quint16 s = r.first;
                    for (int i = 0; i < r.count() && i < kMaxRetransmitSequences; ++i, ++s) {
                        if (s == outerSeq) {
                            sock.write(reinterpret_cast<const char*>(sentPacket.data()),
                                       static_cast<qint64>(sentPacket.size()));
                        } else {
                            const auto idle = buildIdle(localSid, remoteSid, s);
                            sock.write(reinterpret_cast<const char*>(idle.data()),
                                       static_cast<qint64>(idle.size()));
                        }
                    }
                }
                sock.flush();
                continue;
            }
            const ControlOpReply reply = parseControlOpReply(pkt);
            if (reply.valid && reply.op == expectedOp && reply.innerSeq == expectedInnerSeq) {
                return reply.status == 0;
            }
        }
    }
    return false;
}

}  // namespace

IcomSession::IcomSession(QObject* parent) : QObject(parent)
{
    qRegisterMetaType<AetherSDR::icom::IcomSession::Params>();
    qRegisterMetaType<AetherSDR::icom::CivFrame>();
    qRegisterMetaType<std::vector<float>>();
}

IcomSession::~IcomSession() { stop(); }

int IcomSession::computeAdaptiveTxBufferMs(int rttMs, int jitterMs) noexcept
{
    if (rttMs < 0) {
        return static_cast<int>(kDefaultTxBufferMs);
    }
    const int clampedRtt = std::min(rttMs, 1000);
    const int clampedJitter = std::clamp(jitterMs, 0, 1000);
    const int raw = 80 + clampedRtt * 2 + clampedJitter * 4;
    const int rounded = ((raw + 5) / 10) * 10;
    return std::clamp(rounded, static_cast<int>(kMinAdaptiveTxBufferMs),
                      static_cast<int>(kMaxAdaptiveTxBufferMs));
}

void IcomSession::recordHandshakeRttSample(int sampleMs) noexcept
{
    const int clamped = std::clamp(sampleMs, 0, 10000);
    if (m_handshakeRttMs < 0) {
        m_handshakeRttMs = clamped;
        m_handshakeJitterMs = 0;
    } else {
        m_handshakeJitterMs = std::abs(clamped - m_handshakeRttMs);
        m_handshakeRttMs = (m_handshakeRttMs + clamped) / 2;
    }
}

void IcomSession::applyTxLowLatencyConfigLocked() noexcept
{
    if (m_txLowLatency.load(std::memory_order_acquire)) {
        m_tx.setMaxPendingBytes(TxPacketizer::kLiveVoiceMaxPendingBytes);
        m_tx.setTrimTargetBytes(TxPacketizer::kLiveVoiceTrimTargetBytes);
    } else {
        m_tx.setMaxPendingBytes(TxPacketizer::kMaxPendingBytes);
    }
}

qint64 IcomSession::monotonicNowMs() const
{
    if (!m_leaseClock.isValid()) {
        m_leaseClock.start();
    }
    return m_leaseClock.elapsed();
}

void IcomSession::updateLinkHealth() noexcept
{
    const bool healthy = m_connected.load(std::memory_order_acquire)
        && !m_failing
        && m_authOk.load(std::memory_order_acquire)
        && m_control && m_control->isLinkHealthy()
        && m_serial && m_serial->isLinkHealthy()
        && (!m_audio || !m_audioReady.load(std::memory_order_acquire) || m_audio->isLinkHealthy());
    m_linkHealthy.store(healthy, std::memory_order_release);
}

QString IcomSession::deviceName() const
{
    QMutexLocker lock(&m_stateMutex);
    return m_deviceName;
}

bool IcomSession::start(const Params& params)
{
    stop();
    m_params = params;
    m_civAddress.store(params.civAddress, std::memory_order_release);
    m_negotiatedTxBufferMs.store(static_cast<int>(params.txBufferMs),
                                 std::memory_order_release);
    m_loginSentMonoMs.reset();
    m_initialRenewSentMonoMs.reset();
    m_handshakeRttMs = -1;
    m_handshakeJitterMs = 0;
    m_leaseClock.start();
    m_tokenRequestId = params.tokenRequestId != 0
        ? params.tokenRequestId
        : static_cast<quint16>(QRandomGenerator::global()->bounded(1, 0x10000));
    {
        QMutexLocker lock(&m_stateMutex);
        m_lastAuthOkMonoMs.reset();
        m_lastWatchWallMs = QDateTime::currentMSecsSinceEpoch();
        m_lastWatchMonoMs = m_leaseClock.elapsed();
        m_wakeProbeDeadlineMs = -1;
        m_wakeProbeBaselineRxMs = -1;
        m_lastRenewalSeq = 0;
        m_lastRenewalResult = QStringLiteral("not sent");
        m_lastRenewalResponse = 0;
        m_renewAcceptedCount = 0;
        m_tokenReissuedCount = 0;
        m_renewRejectedCount = 0;
        m_ignoredAuthReplies = 0;
        m_ignoredControlPackets = 0;
        m_rxReceivedPackets = 0;
        m_rxReceivedFrames = 0;
        m_rxConcealedFrames = 0;
        m_rxConcealmentBlocks = 0;
    }
    {
        QMutexLocker txLock(&m_txMutex);
        m_tx = TxPacketizer(params.codec);
        applyTxLowLatencyConfigLocked();
        m_txContext = {};
        m_txPumpClock.invalidate();
        m_txFramesSent = 0;
    }
    m_rxCodec.store(params.codec, std::memory_order_release);
    m_rx = RxAssembler(params.codec);

    if (!codecSupported(params.codec)) {
        // Refusing here rather than at decode time is deliberate: a codec we
        // cannot decode, fed through the LPCM path, is full-scale noise into
        // the operator's headphones.
        fail(QStringLiteral("audio codec %1 is not supported by this client")
                 .arg(static_cast<int>(params.codec)));
        return false;
    }
    if (params.tokenRenewalMs <= 0 || params.tokenAckGraceMs <= 0
        || params.initialMaintenanceMs <= 0
        || params.tokenDeadMs <= params.tokenRenewalMs) {
        fail(QStringLiteral("invalid RS-BA1 lease timing configuration"));
        return false;
    }
    if (params.requireExplicitLocalBind) {
        if (params.localBindAddress.isNull()
            || params.localBindAddress.protocol() != QAbstractSocket::IPv4Protocol
            || params.localBindAddress == QHostAddress::AnyIPv4) {
            fail(QStringLiteral("explicit IPv4 local bind address is required"));
            return false;
        }
    } else if (!params.localBindAddress.isNull()
               && params.localBindAddress.protocol() != QAbstractSocket::IPv4Protocol) {
        fail(QStringLiteral("local bind address %1 is not IPv4")
                 .arg(params.localBindAddress.toString()));
        return false;
    }

    // Bind the media sockets FIRST, without handshaking. The control stream's
    // request has to announce their local ports, and it is sent before either
    // may start — so we have to know the ports by then.
    auto* serial = new IcomStream(this);
    auto* audio  = new IcomStream(this);
    {
        QMutexLocker lock(&m_stateMutex);
        m_serial = serial;
        m_audio  = audio;
    }

    IcomStream::Config serialCfg{params.host, params.serialPort, 0, IcomStream::Role::Serial,
                                 params.localBindAddress, params.requireExplicitLocalBind};
    IcomStream::Config audioCfg{params.host, params.audioPort, 0, IcomStream::Role::Audio,
                                params.localBindAddress, params.requireExplicitLocalBind};
    if (!m_serial->bindOnly(serialCfg) || !m_audio->bindOnly(audioCfg)) {
        fail(QStringLiteral("cannot bind local UDP sockets for the CI-V and audio streams"));
        return false;
    }

    connect(m_serial, &IcomStream::ready, this, &IcomSession::onSerialReady);
    connect(m_serial, &IcomStream::payloadReady, this, &IcomSession::onSerialPayload);
    connect(m_serial, &IcomStream::failed, this, &IcomSession::fail);
    connect(m_audio, &IcomStream::ready, this, &IcomSession::onAudioReady);
    connect(m_audio, &IcomStream::payloadReady, this, &IcomSession::onAudioPayload);
    connect(m_audio, &IcomStream::failed, this, [this](const QString& reason) {
        m_audioReady.store(false, std::memory_order_release);
        updateLinkHealth();
        fail(reason.isEmpty() ? QStringLiteral("the audio stream failed") : reason);
    });
    // Mono retains its legacy estimate. Stereo fills only proven media gaps
    // below: outer gaps can be idles and are not an audio duration.
    connect(m_audio, &IcomStream::packetsLost, this, [this](int packets) {
        emit audioLost(packets);
        if (packets <= 0) {
            return;
        }
        auto fill = m_rx.concealLoss(packets, m_params.sampleRateHz);
        if (!fill.empty()) {
            const int channels = std::max(1, rxChannels());
            {
                QMutexLocker lock(&m_stateMutex);
                m_rxConcealedFrames += fill.size() / static_cast<std::size_t>(channels);
                ++m_rxConcealmentBlocks;
            }
            emit audioReady(fill);
        }
    });

    auto* control = new IcomStream(this);
    {
        QMutexLocker lock(&m_stateMutex);
        m_control = control;
    }
    connect(m_control, &IcomStream::ready, this, &IcomSession::onControlReady);
    connect(m_control, &IcomStream::payloadReady, this, &IcomSession::onControlPayload);
    connect(m_control, &IcomStream::failed, this, &IcomSession::fail);

    IcomStream::Config controlCfg{params.host, params.controlPort, 0, IcomStream::Role::Control,
                                  params.localBindAddress, params.requireExplicitLocalBind};
    if (!m_control->start(controlCfg)) {
        return false;
    }

    m_sleepWatchTimer = new QTimer(this);
    connect(m_sleepWatchTimer, &QTimer::timeout, this, &IcomSession::onSleepWatchTick);
    m_sleepWatchTimer->start(kSleepWatchIntervalMs);
    return true;
}

void IcomSession::sendDeadMediaDisconnect(const QHostAddress& host, quint16 remotePort,
                                          quint32 localSid, quint32 remoteSid)
{
    if (host.isNull() || remotePort == 0 || remoteSid == 0) {
        return;
    }
    QUdpSocket rebound;
    if (!rebound.bind(QHostAddress::AnyIPv4, 0)) {
        qCWarning(lcIcom) << "failed to bind temporary UDP socket for dead-media disconnect to port"
                          << remotePort;
        return;
    }
    rebound.connectToHost(host, remotePort);
    const auto bye = buildDisconnect(localSid, remoteSid);
    rebound.write(reinterpret_cast<const char*>(bye.data()), static_cast<qint64>(bye.size()));
    rebound.write(reinterpret_cast<const char*>(bye.data()), static_cast<qint64>(bye.size()));
    rebound.flush();
    rebound.close();
    qCInfo(lcIcom) << "sent old-SID disconnect twice from fresh UDP socket to port" << remotePort;
}

void IcomSession::cleanupDeadControlAssociation(const QHostAddress& host, quint16 controlPort,
                                                bool releaseLease)
{
    if (host.isNull() || controlPort == 0) {
        return;
    }
    QUdpSocket rebound;
    if (!rebound.bind(QHostAddress::AnyIPv4, 0)) {
        qCWarning(lcIcom) << "failed to bind temporary UDP socket for control cleanup";
        return;
    }
    const quint32 tempLocalSid = deriveLocalSessionId(
        QRandomGenerator::global()->generate() & 0xffff, rebound.localPort());
    rebound.connectToHost(host, controlPort);

    // Discovery/sync handshake only — never send login or claim media on the temporary socket.
    const auto ayt = buildAreYouThere(tempLocalSid);
    rebound.write(reinterpret_cast<const char*>(ayt.data()), static_cast<qint64>(ayt.size()));
    rebound.write(reinterpret_cast<const char*>(ayt.data()), static_cast<qint64>(ayt.size()));
    rebound.flush();

    QElapsedTimer deadline;
    deadline.start();
    quint32 tempRemoteSid = 0;
    bool gotHere = false;
    bool gotReady = false;
    qint64 lastRetryMs = 0;

    while (!gotReady && deadline.elapsed() < kTempCleanupHandshakeTimeoutMs) {
        const int remaining = std::max(
            1, kTempCleanupHandshakeTimeoutMs - static_cast<int>(deadline.elapsed()));
        if (!rebound.hasPendingDatagrams() && !rebound.waitForReadyRead(std::min(remaining, 100))) {
            if (deadline.elapsed() - lastRetryMs >= 200) {
                lastRetryMs = deadline.elapsed();
                if (!gotHere) {
                    rebound.write(reinterpret_cast<const char*>(ayt.data()),
                                  static_cast<qint64>(ayt.size()));
                } else {
                    const auto ayr = buildAreYouReady(tempLocalSid, tempRemoteSid);
                    rebound.write(reinterpret_cast<const char*>(ayr.data()),
                                  static_cast<qint64>(ayr.size()));
                }
                rebound.flush();
            }
            continue;
        }
        while (rebound.hasPendingDatagrams()) {
            QByteArray buf;
            buf.resize(static_cast<qsizetype>(rebound.pendingDatagramSize()));
            const qint64 n = rebound.readDatagram(buf.data(), buf.size());
            if (n <= 0) {
                continue;
            }
            buf.resize(static_cast<qsizetype>(n));
            const auto pkt = asSpan(buf);
            if (!gotHere) {
                if (parseIAmHere(pkt, tempRemoteSid)) {
                    gotHere = true;
                    const auto ayr = buildAreYouReady(tempLocalSid, tempRemoteSid);
                    rebound.write(reinterpret_cast<const char*>(ayr.data()),
                                  static_cast<qint64>(ayr.size()));
                    rebound.write(reinterpret_cast<const char*>(ayr.data()),
                                  static_cast<qint64>(ayr.size()));
                    rebound.flush();
                }
            } else if (isIAmReady(pkt)) {
                const Header h = parseHeader(pkt);
                if (h.sentId == tempRemoteSid && h.rcvdId == tempLocalSid) {
                    gotReady = true;
                    break;
                }
            }
        }
    }

    if (!gotReady) {
        qCWarning(lcIcom) << "temporary control handshake for dead-socket cleanup timed out";
        rebound.close();
        return;
    }

    quint16 tempTxSeq = 1;
    if (releaseLease) {
        const quint16 releaseInnerSeq = m_innerSeq++;
        auto rel = buildAuthRelease(tempLocalSid, tempRemoteSid, releaseInnerSeq,
                                    m_authId, m_radioId);
        const quint16 outerSeq = tempTxSeq++;
        rel[0x06] = static_cast<std::uint8_t>(outerSeq & 0xff);
        rel[0x07] = static_cast<std::uint8_t>((outerSeq >> 8) & 0xff);
        rebound.write(reinterpret_cast<const char*>(rel.data()), static_cast<qint64>(rel.size()));
        rebound.flush();
        const bool confirmed = waitTempControlReply(
            rebound, tempLocalSid, tempRemoteSid, AuthKind::Release, releaseInnerSeq,
            rel, outerSeq, kTempCleanupOpTimeoutMs);
        qCInfo(lcIcom) << "dead-socket temporary control Release (0x04) confirmed =" << confirmed;
    }

    {
        const quint16 deauthInnerSeq = m_innerSeq++;
        auto bye = buildAuth(tempLocalSid, tempRemoteSid, deauthInnerSeq, m_authId, AuthKind::Deauth);
        const quint16 outerSeq = tempTxSeq++;
        bye[0x06] = static_cast<std::uint8_t>(outerSeq & 0xff);
        bye[0x07] = static_cast<std::uint8_t>((outerSeq >> 8) & 0xff);
        rebound.write(reinterpret_cast<const char*>(bye.data()), static_cast<qint64>(bye.size()));
        rebound.flush();
        const bool confirmed = waitTempControlReply(
            rebound, tempLocalSid, tempRemoteSid, AuthKind::Deauth, deauthInnerSeq,
            bye, outerSeq, kTempCleanupOpTimeoutMs);
        qCInfo(lcIcom) << "dead-socket temporary control Deauth (0x01) confirmed =" << confirmed;
    }

    const auto disc = buildDisconnect(tempLocalSid, tempRemoteSid);
    rebound.write(reinterpret_cast<const char*>(disc.data()), static_cast<qint64>(disc.size()));
    rebound.write(reinterpret_cast<const char*>(disc.data()), static_cast<qint64>(disc.size()));
    rebound.flush();
    rebound.close();
}

void IcomSession::stop()
{
    if (m_stopping) {
        return;
    }
    m_stopping = true;
    const auto clearStopping = qScopeGuard([this] { m_stopping = false; });
    m_connected.store(false, std::memory_order_release);
    m_linkHealthy.store(false, std::memory_order_release);

    for (QTimer** t : {&m_tokenTimer, &m_sleepWatchTimer, &m_txTimer,
                       &m_civTimeout, &m_civOpenRetry}) {
        if (*t) {
            (*t)->stop();
            (*t)->deleteLater();
            *t = nullptr;
        }
    }
    const bool serialLocalAddrLost = m_serial && m_serial->hasLocalAddressFailure();
    const bool audioLocalAddrLost = m_audio && m_audio->hasLocalAddressFailure();
    const bool controlLocalAddrLost = m_control && m_control->hasLocalAddressFailure();
    const bool shouldRelease = (m_streamsRequested || m_streamGranted.load(std::memory_order_acquire))
        && m_haveRadioId.load(std::memory_order_acquire);

    // 1. Send CI-V close (C0 01 00 ... 00) on healthy serial stream before disconnecting media.
    if (m_serial && m_serial->isReady() && !serialLocalAddrLost) {
        m_serial->sendTracked(buildSerialOpen(m_serial->localSessionId(),
                                              m_serial->remoteSessionId(),
                                              m_serialSendSeq++, false));
        m_serial->flush();
    }

    // 2. Send type 5 Disconnect on audio + serial FIRST (using fresh temp UDP socket if dead).
    if (m_audio) {
        if (audioLocalAddrLost && m_audio->remoteSessionId() != 0) {
            sendDeadMediaDisconnect(m_audio->remoteHost(), m_audio->remotePort(),
                                    m_audio->localSessionId(), m_audio->remoteSessionId());
        }
        IcomStream* audio = nullptr;
        {
            QMutexLocker lock(&m_stateMutex);
            audio = m_audio;
            m_audio = nullptr;
        }
        audio->disconnect(this);
        audio->stop();
        audio->deleteLater();
    }
    if (m_serial) {
        if (serialLocalAddrLost && m_serial->remoteSessionId() != 0) {
            sendDeadMediaDisconnect(m_serial->remoteHost(), m_serial->remotePort(),
                                    m_serial->localSessionId(), m_serial->remoteSessionId());
        }
        IcomStream* serial = nullptr;
        {
            QMutexLocker lock(&m_stateMutex);
            serial = m_serial;
            m_serial = nullptr;
        }
        serial->disconnect(this);
        serial->stop();
        serial->deleteLater();
    }

    // 3. Send AuthKind::Release (0x04), then AuthKind::Deauth (0x01), then type 5 on control.
    if (m_control) {
        m_control->disconnect(this);
        if (controlLocalAddrLost && (m_authOk.load(std::memory_order_acquire) || shouldRelease)) {
            cleanupDeadControlAssociation(m_control->remoteHost(), m_control->remotePort(),
                                          shouldRelease);
        } else if (m_control->isReady() && !controlLocalAddrLost) {
            const bool waitForReplies = m_control->hasControlOpWaitTransport()
                && m_control->isLinkHealthy();
            const int rttMs = std::max(0, m_control->counters().rttMs);
            const int opWaitMs = std::clamp(std::max(250, 2 * rttMs + 100), 250, 600);

            if (shouldRelease) {
                const quint16 releaseSeq = m_innerSeq++;
                const auto releasePkt = buildAuthRelease(m_control->localSessionId(),
                                                         m_control->remoteSessionId(),
                                                         releaseSeq, m_authId, m_radioId);
                m_control->sendTracked(releasePkt);
                m_control->flush();
                if (waitForReplies) {
                    (void)m_control->waitForControlOpReply(AuthKind::Release, releaseSeq, opWaitMs);
                }
            }

            const quint16 deauthSeq = m_innerSeq++;
            const auto bye = buildAuth(m_control->localSessionId(),
                                       m_control->remoteSessionId(), deauthSeq, m_authId,
                                       AuthKind::Deauth);
            m_control->sendTracked(bye);
            if (waitForReplies) {
                m_control->flush();
                if (!m_control->waitForControlOpReply(AuthKind::Deauth, deauthSeq, opWaitMs)) {
                    m_control->sendTracked(bye);
                    m_control->flush();
                }
            } else {
                m_control->sendTracked(bye);
                m_control->flush();
            }
        }

        IcomStream* control = nullptr;
        {
            QMutexLocker lock(&m_stateMutex);
            control = m_control;
            m_control = nullptr;
        }
        control->stop();
        control->deleteLater();
    }

    m_authOk.store(false, std::memory_order_release);
    m_renewUnacked = false;
    m_initialMaintenancePending = false;
    m_renewRetries = 0;
    m_pendingRenewals.clear();
    m_haveRadioId.store(false, std::memory_order_release);
    m_advertisedCivAddress.store(0, std::memory_order_release);
    m_streamsRequested = false;
    m_streamGranted.store(false, std::memory_order_release);
    m_audioReady.store(false, std::memory_order_release);
    m_connected.store(false, std::memory_order_release);
    m_linkHealthy.store(false, std::memory_order_release);
    m_civDataSeen.store(false, std::memory_order_release);
    m_lastAuthOkMonoMs.reset();
    m_lastWatchWallMs = -1;
    m_lastWatchMonoMs = -1;
    m_wakeProbeDeadlineMs = -1;
    m_wakeProbeBaselineRxMs = -1;
    m_innerSeq = 0;
    m_serialSendSeq = 0;
    m_audioSendSeq = 1;
    m_loginSentMonoMs.reset();
    m_initialRenewSentMonoMs.reset();
    m_handshakeRttMs = -1;
    m_handshakeJitterMs = 0;
    m_negotiatedTxBufferMs.store(static_cast<int>(m_params.txBufferMs),
                                 std::memory_order_release);
    m_civ.reset();
    flushTxAudio();
}

void IcomSession::fail(const QString& reason)
{
    if (m_failing || m_stopping) {
        return;   // a teardown can make several streams fail at once
    }
    if (!m_connected.load(std::memory_order_acquire) && reason.isEmpty()) {
        return;
    }
    m_failing = true;
    qCWarning(lcIcom) << "session failed:" << reason;
    m_connected.store(false, std::memory_order_release);
    m_linkHealthy.store(false, std::memory_order_release);
    const QPointer<IcomSession> alive(this);
    emit disconnected(reason);
    if (!alive) {
        return;  // The session destructor already stopped the streams.
    }

    // ACTUALLY TEAR DOWN. Emitting disconnected() and leaving the streams
    // running left three UDP sockets open to the radio after a failed connect
    // — and because an Icom serves ONE client, that held the radio's session
    // slot so every later attempt timed out with "no answer". The operator sees
    // a radio that worked once and then refuses to talk to anything.
    //
    // Deferred to the event loop because fail() is usually reached FROM a
    // stream's own signal, and stop() deletes those streams.
    QTimer::singleShot(0, this, [this] {
        stop();
        m_failing = false;
    });
}

void IcomSession::sendRenewal(const QString& reason)
{
    if (!m_control || !m_control->isReady()) {
        return;
    }
    const quint16 seq = m_innerSeq++;
    if (!m_authOk.load(std::memory_order_acquire) && !m_initialRenewSentMonoMs.has_value()) {
        m_initialRenewSentMonoMs = monotonicNowMs();
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_pendingRenewals.insert(seq);
        m_lastRenewalSeq = seq;
        m_lastRenewalResult = QStringLiteral("pending");
        m_lastRenewalResponse = 0;
        m_renewUnacked = true;
    }
    qCInfo(lcIcom).noquote() << "RS-BA1 token renewal sent: seq" << seq
                             << "reason" << reason
                             << "pending" << m_pendingRenewals.size();
    m_control->sendTracked(buildAuth(m_control->localSessionId(),
                                     m_control->remoteSessionId(), seq, m_authId,
                                     AuthKind::Renew));
}

bool IcomSession::isCurrentControlPacket(std::span<const std::uint8_t> packet) const
{
    if (!m_control || packet.size() < kHeaderSize) {
        return false;
    }
    const Header header = parseHeader(packet);
    return header.sentId == m_control->remoteSessionId()
        && header.rcvdId == m_control->localSessionId();
}

void IcomSession::onControlReady()
{
    qCInfo(lcIcom) << "control stream ready — sending login for user"
                   << m_params.username << "(password"
                   << (m_params.password.isEmpty() ? "EMPTY)" : "supplied)")
                   << "token request"
                   << QStringLiteral("0x%1").arg(m_tokenRequestId, 4, 16, QLatin1Char('0'));
    m_loginSentMonoMs = monotonicNowMs();
    m_control->sendTracked(buildLogin(m_control->localSessionId(), m_control->remoteSessionId(),
                                      m_innerSeq++, m_tokenRequestId,
                                      m_params.username.toStdString(),
                                      m_params.password.toStdString()));
}

void IcomSession::onControlPayload(const QByteArray& packet)
{
    // Failure is terminal even while its deferred stream teardown is pending.
    if (m_failing || m_stopping) {
        return;
    }
    const auto pkt = asSpan(packet);

    // Dispatch on LENGTH, not on type: every one of these rides packet type
    // 0x00, and the length is the only thing that distinguishes them.
    switch (packet.size()) {
    case static_cast<qsizetype>(kLenLoginReply): {
        qCInfo(lcIcom) << "got login reply";
        AuthId id{};
        switch (parseLoginReply(pkt, id)) {
        case LoginResult::BadCredentials:
            fail(QStringLiteral("the radio rejected the username or password"));
            return;
        case LoginResult::Busy:
            fail(QStringLiteral("the radio is currently in use by another client"));
            return;
        case LoginResult::Error:
            fail(QStringLiteral("the radio rejected the RS-BA1 login request"));
            return;
        case LoginResult::NotALoginReply:
            return;
        case LoginResult::Ok:
            break;
        }
        if (m_loginSentMonoMs.has_value()) {
            recordHandshakeRttSample(static_cast<int>(
                std::max<qint64>(0, monotonicNowMs() - *m_loginSentMonoMs)));
            m_loginSentMonoMs.reset();
        }
        m_authId = id;
        qCInfo(lcIcom) << "login accepted — sending first auth + token request";
        // Two auths, in this order. The first establishes the session and the
        // second requests the token that actually gates the media streams;
        // sending only one leaves a session that looks logged in and never
        // opens audio.
        m_control->sendTracked(buildAuth(m_control->localSessionId(),
                                         m_control->remoteSessionId(), m_innerSeq++, m_authId,
                                         AuthKind::First));
        sendRenewal(QStringLiteral("initial token request"));
        return;
    }

    case static_cast<qsizetype>(kLenToken): {
        const AuthReply reply = parseAuthReply(pkt);
        if (reply.result == AuthReplyResult::NotRenewal) {
            if (!m_authOk.load(std::memory_order_acquire)) {
                AuthId ignored{};
                const LoginResult loginRes = parseLoginReply(pkt, ignored);
                if (loginRes == LoginResult::BadCredentials) {
                    fail(QStringLiteral("the radio rejected the username or password"));
                    return;
                }
                if (loginRes == LoginResult::Busy) {
                    fail(QStringLiteral("the radio is currently in use by another client"));
                    return;
                }
            }
            return;
        }
        const bool initialToken = !m_authOk.load(std::memory_order_acquire)
            && !m_streamsRequested && !m_streamGranted.load(std::memory_order_acquire);
        const bool mayRotateInitialToken = initialToken
            && reply.result == AuthReplyResult::Nonzero;
        bool removed = false;
        {
            QMutexLocker lock(&m_stateMutex);
            removed = isCurrentControlPacket(pkt)
                && (reply.authId == m_authId || mayRotateInitialToken)
                && m_pendingRenewals.remove(reply.innerSeq);
            if (!removed) {
                ++m_ignoredAuthReplies;
            }
        }
        if (!removed) {
            qCWarning(lcIcom).noquote()
                << "ignoring stale or duplicate RS-BA1 token reply: seq"
                << reply.innerSeq << "response"
                << QStringLiteral("0x%1").arg(reply.response, 8, 16, QLatin1Char('0'))
                << "pending" << m_pendingRenewals.size();
            return;
        }
        {
            QMutexLocker lock(&m_stateMutex);
            m_lastRenewalSeq = reply.innerSeq;
            m_lastRenewalResponse = reply.response;
        }
        if (reply.result == AuthReplyResult::Nonzero && !initialToken) {
            {
                QMutexLocker lock(&m_stateMutex);
                ++m_renewRejectedCount;
                m_lastRenewalResult = QStringLiteral("rejected");
            }
            qCWarning(lcIcom).noquote()
                << "RS-BA1 token renewal rejected: seq" << reply.innerSeq
                << "response"
                << QStringLiteral("0x%1").arg(reply.response, 8, 16, QLatin1Char('0'));
            fail(QStringLiteral("the radio rejected RS-BA1 session renewal %1 (response 0x%2)")
                     .arg(reply.innerSeq)
                     .arg(reply.response, 8, 16, QLatin1Char('0')));
            return;
        }

        if (reply.result == AuthReplyResult::Nonzero) {
            // wfview follows this exact reconnect path: the radio can answer
            // the first post-login token request with 0xffffffff while
            // returning the token that must be used for the stream request.
            // The same response on an established lease is a real rejection,
            // handled above. Context, not packet shape, is the discriminator.
            m_authId = reply.authId;
            {
                QMutexLocker lock(&m_stateMutex);
                ++m_tokenReissuedCount;
                m_lastRenewalResult = QStringLiteral("reissued");
            }
            qCWarning(lcIcom) << "RS-BA1 token reissued during reconnect: seq"
                              << reply.innerSeq;
        } else {
            {
                QMutexLocker lock(&m_stateMutex);
                ++m_renewAcceptedCount;
                m_lastRenewalResult = QStringLiteral("accepted");
            }
            qCInfo(lcIcom) << "RS-BA1 token renewal accepted: seq" << reply.innerSeq;
        }
        if (initialToken && m_initialRenewSentMonoMs.has_value()) {
            recordHandshakeRttSample(static_cast<int>(
                std::max<qint64>(0, monotonicNowMs() - *m_initialRenewSentMonoMs)));
            m_initialRenewSentMonoMs.reset();
        }
        {
            QMutexLocker lock(&m_stateMutex);
            m_pendingRenewals.clear();
            m_lastAuthOkMonoMs = monotonicNowMs();
            m_renewUnacked = false;
            m_renewRetries = 0;
            // A live immediate reconnect received a media grant that went silent
            // around 45 s even though the ordinary 60 s renewal was later accepted.
            // Renew once at 30 s after initial authentication, then use the normal
            // reference cadence for the rest of the session.
            m_initialMaintenancePending = initialToken;
        }
        m_authOk.store(true, std::memory_order_release);
        if (!m_tokenTimer) {
            m_tokenTimer = new QTimer(this);
            connect(m_tokenTimer, &QTimer::timeout, this, &IcomSession::onTokenRenew);
            // This timer is both the 60 s renewal scheduler and the watchdog
            // for a missing acknowledgement.
            m_tokenTimer->start(m_params.tokenAckGraceMs);
        }
        updateLinkHealth();
        requestStreamsIfReady();
        return;
    }

    case static_cast<qsizetype>(kLenCapabilities):
        qCInfo(lcIcom) << "got capabilities packet";
        if (parseCapabilities(pkt, m_radioId)) {
            m_haveRadioId.store(true, std::memory_order_release);
            m_advertisedCivAddress.store(parseCapabilitiesCivAddress(pkt),
                                         std::memory_order_release);
            m_radioName = QString::fromStdString(parseCapabilitiesName(pkt));
            requestStreamsIfReady();
        }
        return;

    case static_cast<qsizetype>(kLenStatus):
        switch (parseStatus(pkt)) {
        case StatusKind::Busy:
            if (!isCurrentControlPacket(pkt)) {
                QMutexLocker lock(&m_stateMutex);
                ++m_ignoredControlPackets;
                return;
            }
            fail(QStringLiteral("the radio is currently in use by another client"));
            return;
        case StatusKind::AuthFailed:
            // There are two distinguishable late-teardown shapes. A previous
            // session can carry its old header IDs, but the IC-7300MK2 also
            // sends 0x50/ffffffff on the NEW control association after that
            // association's stream grant. wfview applies the same lifecycle
            // discriminator: the sentinel is fatal before streamOpened and is
            // ignored afterwards. Keep the header check as stronger evidence,
            // then preserve the proven post-grant exception even if the radio
            // stamped the status with this session's IDs.
            if (!isCurrentControlPacket(pkt)) {
                {
                    QMutexLocker lock(&m_stateMutex);
                    ++m_ignoredControlPackets;
                }
                qCWarning(lcIcom) << "ignoring auth-failure status for a stale control session";
                return;
            }
            if (m_streamGranted.load(std::memory_order_acquire)
                && m_authOk.load(std::memory_order_acquire)) {
                {
                    QMutexLocker lock(&m_stateMutex);
                    ++m_ignoredControlPackets;
                }
                qCWarning(lcIcom) << "ignoring late auth-failure status after the current "
                                     "session's stream grant";
                return;
            }
            fail(QStringLiteral("authentication failed — check the user name and password, "
                                "or power-cycle the radio"));
            return;
        case StatusKind::Disconnected:
            fail(QStringLiteral("the radio dropped the session"));
            return;
        default:
            return;
        }

    case static_cast<qsizetype>(kLenConnInfo): {
        if (m_connected.load(std::memory_order_acquire)) {
            const ConnectionUsage usage = parseConnectionUsage(pkt);
            if (usage.kind == ConnectionUsageKind::Available
                && isCurrentControlPacket(pkt) && usage.authId == m_authId
                && m_haveRadioId.load(std::memory_order_acquire) && usage.radioId == m_radioId) {
                fail(QStringLiteral("the radio released the serial and audio streams; "
                                    "reconnecting the Icom session"));
            }
            return;
        }
        const StreamGrant grant = parseStreamGrant(pkt);
        qCInfo(lcIcom) << "got stream-request reply, granted =" << grant.granted
                       << "byte0x60 =" << static_cast<quint8>(packet.at(0x60));
        if (!grant.granted) {
            return;
        }
        if (!m_streamsRequested || !m_authOk.load(std::memory_order_acquire)
            || grant.localSid != m_control->localSessionId()
            || grant.remoteSid != m_control->remoteSessionId()) {
            {
                QMutexLocker lock(&m_stateMutex);
                ++m_ignoredControlPackets;
            }
            qCWarning(lcIcom) << "ignoring stale RS-BA1 stream grant: requested="
                              << m_streamsRequested << "authenticated="
                              << m_authOk.load(std::memory_order_acquire)
                              << "headerMatches=" << isCurrentControlPacket(pkt);
            return;
        }
        {
            QMutexLocker lock(&m_stateMutex);
            m_deviceName = QString::fromStdString(grant.deviceName);
        }
        m_authId = grant.authId;
        m_streamGranted.store(true, std::memory_order_release);
        openMediaStreams();
        return;
    }

    default:
        if (!m_authOk.load(std::memory_order_acquire)) {
            AuthId ignored{};
            const LoginResult loginRes = parseLoginReply(pkt, ignored);
            if (loginRes == LoginResult::BadCredentials) {
                fail(QStringLiteral("the radio rejected the username or password"));
                return;
            }
            if (loginRes == LoginResult::Busy) {
                fail(QStringLiteral("the radio is currently in use by another client"));
                return;
            }
        }
        // THE diagnostic that matters most on first contact: a control payload
        // whose length we do not recognise means the radio answered with
        // something this client does not model, and silently ignoring it is
        // indistinguishable from the radio saying nothing at all.
        qCWarning(lcIcom) << "UNHANDLED control payload, length" << packet.size()
                          << "first bytes" << packet.left(24).toHex(' ');
        return;
    }
}

void IcomSession::requestStreamsIfReady()
{
    if (m_streamsRequested || !m_authOk.load(std::memory_order_acquire)
        || !m_haveRadioId.load(std::memory_order_acquire)) {
        qCDebug(lcIcom) << "stream request not yet possible: requested="
                        << m_streamsRequested << "authOk="
                        << m_authOk.load(std::memory_order_acquire)
                        << "haveRadioId=" << m_haveRadioId.load(std::memory_order_acquire);
        return;
    }
    qCInfo(lcIcom) << "requesting serial + audio streams; radio name =" << m_radioName
                   << "civ port =" << m_serial->localPort()
                   << "audio port =" << m_audio->localPort();
    m_streamsRequested = true;

    StreamRequest req;
    req.localSid  = m_control->localSessionId();
    req.remoteSid = m_control->remoteSessionId();
    req.innerSeq  = m_innerSeq++;
    req.authId    = m_authId;
    req.radioId   = m_radioId;
    req.radioName = m_radioName.toStdString();
    req.username  = m_params.username.toStdString();
    const auto hint = m_params.modelHint
        ? m_params.modelHint
        : m_advertisedCivAddress.load(std::memory_order_acquire);
    const IcomModel* mediaModel = modelForId(hint);
    const bool receiveOnly = mediaModel && !mediaModel->hasTransmit;
    if (receiveOnly) {
        m_params.enableTx = false;
    }
    const bool stereoRx = !receiveOnly && (m_params.rxChannels == 2
        || (m_params.rxChannels == 0
            && preferredRxChannelsForModelHint(hint) == 2));
    const AudioCodec rxCodec = stereoRx ? AudioCodec::Lpcm2ch16 : m_params.codec;
    m_rxCodec.store(rxCodec, std::memory_order_release);
    m_rx = RxAssembler(rxCodec);
    req.rxCodec   = rxCodec;
    req.txCodec   = m_params.codec;
    req.sampleRateHz = m_params.sampleRateHz;
    // The ports we ACTUALLY bound, not the defaults. This is why the media
    // sockets are bound before the handshake runs.
    req.civLocalPort   = m_serial->localPort();
    req.audioLocalPort = m_audio->localPort();

    const IcomStream::Counters controlStats = m_control->counters();
    int measuredRttMs = controlStats.rttMs;
    int measuredJitterMs = controlStats.jitterMs;
    const char* rttSource = "ping";
    if (measuredRttMs < 0) {
        if (m_handshakeRttMs >= 0) {
            measuredRttMs = m_handshakeRttMs;
            measuredJitterMs = m_handshakeJitterMs;
            rttSource = "handshake";
        } else {
            rttSource = "unknown";
        }
    }
    quint16 effectiveTxBufferMs = m_params.txBufferMs;
    if (m_params.adaptiveTxBuffer && m_params.txBufferMs == kDefaultTxBufferMs) {
        effectiveTxBufferMs = static_cast<quint16>(
            computeAdaptiveTxBufferMs(measuredRttMs, measuredJitterMs));
    }
    m_negotiatedTxBufferMs.store(static_cast<int>(effectiveTxBufferMs),
                                 std::memory_order_release);
    qCInfo(lcIcom) << "negotiated txBufferMs=" << effectiveTxBufferMs
                   << "(adaptive=" << m_params.adaptiveTxBuffer
                   << "configured=" << m_params.txBufferMs
                   << "rttMs=" << measuredRttMs
                   << "jitterMs=" << measuredJitterMs
                   << "source=" << rttSource << ")";
    req.txBufferMs = effectiveTxBufferMs;
    req.enableTx   = m_params.enableTx;

    m_control->sendTracked(buildStreamRequest(req));
}

void IcomSession::openMediaStreams()
{
    // The runtime rate check. IcomProtocol.h's static_assert only sees the
    // compile-time kAudioRateHz; any other sampleRateHz here would still produce
    // 1920-byte frames (60 ms at 16 kHz) and a transmitter that keys with zero
    // forward power. Clamped rather than refused. Supporting another rate requires
    // re-deriving the 1364/556 split.
    if (m_params.sampleRateHz != kAudioRateHz) {
        qCWarning(lcIcom) << "audio sample rate" << m_params.sampleRateHz
                          << "Hz cannot be honoured — the packet split is sized for"
                          << kAudioRateHz << "Hz; clamping. Changing the rate "
                             "requires re-deriving kAudioSplitLarge/Small.";
        m_params.sampleRateHz = kAudioRateHz;
    }

    if (m_control) {
        const IcomStream::Counters controlStats = m_control->counters();
        int fallbackRttMs = controlStats.rttMs;
        int fallbackJitterMs = controlStats.jitterMs;
        if (fallbackRttMs < 0 && m_handshakeRttMs >= 0) {
            fallbackRttMs = m_handshakeRttMs;
            fallbackJitterMs = m_handshakeJitterMs;
        }
        if (fallbackRttMs >= 0) {
            if (m_serial) {
                m_serial->setFallbackRtt(fallbackRttMs, fallbackJitterMs);
            }
            if (m_audio) {
                m_audio->setFallbackRtt(fallbackRttMs, fallbackJitterMs);
            }
        }
    }

    m_serial->beginHandshake();
    m_audio->beginHandshake();
}

// Token ticker and renewal watchdog in one timer. The radio stops media
// silently after the last accepted token (no disconnect packet; untokened idle
// keepalives keep the transport and isConnected() alive). Observed on an
// IC-7300MK2: ~90 s after an established token, ~45 s after a reconnect grant.
// So: renew once at 30 s, then every 60 s, retry within 3 s, fail at 80 s.
void IcomSession::onTokenRenew()
{
    onTokenRenewAt(monotonicNowMs());
}

void IcomSession::onTokenRenewAt(qint64 nowMonoMs)
{
    if (!m_control || !m_control->isReady()) {
        return;
    }

    if (!m_lastAuthOkMonoMs.has_value()) {
        m_lastAuthOkMonoMs = nowMonoMs;
    }

    const qint64 sinceAck = std::max<qint64>(0, nowMonoMs - *m_lastAuthOkMonoMs);

    // Nothing has been acknowledged for most of the contract. Report it while
    // it is still true — a session that dies here used to be discovered minutes
    // later as "the meters stopped".
    if (sinceAck > m_params.tokenDeadMs) {
        fail(QStringLiteral(
                 "the radio stopped renewing our session token (no acknowledgement "
                 "for %1 s). The link is up but the session has expired — this is "
                 "usually a lossy or power-saving WiFi path to the radio.")
                 .arg(sinceAck / 1000));
        return;
    }

    // A renewal is outstanding: resend it rather than waiting for the next
    // interval, because the next interval may be past the expiry.
    if (m_renewUnacked) {
        if (m_renewRetries < kTokenRenewMaxRetries) {
            ++m_renewRetries;
            qCWarning(lcIcom) << "token renewal unacknowledged after"
                              << m_params.tokenAckGraceMs << "ms — resend" << m_renewRetries
                              << "of" << kTokenRenewMaxRetries;
            sendRenewal(QStringLiteral("acknowledgement retry %1")
                            .arg(m_renewRetries));
            return;
        }
        // Release the latch: retries for THIS renewal are exhausted, but the token
        // lives until tokenDeadMs, so fall through and let the cadence start a fresh
        // renewal with a fresh budget — effectively continuous retry until the deadline.
        m_renewUnacked = false;
        m_renewRetries = 0;
    }

    // A reconnect grant can have a shorter first window than an established
    // lease. Cover it once, then return to the wfview/kappanhang 60 s cadence.
    const int cadenceMs = m_initialMaintenancePending
        ? std::min(m_params.tokenRenewalMs, m_params.initialMaintenanceMs)
        : m_params.tokenRenewalMs;
    if (sinceAck < cadenceMs) {
        return;
    }
    m_renewRetries = 0;
    sendRenewal(QStringLiteral("scheduled"));
}

void IcomSession::onSleepWatchTick()
{
    onSleepWatchTickAt(monotonicNowMs(), QDateTime::currentMSecsSinceEpoch());
}

void IcomSession::onSleepWatchTickAt(qint64 nowMonoMs, qint64 nowWallMs)
{
    if (m_failing || !m_control || !m_control->isReady()) {
        m_lastWatchMonoMs = nowMonoMs;
        m_lastWatchWallMs = nowWallMs;
        return;
    }

    if (m_lastWatchWallMs >= 0 && m_lastWatchMonoMs >= 0) {
        const qint64 wallDelta = nowWallMs - m_lastWatchWallMs;
        const qint64 monoDelta = nowMonoMs - m_lastWatchMonoMs;
        const qint64 sleepJump = wallDelta - monoDelta;
        const bool wallAheadJump = sleepJump > kSleepJumpThresholdMs;
        const bool bothJumped = monoDelta > (kSleepJumpThresholdMs + kSleepWatchIntervalMs)
            && wallDelta > kSleepJumpThresholdMs;

        if (wallAheadJump || bothJumped) {
            qCWarning(lcIcom) << "sleep/wake clock jump detected: wallDeltaMs=" << wallDelta
                              << "monoDeltaMs=" << monoDelta << "— probing link";
            if (m_wakeProbeDeadlineMs < 0) {
                m_wakeProbeBaselineRxMs = m_control->lastAcceptedRxAtMs();
                m_wakeProbeDeadlineMs = nowMonoMs + kWakeProbeTimeoutMs;
            }
            m_control->sendPingNow();
            if (m_serial && m_serial->isReady()) {
                m_serial->sendPingNow();
            }
            if (m_audio && m_audio->isReady()) {
                m_audio->sendPingNow();
            }
        }
    }

    m_lastWatchMonoMs = nowMonoMs;
    m_lastWatchWallMs = nowWallMs;

    if (m_wakeProbeDeadlineMs >= 0) {
        if (m_control->lastAcceptedRxAtMs() > m_wakeProbeBaselineRxMs) {
            qCInfo(lcIcom) << "radio responded to post-wake ping probe — link alive";
            m_wakeProbeDeadlineMs = -1;
            m_wakeProbeBaselineRxMs = -1;
            if (m_authOk.load(std::memory_order_acquire) && !m_renewUnacked) {
                sendRenewal(QStringLiteral("post-wake lease check"));
            }
        } else if (nowMonoMs >= m_wakeProbeDeadlineMs) {
            m_wakeProbeDeadlineMs = -1;
            m_wakeProbeBaselineRxMs = -1;
            fail(QStringLiteral("the radio did not respond after system sleep/wake"));
            return;
        }
    }

    updateLinkHealth();
}

void IcomSession::confirmCivReady()
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, &IcomSession::confirmCivReady, Qt::QueuedConnection);
        return;
    }
    if (!m_civDataSeen.exchange(true, std::memory_order_acq_rel)) {
        if (m_civOpenRetry) {
            m_civOpenRetry->stop();
        }
        qCInfo(lcIcom) << "CI-V stream confirmed live — open-retry stopped";
    }
}

void IcomSession::onSerialReady()
{
    qCInfo(lcIcom) << "serial stream ready — opening the CI-V pipe";
    // Opening the CI-V pipe is a separate step from the stream handshake. A
    // serial stream that handshakes and never opens carries keepalives forever
    // and no commands.
    m_serial->sendTracked(buildSerialOpen(m_serial->localSessionId(),
                                          m_serial->remoteSessionId(), m_serialSendSeq++, true));

    // One open is not enough: an IC-9700 can accept the CI-V open, report ready,
    // and stream nothing (then the model never resolves and scope/TX stay off).
    // Re-send the open on a timer until non-scope CI-V data flows.
    m_civDataSeen.store(false, std::memory_order_release);
    m_civOpenAttempts = 0;
    if (!m_civOpenRetry) {
        m_civOpenRetry = new QTimer(this);
        connect(m_civOpenRetry, &QTimer::timeout, this, [this]() {
            if (m_civDataSeen.load(std::memory_order_acquire) || !m_serial) {
                m_civOpenRetry->stop();
                return;
            }
            // Bounded. The reference retries indefinitely, but it is a headless
            // bridge; here an unbounded 10 Hz stream of opens at a radio that is
            // never going to answer is just noise that hides the real fault. Say
            // so once and stop — a silent forever-retry is how "it just does not
            // work" becomes unreportable.
            if (++m_civOpenAttempts > kCivOpenMaxAttempts) {
                m_civOpenRetry->stop();
                qCWarning(lcIcom)
                    << "CI-V stream never confirmed after" << kCivOpenMaxAttempts
                    << "open attempts — the radio accepted the open and sent no command reply."
                    << "Check CI-V is enabled for the network port on the radio.";
                return;
            }
            m_serial->sendTracked(buildSerialOpen(m_serial->localSessionId(),
                                                  m_serial->remoteSessionId(),
                                                  m_serialSendSeq++, true));
        });
    }
    m_civOpenRetry->start(kCivOpenRetryMs);

    if (!m_civTimeout) {
        m_civTimeout = new QTimer(this);
        connect(m_civTimeout, &QTimer::timeout, this, &IcomSession::onCivFrameTimeout);
        m_civTimeout->start(kCivFrameTimeoutMs);
    }

    if (!m_connected.load(std::memory_order_acquire)) {
        m_connected.store(true, std::memory_order_release);
        updateLinkHealth();
        const QString name = deviceName();
        emit connected(name.isEmpty() ? m_radioName : name);
    }
}

void IcomSession::onSerialPayload(const QByteArray& packet)
{
    const auto payload = serialPayload(asSpan(packet));
    if (payload.empty()) {
        return;   // a keepalive idle, or the serial open/close echo
    }

    for (const auto& raw : m_civ.feed(payload)) {
        auto frame = parseFrame(raw);
        if (!frame) {
            continue;
        }
        // Drop our OWN commands: the radio echoes every frame on the CI-V bus, and an
        // echo is never radio state. `from` ALONE is the test — `to` isn't reliable
        // because setCivAddress() can move our target mid-session, and a 0x19 0x00
        // query to broadcast 0x00 echoes as to=0x00, from=0xE0 (the echo arrives before
        // the real reply). A radio's transceive to 0x00 still passes: its `from` is the
        // radio's address.
        if (frame->from == kControllerAddress) {
            continue;
        }
        // Scope sweeps (0x27) can stream on a stale lease while commands are ignored,
        // and bare FB/FA carries no command identity; confirm CI-V open only on a
        // real non-scope command reply (or via confirmCivReady() from IcomCivBackend).
        if (!m_civDataSeen.load(std::memory_order_acquire)
            && frame->cmd != cmd::kScope
            && !frame->isOk()
            && !frame->isNg()) {
            confirmCivReady();
        }
        emit civFrameReady(*frame);
    }
}

void IcomSession::onCivFrameTimeout()
{
    if (m_civ.framePending()) {
        m_civ.timeout();
    }
}

void IcomSession::onAudioReady()
{
    qCInfo(lcIcom) << "audio stream ready";
    m_audioReady.store(true, std::memory_order_release);
    updateLinkHealth();
    if (!m_txTimer && m_params.enableTx) {
        m_txTimer = new QTimer(this);
        m_txTimer->setTimerType(Qt::PreciseTimer);
        connect(m_txTimer, &QTimer::timeout, this, &IcomSession::onTxPump);
        m_txTimer->start(kTxPumpMs);
    }
}

void IcomSession::onAudioPayload(const QByteArray& packet)
{
    const auto payload = audioPayload(asSpan(packet));
    if (payload.empty()) {
        return;
    }
    const auto bytes = asSpan(packet);
    const auto mediaSequence = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[0x12]) << 8) | bytes[0x13]);
    const int channels = std::max(1, rxChannels());
    for (const auto& silence : m_rx.concealBefore(payload, mediaSequence)) {
        {
            QMutexLocker lock(&m_stateMutex);
            m_rxConcealedFrames += silence.size() / static_cast<std::size_t>(channels);
            ++m_rxConcealmentBlocks;
        }
        emit audioReady(silence);
    }
    auto samples = m_rx.accept(payload);
    if (!samples.empty()) {
        {
            QMutexLocker lock(&m_stateMutex);
            ++m_rxReceivedPackets;
            m_rxReceivedFrames += samples.size() / static_cast<std::size_t>(channels);
        }
        emit audioReady(samples);
    }
}

void IcomSession::onTxPump()
{
    std::vector<TxPacketizer::Chunk> toSend;
    TxCoordinator::Context activeContext;
    {
        QMutexLocker txLock(&m_txMutex);
        if (!m_txContext.permitsDispatch(TxCoordinator::monotonicMs())) {
            m_tx.flush();
            m_txContext = {};
            m_txPumpClock.invalidate();
            m_txFramesSent = 0;
        }
        if (!m_audio || !m_audio->isReady()) {
            return;
        }
        if (m_tx.pendingBytes() < kAudioFrameBytes) {
            // Idle. Forget the reference clock so the gap between transmissions
            // is not counted as frames owed to the next one.
            m_txPumpClock.invalidate();
            m_txFramesSent = 0;
            return;
        }

        if (m_txLowLatency.load(std::memory_order_acquire)
            && m_tx.pendingBytes() >= TxPacketizer::kLiveVoiceMaxPendingBytes) {
            (void)m_tx.trimOldestFramesTo(TxPacketizer::kLiveVoiceTrimTargetBytes);
        }

        // Frames due since this stream started flowing: one on the first tick,
        // then one per kTxPumpMs of wall clock. AudioEngine and AetherModem may
        // submit larger blocks to build a jitter cushion; that queue depth changes
        // nothing here while ticks arrive on time, and only lateness is paid back.
        qint64 due = 1;
        qint64 shouldHaveSent = 1;
        if (!m_txPumpClock.isValid()) {
            m_txPumpClock.start();
            m_txFramesSent = 0;
        } else {
            shouldHaveSent = 1 + m_txPumpClock.elapsed() / kTxPumpMs;
            due = std::clamp<qint64>(shouldHaveSent - m_txFramesSent, 1,
                                     kTxPumpMaxFramesPerTick);
        }

        activeContext = m_txContext;
        qint64 sent = 0;
        for (; sent < due; ++sent) {
            auto chunks = m_tx.takeFrame();
            if (chunks.empty()) {
                break;
            }
            for (auto& c : chunks) {
                toSend.push_back(std::move(c));
            }
        }
        m_txFramesSent += sent;
        if (sent < due) {
            // The queue ran short of what the clock says is owed: the producer,
            // not this pump, is behind. Forgive the difference rather than burst
            // it later when the producer catches up.
            m_txFramesSent = shouldHaveSent;
        }
    }

    if (!m_audio || !m_audio->isReady()) {
        return;
    }
    for (const auto& c : toSend) {
        m_audio->sendTrackedTxAudio(buildAudio(m_audio->localSessionId(),
                                               m_audio->remoteSessionId(), 0, m_audioSendSeq++,
                                               c.bytes), activeContext);
    }
}

int IcomSession::txAudioDrainMs() const
{
    if (!m_params.enableTx) {
        return 0;
    }
    // Every codec's frame is 20 ms of audio, so pending bytes convert through
    // the frame size regardless of sample width. The last partial or whole
    // frame leaves on the next tick; then the radio plays out its own buffer.
    QMutexLocker txLock(&m_txMutex);
    const std::size_t pendingFrames =
        (m_tx.pendingBytes() + kAudioFrameBytes - 1) / kAudioFrameBytes;
    return static_cast<int>(pendingFrames) * kTxPumpMs + kTxPumpMs
        + negotiatedTxBufferMs();
}

void IcomSession::setTxLowLatencyMode(bool enabled)
{
    QMutexLocker txLock(&m_txMutex);
    m_txLowLatency.store(enabled, std::memory_order_release);
    applyTxLowLatencyConfigLocked();
}

bool IcomSession::ownsCivStream() const noexcept
{
    QMutexLocker lock(&m_stateMutex);
    return m_connected.load(std::memory_order_acquire)
        && m_authOk.load(std::memory_order_acquire)
        && m_haveRadioId.load(std::memory_order_acquire)
        && m_streamGranted.load(std::memory_order_acquire)
        && m_control && m_control->isReady() && m_serial && m_serial->isReady();
}

void IcomSession::sendCiv(std::span<const std::uint8_t> frame,
                          const std::optional<TxCoordinator::Command>& command,
                          std::function<bool()> replayAllowed)
{
    if (QThread::currentThread() != thread()) {
        std::vector<std::uint8_t> copy(frame.begin(), frame.end());
        QMetaObject::invokeMethod(
            this,
            [this, bytes = std::move(copy), command, replay = std::move(replayAllowed)]() mutable {
                sendCiv(bytes, command, std::move(replay));
            },
            Qt::QueuedConnection);
        return;
    }
    if (!m_serial || !m_serial->isReady()) {
        return;
    }
    if (command) {
        if (!command->permitsDispatch(TxCoordinator::monotonicMs())) {
            return;
        }
        m_serial->sendTrackedTxCommand(buildSerialData(m_serial->localSessionId(),
            m_serial->remoteSessionId(), 0, m_serialSendSeq++, frame), *command);
        return;
    }
    m_serial->sendTracked(buildSerialData(m_serial->localSessionId(),
                                          m_serial->remoteSessionId(), 0, m_serialSendSeq++,
                                          frame), std::move(replayAllowed));
}

bool IcomSession::reopenCivPipe()
{
    if (QThread::currentThread() != thread()) {
        const bool eligible = ownsCivStream();
        if (eligible) {
            QMetaObject::invokeMethod(this, [this] { (void)reopenCivPipe(); },
                                      Qt::QueuedConnection);
        }
        return eligible;
    }
    if (!m_serial || !m_serial->isReady()) {
        return false;
    }
    m_serial->sendTracked(buildSerialRestart(m_serial->localSessionId(),
                                             m_serial->remoteSessionId(),
                                             m_serialSendSeq++));
    return true;
}

void IcomSession::sendAudio(std::span<const float> mono, const TxCoordinator::Context& context)
{
    if (!m_params.enableTx || !context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    QMutexLocker txLock(&m_txMutex);
    if (!m_txContext.sameContext(context)) {
        m_tx.flush();
        m_txContext = context;
        m_txPumpClock.invalidate();
        m_txFramesSent = 0;
    }
    m_tx.submit(mono);
}

std::size_t IcomSession::padTxAudioToFrame(const TxCoordinator::Context& context)
{
    if (!m_params.enableTx) {
        return 0;
    }
    QMutexLocker txLock(&m_txMutex);
    return context.sameContext(m_txContext)
        && context.permitsDispatch(TxCoordinator::monotonicMs()) ? m_tx.padToFrame() : 0;
}

void IcomSession::flushTxAudio()
{
    QMutexLocker txLock(&m_txMutex);
    m_tx.flush();
    m_txContext = {};
    m_txPumpClock.invalidate();
    m_txFramesSent = 0;
}

IcomSession::Stats IcomSession::stats() const
{
    Stats s;
    QMutexLocker lock(&m_stateMutex);
    if (m_control) {
        s.control = m_control->counters();
    }
    if (m_serial) {
        s.serial = m_serial->counters();
    }
    if (m_audio) {
        s.audio = m_audio->counters();
    }
    return s;
}

QVariantMap IcomSession::leaseDiagnostics() const
{
    QVariantMap out;
    QMutexLocker lock(&m_stateMutex);
    const qint64 ageMs = m_lastAuthOkMonoMs.has_value() && m_leaseClock.isValid()
        ? std::max<qint64>(0, m_leaseClock.elapsed() - *m_lastAuthOkMonoMs) : -1;
    out.insert(QStringLiteral("authenticated"), m_authOk.load(std::memory_order_acquire));
    out.insert(QStringLiteral("connected"), m_connected.load(std::memory_order_acquire));
    out.insert(QStringLiteral("linkHealthy"), m_linkHealthy.load(std::memory_order_acquire));
    out.insert(QStringLiteral("civConfirmed"), m_civDataSeen.load(std::memory_order_acquire));
    out.insert(QStringLiteral("streamsRequested"), m_streamsRequested);
    out.insert(QStringLiteral("streamGranted"), m_streamGranted.load(std::memory_order_acquire));
    out.insert(QStringLiteral("nextInnerSequence"), m_innerSeq);
    out.insert(QStringLiteral("tokenRequestId"),
               QStringLiteral("0x%1").arg(m_tokenRequestId, 4, 16, QLatin1Char('0')));
    out.insert(QStringLiteral("lastRenewalSequence"), m_lastRenewalSeq);
    out.insert(QStringLiteral("lastRenewalResult"), m_lastRenewalResult);
    out.insert(QStringLiteral("lastRenewalResponse"),
               QStringLiteral("0x%1").arg(m_lastRenewalResponse, 8, 16, QLatin1Char('0')));
    out.insert(QStringLiteral("lastAcceptedAgeMs"), ageMs);
    out.insert(QStringLiteral("pendingRenewals"), m_pendingRenewals.size());
    out.insert(QStringLiteral("renewalRetries"), m_renewRetries);
    out.insert(QStringLiteral("acceptedRenewals"),
               QVariant::fromValue<qulonglong>(m_renewAcceptedCount));
    out.insert(QStringLiteral("reissuedTokens"),
               QVariant::fromValue<qulonglong>(m_tokenReissuedCount));
    out.insert(QStringLiteral("rejectedRenewals"),
               QVariant::fromValue<qulonglong>(m_renewRejectedCount));
    out.insert(QStringLiteral("ignoredAuthReplies"),
               QVariant::fromValue<qulonglong>(m_ignoredAuthReplies));
    out.insert(QStringLiteral("ignoredControlPackets"),
               QVariant::fromValue<qulonglong>(m_ignoredControlPackets));
    out.insert(QStringLiteral("renewalCadenceMs"), m_params.tokenRenewalMs);
    out.insert(QStringLiteral("initialMaintenanceMs"), m_params.initialMaintenanceMs);
    out.insert(QStringLiteral("initialMaintenancePending"), m_initialMaintenancePending);
    out.insert(QStringLiteral("ackGraceMs"), m_params.tokenAckGraceMs);
    out.insert(QStringLiteral("deadSessionMs"), m_params.tokenDeadMs);
    return out;
}

QVariantMap IcomSession::transportDiagnostics() const
{
    const Stats snapshot = stats();
    const auto streamMap = [](const IcomStream::Counters& counters) {
        QVariantMap out;
        out.insert(QStringLiteral("rxBytes"),
                   QVariant::fromValue<qulonglong>(counters.rxBytes));
        out.insert(QStringLiteral("txBytes"),
                   QVariant::fromValue<qulonglong>(counters.txBytes));
        out.insert(QStringLiteral("rxPackets"),
                   QVariant::fromValue<qulonglong>(counters.rxPackets));
        out.insert(QStringLiteral("txPackets"),
                   QVariant::fromValue<qulonglong>(counters.txPackets));
        out.insert(QStringLiteral("rxLost"),
                   QVariant::fromValue<qulonglong>(counters.rxLost));
        out.insert(QStringLiteral("retransmitsAsked"),
                   QVariant::fromValue<qulonglong>(counters.retransmitsAsked));
        out.insert(QStringLiteral("retransmitsServed"),
                   QVariant::fromValue<qulonglong>(counters.retransmitsServed));
        out.insert(QStringLiteral("rttMs"), counters.rttMs);
        out.insert(QStringLiteral("jitterMs"), counters.jitterMs);
        out.insert(QStringLiteral("lastRxAgeMs"), counters.lastRxAgeMs);
        out.insert(QStringLiteral("lastTxAgeMs"), counters.lastTxAgeMs);
        out.insert(QStringLiteral("lastPayloadAgeMs"), counters.lastPayloadAgeMs);
        out.insert(QStringLiteral("lastPingReplyAgeMs"), counters.lastPingReplyAgeMs);
        out.insert(QStringLiteral("socketErrors"),
                   QVariant::fromValue<qulonglong>(counters.socketErrors));
        out.insert(QStringLiteral("lastSocketError"), counters.lastSocketError);
        return out;
    };
    quint64 rxPackets = 0;
    quint64 rxFrames = 0;
    quint64 rxConcealedFrames = 0;
    quint64 rxConcealmentBlocks = 0;
    {
        QMutexLocker lock(&m_stateMutex);
        rxPackets = m_rxReceivedPackets;
        rxFrames = m_rxReceivedFrames;
        rxConcealedFrames = m_rxConcealedFrames;
        rxConcealmentBlocks = m_rxConcealmentBlocks;
    }
    QVariantMap out;
    out.insert(QStringLiteral("linkHealthy"), m_linkHealthy.load(std::memory_order_acquire));
    out.insert(QStringLiteral("audioReady"), m_audioReady.load(std::memory_order_acquire));
    out.insert(QStringLiteral("control"), streamMap(snapshot.control));
    out.insert(QStringLiteral("serial"), streamMap(snapshot.serial));
    out.insert(QStringLiteral("audio"), streamMap(snapshot.audio));
    out.insert(QStringLiteral("media"), QVariantMap{
        {QStringLiteral("rxChannels"), rxChannels()},
        {QStringLiteral("sampleRateHz"), m_params.sampleRateHz},
        {QStringLiteral("txBufferMs"), negotiatedTxBufferMs()},
        {QStringLiteral("txLowLatencyMode"), txLowLatencyMode()},
        {QStringLiteral("receivedPackets"), QVariant::fromValue<qulonglong>(rxPackets)},
        {QStringLiteral("receivedFrames"), QVariant::fromValue<qulonglong>(rxFrames)},
        {QStringLiteral("concealedFrames"), QVariant::fromValue<qulonglong>(rxConcealedFrames)},
        {QStringLiteral("concealmentBlocks"), QVariant::fromValue<qulonglong>(rxConcealmentBlocks)}});
    return out;
}

}  // namespace AetherSDR::icom
