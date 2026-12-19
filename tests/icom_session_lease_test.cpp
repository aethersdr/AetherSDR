// Socket-free RS-BA1 lease and echo policy for IcomSession. The session is
// never started: a test-built control IcomStream captures every outbound
// packet through its writer seam, and radio replies enter onControlPayload /
// onSerialPayload directly.
#include "core/backends/icom/IcomSession.h"
#include "core/backends/icom/IcomStream.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QSignalSpy>
#include <QThread>
#include <QTimer>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <cstdio>
#include <limits>
#include <vector>

using namespace AetherSDR::icom;

namespace AetherSDR::icom {

struct IcomStreamTestAccess {
    static void attach(IcomStream& stream, std::vector<std::vector<std::uint8_t>>& sink,
                       IcomStream::Role role = IcomStream::Role::Control)
    {
        stream.m_config.role = role;
        stream.m_testWriter = [&sink](std::span<const std::uint8_t> packet) {
            sink.emplace_back(packet.begin(), packet.end());
        };
        stream.m_localSid = 0x11112222;
        stream.m_remoteSid = 0x33334444;
        stream.m_gotRemoteSid = true;
        stream.m_ready.store(true, std::memory_order_release);
        stream.m_linkHealthy.store(true, std::memory_order_release);
        stream.m_activityClock.start();
        stream.m_lastAcceptedRxAtMs = 0;
    }
    static void attachReader(IcomStream& stream,
                             std::function<std::optional<QByteArray>(int)> reader)
    {
        stream.m_testReader = std::move(reader);
    }
    static void setWriter(IcomStream& stream,
                          std::function<void(std::span<const std::uint8_t>)> writer)
    {
        stream.m_testWriter = std::move(writer);
    }
    static void emitSocketError(IcomStream& stream, QAbstractSocket::SocketError error)
    {
        stream.handleSocketError(error);
    }
    static void sendPingAt(IcomStream& stream, qint64 nowMs) { stream.sendPingAt(nowMs); }
    static void datagramAt(IcomStream& stream, const std::vector<std::uint8_t>& pkt, qint64 nowMs)
    {
        stream.handleDatagramAt(QByteArray(reinterpret_cast<const char*>(pkt.data()),
                                           static_cast<qsizetype>(pkt.size())), nowMs);
    }
    static void checkLivenessAt(IcomStream& stream, qint64 nowMs) { stream.checkLivenessAt(nowMs); }
    static void setRttJitter(IcomStream& stream, int rttMs, int jitterMs)
    {
        stream.m_counters.rttMs = rttMs;
        stream.m_counters.jitterMs = jitterMs;
    }
    static void receiveAt(IcomStream& stream, quint16 seq, qint64 nowMs)
    {
        stream.queueForReorderAt(seq, QByteArray(1, static_cast<char>(seq & 0xff)), nowMs);
    }
    static void reorderTickAt(IcomStream& stream, qint64 nowMs) { stream.onReorderTickAt(nowMs); }
    static void retransmit(IcomStream& stream, quint16 seq)
    {
        stream.handleRetransmitRequest(buildRetransmitRequest(0x33334444, 0x11112222, seq));
    }
    static void sendFailureAt(IcomStream& stream, qint64 nowMs, bool fatalNet = true)
    {
        stream.recordSendFailureAt(nowMs, fatalNet, QStringLiteral("EADDRNOTAVAIL"));
    }
    static void resetSendFailures(IcomStream& stream)
    {
        stream.m_sendFailureStreak = 0;
        stream.m_sendFailureFirstMs = -1;
    }
};

// IcomSession already befriends this name; the definition is local to this test.
struct IcomCivBackendTestAccess {
    static void attachControl(IcomSession& session,
                              std::vector<std::vector<std::uint8_t>>& sink)
    {
        session.m_control = new IcomStream(&session);
        IcomStreamTestAccess::attach(*session.m_control, sink, IcomStream::Role::Control);
        session.m_params.tokenRenewalMs = 60000;
        session.m_params.tokenAckGraceMs = 3000;
        session.m_params.tokenDeadMs = 80000;
        session.m_params.initialMaintenanceMs = 30000;
        session.m_leaseClock.start();
    }
    static void attachSerial(IcomSession& session,
                             std::vector<std::vector<std::uint8_t>>& sink)
    {
        session.m_serial = new IcomStream(&session);
        IcomStreamTestAccess::attach(*session.m_serial, sink, IcomStream::Role::Serial);
    }
    static void attachAudio(IcomSession& session,
                            std::vector<std::vector<std::uint8_t>>& sink)
    {
        session.m_audio = new IcomStream(&session);
        IcomStreamTestAccess::attach(*session.m_audio, sink, IcomStream::Role::Audio);
    }
    static void setParams(IcomSession& s, const IcomSession::Params& params)
    {
        s.m_params = params;
        s.m_negotiatedTxBufferMs.store(params.txBufferMs.value_or(IcomSession::kDefaultTxBufferMs),
                                       std::memory_order_release);
    }
    static void backdateLoginSent(IcomSession& s, qint64 elapsedMs)
    {
        s.m_loginSentMonoMs = s.monotonicNowMs() - elapsedMs;
    }
    static void backdateInitialRenewSent(IcomSession& s, qint64 elapsedMs)
    {
        s.m_initialRenewSentMonoMs = s.monotonicNowMs() - elapsedMs;
    }
    static void requestStreams(IcomSession& s) { s.requestStreamsIfReady(); }
    static void txPump(IcomSession& s) { s.onTxPump(); }
    static std::size_t txPendingBytes(const IcomSession& s) { return s.m_tx.pendingBytes(); }
    static std::uint64_t txDroppedFrames(const IcomSession& s) { return s.m_tx.droppedFrames(); }
    static void control(IcomSession& s, const std::vector<std::uint8_t>& packet)
    {
        s.onControlPayload(QByteArray(reinterpret_cast<const char*>(packet.data()),
                                      static_cast<qsizetype>(packet.size())));
    }
    static void serial(IcomSession& s, const std::vector<std::uint8_t>& packet)
    {
        s.onSerialPayload(QByteArray(reinterpret_cast<const char*>(packet.data()),
                                     static_cast<qsizetype>(packet.size())));
    }
    static void controlReady(IcomSession& s) { s.onControlReady(); }
    static void serialReady(IcomSession& s) { s.onSerialReady(); }
    static void tokenTick(IcomSession& s) { s.onTokenRenew(); }
    static void tokenTickAt(IcomSession& s, qint64 nowMonoMs) { s.onTokenRenewAt(nowMonoMs); }
    static void sleepWatchAt(IcomSession& s, qint64 nowMonoMs, qint64 nowWallMs)
    {
        s.onSleepWatchTickAt(nowMonoMs, nowWallMs);
    }
    static void establish(IcomSession& s, const AuthId& id)
    {
        s.m_authId = id;
        s.m_authOk = true;
        s.m_streamsRequested = true;
        s.m_streamGranted = true;
        s.m_connected = true;
        s.m_lastAuthOkMonoMs = s.monotonicNowMs();
        s.updateLinkHealth();
    }
    static void awaitGrant(IcomSession& s, const AuthId& id)
    {
        s.m_authId = id;
        s.m_authOk = true;
        s.m_streamsRequested = true;
        // Media streams exist but never bind; beginHandshake() is then a no-op.
        s.m_serial = new IcomStream(&s);
        s.m_audio = new IcomStream(&s);
    }
    static void pending(IcomSession& s, quint16 seq)
    {
        s.m_pendingRenewals.insert(seq);
        s.m_renewUnacked = true;
    }
    static void backdateAuth(IcomSession& s, qint64 ageMs, bool earlyPending)
    {
        s.m_lastAuthOkMonoMs = s.monotonicNowMs() - ageMs;
        s.m_initialMaintenancePending = earlyPending;
        s.m_renewUnacked = false;
    }
    static void selectRadio(IcomSession& s, const RadioId& id)
    {
        s.m_radioId = id;
        s.m_haveRadioId = true;
    }
    static bool civRetryActive(const IcomSession& s)
    {
        return s.m_civOpenRetry && s.m_civOpenRetry->isActive();
    }
    static IcomStream* controlStream(const IcomSession& s) { return s.m_control; }
    static IcomStream* serialStream(const IcomSession& s) { return s.m_serial; }
    static IcomStream* audioStream(const IcomSession& s) { return s.m_audio; }
    static void wireFailure(IcomSession& s, IcomStream& stream)
    {
        QObject::connect(&stream, &IcomStream::failed, &s, &IcomSession::fail);
    }
    static AuthId authId(const IcomSession& s) { return s.m_authId; }
    static int retries(const IcomSession& s) { return s.m_renewRetries; }
};

}  // namespace AetherSDR::icom

