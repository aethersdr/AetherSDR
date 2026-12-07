#include "core/backends/icom/IcomSession.h"
#include "core/backends/icom/IcomModels.h"

#include <QDateTime>

#include <QLoggingCategory>
#include <QPointer>
#include <QRandomGenerator>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace AetherSDR::icom {

Q_LOGGING_CATEGORY(lcIcom, "aether.icom.session")

namespace {

constexpr int kTxPumpMs = 20;
constexpr qint64 kTxPumpMaxFramesPerTick = 3;

constexpr int kCivFrameTimeoutMs = 100;
constexpr int kCivOpenRetryMs = 100;
constexpr int kCivOpenMaxAttempts = 50;

std::span<const std::uint8_t> asSpan(const QByteArray& b)
{
    return {reinterpret_cast<const std::uint8_t*>(b.constData()),
            static_cast<std::size_t>(b.size())};
}

}

IcomSession::IcomSession(QObject* parent) : QObject(parent) {}

IcomSession::~IcomSession() { stop(); }

bool IcomSession::start(const Params& params)
{
    stop();
    m_params = params;
    m_tokenRequestId = params.tokenRequestId != 0
        ? params.tokenRequestId
        : static_cast<quint16>(QRandomGenerator::global()->bounded(1, 0x10000));
    m_lastAuthOkMs = 0;
    m_lastRenewalSeq = 0;
    m_lastRenewalResult = QStringLiteral("not sent");
    m_lastRenewalResponse = 0;
    m_renewAcceptedCount = 0;
    m_tokenReissuedCount = 0;
    m_renewRejectedCount = 0;
    m_ignoredAuthReplies = 0;
    m_ignoredControlPackets = 0;
    m_tx = TxPacketizer(params.codec);
    m_rxCodec = params.codec;
    m_rx = RxAssembler(m_rxCodec);
    m_rxReceivedPackets = 0;
    m_rxReceivedFrames = 0;
    m_rxConcealedFrames = 0;
    m_rxConcealmentBlocks = 0;

    if (!codecSupported(params.codec)) {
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

    m_serial = new IcomStream(this);
    m_audio  = new IcomStream(this);
    IcomStream::Config serialCfg{params.host, params.serialPort, 0, IcomStream::Role::Serial};
    IcomStream::Config audioCfg{params.host, params.audioPort, 0, IcomStream::Role::Audio};
    if (!m_serial->bindOnly(serialCfg) || !m_audio->bindOnly(audioCfg)) {
        fail(QStringLiteral("cannot bind local UDP sockets for the CI-V and audio streams"));
        return false;
    }

    connect(m_serial, &IcomStream::ready, this, &IcomSession::onSerialReady);
    connect(m_serial, &IcomStream::payloadReady, this, &IcomSession::onSerialPayload);
    connect(m_serial, &IcomStream::failed, this, &IcomSession::fail);
    connect(m_audio, &IcomStream::ready, this, &IcomSession::onAudioReady);
    connect(m_audio, &IcomStream::payloadReady, this, &IcomSession::onAudioPayload);
    connect(m_audio, &IcomStream::failed, this, &IcomSession::fail);
    connect(m_audio, &IcomStream::packetsLost, this, [this](int packets) {
        emit audioLost(packets);
        if (packets <= 0)
            return;
        auto fill = m_rx.concealLoss(packets, m_params.sampleRateHz);
        if (!fill.empty()) {
            m_rxConcealedFrames += fill.size() / rxChannels();
            ++m_rxConcealmentBlocks;
            emit audioReady(fill);
        }
    });

    m_control = new IcomStream(this);
    connect(m_control, &IcomStream::ready, this, &IcomSession::onControlReady);
    connect(m_control, &IcomStream::payloadReady, this, &IcomSession::onControlPayload);
    connect(m_control, &IcomStream::failed, this, &IcomSession::fail);

    IcomStream::Config controlCfg{params.host, params.controlPort, 0, IcomStream::Role::Control};
    return m_control->start(controlCfg);
}

void IcomSession::stop()
{
    for (QTimer** t : {&m_tokenTimer, &m_txTimer, &m_civTimeout, &m_civOpenRetry}) {
        if (*t) {
            (*t)->stop();
            (*t)->deleteLater();
            *t = nullptr;
        }
    }
    if (m_control && m_control->isReady()) {
        const auto bye = buildAuth(m_control->localSessionId(),
                                   m_control->remoteSessionId(), m_innerSeq++, m_authId,
                                   AuthKind::Deauth);
        m_control->sendTracked(bye);
        m_control->sendTracked(bye);
        m_control->flush();
    }

    for (IcomStream** s : {&m_control, &m_serial, &m_audio}) {
        if (*s) {
            (*s)->stop();
            (*s)->deleteLater();
            *s = nullptr;
        }
    }
    m_authOk = false;
    m_renewUnacked = false;
    m_initialMaintenancePending = false;
    m_renewRetries = 0;
    m_pendingRenewals.clear();
    m_haveRadioId = false;
    m_advertisedCivAddress = 0;
    m_streamsRequested = false;
    m_streamGranted = false;
    m_connected = false;
    m_innerSeq = 0;
    m_serialSendSeq = 0;
    m_audioSendSeq = 1;
    m_civ.reset();
    m_tx.flush();
}

void IcomSession::fail(const QString& reason)
{
    if (m_failing)
        return;
    if (!m_connected && reason.isEmpty())
        return;
    m_failing = true;
    qCWarning(lcIcom) << "session failed:" << reason;
    m_connected = false;
    const QPointer<IcomSession> alive(this);
    emit disconnected(reason);
    if (!alive) {
        return;
    }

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
    m_pendingRenewals.insert(seq);
    m_lastRenewalSeq = seq;
    m_lastRenewalResult = QStringLiteral("pending");
    m_lastRenewalResponse = 0;
    m_renewUnacked = true;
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
    m_control->sendTracked(buildLogin(m_control->localSessionId(), m_control->remoteSessionId(),
                                      m_innerSeq++, m_tokenRequestId,
                                      m_params.username.toStdString(),
                                      m_params.password.toStdString()));
}

void IcomSession::onControlPayload(const QByteArray& packet)
{
    if (m_failing) {
        return;
    }
    const auto pkt = asSpan(packet);

    switch (packet.size()) {
    case static_cast<qsizetype>(kLenLoginReply): {
        qCInfo(lcIcom) << "got login reply";
        AuthId id{};
        switch (parseLoginReply(pkt, id)) {
        case LoginResult::BadCredentials:
            fail(QStringLiteral("the radio rejected the username or password"));
            return;
        case LoginResult::NotALoginReply:
            return;
        case LoginResult::Ok:
            break;
        }
        m_authId = id;
        qCInfo(lcIcom) << "login accepted — sending first auth + token request";
        m_control->sendTracked(buildAuth(m_control->localSessionId(),
                                         m_control->remoteSessionId(), m_innerSeq++, m_authId,
                                         AuthKind::First));
        sendRenewal(QStringLiteral("initial token request"));
        return;
    }

    case static_cast<qsizetype>(kLenToken): {
        const AuthReply reply = parseAuthReply(pkt);
        if (reply.result == AuthReplyResult::NotRenewal) {
            return;
        }
        const bool initialToken = !m_authOk && !m_streamsRequested && !m_streamGranted;
        const bool mayRotateInitialToken = initialToken
            && reply.result == AuthReplyResult::Nonzero;
        if (!isCurrentControlPacket(pkt)
            || (reply.authId != m_authId && !mayRotateInitialToken)
            || !m_pendingRenewals.remove(reply.innerSeq)) {
            ++m_ignoredAuthReplies;
            qCWarning(lcIcom).noquote()
                << "ignoring stale or duplicate RS-BA1 token reply: seq"
                << reply.innerSeq << "response"
                << QStringLiteral("0x%1").arg(reply.response, 8, 16, QLatin1Char('0'))
                << "pending" << m_pendingRenewals.size();
            return;
        }
        m_lastRenewalSeq = reply.innerSeq;
        m_lastRenewalResponse = reply.response;
        if (reply.result == AuthReplyResult::Nonzero && !initialToken) {
            ++m_renewRejectedCount;
            m_lastRenewalResult = QStringLiteral("rejected");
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
            m_authId = reply.authId;
            ++m_tokenReissuedCount;
            m_lastRenewalResult = QStringLiteral("reissued");
            qCWarning(lcIcom) << "RS-BA1 token reissued during reconnect: seq"
                              << reply.innerSeq;
        } else {
            ++m_renewAcceptedCount;
            m_lastRenewalResult = QStringLiteral("accepted");
            qCInfo(lcIcom) << "RS-BA1 token renewal accepted: seq" << reply.innerSeq;
        }
        m_pendingRenewals.clear();
        m_authOk = true;
        m_lastAuthOkMs = QDateTime::currentMSecsSinceEpoch();
        m_renewUnacked = false;
        m_renewRetries = 0;
        m_initialMaintenancePending = initialToken;
        if (!m_tokenTimer) {
            m_tokenTimer = new QTimer(this);
            connect(m_tokenTimer, &QTimer::timeout, this, &IcomSession::onTokenRenew);
            m_tokenTimer->start(m_params.tokenAckGraceMs);
        }
        requestStreamsIfReady();
        return;
    }

    case static_cast<qsizetype>(kLenCapabilities):
        qCInfo(lcIcom) << "got capabilities packet";
        if (parseCapabilities(pkt, m_radioId)) {
            m_haveRadioId = true;
            m_advertisedCivAddress = parseCapabilitiesCivAddress(pkt);
            m_radioName = QString::fromStdString(parseCapabilitiesName(pkt));
            requestStreamsIfReady();
        }
        return;

    case static_cast<qsizetype>(kLenStatus):
        switch (parseStatus(pkt)) {
        case StatusKind::AuthFailed:
            if (!isCurrentControlPacket(pkt)) {
                ++m_ignoredControlPackets;
                qCWarning(lcIcom) << "ignoring auth-failure status for a stale control session";
                return;
            }
            if (m_streamGranted && m_authOk) {
                ++m_ignoredControlPackets;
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
        if (m_connected) {
            const ConnectionUsage usage = parseConnectionUsage(pkt);
            if (usage.kind == ConnectionUsageKind::Available
                && isCurrentControlPacket(pkt) && usage.authId == m_authId
                && m_haveRadioId && usage.radioId == m_radioId) {
                fail(QStringLiteral("the radio released the serial and audio streams; "
                                    "reconnecting the Icom session"));
            }
            return;
        }
        const StreamGrant grant = parseStreamGrant(pkt);
        qCInfo(lcIcom) << "got stream-request reply, granted =" << grant.granted
                       << "byte0x60 =" << static_cast<quint8>(packet.at(0x60));
        if (!grant.granted)
            return;
        if (!m_streamsRequested || !m_authOk
            || grant.localSid != m_control->localSessionId()
            || grant.remoteSid != m_control->remoteSessionId()) {
            ++m_ignoredControlPackets;
            qCWarning(lcIcom) << "ignoring stale RS-BA1 stream grant: requested="
                              << m_streamsRequested << "authenticated=" << m_authOk
                              << "headerMatches=" << isCurrentControlPacket(pkt);
            return;
        }
        m_deviceName = QString::fromStdString(grant.deviceName);
        m_authId = grant.authId;
        m_streamGranted = true;
        openMediaStreams();
        return;
    }

    default:
        qCWarning(lcIcom) << "UNHANDLED control payload, length" << packet.size()
                          << "first bytes" << packet.left(24).toHex(' ');
        return;
    }
}

void IcomSession::requestStreamsIfReady()
{
    if (m_streamsRequested || !m_authOk || !m_haveRadioId) {
        qCDebug(lcIcom) << "stream request not yet possible: requested="
                        << m_streamsRequested << "authOk=" << m_authOk
                        << "haveRadioId=" << m_haveRadioId;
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
    const auto hint = m_params.modelHint ? m_params.modelHint : m_advertisedCivAddress;
    const IcomModel* mediaModel = modelForId(hint);
    const bool receiveOnly = mediaModel && !mediaModel->hasTransmit;
    if (receiveOnly) {
        m_params.enableTx = false;
    }
    const bool stereoRx = !receiveOnly && (m_params.rxChannels == 2
        || (m_params.rxChannels == 0
            && preferredRxChannelsForModelHint(hint) == 2));
    m_rxCodec = stereoRx ? AudioCodec::Lpcm2ch16 : m_params.codec;
    m_rx = RxAssembler(m_rxCodec);
    req.rxCodec   = m_rxCodec;
    req.txCodec   = m_params.codec;
    req.sampleRateHz = m_params.sampleRateHz;
    req.civLocalPort   = m_serial->localPort();
    req.audioLocalPort = m_audio->localPort();
    req.txBufferMs = m_params.txBufferMs;
    req.enableTx   = m_params.enableTx;

    m_control->sendTracked(buildStreamRequest(req));
}

void IcomSession::openMediaStreams()
{
    if (m_params.sampleRateHz != kAudioRateHz) {
        qCWarning(lcIcom) << "audio sample rate" << m_params.sampleRateHz
                          << "Hz cannot be honoured — the packet split is sized for"
                          << kAudioRateHz << "Hz; clamping. Changing the rate "
                             "requires re-deriving kAudioSplitLarge/Small.";
        m_params.sampleRateHz = kAudioRateHz;
    }

    m_serial->beginHandshake();
    m_audio->beginHandshake();
}

void IcomSession::onTokenRenew()
{
    if (!m_control || !m_control->isReady())
        return;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_lastAuthOkMs <= 0)
        m_lastAuthOkMs = now;

    const qint64 sinceAck = now - m_lastAuthOkMs;

    if (sinceAck > m_params.tokenDeadMs) {
        fail(QStringLiteral(
                 "the radio stopped renewing our session token (no acknowledgement "
                 "for %1 s). The link is up but the session has expired — this is "
                 "usually a lossy or power-saving WiFi path to the radio.")
                 .arg(sinceAck / 1000));
        return;
    }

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
        m_renewUnacked = false;
        m_renewRetries = 0;
    }

    const int cadenceMs = m_initialMaintenancePending
        ? std::min(m_params.tokenRenewalMs, m_params.initialMaintenanceMs)
        : m_params.tokenRenewalMs;
    if (sinceAck < cadenceMs)
        return;
    m_renewRetries = 0;
    sendRenewal(QStringLiteral("scheduled"));
}

void IcomSession::onSerialReady()
{
    qCInfo(lcIcom) << "serial stream ready — opening the CI-V pipe";
    m_serial->sendTracked(buildSerialOpen(m_serial->localSessionId(),
                                          m_serial->remoteSessionId(), m_serialSendSeq++, true));

    m_civDataSeen = false;
    m_civOpenAttempts = 0;
    if (!m_civOpenRetry) {
        m_civOpenRetry = new QTimer(this);
        connect(m_civOpenRetry, &QTimer::timeout, this, [this]() {
            if (m_civDataSeen || !m_serial) {
                m_civOpenRetry->stop();
                return;
            }
            if (++m_civOpenAttempts > kCivOpenMaxAttempts) {
                m_civOpenRetry->stop();
                qCWarning(lcIcom)
                    << "CI-V stream never started after" << kCivOpenMaxAttempts
                    << "open attempts — the radio accepted the open and sent no data."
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

    if (!m_connected) {
        m_connected = true;
        emit connected(m_deviceName.isEmpty() ? m_radioName : m_deviceName);
    }
}

void IcomSession::onSerialPayload(const QByteArray& packet)
{
    const auto payload = serialPayload(asSpan(packet));
    if (payload.empty())
        return;

    if (!m_civDataSeen) {
        m_civDataSeen = true;
        if (m_civOpenRetry)
            m_civOpenRetry->stop();
        qCInfo(lcIcom) << "CI-V stream live — open-retry stopped";
    }

    for (const auto& raw : m_civ.feed(payload)) {
        auto frame = parseFrame(raw);
        if (!frame)
            continue;
        if (frame->from == kControllerAddress)
            continue;
        emit civFrameReady(*frame);
    }
}

void IcomSession::onCivFrameTimeout()
{
    if (m_civ.framePending())
        m_civ.timeout();
}

void IcomSession::onAudioReady()
{
    qCInfo(lcIcom) << "audio stream ready";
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
    if (payload.empty())
        return;
    const auto bytes = asSpan(packet);
    const auto mediaSequence = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[0x12]) << 8) | bytes[0x13]);
    for (const auto& silence : m_rx.concealBefore(payload, mediaSequence)) {
        m_rxConcealedFrames += silence.size() / rxChannels();
        ++m_rxConcealmentBlocks;
        emit audioReady(silence);
    }
    auto samples = m_rx.accept(payload);
    if (!samples.empty()) {
        ++m_rxReceivedPackets;
        m_rxReceivedFrames += samples.size() / rxChannels();
        emit audioReady(samples);
    }
}

void IcomSession::onTxPump()
{
    if (!m_txContext.permitsDispatch(TxCoordinator::monotonicMs())) {
        flushTxAudio();
    }
    if (!m_audio || !m_audio->isReady())
        return;
    if (m_tx.pendingBytes() < kAudioFrameBytes) {
        m_txPumpClock.invalidate();
        m_txFramesSent = 0;
        return;
    }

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

    qint64 sent = 0;
    for (; sent < due; ++sent) {
        const auto chunks = m_tx.takeFrame();
        if (chunks.empty())
            break;
        for (const auto& c : chunks) {
            m_audio->sendTrackedTxAudio(buildAudio(m_audio->localSessionId(),
                                            m_audio->remoteSessionId(), 0, m_audioSendSeq++,
                                            c.bytes), m_txContext);
        }
    }
    m_txFramesSent += sent;
    if (sent < due) {
        m_txFramesSent = shouldHaveSent;
    }
}

int IcomSession::txAudioDrainMs() const
{
    if (!m_params.enableTx)
        return 0;
    const std::size_t pendingFrames =
        (m_tx.pendingBytes() + kAudioFrameBytes - 1) / kAudioFrameBytes;
    return static_cast<int>(pendingFrames) * kTxPumpMs + kTxPumpMs
        + static_cast<int>(m_params.txBufferMs);
}

bool IcomSession::ownsCivStream() const noexcept
{
    return m_connected && m_authOk && m_haveRadioId && m_streamGranted
        && m_control && m_control->isReady() && m_serial && m_serial->isReady();
}

void IcomSession::sendCiv(std::span<const std::uint8_t> frame,
                          const std::optional<TxCoordinator::Command>& command,
                          std::function<bool()> replayAllowed)
{
    if (!m_serial || !m_serial->isReady())
        return;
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
    if (!m_txContext.sameContext(context)) {
        flushTxAudio();
        m_txContext = context;
    }
    m_tx.submit(mono);
}

std::size_t IcomSession::padTxAudioToFrame(const TxCoordinator::Context& context)
{
    return m_params.enableTx && context.sameContext(m_txContext)
        && context.permitsDispatch(TxCoordinator::monotonicMs()) ? m_tx.padToFrame() : 0;
}

void IcomSession::flushTxAudio()
{
    m_tx.flush();
    m_txContext = {};
    m_txPumpClock.invalidate();
    m_txFramesSent = 0;
}

IcomSession::Stats IcomSession::stats() const
{
    Stats s;
    if (m_control) s.control = m_control->counters();
    if (m_serial)  s.serial  = m_serial->counters();
    if (m_audio)   s.audio   = m_audio->counters();
    return s;
}

QVariantMap IcomSession::leaseDiagnostics() const
{
    QVariantMap out;
    const qint64 ageMs = m_lastAuthOkMs > 0
        ? QDateTime::currentMSecsSinceEpoch() - m_lastAuthOkMs : -1;
    out.insert(QStringLiteral("authenticated"), m_authOk);
    out.insert(QStringLiteral("connected"), m_connected);
    out.insert(QStringLiteral("streamsRequested"), m_streamsRequested);
    out.insert(QStringLiteral("streamGranted"), m_streamGranted);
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
        out.insert(QStringLiteral("lastRxAgeMs"), counters.lastRxAgeMs);
        out.insert(QStringLiteral("lastTxAgeMs"), counters.lastTxAgeMs);
        out.insert(QStringLiteral("lastPayloadAgeMs"), counters.lastPayloadAgeMs);
        out.insert(QStringLiteral("lastPingReplyAgeMs"), counters.lastPingReplyAgeMs);
        out.insert(QStringLiteral("socketErrors"),
                   QVariant::fromValue<qulonglong>(counters.socketErrors));
        out.insert(QStringLiteral("lastSocketError"), counters.lastSocketError);
        return out;
    };
    QVariantMap out;
    out.insert(QStringLiteral("control"), streamMap(snapshot.control));
    out.insert(QStringLiteral("serial"), streamMap(snapshot.serial));
    out.insert(QStringLiteral("audio"), streamMap(snapshot.audio));
    out.insert(QStringLiteral("media"), QVariantMap{
        {QStringLiteral("rxChannels"), rxChannels()},
        {QStringLiteral("sampleRateHz"), m_params.sampleRateHz},
        {QStringLiteral("receivedPackets"), QVariant::fromValue<qulonglong>(m_rxReceivedPackets)},
        {QStringLiteral("receivedFrames"), QVariant::fromValue<qulonglong>(m_rxReceivedFrames)},
        {QStringLiteral("concealedFrames"), QVariant::fromValue<qulonglong>(m_rxConcealedFrames)},
        {QStringLiteral("concealmentBlocks"), QVariant::fromValue<qulonglong>(m_rxConcealmentBlocks)}});
    return out;
}

}