namespace {

int g_failures = 0;
void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

using Packets = std::vector<std::vector<std::uint8_t>>;
using Access = IcomCivBackendTestAccess;

constexpr std::uint32_t kLocal = 0x11112222;
constexpr std::uint32_t kRemote = 0x33334444;
const AuthId kLoginId{0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5};
const AuthId kRotatedId{0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5};

// A radio reply on the current association: header IDs mirrored.
std::vector<std::uint8_t> tokenReply(quint16 innerSeq, const AuthId& id,
                                     std::uint32_t response,
                                     std::uint32_t sent = kRemote,
                                     std::uint32_t rcvd = kLocal)
{
    auto p = buildAuth(sent, rcvd, innerSeq, id, AuthKind::Renew);
    p[0x14] = 0x02;
    p[0x30] = static_cast<std::uint8_t>(response & 0xff);
    p[0x31] = static_cast<std::uint8_t>((response >> 8) & 0xff);
    p[0x32] = static_cast<std::uint8_t>((response >> 16) & 0xff);
    p[0x33] = static_cast<std::uint8_t>((response >> 24) & 0xff);
    return p;
}

std::vector<std::uint8_t> authFailureStatus(std::uint32_t sent, std::uint32_t rcvd)
{
    std::vector<std::uint8_t> p(kLenStatus, 0);
    Header h;
    h.len = static_cast<std::uint32_t>(kLenStatus);
    h.sentId = sent;
    h.rcvdId = rcvd;
    writeHeader(p, h);
    p[0x30] = p[0x31] = p[0x32] = p[0x33] = 0xff;
    return p;
}

std::vector<std::uint8_t> streamGrant(std::uint32_t sent, std::uint32_t rcvd,
                                      const AuthId& id = {})
{
    std::vector<std::uint8_t> p(kLenConnInfo, 0);
    Header h;
    h.len = static_cast<std::uint32_t>(kLenConnInfo);
    h.sentId = sent;
    h.rcvdId = rcvd;
    writeHeader(p, h);
    p[0x60] = 0x01;
    std::copy(id.begin(), id.end(), p.begin() + 0x1a);
    return p;
}

const RadioId kSelectedRadio{0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                             0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};

// RS-BA1 connection-usage notification: reply 03/type 00, not a stream request.
std::vector<std::uint8_t> connectionUsage(std::uint32_t busy = 0)
{
    std::vector<std::uint8_t> packet(kLenConnInfo, 0);
    Header header;
    header.len = static_cast<std::uint32_t>(kLenConnInfo);
    header.sentId = kRemote;
    header.rcvdId = kLocal;
    writeHeader(packet, header);
    packet[0x13] = 0x80; // 128-byte inner payload, big-endian.
    packet[0x14] = 0x03;
    std::copy(kLoginId.begin(), kLoginId.end(), packet.begin() + 0x1a);
    std::copy(kSelectedRadio.begin(), kSelectedRadio.end(), packet.begin() + 0x20);
    for (std::size_t byte = 0; byte < 4; ++byte) {
        packet[0x60 + byte] = static_cast<std::uint8_t>(busy >> (byte * 8));
    }
    return packet;
}

std::vector<std::uint8_t> loginReply()
{
    std::vector<std::uint8_t> p(kLenLoginReply, 0);
    Header h;
    h.len = static_cast<std::uint32_t>(kLenLoginReply);
    h.sentId = kRemote;
    h.rcvdId = kLocal;
    writeHeader(p, h);
    std::copy(kLoginId.begin(), kLoginId.end(), p.begin() + 0x1a);
    return p;
}

bool isAuth(const std::vector<std::uint8_t>& p, AuthKind kind)
{
    return p.size() == kLenToken && p[0x14] == 0x01
        && p[0x15] == static_cast<std::uint8_t>(kind);
}

AuthId authIdOf(const std::vector<std::uint8_t>& p)
{
    AuthId id{};
    std::copy_n(p.begin() + 0x1a, id.size(), id.begin());
    return id;
}

quint16 innerSeqOf(const std::vector<std::uint8_t>& p)
{
    return static_cast<quint16>((p[0x16] << 8) | p[0x17]);
}

QVariant lease(const IcomSession& s, const char* key)
{
    return s.leaseDiagnostics().value(QString::fromLatin1(key));
}

void testOwnEchoIsDropped()
{
    IcomSession session;
    std::vector<CivFrame> frames;
    QObject::connect(&session, &IcomSession::civFrameReady,
                     [&](const CivFrame& f) { frames.push_back(f); });

    const std::vector<std::uint8_t> echo = cmdReadFrequency(0xA4);
    Access::serial(session, buildSerialData(kRemote, kLocal, 1, 1, echo));
    check(frames.empty(), "an echo of our own CI-V command is never radio state");

    const std::vector<std::uint8_t> reply{0xFE, 0xFE, kControllerAddress, 0xA4,
                                          cmd::kReadFreq, 0x00, 0x00, 0x10, 0x14, 0x00,
                                          kCivEom};
    Access::serial(session, buildSerialData(kRemote, kLocal, 2, 2, reply));
    check(frames.size() == 1 && frames.front().from == 0xA4,
          "the radio's own reply on the same pipe is delivered");

    const std::vector<std::uint8_t> broadcastEcho{0xFE, 0xFE, 0x00, kControllerAddress,
                                                  cmd::kReadId, 0x00, kCivEom};
    Access::serial(session, buildSerialData(kRemote, kLocal, 3, 3, broadcastEcho));
    check(frames.size() == 1, "a broadcast-addressed echo is still filtered by its source");
}

void testPartialLoginDeauths()
{
    Packets sent;  // outlives the session: its destructor still writes
    IcomSession session;
    Access::attachControl(session, sent);
    Access::controlReady(session);
    check(sent.size() == 1, "the ready control stream sends exactly the login");

    session.stop();
    std::vector<std::uint16_t> deauthSeqs;
    for (const auto& p : sent) {
        if (isAuth(p, AuthKind::Deauth)) {
            deauthSeqs.push_back(parseHeader(p).seq);
        }
    }
    check(deauthSeqs.size() == 2,
          "stopping a partial login sends exactly two token removals");
    check(deauthSeqs.size() == 2 && deauthSeqs[0] != 0 && deauthSeqs[1] != 0
              && deauthSeqs[0] != deauthSeqs[1],
          "each removal carries a distinct nonzero tracked outer sequence");
    check(!session.isConnected(), "the partial login is closed synchronously");
}

void testLoginThenReissuedToken()
{
    Packets sent;
    IcomSession session;
    Access::attachControl(session, sent);
    Access::control(session, loginReply());

    const auto first = std::find_if(sent.begin(), sent.end(),
                                    [](const auto& p) { return isAuth(p, AuthKind::First); });
    const auto renew = std::find_if(sent.begin(), sent.end(),
                                    [](const auto& p) { return isAuth(p, AuthKind::Renew); });
    check(first != sent.end() && renew != sent.end() && first < renew,
          "login acceptance sends the first auth, then the token request");
    if (renew == sent.end()) {
        return;
    }
    const quint16 seq = innerSeqOf(*renew);

    Access::control(session, tokenReply(seq, kRotatedId, 0xffffffffu));
    check(Access::authId(session) == kRotatedId,
          "a nonzero initial token reply rotates to the radio's reissued token");
    check(lease(session, "lastRenewalResult").toString() == QLatin1String("reissued")
              && lease(session, "reissuedTokens").toULongLong() == 1
              && lease(session, "rejectedRenewals").toULongLong() == 0,
          "the initial nonzero reply is a reissue, not a rejection");
    check(lease(session, "initialMaintenancePending").toBool(),
          "the initial token schedules the one-time early maintenance renewal");
}

void testStaleGrantAndAuthFailureRules()
{
    {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        QSignalSpy dropped(&session, &IcomSession::disconnected);
        Access::control(session, authFailureStatus(0x55556666, 0x77778888));
        check(dropped.isEmpty() && lease(session, "ignoredControlPackets").toULongLong() == 1,
              "a previous session's auth-failure status cannot abort this login");
        Access::control(session, authFailureStatus(kRemote, kLocal));
        check(dropped.count() == 1
                  && dropped.first().at(0).toString().contains(
                      QLatin1String("authentication failed")),
              "a current-session auth failure before the grant is fatal");
    }
    {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        Access::establish(session, kLoginId);
        QSignalSpy dropped(&session, &IcomSession::disconnected);
        Access::control(session, authFailureStatus(kRemote, kLocal));
        check(dropped.isEmpty() && lease(session, "ignoredControlPackets").toULongLong() == 1,
              "a post-grant 0x50 sentinel stamped with current IDs is ignored");
        auto busy = authFailureStatus(kRemote, kLocal);
        busy[0x33] = 0xfd;
        Access::control(session, busy);
        check(dropped.isEmpty() && lease(session, "ignoredControlPackets").toULongLong() == 2,
              "late login busy status cannot revoke an existing grant");
    }
    {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        QSignalSpy dropped(&session, &IcomSession::disconnected);
        auto busy = authFailureStatus(kRemote, kLocal);
        busy[0x33] = 0xfd;
        Access::control(session, busy);
        check(dropped.count() == 1 && dropped.front().front().toString().contains(QLatin1String("in use")),
              "busy status during login explains the refusal");
    }
}

void testGrantCorrelation()
{
    Packets sent;
    IcomSession session;
    Access::attachControl(session, sent);
    Access::control(session, streamGrant(kRemote, kLocal));
    check(!lease(session, "streamGranted").toBool()
              && lease(session, "ignoredControlPackets").toULongLong() == 1,
          "a grant before our stream request and authentication is ignored");

    Access::awaitGrant(session, kLoginId);
    Access::control(session, streamGrant(0x55556666, 0x77778888, kRotatedId));
    check(!lease(session, "streamGranted").toBool()
              && lease(session, "ignoredControlPackets").toULongLong() == 2
              && Access::authId(session) == kLoginId,
          "a previous session's grant opens no media and lends no token");
    Access::control(session, streamGrant(kRemote, kLocal, kRotatedId));
    check(lease(session, "streamGranted").toBool() && Access::authId(session) == kRotatedId,
          "only the correlated grant is adopted, with its token");
}

void testConnectedConnectionUsage()
{
    const auto remainsConnected = [](const std::vector<std::uint8_t>& packet,
                                     const char* reason) {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        Access::establish(session, kLoginId);
        Access::selectRadio(session, kSelectedRadio);
        QSignalSpy dropped(&session, &IcomSession::disconnected);
        QSignalSpy connected(&session, &IcomSession::connected);
        const QVariantMap before = session.leaseDiagnostics();
        Access::control(session, packet);
        Access::control(session, packet);
        const QVariantMap after = session.leaseDiagnostics();
        check(session.isConnected() && dropped.isEmpty() && connected.isEmpty()
                  && Access::authId(session) == kLoginId && sent.empty()
                  && after.value(QStringLiteral("authenticated")) == before.value(QStringLiteral("authenticated"))
                  && after.value(QStringLiteral("streamGranted")) == before.value(QStringLiteral("streamGranted"))
                  && after.value(QStringLiteral("acceptedRenewals")) == before.value(QStringLiteral("acceptedRenewals"))
                  && after.value(QStringLiteral("nextInnerSequence")) == before.value(QStringLiteral("nextInnerSequence")),
              reason);
    };

    remainsConnected(connectionUsage(1),
                     "duplicate busy notifications neither reopen nor stop healthy media");
    std::vector<std::uint8_t> foreign = connectionUsage();
    foreign[0x08] ^= 0x01;
    remainsConnected(foreign, "a release with another remote SID is inert");
    foreign = connectionUsage();
    foreign[0x0c] ^= 0x01;
    remainsConnected(foreign, "a release with another local SID is inert");
    foreign = connectionUsage();
    foreign[0x1a] ^= 0x01;
    remainsConnected(foreign, "a release with another auth ID cannot retire this lease");
    foreign = connectionUsage();
    foreign[0x20] ^= 0x01;
    remainsConnected(foreign, "another radio's availability cannot retire selected media");
    foreign = connectionUsage();
    foreign[0x14] = 0x02;
    remainsConnected(foreign, "a reply-shaped packet is not a connection-usage release");
    foreign = connectionUsage();
    foreign[0x15] = 0x03;
    remainsConnected(foreign, "a stream-request-shaped packet is not a release notification");
    foreign = connectionUsage();
    foreign[0x13] = 0x7f;
    remainsConnected(foreign, "a release with an inconsistent inner size is inert");
    foreign = connectionUsage();
    foreign[0] = 0x8f;
    remainsConnected(foreign, "a release with an inconsistent outer size is inert");
    foreign = connectionUsage();
    foreign[4] = static_cast<std::uint8_t>(PacketType::Retransmit);
    remainsConnected(foreign, "another outer packet type cannot release media");
    foreign = connectionUsage();
    foreign.pop_back();
    remainsConnected(foreign, "a truncated availability notification is inert");
    foreign = connectionUsage();
    foreign.push_back(0);
    remainsConnected(foreign, "an oversized availability notification is inert");
    remainsConnected(connectionUsage(2), "unavailable is not the captured available release");
    remainsConnected(connectionUsage(0x100), "busy uses all four bytes, not only its low byte");
    foreign = connectionUsage();
    foreign[0x64] = 'x';
    remainsConnected(foreign, "available with a named owner is not a released stream");
    foreign = connectionUsage();
    foreign[0x84] = 1;
    remainsConnected(foreign, "available with an owner IP is not a released stream");

    Packets sent;
    IcomSession session;
    Access::attachControl(session, sent);
    Access::awaitGrant(session, kLoginId);
    Access::establish(session, kLoginId);
    Access::selectRadio(session, kSelectedRadio);
    Access::pending(session, 9);
    Access::pending(session, 10);
    QSignalSpy dropped(&session, &IcomSession::disconnected);
    Access::control(session, connectionUsage());
    Access::control(session, connectionUsage());
    // One readyRead can deliver these before fail()'s deferred stop runs.
    Access::control(session, streamGrant(kRemote, kLocal, kRotatedId));
    Access::control(session, tokenReply(9, kRotatedId, 0));
    Access::control(session, tokenReply(10, kLoginId, 0));
    check(!session.isConnected() && dropped.count() == 1
              && !dropped.first().at(0).toString().isEmpty() && sent.empty(),
          "a correlated available notification terminates connected media exactly once");
    check(Access::authId(session) == kLoginId
              && lease(session, "acceptedRenewals").toULongLong() == 0
              && lease(session, "pendingRenewals").toInt() == 2
              && lease(session, "ignoredAuthReplies").toULongLong() == 0,
          "release is terminal before deferred stop: queued grants and token replies are ignored");
    QCoreApplication::processEvents();
    check(!lease(session, "authenticated").toBool()
              && !lease(session, "streamGranted").toBool(),
          "release teardown clears the cached lease rather than claiming media remains granted");
    check(sent.size() == 3 && isAuth(sent[0], AuthKind::Release)
              && isAuth(sent[1], AuthKind::Deauth)
              && isAuth(sent[2], AuthKind::Deauth),
          "control cleanup sends Release (0x04) before the two Deauth (0x01) packets");
    check(sent.size() >= 1
              && std::equal(kSelectedRadio.begin(), kSelectedRadio.end(), sent[0].begin() + 0x20),
          "Release packet carries the selected 16-byte radio identity at 0x20..0x2f");
    Access::control(session, connectionUsage());
    check(dropped.count() == 1, "a release after teardown cannot emit another terminal event");
}

void testAvailabilityBeforeGrant()
{
    Packets sent;
    IcomSession session;
    Access::attachControl(session, sent);
    Access::awaitGrant(session, kLoginId);
    Access::selectRadio(session, kSelectedRadio);
    QSignalSpy dropped(&session, &IcomSession::disconnected);
    Access::control(session, connectionUsage());
    check(dropped.isEmpty() && !session.isConnected()
              && !lease(session, "streamGranted").toBool()
              && Access::authId(session) == kLoginId && sent.empty(),
          "initial available status is not a release of media that has never opened");
    Access::control(session, streamGrant(kRemote, kLocal, kRotatedId));
    check(lease(session, "streamGranted").toBool()
              && Access::authId(session) == kRotatedId && dropped.isEmpty(),
          "initial availability does not suppress the existing startup grant path");
}

void testRejectedRenewalFailsFast()
{
    Packets sent;
    IcomSession session;
    Access::attachControl(session, sent);
    Access::establish(session, kLoginId);
    Access::pending(session, 7);
    QSignalSpy dropped(&session, &IcomSession::disconnected);
    Access::control(session, tokenReply(7, kLoginId, 0xffffffffu));
    check(dropped.count() == 1
              && dropped.first().at(0).toString().contains(
                  QLatin1String("rejected RS-BA1 session renewal")),
          "a rejected renewal on an established lease disconnects immediately");
    check(lease(session, "lastRenewalResult").toString() == QLatin1String("rejected")
              && lease(session, "rejectedRenewals").toULongLong() == 1,
          "lease diagnostics record exactly one rejection");
    check(Access::authId(session) == kLoginId,
          "a rejection never adopts the reply's token");
}

void testMiscorrelatedAckResends()
{
    Packets sent;
    IcomSession session;
    Access::attachControl(session, sent);
    Access::establish(session, kLoginId);
    Access::pending(session, 9);
    Access::control(session, tokenReply(10, kLoginId, 0));
    check(lease(session, "ignoredAuthReplies").toULongLong() == 1
              && lease(session, "acceptedRenewals").toULongLong() == 0,
          "a token reply for an unsent inner sequence is not an acknowledgement");

    sent.clear();
    Access::tokenTick(session);
    check(sent.size() == 1 && isAuth(sent.front(), AuthKind::Renew)
              && Access::retries(session) == 1,
          "the still-unacknowledged renewal is resent on the next watchdog tick");
    if (sent.size() == 1) {
        Access::control(session, tokenReply(innerSeqOf(sent.front()), kLoginId, 0));
        check(lease(session, "acceptedRenewals").toULongLong() == 1
                  && session.isConnected(),
              "the correlated retry is accepted and the lease survives");
    }
}

void testEarlyRenewalAndRandomTokenId()
{
    {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        Access::establish(session, kLoginId);
        Access::backdateAuth(session, 31000, false);
        Access::tokenTick(session);
        check(sent.empty(), "31 s after the last ack the steady 60 s cadence is quiet");
        Access::backdateAuth(session, 31000, true);
        Access::tokenTick(session);
        check(sent.size() == 1 && isAuth(sent.front(), AuthKind::Renew)
                  && authIdOf(sent.front()) == kLoginId,
              "the one-time early maintenance window renews at 30 s");
    }
    // start() draws the ID before anything binds; invalid lease timing
    // returns there, so no socket is opened.
    std::vector<QString> ids;
    for (int i = 0; i < 3; ++i) {
        IcomSession session;
        IcomSession::Params params;
        params.tokenRequestId = 0;
        params.tokenDeadMs = params.tokenRenewalMs;
        check(!session.start(params), "invalid lease timing refuses before binding");
        ids.push_back(lease(session, "tokenRequestId").toString());
    }
    check(std::none_of(ids.begin(), ids.end(),
                       [](const QString& id) { return id == QLatin1String("0x0000"); }),
          "an unconfigured session never uses token-request ID 0x0000");
    check(!std::all_of(ids.begin(), ids.end(),
                       [&](const QString& id) { return id == ids.front(); }),
          "consecutive unconfigured sessions draw fresh token-request IDs");
}

void testCivOpenConfirmationRejectsScopeAndAck()
{
    Packets ctrlSent;
    Packets serialSent;
    IcomSession session;
    Access::attachControl(session, ctrlSent);
    Access::attachSerial(session, serialSent);
    Access::establish(session, kLoginId);
    Access::selectRadio(session, kSelectedRadio);
    Access::serialReady(session);

    check(!session.isCivConfirmed() && Access::civRetryActive(session),
          "serial open starts with CI-V unconfirmed and retry timer active");

    // Scope sweep (0x27 0x00) must NEVER falsely confirm CI-V open.
    const std::vector<std::uint8_t> scopeSweep{0xFE, 0xFE, kControllerAddress, 0x8E,
                                               cmd::kScope, 0x00, 0x00, 0x01, 0x01, kCivEom};
    Access::serial(session, buildSerialData(kRemote, kLocal, 1, 1, scopeSweep));
    check(!session.isCivConfirmed() && Access::civRetryActive(session),
          "unsolicited 27 00 scope sweeps do not stop CI-V open retry");

    // Bare FB (OK) and FA (NG) must NEVER falsely confirm CI-V open.
    const std::vector<std::uint8_t> fb{0xFE, 0xFE, kControllerAddress, 0x8E, kCivOk, kCivEom};
    const std::vector<std::uint8_t> fa{0xFE, 0xFE, kControllerAddress, 0x8E, kCivNg, kCivEom};
    Access::serial(session, buildSerialData(kRemote, kLocal, 2, 2, fb));
    Access::serial(session, buildSerialData(kRemote, kLocal, 3, 3, fa));
    check(!session.isCivConfirmed() && Access::civRetryActive(session),
          "bare FB/FA frames do not stop CI-V open retry");

    QSignalSpy forwarded(&session, &IcomSession::civFrameReady);
    const std::vector<std::uint8_t> dial{0xFE, 0xFE, kBroadcastAddress, 0x8E,
                                         0x00, 0, 0, 7, 0x14, 0, kCivEom};
    Access::serial(session, buildSerialData(kRemote, kLocal, 4, 4, dial));
    check(forwarded.count() == 1 && !session.isCivConfirmed() && Access::civRetryActive(session),
          "a broadcast frequency update reaches the model without confirming the command pipe");

    const std::vector<std::uint8_t> modelId{0xFE, 0xFE, kControllerAddress, 0x8E,
                                            cmd::kReadId, 0x00, 0x8E, kCivEom};
    Access::serial(session, buildSerialData(kRemote, kLocal, 5, 5, modelId));
    check(session.isCivConfirmed() && !Access::civRetryActive(session),
          "a real non-scope CI-V reply confirms CI-V open and stops retry timer");

    // Explicit confirmCivReady() also works on a fresh open.
    Access::serialReady(session);
    check(!session.isCivConfirmed() && Access::civRetryActive(session),
          "re-opening resets CI-V confirmation");
    session.confirmCivReady();
    check(session.isCivConfirmed() && !Access::civRetryActive(session),
          "explicit confirmCivReady() confirms CI-V and stops retry timer");

    // Verify clean teardown sends CI-V close (C0 01 00 ... 00) on serial before Release + Deauth on control.
    serialSent.clear();
    ctrlSent.clear();
    session.stop();
    const bool sentCivClose = std::any_of(serialSent.begin(), serialSent.end(),
                                          [](const auto& p) {
                                              return p.size() == kLenOpenClose && p[0x10] == 0xc0
                                                  && p[0x15] == 0x00;
                                          });
    check(sentCivClose, "clean stop sends CI-V close (0xC0 ... 0x00) on serial");
    check(ctrlSent.size() >= 3 && isAuth(ctrlSent[0], AuthKind::Release)
              && isAuth(ctrlSent[1], AuthKind::Deauth),
          "clean stop sends Release (0x04) then Deauth (0x01) on control");
}

void testPingTrackerHighRttAndJitter()
{
    Packets sent;
    IcomStream stream;
    IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Control);

    // Send 3 pings 500 ms apart so ping #0 is still in flight when ping #1/#2 are sent (RTT > 500 ms).
    IcomStreamTestAccess::sendPingAt(stream, 0);
    IcomStreamTestAccess::sendPingAt(stream, 500);
    IcomStreamTestAccess::sendPingAt(stream, 1000);
    check(sent.size() == 3, "three pings transmitted");

    // Reply to ping #0 at t=700 ms (700 ms RTT, zero-declared-length 21B radio ping variant).
    auto p0 = parsePing(sent[0]);
    check(p0.has_value(), "first ping parsed");
    auto r0 = buildPingReply(kRemote, kLocal, *p0);
    r0[0] = 0x00;  // radio zero-declared-length ping variant
    IcomStreamTestAccess::datagramAt(stream, r0, 700);
    auto c = stream.counters();
    check(c.rttMs == 700 && c.jitterMs == 0,
          "PingTracker measures >500 ms RTT on zero-declared-length ping and initializes jitter");

    // Reply to ping #1 at t=1250 ms (750 ms RTT -> delta 50 ms -> RFC 3550 jitter > 0).
    auto p1 = parsePing(sent[1]);
    auto r1 = buildPingReply(kRemote, kLocal, *p1);
    IcomStreamTestAccess::datagramAt(stream, r1, 1250);
    c = stream.counters();
    check(c.rttMs > 700 && c.rttMs < 750 && c.jitterMs >= 3,
          "PingTracker smooths RTT via EWMA and computes RFC 3550 jitter");
}

void testDebouncedRetransmitCoalescingAndResync()
{
    // 1. Audio stream: 16B type-1 sent twice per missing seq, single debounced retry, adaptive hold window.
    {
        Packets sent;
        IcomStream audio;
        IcomStreamTestAccess::attach(audio, sent, IcomStream::Role::Audio);
        IcomStreamTestAccess::setRttJitter(audio, 150, 30);  // retryInterval = 210 ms, hold = 300 ms

        IcomStreamTestAccess::receiveAt(audio, 10, 0);
        IcomStreamTestAccess::receiveAt(audio, 15, 10);  // missing 11..14 (4 packets)
        check(sent.size() == 8 && audio.counters().retransmitsAsked == 4,
              "4-packet gap sends 16B type-1 retransmit twice per missing seq (matching icomlab)");
        bool allSixteenBytes = true;
        for (std::size_t i = 0; i < sent.size(); ++i) {
            const Header h = parseHeader(sent[i]);
            const quint16 wantSeq = static_cast<quint16>(11 + (i / 2));
            if (sent[i].size() != kLenRetransmitOne
                || h.type != static_cast<std::uint16_t>(PacketType::Retransmit)
                || h.seq != wantSeq) {
                allSixteenBytes = false;
            }
        }
        check(allSixteenBytes, "client->radio ARQ uses 16B single-seq packets in order, twice each");

        // Tick every 20 ms from 30..210 ms — must NOT storm!
        for (qint64 t = 30; t <= 210; t += 20) {
            IcomStreamTestAccess::reorderTickAt(audio, t);
        }
        check(sent.size() == 8, "no duplicate retransmit storm before rtt + 2*jitter retry interval");

        // At t=220 ms (210 ms since initial ask at t=10), exactly 1 debounced retry per seq fires.
        IcomStreamTestAccess::reorderTickAt(audio, 220);
        check(sent.size() == 12 && audio.counters().retransmitsAsked == 8,
              "debounced retry fires once per missing seq after retry interval");
        check(audio.counters().rxLost == 0, "Tailscale audio hole survives 220 ms (< 300 ms hold)");

        // No further retries beyond maxRetxRetries=1 for audio, even right before deadline.
        IcomStreamTestAccess::reorderTickAt(audio, 300);
        check(sent.size() == 12 && audio.counters().rxLost == 0,
              "audio hole survives 290 ms waited (< 300 ms hold) with no extra retry");

        // Expire at t=310 ms (300 ms waited == adaptive deadline 150 + 90 + 60 = 300 ms).
        IcomStreamTestAccess::reorderTickAt(audio, 310);
        check(audio.counters().rxLost == 4, "audio hole expires at adaptive 300 ms deadline");
    }

    // 1b. Large forward jump (> kMaxRetransmitRun == 10) does not storm ARQ requests.
    {
        Packets sent;
        IcomStream audio;
        IcomStreamTestAccess::attach(audio, sent, IcomStream::Role::Audio);
        IcomStreamTestAccess::setRttJitter(audio, 100, 5);
        IcomStreamTestAccess::receiveAt(audio, 100, 0);
        IcomStreamTestAccess::receiveAt(audio, 115, 10);  // 14 missing > kMaxRetransmitRun
        check(sent.empty() && audio.counters().retransmitsAsked == 0,
              "forward gap > 10 packets does not blast ARQ requests");
    }

    // 2. Serial stream: longer adaptive hold window (clamp(2*rtt + 4*jitter + 80, 150, 900)).
    {
        Packets sent;
        IcomStream serial;
        IcomStreamTestAccess::attach(serial, sent, IcomStream::Role::Serial);
        IcomStreamTestAccess::setRttJitter(serial, 150, 30);  // hold = 300 + 120 + 80 = 500 ms

        IcomStreamTestAccess::receiveAt(serial, 1, 0);
        IcomStreamTestAccess::receiveAt(serial, 3, 10);
        IcomStreamTestAccess::reorderTickAt(serial, 450);
        check(serial.counters().rxLost == 0, "serial stream holds up to 500 ms on high-RTT Tailscale");
        IcomStreamTestAccess::reorderTickAt(serial, 510);
        check(serial.counters().rxLost == 1, "serial hole expires at 500 ms deadline");
    }

    // 3. Outbound cache miss sends 16B idle twice with requested seq.
    {
        Packets sent;
        IcomStream stream;
        IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Serial);
        IcomStreamTestAccess::retransmit(stream, 0x0042);
        check(sent.size() == 2 && sent[0].size() == kHeaderSize
                  && parseHeader(sent[0]).type == static_cast<std::uint16_t>(PacketType::Idle)
                  && parseHeader(sent[0]).seq == 0x0042
                  && sent[1] == sent[0],
              "outbound retransmit cache miss sends 16B idle twice with requested seq");
    }

    {
        Packets sent;
        IcomStream stream;
        IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Audio);
        const std::array<SeqRange, 2> ranges{SeqRange{1, 50}, SeqRange{100, 149}};
        IcomStreamTestAccess::datagramAt(stream, buildRetransmitRanges(kRemote, kLocal, ranges), 5);
        check(sent.size() == 2 * kMaxRetransmitSequences
                  && parseHeader(sent.back()).seq == 113,
              "the retransmit limit spans the whole datagram, including subsequent ranges");
    }

    // A sequence restart outside the replay window still resynchronizes.
    {
        Packets sent;
        IcomStream stream;
        IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Audio);
        std::vector<int> delivered;
        QObject::connect(&stream, &IcomStream::payloadReady, [&](const QByteArray& p) {
            delivered.push_back(static_cast<unsigned char>(p[0]));
        });
        IcomStreamTestAccess::receiveAt(stream, 500, 0);
        IcomStreamTestAccess::receiveAt(stream, 10, 10);   // 1st far-behind: ignored
        check(delivered.size() == 1, "single far-behind packet is treated as late replay");
        IcomStreamTestAccess::receiveAt(stream, 501, 20);  // normal packet clears candidate
        check(delivered.size() == 2, "normal packet resumes and clears restart candidate");
        IcomStreamTestAccess::receiveAt(stream, 10, 30);   // 1st far-behind again
        IcomStreamTestAccess::receiveAt(stream, 11, 40);   // 2nd consecutive far-behind -> resync!
        check(delivered.size() == 3 && delivered.back() == 11,
              "two consecutive far-behind packets trigger inbound sequence resync");
    }
}

void testLateRepairsAndLargeSerialGaps()
{
    for (const int offset : {0, 65436, 65435}) {
        for (const int next : {180, 410}) {
            Packets sent;
            IcomStream stream;
            IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Audio);
            IcomStreamTestAccess::setRttJitter(stream, 150, 20);
            QSignalSpy delivered(&stream, &IcomStream::payloadReady);
            const auto receive = [&](int n, int at) {
                IcomStreamTestAccess::receiveAt(stream, static_cast<quint16>(offset + n), at);
            };
            for (int i = 0; i < next; ++i) {
                if (i != 100 && i != 101) {
                    receive(i, i * 7);
                }
                IcomStreamTestAccess::reorderTickAt(stream, i * 7);
            }
            check(stream.counters().rxLost == 2 && delivered.count() == next - 2,
                  "two missing audio blocks expire before delayed repairs arrive");
            for (const int n : {100, 100, 101, 101}) {
                receive(n, next * 7);
            }
            check(delivered.count() == next - 2, "consecutive late repairs cannot rewind audio");
            receive(next, next * 7 + 1);
            check(delivered.count() == next - 1, "next live block arrives immediately");
            IcomStreamTestAccess::reorderTickAt(stream, next * 7 + 500);
            check(stream.counters().rxLost == 2, "expired repair never creates a second gap");
        }
    }

    for (const int gap : {10, 11, 12}) {
        Packets sent;
        IcomStream stream;
        IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Serial);
        IcomStreamTestAccess::receiveAt(stream, 1, 0);
        IcomStreamTestAccess::receiveAt(stream, static_cast<quint16>(gap + 2), 10);
        const auto stats = stream.counters();
        check(sent.size() == 20 && stats.retransmitsAsked == 10 && stats.retransmitDatagrams == 20,
              "CI-V repairs the first ten packets and counts both copies of each request");
        for (std::size_t i = 0; i < sent.size(); ++i) {
            check(parseHeader(sent[i]).seq == 2 + i / 2, "CI-V repair begins at the oldest hole");
        }
    }
}

void testDelayedTimers()
{
    for (const bool pingFirst : {false, true}) {
        for (const bool answers : {false, true}) {
            Packets control, serial, audio;
            IcomSession session;
            Access::attachControl(session, control);
            Access::attachSerial(session, serial);
            Access::attachAudio(session, audio);
            Access::establish(session, kLoginId);
            QSignalSpy dropped(&session, &IcomSession::disconnected);
            IcomStream* streams[]{Access::controlStream(session), Access::serialStream(session),
                                  Access::audioStream(session)};
            for (IcomStream* stream : streams) {
                Access::wireFailure(session, *stream);
                IcomStreamTestAccess::checkLivenessAt(*stream, 1000);
            }
            Access::sleepWatchAt(session, 1000, 10000);
            const auto tick = [&](qint64 time) {
                for (IcomStream* stream : streams) {
                    IcomStreamTestAccess::checkLivenessAt(*stream, time);
                }
            };
            if (pingFirst) {
                tick(32000);
            }
            Access::sleepWatchAt(session, 32000, 41000);
            if (!pingFirst) {
                tick(32000);
            }
            check(dropped.isEmpty() && session.isConnected()
                      && control.size() == 1 && serial.size() == 1 && audio.size() == 1,
                  "both timer orders probe all streams before declaring a disconnect");
            if (answers) {
                const Packets* captures[]{&control, &serial, &audio};
                for (int i = 0; i < 3; ++i) {
                    const auto ping = captures[i]->empty() ? std::nullopt : parsePing(captures[i]->front());
                    check(ping.has_value(), "each wake probe is a ping");
                    if (ping) {
                        IcomStreamTestAccess::datagramAt(*streams[i], buildPingReply(kRemote, kLocal, *ping), 32100);
                    }
                }
            }
            tick(35999);
            Access::sleepWatchAt(session, 35999, 44999);
            check(dropped.isEmpty(), "the wake probe has its full four-second reply budget");
            Access::sleepWatchAt(session, 36000, 45000);
            tick(36000);
            check(answers ? (dropped.isEmpty() && session.isConnected())
                          : (dropped.count() == 1 && !session.isConnected()),
                  "a prompt response recovers and silence fails exactly once");
        }
    }
}

void testLivenessDeadAddressAndSleepWake()
{
    // 1. Dead source IP debounce (>=3 failures spanning >=500 ms, reset on success).
    {
        Packets sent;
        IcomStream stream;
        IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Control);
        QSignalSpy lostSpy(&stream, &IcomStream::localAddressLost);
        QSignalSpy failSpy(&stream, &IcomStream::failed);

        IcomStreamTestAccess::sendFailureAt(stream, 100);
        IcomStreamTestAccess::sendFailureAt(stream, 200);
        IcomStreamTestAccess::sendFailureAt(stream, 400);  // 3 failures but span = 300 ms < 500 ms
        check(lostSpy.isEmpty() && !stream.hasLocalAddressFailure(),
              "3 send failures within <500 ms do not falsely trigger localAddressLost");

        IcomStreamTestAccess::resetSendFailures(stream);   // simulates a successful send
        IcomStreamTestAccess::sendFailureAt(stream, 500);
        IcomStreamTestAccess::sendFailureAt(stream, 800);
        check(lostSpy.isEmpty(), "2 failures after reset do not trigger localAddressLost");

        IcomStreamTestAccess::sendFailureAt(stream, 1000); // 3rd failure, span = 500 ms!
        check(lostSpy.count() == 1 && failSpy.count() == 1 && stream.hasLocalAddressFailure(),
              ">=3 failures spanning >=500 ms trigger localAddressLost and failed");
    }

    {
        Packets sent;
        IcomStream stream;
        IcomStreamTestAccess::attach(stream, sent);
        for (int i = 0; i < 4; ++i) {
            IcomStreamTestAccess::emitSocketError(stream, QAbstractSocket::NetworkError);
        }
        IcomStreamTestAccess::sendFailureAt(stream, 0);
        IcomStreamTestAccess::sendFailureAt(stream, 300);
        IcomStreamTestAccess::sendFailureAt(stream, 400, false);
        IcomStreamTestAccess::sendFailureAt(stream, 700);
        check(!stream.hasLocalAddressFailure(), "unrelated errors interrupt the address-loss streak");
    }

    // 2. Per-stream receive-liveness watchdog (20-30 s adaptive, ignores foreign SID).
    {
        Packets sent;
        IcomStream stream;
        IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Control);
        IcomStreamTestAccess::setRttJitter(stream, 150, 10);  // clamp(1500+15000, 20000, 30000) = 20000 ms
        QSignalSpy failSpy(&stream, &IcomStream::failed);

        // Foreign SID packet at t=15000 ms must NOT refresh liveness.
        auto foreignIdle = buildIdle(0x99999999, kLocal, 1);
        IcomStreamTestAccess::datagramAt(stream, foreignIdle, 15000);
        IcomStreamTestAccess::checkLivenessAt(stream, 15000);
        check(failSpy.isEmpty(), "15 s outage survives liveness watchdog");

        IcomStreamTestAccess::checkLivenessAt(stream, 20000);
        check(failSpy.count() == 1 && !stream.isLinkHealthy(),
              "silent stream fails at adaptive 20 s watchdog despite foreign SID traffic");
    }

    // 3. Sleep/wake jump detector: probes immediately, fails within 4 s if dead, survives if alive.
    {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        Access::establish(session, kLoginId);
        QSignalSpy dropped(&session, &IcomSession::disconnected);

        Access::sleepWatchAt(session, 1000, 10000);
        sent.clear();
        // Wall clock jumped +15 s while monotonic only advanced +1 s (OS sleep).
        Access::sleepWatchAt(session, 2000, 26000);
        check(sent.size() == 1 && isPing(sent[0]),
              "sleep/wake >5 s clock jump immediately sends a ping probe");
        Access::sleepWatchAt(session, 5000, 29000);
        check(dropped.isEmpty(), "session waits up to 4 s for wake probe response");
        Access::sleepWatchAt(session, 6000, 30000);
        check(dropped.count() == 1, "unresponsive radio after wake fails cleanly within 4 s");
    }
    {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        Access::establish(session, kLoginId);
        QSignalSpy dropped(&session, &IcomSession::disconnected);

        Access::sleepWatchAt(session, 1000, 10000);
        sent.clear();
        Access::sleepWatchAt(session, 2000, 26000);
        check(sent.size() == 1 && isPing(sent[0]), "wake probe sent");
        // The control reply arrives 100 ms after the probe.
        const auto req = sent.empty() ? std::nullopt : parsePing(sent.front());
        if (!req) {
            return;
        }
        auto reply = buildPingReply(kRemote, kLocal, *req);
        IcomStreamTestAccess::datagramAt(*Access::controlStream(session), reply, 2100);
        Access::sleepWatchAt(session, 6000, 30000);
        check(dropped.isEmpty() && session.isConnected(),
              "radio response to wake probe keeps session alive");
    }

    // 4. Explicit local bind validation & worker-QThread readiness.
    {
        IcomSession session;
        IcomSession::Params params;
        params.requireExplicitLocalBind = true;
        params.localBindAddress = QHostAddress();  // null
        check(!session.start(params), "requireExplicitLocalBind rejects null address");
        params.localBindAddress = QHostAddress(QStringLiteral("::1"));  // IPv6
        check(!session.start(params), "requireExplicitLocalBind rejects IPv6 address");
    }
    {
        QThread worker;
        worker.start();
        auto* session = new IcomSession();
        session->moveToThread(&worker);
        check(!session->isLinkHealthy(), "isLinkHealthy is thread-safe from main thread");
        session->confirmCivReady();
        QMetaObject::invokeMethod(session, [] {}, Qt::BlockingQueuedConnection);
        check(session->isCivConfirmed(), "queued confirmCivReady executes cleanly on worker thread");
        QMetaObject::invokeMethod(session, &IcomSession::stop, Qt::BlockingQueuedConnection);
        check(!session->isCivConfirmed(), "stop on worker thread resets CI-V confirmation");
        QMetaObject::invokeMethod(session, &QObject::deleteLater, Qt::BlockingQueuedConnection);
        worker.quit();
        worker.wait();
    }
}

void testCleanStopTeardownAndSocketTimeoutSuppression()
{
    for (const int rtt : {6, 275}) {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        Access::establish(session, kLoginId);
        Access::selectRadio(session, kSelectedRadio);
        IcomStream* stream = Access::controlStream(session);
        IcomStreamTestAccess::setRttJitter(*stream, rtt, 2);
        int polls = 0;
        IcomStreamTestAccess::attachReader(*stream, [&](int timeoutMs) -> std::optional<QByteArray> {
            ++polls;
            check(timeoutMs == 0, "disconnect never requests a blocking read");
            return timeoutMs == 0 ? std::optional<QByteArray>(QByteArray{}) : std::nullopt;
        });
        session.stop();
        session.stop();
        check(polls == 2 && sent.size() == 3 && isAuth(sent[0], AuthKind::Release)
                  && isAuth(sent[1], AuthKind::Deauth) && isAuth(sent[2], AuthKind::Deauth),
              "a silent radio gets one ordered cleanup and one bounded deauth retry");
    }

    {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        Access::establish(session, kLoginId);
        Access::selectRadio(session, kSelectedRadio);
        int polls = 0;
        IcomStreamTestAccess::attachReader(*Access::controlStream(session),
            [&](int) -> std::optional<QByteArray> {
                ++polls;
                return QByteArray(1, 'x');
            });
        session.stop();
        check(polls > 0 && polls <= 128 && sent.size() == 3,
              "continuous unrelated traffic cannot keep cleanup running");
    }

    // Poll timeouts are not socket faults.
    {
        Packets sent;
        IcomStream stream;
        IcomStreamTestAccess::attach(stream, sent, IcomStream::Role::Control);
        IcomStreamTestAccess::emitSocketError(stream, QAbstractSocket::SocketTimeoutError);
        IcomStreamTestAccess::emitSocketError(stream, QAbstractSocket::SocketTimeoutError);
        check(stream.counters().socketErrors == 0 && stream.counters().lastSocketError.isEmpty(),
              "SocketTimeoutError is suppressed and never recorded as a UDP socket error");

        IcomStreamTestAccess::emitSocketError(stream, QAbstractSocket::NetworkError);
        check(stream.counters().socketErrors == 1,
              "real UDP network errors are still recorded in socketErrors");
    }

    // 2. Clean stop() matches Release (0x04) and Deauth (0x01) ACKs immediately,
    //    answers radio pings cleanly, ignores ConnectionUsage::Available, emits 0 failed/disconnected signals.
    {
        Packets sent;
        IcomSession session;
        Access::attachControl(session, sent);
        Access::establish(session, kLoginId);
        Access::selectRadio(session, kSelectedRadio);

        QSignalSpy dropped(&session, &IcomSession::disconnected);
        QSignalSpy controlFailed(Access::controlStream(session), &IcomStream::failed);

        std::deque<QByteArray> radioInbox;
        int readerCalls = 0;

        IcomStreamTestAccess::setWriter(
            *Access::controlStream(session),
            [&](std::span<const std::uint8_t> pkt) {
                sent.emplace_back(pkt.begin(), pkt.end());
                if (pkt.size() == kLenToken && pkt[0x14] == 0x01) {
                    const quint16 seq = innerSeqOf(sent.back());
                    if (pkt[0x15] == static_cast<std::uint8_t>(AuthKind::Release)) {
                        // Also prove an in-flight connection-usage callback during stop() is ignored!
                        Access::control(session, connectionUsage());

                        // Radio sends a ping, a ConnectionUsage::Available notification,
                        // and the matching Release (0x04) ACK.
                        const auto pingReq = buildPingRequest(kRemote, kLocal, 42, {1, 2, 3, 4});
                        radioInbox.emplace_back(reinterpret_cast<const char*>(pingReq.data()),
                                                static_cast<qsizetype>(pingReq.size()));
                        const auto avail = connectionUsage();
                        radioInbox.emplace_back(reinterpret_cast<const char*>(avail.data()),
                                                static_cast<qsizetype>(avail.size()));
                        auto stale = buildAuthRelease(kRemote, kLocal, seq + 1, kLoginId, kSelectedRadio);
                        stale[0x14] = 0x02;
                        radioInbox.emplace_back(reinterpret_cast<const char*>(stale.data()),
                                                static_cast<qsizetype>(stale.size()));
                        auto wrongOp = buildAuth(kRemote, kLocal, seq, kLoginId, AuthKind::Deauth);
                        wrongOp[0x14] = 0x02;
                        radioInbox.emplace_back(reinterpret_cast<const char*>(wrongOp.data()),
                                                static_cast<qsizetype>(wrongOp.size()));
                        auto relAck = buildAuthRelease(kRemote, kLocal, seq, kLoginId, kSelectedRadio);
                        relAck[0x14] = 0x02;
                        radioInbox.emplace_back(reinterpret_cast<const char*>(relAck.data()),
                                                static_cast<qsizetype>(relAck.size()));
                    } else if (pkt[0x15] == static_cast<std::uint8_t>(AuthKind::Deauth)) {
                        check(readerCalls == 5, "only the matching Release ACK completes the first poll");
                        auto deauthAck = buildAuth(kRemote, kLocal, seq, kLoginId, AuthKind::Deauth);
                        deauthAck[0x14] = 0x02;
                        radioInbox.emplace_back(reinterpret_cast<const char*>(deauthAck.data()),
                                                static_cast<qsizetype>(deauthAck.size()));
                    }
                }
            });

        IcomStreamTestAccess::attachReader(
            *Access::controlStream(session),
            [&](int) -> std::optional<QByteArray> {
                ++readerCalls;
                if (radioInbox.empty()) {
                    return std::nullopt;
                }
                QByteArray next = radioInbox.front();
                radioInbox.pop_front();
                return next;
            });

        QElapsedTimer stopTimer;
        stopTimer.start();
        session.stop();
        const qint64 elapsedMs = stopTimer.elapsed();

        int releaseCount = 0;
        int deauthCount = 0;
        int pingReplyCount = 0;
        for (const auto& p : sent) {
            if (isAuth(p, AuthKind::Release)) {
                ++releaseCount;
            } else if (isAuth(p, AuthKind::Deauth)) {
                ++deauthCount;
            } else if (auto ping = parsePing(p); ping && ping->isReply && ping->seq == 42) {
                ++pingReplyCount;
            }
        }
        check(elapsedMs < 100, "clean stop() returns immediately upon Release+Deauth ACK");
        check(dropped.isEmpty() && controlFailed.isEmpty(),
              "clean stop() emits 0 disconnected/failed signals even when ConnectionUsage::Available arrives");
        check(releaseCount == 1 && deauthCount == 1,
              "matched Release+Deauth ACKs send each op exactly once without fallback retry");
        check(pingReplyCount == 1, "teardown answers queued radio pings");
        check(readerCalls == 6, "teardown stops reading immediately on each matched ACK");
    }
}

void testHighRttStereoAudioArqRecovery()
{
    // 1. 150 ms RTT, 150 pkt/s stereo audio stream (~7 ms packet cadence) with fallback RTT
    //    seeded before first ping reply (own rttMs == -1), recovering single + 3-packet burst
    //    + overlapping younger hole via 16B ARQ with 0 lost packets.
    {
        Packets sent;
        IcomStream audio;
        IcomStreamTestAccess::attach(audio, sent, IcomStream::Role::Audio);
        audio.setFallbackRtt(150, 10);  // own rttMs stays -1; fallback gives 150+30+60 = 240 ms hold

        std::vector<quint16> delivered;
        QSignalSpy lostSpy(&audio, &IcomStream::packetsLost);
        QObject::connect(&audio, &IcomStream::payloadReady, [&](const QByteArray& p) {
            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t*>(p.constData()),
                static_cast<std::size_t>(p.size()));
            delivered.push_back(parseHeader(bytes).seq);
        });

        // Schedule simulated 155 ms Tailscale round-trip replays whenever a 16B retx request is sent.
        struct PendingReplay {
            qint64 arriveAtMs = 0;
            quint16 seq = 0;
        };
        std::vector<PendingReplay> inFlightReplays;
        std::size_t prevSentCount = 0;

        auto dropSet = [](quint16 s) {
            return s == 15 || s == 30 || s == 31 || s == 32 || s == 42;
        };

        qint64 nowMs = 0;
        for (quint16 seq = 1; seq <= 75; ++seq) {
            nowMs = static_cast<qint64>(seq - 1) * 7;  // ~143-150 pkt/s stereo cadence

            // Deliver any replays whose 155 ms RTT has elapsed.
            for (auto it = inFlightReplays.begin(); it != inFlightReplays.end();) {
                if (it->arriveAtMs <= nowMs) {
                    const quint16 rSeq = it->seq;
                    it = inFlightReplays.erase(it);
                    auto p = buildAudio(kRemote, kLocal, rSeq, rSeq,
                                        std::vector<std::uint8_t>{
                                            static_cast<std::uint8_t>(rSeq & 0xff),
                                            static_cast<std::uint8_t>((rSeq >> 8) & 0xff)});
                    IcomStreamTestAccess::datagramAt(audio, p, nowMs);
                } else {
                    ++it;
                }
            }

            if (!dropSet(seq)) {
                auto p = buildAudio(kRemote, kLocal, seq, seq,
                                    std::vector<std::uint8_t>{
                                        static_cast<std::uint8_t>(seq & 0xff),
                                        static_cast<std::uint8_t>((seq >> 8) & 0xff)});
                IcomStreamTestAccess::datagramAt(audio, p, nowMs);
            }

            // Inspect newly emitted retransmit requests and schedule radio replay 155 ms later.
            while (prevSentCount < sent.size()) {
                const auto& req = sent[prevSentCount++];
                const Header h = parseHeader(req);
                if (req.size() == kLenRetransmitOne
                    && h.type == static_cast<std::uint16_t>(PacketType::Retransmit)) {
                    inFlightReplays.push_back(PendingReplay{nowMs + 155, h.seq});
                }
            }

            if (nowMs % 21 == 0) {
                IcomStreamTestAccess::reorderTickAt(audio, nowMs);
            }
        }
        // Drain any remaining in-flight replays.
        std::sort(inFlightReplays.begin(), inFlightReplays.end(),
                  [](const PendingReplay& a, const PendingReplay& b) {
                      return a.arriveAtMs < b.arriveAtMs;
                  });
        for (const auto& r : inFlightReplays) {
            auto p = buildAudio(kRemote, kLocal, r.seq, r.seq,
                                std::vector<std::uint8_t>{
                                    static_cast<std::uint8_t>(r.seq & 0xff),
                                    static_cast<std::uint8_t>((r.seq >> 8) & 0xff)});
            IcomStreamTestAccess::datagramAt(audio, p, r.arriveAtMs);
        }

        // Verify all outbound ARQ requests were 16B single-seq packets.
        bool only16B = !sent.empty();
        for (const auto& req : sent) {
            if (req.size() != kLenRetransmitOne
                || parseHeader(req).type != static_cast<std::uint16_t>(PacketType::Retransmit)) {
                only16B = false;
            }
        }
        check(only16B, "high-RTT stereo recovery emits strictly 16B type-1 retransmit requests");
        check(audio.counters().rxLost == 0 && lostSpy.isEmpty(),
              "150 ms RTT 150 pkt/s stereo stream recovers single + 3-pkt burst + younger hole with 0 loss");
        check(audio.counters().retransmitsAsked == 5 && sent.size() == 10,
              "5 missing packets produce exactly 5 logical asks (10 16B packets, 0 retries/storm)");
        bool inOrder = delivered.size() == 75;
        for (std::size_t i = 0; i < delivered.size() && inOrder; ++i) {
            if (delivered[i] != static_cast<quint16>(i + 1)) {
                inOrder = false;
            }
        }
        check(inOrder, "all 75 stereo packets delivered in exact sequence order without loss or duplication");
    }

    // 2. Per-hole expiration expires ONLY the oldest hole and preserves younger holes' full deadline.
    {
        Packets sent;
        IcomStream audio;
        IcomStreamTestAccess::attach(audio, sent, IcomStream::Role::Audio);
        IcomStreamTestAccess::setRttJitter(audio, 100, 4);  // hold = 100 + 12 + 60 = 172 ms

        std::vector<int> delivered;
        QObject::connect(&audio, &IcomStream::payloadReady, [&](const QByteArray& p) {
            delivered.push_back(static_cast<unsigned char>(p[0]));
        });

        IcomStreamTestAccess::receiveAt(audio, 1, 0);
        IcomStreamTestAccess::receiveAt(audio, 3, 10);   // Hole 1: seq 2 missing (headSince = 10)
        IcomStreamTestAccess::receiveAt(audio, 4, 20);
        IcomStreamTestAccess::receiveAt(audio, 6, 120);  // Hole 2: seq 5 missing (arrived = 120)

        // At t=185 ms: Hole 1 waited 175 ms >= 172 ms -> expires; Hole 2 waited only 65 ms -> preserved!
        IcomStreamTestAccess::reorderTickAt(audio, 185);
        check(audio.counters().rxLost == 1 && delivered == std::vector<int>({1, 3, 4}),
              "per-hole expiration drops only expired Hole 1 and preserves younger Hole 2");

        // At t=240 ms (Hole 2 waited 120 ms < 172 ms): Hole 2 recovers cleanly!
        IcomStreamTestAccess::receiveAt(audio, 5, 240);
        check(audio.counters().rxLost == 1 && delivered == std::vector<int>({1, 3, 4, 5, 6}),
              "younger Hole 2 recovers within its own full hold deadline");
    }
}

std::uint32_t readBe32(const std::vector<std::uint8_t>& p, std::size_t off)
{
    return (static_cast<std::uint32_t>(p[off]) << 24)
        | (static_cast<std::uint32_t>(p[off + 1]) << 16)
        | (static_cast<std::uint32_t>(p[off + 2]) << 8)
        | static_cast<std::uint32_t>(p[off + 3]);
}

std::vector<std::uint8_t> capabilitiesPacket(const RadioId& id)
{
    std::vector<std::uint8_t> p(kLenCapabilities, 0);
    Header h;
    h.len = static_cast<std::uint32_t>(kLenCapabilities);
    h.sentId = kRemote;
    h.rcvdId = kLocal;
    writeHeader(p, h);
    std::copy(id.begin(), id.end(), p.begin() + 0x42);
    constexpr char name[] = "IC-705";
    std::copy_n(name, sizeof(name), p.begin() + 0x52);
    p[0x94] = 0xA4;
    return p;
}

void testAdaptiveTxBufferAndHandshakeRttFallback()
{
    // 1. Pure computeAdaptiveTxBufferMs() formula verification across network profiles.
    check(IcomSession::computeAdaptiveTxBufferMs(-1, -1) == 300,
          "unknown RTT falls back safely to 300 ms");
    check(IcomSession::computeAdaptiveTxBufferMs(-1, 5) == 300,
          "unknown RTT ignores jitter and stays at 300 ms");
    check(IcomSession::computeAdaptiveTxBufferMs(6, 2) == 100,
          "wired LAN (6 ms RTT, 2 ms jitter) negotiates 100 ms");
    check(IcomSession::computeAdaptiveTxBufferMs(2, 0) == 100,
          "ultra-low-RTT LAN clamps cleanly to 100 ms minimum");
    check(IcomSession::computeAdaptiveTxBufferMs(10, -1) == 100,
          "negative jitter is clamped to 0 ms");
    check(IcomSession::computeAdaptiveTxBufferMs(21, 9) == 160,
          "Wi-Fi (IC-705 21 ms RTT, 9 ms jitter) negotiates 160 ms");
    check(IcomSession::computeAdaptiveTxBufferMs(94, 5) == 290,
          "Tailscale WAN (IC-7851 94 ms RTT, 5 ms jitter) negotiates 290 ms");
    check(IcomSession::computeAdaptiveTxBufferMs(50, 50) == 300,
          "extreme jitter clamps cleanly to 300 ms maximum");
    check(IcomSession::computeAdaptiveTxBufferMs(std::numeric_limits<int>::max(),
                                                 std::numeric_limits<int>::max()) == 300,
          "extreme integer values clamp to 300 ms without overflow");

    const auto runStreamRequest = [](int pingRtt, int pingJitter, std::optional<quint16> configuredBuf,
                                     bool adaptive, IcomSession& session,
                                     Packets& ctrlSent, Packets& serialSent,
                                     Packets& audioSent) -> std::uint32_t {
        Access::attachControl(session, ctrlSent);
        Access::attachSerial(session, serialSent);
        Access::attachAudio(session, audioSent);
        IcomSession::Params params;
        params.txBufferMs = configuredBuf;
        params.adaptiveTxBuffer = adaptive;
        params.tokenRenewalMs = 60000;
        params.tokenAckGraceMs = 3000;
        params.tokenDeadMs = 80000;
        params.initialMaintenanceMs = 30000;
        Access::setParams(session, params);
        if (pingRtt >= 0) {
            IcomStreamTestAccess::setRttJitter(*Access::controlStream(session), pingRtt, pingJitter);
        }
        Access::control(session, loginReply());
        const auto renewIt = std::find_if(ctrlSent.begin(), ctrlSent.end(),
                                          [](const auto& p) { return isAuth(p, AuthKind::Renew); });
        if (renewIt != ctrlSent.end()) {
            Access::control(session, tokenReply(innerSeqOf(*renewIt), kLoginId, 0));
        }
        Access::control(session, capabilitiesPacket(kSelectedRadio));
        const auto reqIt = std::find_if(ctrlSent.begin(), ctrlSent.end(),
                                        [](const auto& p) { return p.size() == kLenConnInfo; });
        check(reqIt != ctrlSent.end()
                  && std::equal(kSelectedRadio.begin(), kSelectedRadio.end(), reqIt->begin() + 0x20)
                  && session.advertisedCivAddress() == 0xA4 && (*reqIt)[0x40] == 'I',
              "the stream request carries the identity and name from capabilities");
        return reqIt != ctrlSent.end() ? readBe32(*reqIt, 0x84) : 0u;
    };

    {
        Packets sent, serialSent, audioSent;
        IcomSession session;
        const IcomSession::Params defaults;
        const auto wire = runStreamRequest(6, 2, defaults.txBufferMs, defaults.adaptiveTxBuffer,
                                           session, sent, serialSent, audioSent);
        check(!defaults.adaptiveTxBuffer && wire == 300 && session.txAudioDrainMs() == 320,
              "default LAN sessions request 300 ms and allow one additional pump interval");
    }
    {
        Packets sent, serialSent, audioSent;
        IcomSession session;
        const auto wire = runStreamRequest(6, 2, 300, true, session, sent, serialSent, audioSent);
        check(wire == 300, "an explicit 300 ms buffer overrides adaptation");
    }

    {
        Packets sent;
        Packets serialSent;
        Packets audioSent;
        IcomSession session;
        const std::uint32_t wire = runStreamRequest(6, 2, std::nullopt, true,
                                                    session, sent, serialSent, audioSent);
        check(wire == 100 && session.negotiatedTxBufferMs() == 100,
              "LAN control ping RTT (6/2 ms) negotiates 100 ms in conninfo");
        check(session.txAudioDrainMs() == 120,
              "txAudioDrainMs reflects negotiated 100 ms txBufferMs (100 + 20 ms pump)");
        check(session.transportDiagnostics().value(QStringLiteral("media")).toMap()
                  .value(QStringLiteral("txBufferMs")).toInt() == 100,
              "transportDiagnostics exposes negotiated txBufferMs");
    }
    {
        Packets sent;
        Packets serialSent;
        Packets audioSent;
        IcomSession session;
        const std::uint32_t wire = runStreamRequest(21, 9, std::nullopt, true,
                                                    session, sent, serialSent, audioSent);
        check(wire == 160 && session.negotiatedTxBufferMs() == 160,
              "Wi-Fi control ping RTT (21/9 ms) negotiates 160 ms in conninfo");
    }
    {
        Packets sent;
        Packets serialSent;
        Packets audioSent;
        IcomSession session;
        const std::uint32_t wire = runStreamRequest(94, 5, std::nullopt, true,
                                                    session, sent, serialSent, audioSent);
        check(wire == 290 && session.negotiatedTxBufferMs() == 290,
              "WAN control ping RTT (94/5 ms) negotiates 290 ms in conninfo");
    }
    {
        Packets sent;
        Packets serialSent;
        Packets audioSent;
        IcomSession session;
        const std::uint32_t wire = runStreamRequest(6, 2, 220, true,
                                                    session, sent, serialSent, audioSent);
        check(wire == 220 && session.negotiatedTxBufferMs() == 220,
              "explicit non-default txBufferMs override (220 ms) is preserved verbatim");
    }
    {
        Packets sent;
        Packets serialSent;
        Packets audioSent;
        IcomSession session;
        const std::uint32_t wire = runStreamRequest(6, 2, IcomSession::kDefaultTxBufferMs, false,
                                                    session, sent, serialSent, audioSent);
        check(wire == 300 && session.negotiatedTxBufferMs() == 300,
              "adaptiveTxBuffer=false preserves 300 ms default even on LAN");
    }

    // 3. Unknown RTT (neither ping nor handshake RTT recorded) stays fail-safe at 300 ms.
    {
        Packets ctrlSent;
        Packets serialSent;
        Packets audioSent;
        IcomSession session;
        Access::attachControl(session, ctrlSent);
        Access::attachSerial(session, serialSent);
        Access::attachAudio(session, audioSent);
        Access::selectRadio(session, kSelectedRadio);
        IcomSession::Params params;
        params.adaptiveTxBuffer = true;
        Access::setParams(session, params);
        Access::pending(session, 1);
        Access::control(session, tokenReply(1, AuthId{}, 0));
        const auto reqIt = std::find_if(ctrlSent.begin(), ctrlSent.end(),
                                        [](const auto& p) { return p.size() == kLenConnInfo; });
        check(reqIt != ctrlSent.end() && readBe32(*reqIt, 0x84) == 300
                  && session.negotiatedTxBufferMs() == 300,
              "unknown RTT with no ping or handshake sample stays at fail-safe 300 ms");
    }

    // 4. Handshake Login-RTT fallback seeding when control ping reply hasn't landed yet.
    {
        Packets ctrlSent;
        Packets serialSent;
        Packets audioSent;
        IcomSession session;
        Access::attachControl(session, ctrlSent);
        Access::attachSerial(session, serialSent);
        Access::attachAudio(session, audioSent);
        IcomSession::Params params;
        params.adaptiveTxBuffer = true;
        Access::setParams(session, params);
        Access::controlReady(session);
        Access::backdateLoginSent(session, 22);
        Access::control(session, loginReply());

        const auto renewIt = std::find_if(ctrlSent.begin(), ctrlSent.end(),
                                          [](const auto& p) { return isAuth(p, AuthKind::Renew); });
        check(renewIt != ctrlSent.end(), "login reply emits initial token renewal");
        if (renewIt != ctrlSent.end()) {
            Access::backdateInitialRenewSent(session, 20);
            Access::control(session, tokenReply(innerSeqOf(*renewIt), kLoginId, 0));
        }
        Access::control(session, capabilitiesPacket(kSelectedRadio));

        const auto reqIt = std::find_if(ctrlSent.begin(), ctrlSent.end(),
                                        [](const auto& p) { return p.size() == kLenConnInfo; });
        const std::uint32_t wire = reqIt != ctrlSent.end() ? readBe32(*reqIt, 0x84) : 0u;
        // Login RTT ~22 ms + Renew RTT ~20 ms -> avg ~21 ms, jitter ~2 ms -> 80 + 42 + 8 = 130 ms
        // (allow 130..150 ms in case test runner adds a few ms of wall jitter).
        check(wire >= 120 && wire <= 160 && session.negotiatedTxBufferMs() == static_cast<int>(wire),
              "handshake Login/Token RTT seeds adaptive txBufferMs before first ping reply");
    }
}

void testSessionTxLowLatencyQueueTightening()
{
    const auto makeFrame = [](float amplitude) {
        return std::vector<float>(kAudioFrameBytes / sizeof(std::int16_t), amplitude);
    };
    const auto firstAudioSample = [](const Packets& packets) -> float {
        std::vector<std::uint8_t> pcm;
        for (const auto& p : packets) {
            const auto payload = audioPayload(p);
            pcm.insert(pcm.end(), payload.begin(), payload.end());
        }
        const auto decoded = decodeAudio(AudioCodec::Lpcm1ch16, pcm);
        return decoded.empty() ? -99.0f : decoded.front();
    };

    TxTestAuthority authority;
    check(authority.context.permitsDispatch(AetherSDR::TxCoordinator::monotonicMs()),
          "local TX authority created for session TX queue test");

    // 1. Default mode (txLowLatencyMode == false) retains >80 ms burst for modem/TCI callers.
    {
        Packets audioSent;
        IcomSession session;
        Access::attachAudio(session, audioSent);
        check(!session.txLowLatencyMode(), "IcomSession defaults to 250 ms burst-safe TX mode");
        for (int i = 1; i <= 6; ++i) {
            session.sendAudio(makeFrame(static_cast<float>(i) * 0.1f), authority.context);
        }
        check(Access::txPendingBytes(session) == 6 * kAudioFrameBytes
                  && Access::txDroppedFrames(session) == 0,
              "default TX mode retains full 120 ms (6-frame) burst without dropping");
        Access::txPump(session);
        check(audioSent.size() == 2 && std::fabs(firstAudioSample(audioSent) - 0.1f) < 1e-3f
                  && Access::txPendingBytes(session) == 5 * kAudioFrameBytes,
              "default TX mode drains oldest frame first (0.1) and keeps remaining 5 frames");
    }

    // 2. Low-latency live-voice mode trims >80 ms bursts down to 40 ms and prevents latch.
    {
        Packets audioSent;
        IcomSession session;
        Access::attachAudio(session, audioSent);
        session.setTxLowLatencyMode(true);
        check(session.txLowLatencyMode(), "setTxLowLatencyMode(true) enables low-latency mode");

        // 2a. Single 6-frame (120 ms) burst trims immediately to <= 40 ms (frames 5 and 6).
        std::vector<float> burst;
        burst.reserve(6 * (kAudioFrameBytes / sizeof(std::int16_t)));
        for (int i = 1; i <= 6; ++i) {
            const auto frame = makeFrame(static_cast<float>(i) * 0.1f);
            burst.insert(burst.end(), frame.begin(), frame.end());
        }
        session.sendAudio(burst, authority.context);
        check(Access::txPendingBytes(session) == TxPacketizer::kLiveVoiceTrimTargetBytes
                  && Access::txDroppedFrames(session) == 4,
              "single 6-frame burst in low-latency mode trims oldest 4 frames down to 40 ms");

        Access::txPump(session);
        check(audioSent.size() == 2 && std::fabs(firstAudioSample(audioSent) - 0.5f) < 1e-3f
                  && Access::txPendingBytes(session) == kAudioFrameBytes,
              "after burst trim, onTxPump transmits newest audio (0.5) leaving 20 ms cushion (0.6)");

        // 2b. Incremental 6-frame backlog triggers trim at frame 5 (drops 1..3) and stays < 80 ms.
        session.flushTxAudio();
        audioSent.clear();
        for (int i = 1; i <= 6; ++i) {
            session.sendAudio(makeFrame(static_cast<float>(i) * 0.1f), authority.context);
        }
        check(Access::txPendingBytes(session) == 3 * kAudioFrameBytes,
              "incremental 6-frame submit trims at frame 5 and bounds backlog to 60 ms (3 frames)");
        Access::txPump(session);
        check(audioSent.size() == 2 && std::fabs(firstAudioSample(audioSent) - 0.4f) < 1e-3f
                  && Access::txPendingBytes(session) == 2 * kAudioFrameBytes,
              "incremental trim preserves newest frames (0.4 sent, 0.5 & 0.6 queued)");

        // 3. Exact 4-frame (80 ms) queue reaching onTxPump() also trims down to 40 ms before pop.
        session.flushTxAudio();
        check(Access::txPendingBytes(session) == 0, "flushTxAudio clears pending TX queue cleanly");
        audioSent.clear();
        for (int i = 1; i <= 4; ++i) {
            session.sendAudio(makeFrame(static_cast<float>(i) * 0.1f), authority.context);
        }
        check(Access::txPendingBytes(session) == 4 * kAudioFrameBytes,
              "exact 4-frame (80 ms) queue enters onTxPump");
        Access::txPump(session);
        check(audioSent.size() == 2 && std::fabs(firstAudioSample(audioSent) - 0.3f) < 1e-3f
                  && Access::txPendingBytes(session) == kAudioFrameBytes,
              "onTxPump trims 80 ms live-voice backlog down to 40 ms and pops 3rd frame (0.3)");

        // 4. flushTxAudio() leaves nothing for onTxPump().
        audioSent.clear();
        session.flushTxAudio();
        Access::txPump(session);
        check(audioSent.empty() && Access::txPendingBytes(session) == 0,
              "flushTxAudio discards queued audio so onTxPump emits nothing after key-off");
    }
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testOwnEchoIsDropped();
    testPartialLoginDeauths();
    testLoginThenReissuedToken();
    testStaleGrantAndAuthFailureRules();
    testGrantCorrelation();
    testConnectedConnectionUsage();
    testAvailabilityBeforeGrant();
    testRejectedRenewalFailsFast();
    testMiscorrelatedAckResends();
    testEarlyRenewalAndRandomTokenId();
    testCivOpenConfirmationRejectsScopeAndAck();
    testPingTrackerHighRttAndJitter();
    testDebouncedRetransmitCoalescingAndResync();
    testLateRepairsAndLargeSerialGaps();
    testDelayedTimers();
    testLivenessDeadAddressAndSleepWake();
    testCleanStopTeardownAndSocketTimeoutSuppression();
    testHighRttStereoAudioArqRecovery();
    testAdaptiveTxBufferAndHandshakeRttFallback();
    testSessionTxLowLatencyQueueTightening();
    QCoreApplication::processEvents();
    if (g_failures == 0) {
        std::printf("icom_session_lease_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
