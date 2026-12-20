#include "core/tnc/Ax25Connection.h"

#include "core/LogManager.h"
#include "core/tnc/CsmaGate.h"

#include <QRandomGenerator>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {
constexpr int kMinAdaptivePaclen = 32;
constexpr int kCleanAcksBeforePaclenGrow = 4;
constexpr int kPaclenGrowStep = 16;
// T1 while a frame we sent waits in the modem's queue or on the air. The modem
// reports every outcome, so this only covers a report that never comes.
constexpr int kTxOnAirMarginMs = 10000;
constexpr int kTxQueuedMarginMs = static_cast<int>(CsmaGate::kMaxBusyMs) + kTxOnAirMarginMs;
} // namespace

using ax25::Address;
using ax25::Frame;
using ax25::FrameType;

Ax25Connection::Ax25Connection(QObject* parent)
    : QObject(parent)
{
    m_t1 = new QTimer(this);
    m_t1->setSingleShot(true);
    connect(m_t1, &QTimer::timeout, this, &Ax25Connection::onT1Timeout);

    m_t2 = new QTimer(this);
    m_t2->setSingleShot(true);
    connect(m_t2, &QTimer::timeout, this, &Ax25Connection::onT2Timeout);

    m_t3 = new QTimer(this);
    m_t3->setSingleShot(true);
    connect(m_t3, &QTimer::timeout, this, &Ax25Connection::onT3Timeout);

    m_clock.start();
}

void Ax25Connection::applyRecommendedTimers()
{
    m_t1ManualOverride = false;
    m_t2ManualOverride = false;
    m_t3ManualOverride = false;
    m_t1Ms = ax25::recommendedT1Ms(m_profile, m_paclen);
    m_t2Ms = ax25::recommendedT2Ms(m_t1Ms, m_profile.baud);
    m_t3Ms = ax25::recommendedT3Ms(m_t1Ms);
}

void Ax25Connection::setPaclen(int bytes)
{
    m_paclen = qBound(kMinPaclen, bytes, 256);
    m_effectivePaclen = transmitPaclen();
    m_cleanAckStreak = 0;
}

void Ax25Connection::setRetryTimeoutMs(int t1)
{
    m_t1Ms = qBound(1000, t1, 60000);
    m_t1ManualOverride = true;
}

void Ax25Connection::setDeterministicJitterForTest(double jitterUnit)
{
    m_useDeterministicJitter = true;
    m_deterministicJitter = std::clamp(jitterUnit, -1.0, 1.0);
}

double Ax25Connection::nextJitterUnit() const
{
    if (m_useDeterministicJitter) {
        return m_deterministicJitter;
    }
    // Avoid identical retry schedules at two freshly started stations.
    return 2.0 * QRandomGenerator::global()->generateDouble() - 1.0;
}

int Ax25Connection::effectiveT1Ms() const
{
    if (!m_retryBackoffEnabled || m_retryCount <= 0) {
        return m_t1Ms;
    }
    const bool directVhf = m_profile.baud >= 1200 && m_profile.digiHops == 0;
    return ax25::backoffT1Ms(m_t1Ms, m_retryCount, nextJitterUnit(), directVhf);
}

void Ax25Connection::syncTimersForHopCount()
{
    m_profile.digiHops = m_via.size();
    if (!m_t1ManualOverride) {
        m_t1Ms = ax25::recommendedT1Ms(m_profile, m_paclen);
        if (!m_t2ManualOverride) {
            m_t2Ms = ax25::recommendedT2Ms(m_t1Ms, m_profile.baud);
        }
        if (!m_t3ManualOverride) {
            m_t3Ms = ax25::recommendedT3Ms(m_t1Ms);
        }
    }
}

void Ax25Connection::notifyTxStarted(const QByteArray& raw)
{
    if (raw.isEmpty()) { return; }
    const qint64 now = m_clock.elapsed();
    // A different queue entry can key up after this I-frame. Never move
    // its RTT origin to an unrelated ACK, beacon or another link's TX.
    for (int seq = m_va; seq != m_vs; seq = (seq + 1) % 8) {
        if (m_iFrameValid[seq] && !m_iFrameResent[seq] && raw == m_sentIFrames[seq]) {
            m_iFrameSentMs[seq] = now;
            break;
        }
    }
    if (!m_externalTxPacing || !m_t1PendingTx) { return; }
    if (raw != m_t1PendingFrame) {
        refreshQueuedWatchdog();
        return;
    }
    m_lastTxStartedMs = now;
    // Extend the pending-TX safety watchdog once audio actually starts keying
    // so T1 never expires mid-transmission and queues a duplicate retry behind it.
    if (m_t1->isActive()) {
        const int timeoutMs = effectiveT1Ms();
        const int watchdogMs = std::min(ax25::kAx25MaxT1Ms + kTxOnAirMarginMs,
                                        timeoutMs + expectedIFrameAirtimeMs() + kTxOnAirMarginMs);
        m_t1->start(watchdogMs);
    }
}

void Ax25Connection::refreshQueuedWatchdog()
{
    // Each frame ahead of ours may use its own full wait for a clear channel.
    if (m_lastTxStartedMs < 0 && m_t1->isActive()) {
        m_t1->start(queuedWatchdogMs());
    }
}

int Ax25Connection::queuedWatchdogMs() const
{
    return std::min(ax25::kAx25MaxT1Ms + kTxQueuedMarginMs,
                    effectiveT1Ms() + expectedIFrameAirtimeMs() + kTxQueuedMarginMs);
}

bool Ax25Connection::isAcknowledged(const QByteArray& raw) const
{
    if (m_state != State::Connected) {
        return false;
    }
    const auto frame = Frame::decode(raw);
    return frame && frame->type == FrameType::I && frame->src == m_local
        && frame->dest == m_remote && (frame->ns - m_va + 8) % 8 >= outstanding();
}

void Ax25Connection::notifyTxDropped(const QByteArray& raw)
{
    if (!m_externalTxPacing || !m_t1PendingTx || m_state == State::Disconnected || raw.isEmpty()) {
        return;
    }
    if (raw != m_t1PendingFrame) {
        refreshQueuedWatchdog();
        return;
    }
    // Treat it like a frame lost on the air: T1 retries it and N2 bounds that.
    startT1();
}

void Ax25Connection::notifyTxCompleted(const QByteArray& raw)
{
    if (!m_externalTxPacing || !m_t1PendingTx || m_state == State::Disconnected) {
        return;
    }
    if (raw.isEmpty()) {
        return;
    }
    if (raw != m_t1PendingFrame) {
        refreshQueuedWatchdog();
        return;
    }
    m_t1PendingTx = false;
    m_t1PendingFrame.clear();
    const int targetMs = effectiveT1Ms();
    int elapsedTxMs = 0;
    if (m_lastTxStartedMs >= 0) {
        const qint64 delta = m_clock.elapsed() - m_lastTxStartedMs;
        if (delta > 0) {
            elapsedTxMs = static_cast<int>(std::min<qint64>(delta, targetMs / 2));
        }
    }
    const int floorMs = std::min(m_t1Ms, ax25::kAx25MinT1Ms);
    const int remainingMs = std::max(floorMs, targetMs - elapsedTxMs);
    stopT3();
    m_t1->start(remainingMs);
}

Ax25Connection::~Ax25Connection() = default;

void Ax25Connection::setLocalAddress(const Address& local)
{
    m_primary = local;
    if (m_state == State::Disconnected)
        m_local = local; // idle: match/answer on the primary until a caller dials
}

int Ax25Connection::outstanding() const
{
    return (m_vs - m_va + 8) % 8;
}

void Ax25Connection::startT1(const QByteArray& queuedFrame)
{
    // T1 and T3 are mutually exclusive by construction: T1 means "something is
    // outstanding, I am waiting for it", T3 means "nothing is outstanding, is
    // the peer still alive". Polling an idle link while frames are in flight
    // would just add traffic to a link that is already waiting.
    stopT3();
    // A partial ACK or a busy peer can restart T1 without queuing anything.
    // Do not wait for completion of a previous, unrelated transmission.
    m_lastTxStartedMs = -1;
    m_t1PendingFrame = queuedFrame;
    m_t1PendingTx = m_externalTxPacing && !queuedFrame.isEmpty();
    if (m_t1PendingTx) {
        // Safety watchdog while the frame waits in the radio TX/CSMA FIFO;
        // notifyTxCompleted() re-arms T1 accurately once PTT releases.
        m_t1->start(queuedWatchdogMs());
    } else {
        m_t1->start(effectiveT1Ms());
    }
}

void Ax25Connection::stopT1()
{
    m_t1PendingTx = false;
    m_t1PendingFrame.clear();
    m_t1->stop();
}

void Ax25Connection::stopT3()
{
    if (m_t3)
        m_t3->stop();
}

bool Ax25Connection::idlePollArmed() const
{
    return m_t3 && m_t3->isActive();
}

void Ax25Connection::armT3IfIdle()
{
    if (m_state == State::Connected && outstanding() == 0 && !m_t1->isActive())
        m_t3->start(m_t3Ms);
    else
        stopT3();
}

void Ax25Connection::onT3Timeout()
{
    if (m_state != State::Connected || outstanding() != 0)
        return;
    // One checkpoint poll. We do NOT declare the link dead here — we hand the
    // question to T1/N2, which already knows how to retry a poll and give up.
    ++m_stats.t3Polls;
    emit activity(QStringLiteral("Idle-link check (T3 %1s): polling %2")
        .arg(m_t3Ms / 1000).arg(m_remote.toString()));
    qCInfo(lcAx25Link).noquote()
        << QStringLiteral("link idle-poll peer=%1 t3Ms=%2 idleForMs=%3")
               .arg(m_remote.toString())
               .arg(m_t3Ms)
               .arg(sessionDurationMs());
    startT1(sendSupervisory(FrameType::RR, /*pollFinal=*/true, /*command=*/true));
}

bool Ax25Connection::isDuplicateIFrame(int ns) const
{
    // An old go-back-N replay can also land in the leading half. Only
    // negotiated selective repeat permits retaining any such payload.
    const int ahead = (ns - m_vr + 8) % 8;
    return ahead >= 4;
}

void Ax25Connection::noteLinkProgress()
{
    m_retryCount = 0;
    m_recoveryRounds = 0;
    m_rnrPollCount = 0;
    m_timerRecovery = false;
}

bool Ax25Connection::beginRecovery(const QString& reason)
{
    // Only an advancing N(R) clears this budget. Repeated RNR(F=1) can
    // legitimately clear T1 probe retries, but must not buy more I-frames.
    if (m_recoveryRounds < m_n2) {
        ++m_recoveryRounds;
        return true;
    }
    emit activity(QStringLiteral("Link failure: %1 %2 recovery rounds without progress")
        .arg(m_recoveryRounds).arg(reason));
    qCWarning(lcAx25Link).noquote()
        << QStringLiteral("link recovery-limit peer=%1 event=%2 n2=%3 vs=%4 va=%5")
               .arg(m_remote.toString(), reason).arg(m_n2).arg(m_vs).arg(m_va);
    sendUFrame(FrameType::DM, /*pollFinal=*/false, /*command=*/false);
    enterDisconnected(/*byPeer=*/true);
    return false;
}

void Ax25Connection::updateAdaptivePaclenOnRetry()
{
    if (!m_adaptivePaclenEnabled) {
        return;
    }
    m_cleanAckStreak = 0;
    if (m_retryCount >= 2 && m_effectivePaclen > kMinAdaptivePaclen) {
        const int next = std::max(kMinAdaptivePaclen, m_effectivePaclen / 2);
        if (next != m_effectivePaclen) {
            m_effectivePaclen = next;
            emit activity(QStringLiteral("Adaptive PACLEN reduced to %1 B (retries=%2)")
                .arg(m_effectivePaclen).arg(m_retryCount));
        }
    }
}

void Ax25Connection::updateAdaptivePaclenOnCleanAck()
{
    if (!m_adaptivePaclenEnabled) {
        return;
    }
    if (m_effectivePaclen >= transmitPaclen()) { return; }
    if (++m_cleanAckStreak >= kCleanAcksBeforePaclenGrow) {
        m_cleanAckStreak = 0;
        m_effectivePaclen = std::min(transmitPaclen(), m_effectivePaclen + kPaclenGrowStep);
        emit activity(QStringLiteral("Adaptive PACLEN increased to %1 B").arg(m_effectivePaclen));
    }
}

void Ax25Connection::clearReorderBuffer()
{
    for (int i = 0; i < 8; ++i) {
        m_rxReorderBuf[i].clear();
        m_rxReorderValid[i] = false;
    }
    m_srejSentMask = 0;
}

void Ax25Connection::drainReorderBuffer()
{
    while (m_rxReorderValid[m_vr]) {
        const QByteArray payload = std::move(m_rxReorderBuf[m_vr]);
        m_rxReorderBuf[m_vr].clear();
        m_rxReorderValid[m_vr] = false;
        m_srejSentMask &= static_cast<quint8>(~(1u << m_vr));
        ++m_stats.iRcvd;
        if (!payload.isEmpty()) {
            m_stats.infoBytesReceived += static_cast<quint64>(payload.size());
            emit dataReceived(payload);
        }
        m_vr = (m_vr + 1) % 8;
    }
}

qint64 Ax25Connection::sessionDurationMs() const
{
    if (m_sessionStartMs == 0)
        return 0;
    return m_clock.elapsed() - m_sessionStartMs;
}

void Ax25Connection::recordRttSample(int seq)
{
    // Karn's algorithm: a retransmitted frame's ack cannot be attributed to a
    // particular copy, so it tells us nothing about the true round trip. Using
    // it anyway would drag the estimate toward T1 and hide a mis-sized timer.
    // -1 means "no send stamp for this slot". A stamp of 0 is a real value (the
    // first frame of a session can land on elapsed()==0), and a round trip of
    // 0 ms is real too on a loopback or a same-tick test path, so neither may be
    // used as the sentinel.
    if (m_iFrameResent[seq] || m_iFrameSentMs[seq] < 0)
        return;

    const qint64 rtt = m_clock.elapsed() - m_iFrameSentMs[seq];
    if (rtt < 0)
        return;

    m_stats.rttLastMs = rtt;
    m_stats.rttSumMs += rtt;
    if (m_stats.rttSamples == 0) {
        m_stats.rttMinMs = rtt;
        m_stats.rttMaxMs = rtt;
    } else {
        m_stats.rttMinMs = std::min(m_stats.rttMinMs, rtt);
        m_stats.rttMaxMs = std::max(m_stats.rttMaxMs, rtt);
    }
    ++m_stats.rttSamples;

    // Jacobson / RFC 6298 smoothed RTT + variance (AX.25 v2.2 SRT/T1V analogue).
    // Start variance at 0.25*sample (not 0.5*sample) because initial T1 is
    // already model-calibrated; 0.5*sample inflates T1 to 3x RTT after 1 packet.
    const double sample = static_cast<double>(rtt);
    if (!m_srttInitialized) {
        m_srttMs = sample;
        m_rttVarMs = sample * 0.25;
        m_srttInitialized = true;
    } else {
        const double err = sample - m_srttMs;
        m_rttVarMs = 0.75 * m_rttVarMs + 0.25 * std::abs(err);
        m_srttMs = 0.875 * m_srttMs + 0.125 * sample;
    }

    if (m_adaptiveT1Enabled && !m_t1ManualOverride) {
        const int modelFloor = std::max(
            ax25::kAx25MinT1Ms,
            static_cast<int>(std::lround(expectedRoundTripMs() * 1.15)));
        const int rto = static_cast<int>(std::lround(m_srttMs + 4.0 * m_rttVarMs));
        const int adapted = std::clamp(rto, std::min(modelFloor, ax25::kAx25MaxT1Ms),
                                       ax25::kAx25MaxT1Ms);
        if (adapted != m_t1Ms) {
            m_t1Ms = adapted;
            if (!m_t2ManualOverride) {
                m_t2Ms = ax25::recommendedT2Ms(m_t1Ms, m_profile.baud);
            }
            if (!m_t3ManualOverride) {
                m_t3Ms = ax25::recommendedT3Ms(m_t1Ms);
            }
        }
    }

    qCInfo(lcAx25Link).noquote()
        << QStringLiteral("link rtt peer=%1 ns=%2 rttMs=%3 t1Ms=%4 headroomPct=%5 "
                          "avgRttMs=%6 srttMs=%7 rttVarMs=%8 samples=%9")
               .arg(m_remote.toString())
               .arg(seq)
               .arg(rtt)
               .arg(m_t1Ms)
               .arg(m_t1Ms > 0 ? (100 * (m_t1Ms - rtt)) / m_t1Ms : 0)
               .arg(m_stats.averageRttMs())
               .arg(static_cast<qint64>(std::lround(m_srttMs)))
               .arg(static_cast<qint64>(std::lround(m_rttVarMs)))
               .arg(m_stats.rttSamples);
}

QString Ax25Connection::sessionSummary() const
{
    const qint64 seconds = std::max<qint64>(1, sessionDurationMs() / 1000);
    const quint32 totalSent = m_stats.iSent + m_stats.iResent;
    return QStringLiteral(
        "durationS=%1 txBytes=%2 rxBytes=%3 throughputBps=%4 iSent=%5 iResent=%6 "
        "resentPct=%7 iRcvd=%8 iDropped=%9 iDuplicate=%19 rejSent=%10 rejRcvd=%11 "
        "t1Timeouts=%12 t3Polls=%13 rttMinMs=%14 rttAvgMs=%15 rttMaxMs=%16 samples=%17 "
        "t1Ms=%18")
        .arg(seconds)
        .arg(m_stats.infoBytesSent)
        .arg(m_stats.infoBytesReceived)
        .arg((m_stats.infoBytesSent + m_stats.infoBytesReceived) / seconds)
        .arg(m_stats.iSent)
        .arg(m_stats.iResent)
        .arg(totalSent > 0 ? (100 * m_stats.iResent) / totalSent : 0)
        .arg(m_stats.iRcvd)
        .arg(m_stats.iDropped)
        .arg(m_stats.rejSent)
        .arg(m_stats.rejRcvd)
        .arg(m_stats.t1Timeouts)
        .arg(m_stats.t3Polls)
        .arg(m_stats.rttMinMs)
        .arg(m_stats.averageRttMs())
        .arg(m_stats.rttMaxMs)
        .arg(m_stats.rttSamples)
        .arg(m_t1Ms)
        .arg(m_stats.iDuplicate);
}

void Ax25Connection::logSessionOpen()
{
    // The whole timing contract in one line. When a link then misbehaves, this
    // says immediately whether the settings were even physically plausible —
    // the failure that motivated all of this was a T1 shorter than our own
    // transmission, which no amount of channel analysis would have revealed.
    qCInfo(lcAx25Link).noquote()
        << QStringLiteral("link up peer=%1 local=%2 baud=%3 preambleFlags=%4 paclen=%5 "
                          "n2=%6 window=%7 t1Ms=%8 t2Ms=%9 t3Ms=%10 "
                          "modelIFrameMs=%11 modelRttMs=%12 via=%13")
               .arg(m_remote.toString(), m_local.toString())
               .arg(m_profile.baud)
               .arg(m_profile.preambleFlags)
               .arg(m_paclen)
               .arg(m_n2)
               .arg(m_window)
               .arg(m_t1Ms)
               .arg(m_t2Ms)
               .arg(m_t3Ms)
               .arg(expectedIFrameAirtimeMs())
               .arg(expectedRoundTripMs())
               .arg(m_via.isEmpty() ? QStringLiteral("direct")
                                    : QString::number(m_via.size()) + QStringLiteral(" hop(s)"));

    if (m_t1Ms < expectedRoundTripMs()) {
        // Impossible by construction, not merely tight: we cannot receive the
        // ack before T1 fires, so every frame will retransmit.
        qCWarning(lcAx25Link).noquote()
            << QStringLiteral("link T1_BELOW_MODEL peer=%1 t1Ms=%2 modelRttMs=%3 — "
                              "every I-frame will time out before the ack can arrive")
                   .arg(m_remote.toString())
                   .arg(m_t1Ms)
                   .arg(expectedRoundTripMs());
    }
}

void Ax25Connection::logSessionClose(bool byPeer)
{
    if (m_sessionStartMs == 0)
        return; // never reached Connected; nothing worth summarising
    qCInfo(lcAx25Link).noquote()
        << QStringLiteral("link down peer=%1 endedBy=%2 %3")
               .arg(m_remote.toString(),
                    byPeer ? QStringLiteral("peer") : QStringLiteral("local"),
                    sessionSummary());
}

void Ax25Connection::startT2()
{
    m_t2BusyDeferrals = 0;
    m_t2->start(m_t2Ms);
}

void Ax25Connection::stopT2()
{
    m_t2BusyDeferrals = 0;
    m_t2->stop();
}

void Ax25Connection::onT2Timeout()
{
    // If the peer is actively transmitting the next frame of a burst, defer
    // emitting an intermediate RR/REJ rather than queuing a redundant ack.
    constexpr int kMaxT2BusyDeferrals = 8; // up to 2.0 s extra burst guard
    constexpr int kT2BusyDeferMs = 250;
    if (m_state == State::Connected && (m_rejPending || m_ackPending)
        && m_channelBusyProvider && m_channelBusyProvider()
        && m_t2BusyDeferrals < kMaxT2BusyDeferrals) {
        ++m_t2BusyDeferrals;
        m_t2->start(kT2BusyDeferMs);
        return;
    }
    m_t2BusyDeferrals = 0;

    // The peer's burst has gone idle; emit either a deferred REJ/SREJ or a
    // single coalesced RR acknowledgement.
    if (m_state == State::Connected && m_rejPending) {
        sendReject(/*pollFinal=*/false);
    } else if (m_state == State::Connected && m_ackPending) {
        ++m_stats.t2Acks;
        sendAck(/*pollFinal=*/false);
    }
    // The burst is over and we owe nothing: start watching for a silent peer.
    armT3IfIdle();
}

void Ax25Connection::sendReject(bool pollFinal)
{
    m_rejPending = false;
    stopT2();
    const bool holdsLaterFrames = std::any_of(std::begin(m_rxReorderValid),
                                              std::end(m_rxReorderValid),
                                              [](bool valid) { return valid; });
    if (m_srejNegotiated && holdsLaterFrames && (m_srejSentMask & (1u << m_vr)) == 0) {
        sendSrejFor(m_vr, pollFinal);
        return;
    }
    m_rejectSent = true;
    sendSupervisory(FrameType::REJ, pollFinal, /*command=*/false);
}

void Ax25Connection::sendPollReply()
{
    if (m_rejPending) {
        sendReject(/*pollFinal=*/true);
    } else if (m_srejNegotiated && (m_srejSentMask & (1u << m_vr)) != 0) {
        sendSrejFor(m_vr, /*pollFinal=*/true);
    } else {
        sendSupervisory(m_rejectSent ? FrameType::REJ : FrameType::RR,
                        /*pollFinal=*/true, /*command=*/false);
    }
}

void Ax25Connection::ackPiggybacked()
{
    m_ackPending = false;
    if (!m_rejPending) { // an I-frame can't carry the reject, so T2 still sends it
        stopT2();
    }
}

void Ax25Connection::sendAck(bool pollFinal)
{
    stopT2();
    m_ackPending = false;
    sendSupervisory(FrameType::RR, pollFinal, /*command=*/false);
}

QVector<Address> Ax25Connection::reverseViaPath(const QVector<Address>& via)
{
    QVector<Address> reversed;
    reversed.reserve(via.size());
    for (int i = via.size() - 1; i >= 0; --i) {
        Address hop = via.at(i);
        hop.hasBeenRepeated = false;
        reversed.append(hop);
    }
    return reversed;
}

QByteArray Ax25Connection::transmit(Frame frame)
{
    return transmitWithVia(std::move(frame), m_via);
}

QByteArray Ax25Connection::transmitWithVia(Frame frame, const QVector<Address>& via)
{
    if (frame.type == FrameType::I) {
        ++m_stats.iSent;
    } else if (frame.type == FrameType::REJ) {
        ++m_stats.rejSent;
    } else if (frame.type == FrameType::SREJ) {
        ++m_stats.srejSent;
    }
    frame.via = via; // attach the digipeater path (H=0, not yet repeated)
    emit activity(QStringLiteral("TX %1 %2>%3%4%5")
        .arg(ax25::frameTypeName(frame.type),
             frame.src.toString(),
             frame.dest.toString(),
             frame.type == FrameType::I
                 ? QStringLiteral(" NS=%1 NR=%2").arg(frame.ns).arg(frame.nr)
                 : (frame.type == FrameType::RR || frame.type == FrameType::RNR
                    || frame.type == FrameType::REJ || frame.type == FrameType::SREJ)
                       ? QStringLiteral(" NR=%1").arg(frame.nr)
                       : QString(),
             frame.pollFinal ? QStringLiteral(" P/F") : QString()));
    const QByteArray raw = frame.encode();
    emit sendFrame(raw);
    return raw;
}

QByteArray Ax25Connection::sendUFrame(FrameType type, bool pollFinal, bool command)
{
    return transmit(Frame::makeU(m_remote, m_local, type, pollFinal, command));
}

QByteArray Ax25Connection::sendSupervisory(FrameType type, bool pollFinal, bool command)
{
    return transmit(Frame::makeS(m_remote, m_local, type, m_vr, pollFinal, command));
}

void Ax25Connection::sendSrejFor(int seq, bool pollFinal)
{
    const int target = seq & 7;
    m_srejSentMask |= static_cast<quint8>(1u << target);
    transmit(Frame::makeS(m_remote, m_local, FrameType::SREJ, target, pollFinal, /*command=*/false));
}

void Ax25Connection::sendXidFrame(bool pollFinal, bool command)
{
    ax25::XidParams params;
    params.halfDuplex = true;
    params.rejSupported = true;
    params.srejSupported = command || m_srejNegotiated;
    params.mod8 = true;
    params.mod128 = false;
    params.rxPaclenBytes = m_paclen;
    // Our receive buffer is independent of the half-duplex TX limit.
    params.rxWindow = selectiveWindow();
    params.t1Ms = m_t1Ms;
    params.n2Retries = m_n2;

    Frame xid = Frame::makeU(m_remote, m_local, FrameType::XID, pollFinal, command);
    xid.info = ax25::encodeXidInfo(params);
    ++m_stats.xidExchanges;
    transmit(std::move(xid));
}

void Ax25Connection::sendXidNegotiation()
{
    if (m_state != State::Connected || !m_remote.isValid()) {
        return;
    }
    sendXidFrame(/*pollFinal=*/true, /*command=*/true);
}

void Ax25Connection::enterConnected(const Address& peer)
{
    m_remote = peer;
    m_state = State::Connected;
    m_vs = m_vr = m_va = 0;
    m_retryCount = 0;
    m_recoveryRounds = 0;
    m_rnrPollCount = 0;
    m_peerBusy = false;
    m_ackPending = false;
    m_rejPending = false;
    m_rejectSent = false;
    m_timerRecovery = false;
    m_srejNegotiated = false;
    m_srttMs = 0.0;
    m_rttVarMs = 0.0;
    m_srttInitialized = false;
    m_peerPaclen = 256;
    m_peerWindow = 7;
    m_effectivePaclen = m_paclen;
    m_cleanAckStreak = 0;
    m_lastTxStartedMs = -1;
    m_t1PendingTx = false;
    m_stats = Stats{}; // fresh telemetry for this session
    m_sendBuffer.clear();
    clearReorderBuffer();
    for (bool& valid : m_iFrameValid) {
        valid = false;
    }
    for (qint64& sentMs : m_iFrameSentMs) {
        sentMs = -1;
    }
    for (bool& resent : m_iFrameResent) {
        resent = false;
    }
    m_sessionStartMs = m_clock.elapsed();
    stopT1();
    stopT2();
    syncTimersForHopCount();
    logSessionOpen();
    emit activity(QStringLiteral("Connected to %1").arg(peer.toString()));
    emit connected(peer);
    // Nothing is in flight yet, so start watching for a peer that goes quiet.
    armT3IfIdle();
}

void Ax25Connection::enterDisconnected(bool byPeer)
{
    const Address peer = m_remote;
    logSessionClose(byPeer);
    stopT1();
    stopT2();
    stopT3();
    m_state = State::Disconnected;
    m_sessionStartMs = 0;
    m_sendBuffer.clear();
    clearReorderBuffer();
    for (bool& valid : m_iFrameValid) {
        valid = false;
    }
    for (qint64& sentMs : m_iFrameSentMs) {
        sentMs = -1;
    }
    for (bool& resent : m_iFrameResent) {
        resent = false;
    }
    m_vs = m_vr = m_va = 0;
    m_retryCount = 0;
    m_recoveryRounds = 0;
    m_rnrPollCount = 0;
    m_peerBusy = false;
    m_ackPending = false;
    m_rejPending = false;
    m_rejectSent = false;
    m_timerRecovery = false;
    m_srejNegotiated = false;
    m_srttMs = 0.0;
    m_rttVarMs = 0.0;
    m_srttInitialized = false;
    m_peerPaclen = 256;
    m_peerWindow = 7;
    m_effectivePaclen = m_paclen;
    m_cleanAckStreak = 0;
    m_lastTxStartedMs = -1;
    m_t1PendingTx = false;
    m_remote = Address{};
    m_via.clear();
    syncTimersForHopCount();
    m_local = m_primary; // back to answering on either address when idle
    emit activity(QStringLiteral("Disconnected from %1 (%2)")
        .arg(peer.toString(), byPeer ? QStringLiteral("by peer") : QStringLiteral("local")));
    emit disconnected(peer, byPeer);
}

void Ax25Connection::connectTo(const Address& peer, const QVector<Address>& via)
{
    if (m_state != State::Disconnected || !peer.isValid()) {
        return;
    }
    m_via.clear();
    for (Address hop : via) { // freshly-keyed: none repeated yet
        hop.hasBeenRepeated = false;
        m_via.append(hop);
    }
    syncTimersForHopCount();
    m_local = m_primary; // outbound calls always go out under our primary address
    m_remote = peer;
    m_state = State::Connecting;
    m_vs = m_vr = m_va = 0;
    m_retryCount = 0;
    m_recoveryRounds = 0;
    m_rnrPollCount = 0;
    m_peerBusy = false;
    m_timerRecovery = false;
    m_srejNegotiated = false;
    m_sendBuffer.clear();
    clearReorderBuffer();
    for (bool& valid : m_iFrameValid) {
        valid = false;
    }
    emit activity(QStringLiteral("Connecting to %1").arg(peer.toString()));
    startT1(sendUFrame(FrameType::SABM, /*pollFinal=*/true, /*command=*/true));
}

void Ax25Connection::onFrameReceived(const Frame& frame)
{
    // Only react to frames addressed to us. While idle we answer on either the
    // primary or the (optional) vanity alias; latch onto whichever the caller
    // dialed so every response in the session uses that address. While in a
    // session, only the dialed address matches.
    if (m_state == State::Disconnected) {
        if (frame.dest == m_primary) {
            m_local = m_primary;
        } else if (m_alias.isValid() && frame.dest == m_alias) {
            m_local = m_alias;
        } else {
            return;
        }
    } else if (frame.dest != m_local) {
        return;
    }

    emit activity(QStringLiteral("RX %1 %2>%3%4")
        .arg(ax25::frameTypeName(frame.type),
             frame.src.toString(),
             frame.dest.toString(),
             frame.type == FrameType::I
                 ? QStringLiteral(" NS=%1 NR=%2").arg(frame.ns).arg(frame.nr)
                 : QString()));

    // Peer isolation: while in any non-Disconnected state, never let a third
    // party's frames corrupt V(A)/V(R), inject data, hijack Connecting, or
    // tear down an active session. Politely refuse connect/data requests with
    // DM routed back along the caller's reversed digipeater path.
    if (m_state != State::Disconnected && frame.src != m_remote) {
        if (frame.type == FrameType::SABM || frame.type == FrameType::SABME
            || frame.type == FrameType::DISC || frame.type == FrameType::I) {
            transmitWithVia(Frame::makeU(frame.src, m_local, FrameType::DM,
                                         frame.pollFinal, /*command=*/false),
                            reverseViaPath(frame.via));
            emit activity(QStringLiteral("Refused %1 %2 (busy with %3)")
                .arg(ax25::frameTypeName(frame.type), frame.src.toString(), m_remote.toString()));
        }
        return;
    }

    // Lost-UA recovery: while awaiting our SABM's UA, a connected-mode frame
    // from our peer with N(R)==0 (we have sent zero I-frames) proves it
    // accepted our SABM; adopt the link rather than resetting the peer with
    // another SABM. Requiring frame.nr == 0 prevents stale frames from a prior
    // session from falsely adopting a desynchronized link.
    if (m_state == State::Connecting && frame.src == m_remote && frame.nr == 0
        && (frame.type == FrameType::I || frame.type == FrameType::RR
            || frame.type == FrameType::RNR || frame.type == FrameType::REJ
            || frame.type == FrameType::SREJ)) {
        emit activity(QStringLiteral("Adopting link to %1 (UA lost; peer already connected)")
            .arg(m_remote.toString()));
        stopT1();
        enterConnected(m_remote);
    }

    const bool wasT1Active = m_t1->isActive();

    switch (frame.type) {
    case FrameType::SABM: {
        // Accept (new connect or reconnect from same peer). Reverse any inbound
        // digipeater path so UA and all session replies return through the digis.
        m_remote = frame.src;
        m_via = reverseViaPath(frame.via);
        transmit(Frame::makeU(m_remote, m_local, FrameType::UA,
                              frame.pollFinal, /*command=*/false));
        enterConnected(frame.src);
        break;
    }
    case FrameType::SABME: {
        // A v2.2 peer asking for mod-128. Refuse promptly with DM along the
        // reversed digipeater path so the caller falls back to SABM immediately.
        transmitWithVia(Frame::makeU(frame.src, m_local, FrameType::DM,
                                     frame.pollFinal, /*command=*/false),
                        reverseViaPath(frame.via));
        emit activity(QStringLiteral("Refused SABME from %1 (mod-128 unsupported; "
                                     "peer should retry with SABM)")
            .arg(frame.src.toString()));
        qCInfo(lcAx25Link).noquote()
            << QStringLiteral("link sabme-refused peer=%1 — answered DM to force v2.0 fallback")
                   .arg(frame.src.toString());
        break;
    }
    case FrameType::DISC: {
        if (m_state != State::Disconnected) {
            sendUFrame(FrameType::UA, frame.pollFinal, /*command=*/false);
            enterDisconnected(/*byPeer=*/true);
        } else {
            transmitWithVia(Frame::makeU(frame.src, m_local, FrameType::DM,
                                         frame.pollFinal, /*command=*/false),
                            reverseViaPath(frame.via));
        }
        break;
    }
    case FrameType::UA: {
        if (m_state == State::Connecting) {
            m_retryCount = 0;
            stopT1();
            enterConnected(m_remote); // our SABM was accepted
        } else if (m_state == State::Disconnecting) {
            m_retryCount = 0;
            enterDisconnected(/*byPeer=*/false);
        }
        break;
    }
    case FrameType::DM: {
        if (m_state == State::Connecting) {
            emit activity(QStringLiteral("Connect refused by %1 (DM)").arg(m_remote.toString()));
            emit connectFailed(m_remote, QStringLiteral("refused (DM)"));
            enterDisconnected(/*byPeer=*/true);
        } else if (m_state != State::Disconnected) {
            enterDisconnected(/*byPeer=*/true);
        }
        break;
    }
    case FrameType::I: {
        if (m_state != State::Connected) {
            transmitWithVia(Frame::makeU(frame.src, m_local, FrameType::DM,
                                         frame.pollFinal, /*command=*/false),
                            reverseViaPath(frame.via));
            break;
        }
        ackUpTo(frame.nr);
        if (outstanding() == 0 && wasT1Active) {
            // Peer answered our T3 idle-link poll with live traffic.
            m_retryCount = 0;
            m_timerRecovery = false;
            m_rnrPollCount = 0;
        }
        if (frame.ns == m_vr) {
            // In-sequence: accept, advance V(R), and drain any contiguous
            // out-of-sequence frames already retained in our reorder buffer.
            ++m_stats.iRcvd;
            m_rxReorderBuf[m_vr].clear();
            m_rxReorderValid[m_vr] = false;
            m_srejSentMask &= static_cast<quint8>(~(1u << m_vr));
            if (!frame.info.isEmpty()) {
                m_stats.infoBytesReceived += static_cast<quint64>(frame.info.size());
                emit dataReceived(frame.info);
            }
            m_vr = (m_vr + 1) % 8;
            drainReorderBuffer();

            // Check whether another gap still sits ahead of the new V(R).
            bool hasBufferedAhead = false;
            for (int off = 1; off <= 3; ++off) {
                if (m_rxReorderValid[(m_vr + off) % 8]) {
                    hasBufferedAhead = true;
                    break;
                }
            }
            m_rejectSent = false;
            m_rejPending = false;
            if (!hasBufferedAhead) {
                m_srejSentMask = 0;
                m_ackPending = true;
                pumpOutbound();
                if (m_ackPending) {
                    if (frame.pollFinal) {
                        sendAck(/*pollFinal=*/true);
                    } else {
                        startT2();
                    }
                }
            } else {
                // Another missing frame precedes already-buffered data.
                m_ackPending = false;
                if (frame.pollFinal || !m_deferUnpolledReject) {
                    stopT2();
                    if (m_srejNegotiated && (m_srejSentMask & (1u << m_vr)) == 0) {
                        sendSrejFor(m_vr, /*pollFinal=*/frame.pollFinal);
                    } else {
                        m_rejectSent = true;
                        sendSupervisory(FrameType::REJ, /*pollFinal=*/frame.pollFinal,
                                        /*command=*/false);
                    }
                } else {
                    m_rejPending = true;
                    startT2();
                }
            }
        } else if (isDuplicateIFrame(frame.ns)) {
            // Re-ack a poll immediately. Unpolled go-back-N copies can still
            // be mid-burst, so allow the usual piggyback or T2 response.
            ++m_stats.iDuplicate;
            emit activity(QStringLiteral("Duplicate I NS=%1 (ack lost) — re-acking N(R)=%2")
                .arg(frame.ns).arg(m_vr));
            m_ackPending = true;
            if (m_rejPending && frame.pollFinal) {
                m_ackPending = false; // the reject's N(R) acknowledges too
                sendPollReply();
            }
            pumpOutbound();
            if (m_ackPending) {
                if (frame.pollFinal) {
                    sendAck(/*pollFinal=*/true);
                } else {
                    startT2();
                }
            }
        } else {
            // AX.25 §4.4.2. In go-back-N a stale replay five places behind
            // V(R) looks three ahead. Never save that copy for a future wrap.
            const int slot = frame.ns & 7;
            const int distance = (slot - m_vr + 8) % 8;
            const bool selective = m_srejNegotiated && distance > 0
                && distance < selectiveWindow();
            if (selective && !m_rxReorderValid[slot]) {
                m_rxReorderBuf[slot] = frame.info;
                m_rxReorderValid[slot] = true;
                ++m_stats.iBuffered;
            } else {
                ++m_stats.iDropped;
            }

            m_ackPending = false;
            if (selective) {
                if ((m_srejSentMask & (1u << m_vr)) == 0) {
                    if (frame.pollFinal || !m_deferUnpolledReject) {
                        m_rejPending = false;
                        stopT2();
                        sendSrejFor(m_vr, /*pollFinal=*/frame.pollFinal);
                    } else {
                        m_rejPending = true;
                        startT2();
                    }
                }
            } else if (!m_rejectSent) {
                if (frame.pollFinal || !m_deferUnpolledReject) {
                    m_rejectSent = true;
                    m_rejPending = false;
                    stopT2();
                    sendSupervisory(FrameType::REJ, /*pollFinal=*/frame.pollFinal,
                                    /*command=*/false);
                } else {
                    // Unpolled mid-burst gap on half-duplex: defer REJ until
                    // either P=1 arrives or T2 detects burst idle.
                    m_rejPending = true;
                    startT2();
                }
            }
        }
        break;
    }
    case FrameType::RR: {
        if (m_state != State::Connected) {
            break;
        }
        ++m_stats.rrRcvd;
        const bool wasPeerBusy = m_peerBusy;
        const bool wasTimerRecovery = m_timerRecovery;
        m_peerBusy = false;

        // AX.25 v1.x frames carry identical C-bits and decode with isV1=true.
        // Treat a polled v1.x RR arriving while T1 is active as an F=1 response
        // so we do not ping-pong a spurious RR(F=1) back at legacy TNCs.
        const bool isFinalResponse =
            (!frame.command && frame.pollFinal) || (frame.isV1 && frame.pollFinal && wasT1Active);
        const bool isCommandPoll = frame.command && frame.pollFinal && !isFinalResponse;

        ackUpTo(frame.nr);
        if (outstanding() == 0 && wasT1Active) {
            m_retryCount = 0;
            m_timerRecovery = false;
            m_rnrPollCount = 0;
        }

        if (isCommandPoll) {
            sendPollReply();
        }

        if (outstanding() > 0 && ((wasTimerRecovery && isFinalResponse) || wasPeerBusy)) {
            // Peer confirmed live and missing from V(A) (or cleared RNR busy):
            // retransmit unacked frames now without resetting retry budget on
            // zero N(R) progress.
            if (wasPeerBusy && !beginRecovery(QStringLiteral("RNR/RR"))) { break; }
            m_timerRecovery = false;
            retransmitUnacked();
        } else {
            pumpOutbound();
        }
        break;
    }
    case FrameType::RNR: {
        if (m_state != State::Connected) {
            break;
        }
        ++m_stats.rnrRcvd;
        const bool isFinalResponse =
            (!frame.command && frame.pollFinal) || (frame.isV1 && frame.pollFinal && wasT1Active);
        const bool isCommandPoll = frame.command && frame.pollFinal && !isFinalResponse;

        m_peerBusy = true;
        ackUpTo(frame.nr);
        if (isCommandPoll) {
            sendPollReply();
        }
        if (isFinalResponse && wasT1Active) {
            // Peer answered our busy probe; tolerate temporary RNR up to 2*N2 rounds.
            if (++m_rnrPollCount <= m_n2 * 2) {
                m_retryCount = 0;
            }
        }
        // Keep polling the busy peer via T1 whenever we have outstanding frames
        // or queued data, so a lost clearing RR cannot stall us until T3.
        if (outstanding() > 0 || !m_sendBuffer.isEmpty()) {
            if (!m_t1->isActive() || isFinalResponse) {
                startT1();
            }
        }
        break;
    }
    case FrameType::REJ: {
        if (m_state != State::Connected) {
            break;
        }
        ++m_stats.rejRcvd;
        const bool isCommandPoll = frame.command && frame.pollFinal && !frame.isV1;
        m_peerBusy = false;
        m_timerRecovery = false;
        ackUpTo(frame.nr);
        if (!beginRecovery(QStringLiteral("REJ"))) { break; }
        ++m_stats.rejRecoveries;
        updateAdaptivePaclenOnRetry();
        if (outstanding() > 0) {
            retransmitUnacked();
        } else {
            if (isCommandPoll) {
                sendPollReply();
            }
            pumpOutbound();
        }
        break;
    }
    case FrameType::SREJ: {
        if (m_state != State::Connected) {
            break;
        }
        ++m_stats.srejRcvd;
        m_peerBusy = false;
        m_timerRecovery = false;
        // Per AX.25 v2.2 §4.3.2.4, SREJ with P/F=1 also acknowledges all
        // frames prior to N(R).
        if (frame.pollFinal) {
            ackUpTo(frame.nr);
        }
        if (!beginRecovery(QStringLiteral("SREJ"))) { break; }
        ++m_stats.rejRecoveries;
        updateAdaptivePaclenOnRetry();
        if (!retransmitSingle(frame.nr, frame.pollFinal)) {
            if (frame.command && frame.pollFinal && !frame.isV1) {
                sendPollReply();
            }
            pumpOutbound();
        }
        break;
    }
    case FrameType::XID: {
        ++m_stats.xidExchanges;
        const auto params = ax25::decodeXidInfo(frame.info);
        if (!params || m_state != State::Connected) { break; }
        const int oldWindow = selectiveWindow();
        if (params->rxWindow > 0 && params->rxWindow <= 7) {
            m_peerWindow = params->rxWindow;
        }
        if (params->hdlcOptionsPresent) {
            m_srejNegotiated = params->srejSupported && params->mod8;
        }
        if (!m_srejNegotiated || selectiveWindow() < oldWindow) {
            clearReorderBuffer();
        }
        if (params->rxPaclenBytes > 0) {
            m_peerPaclen = std::min(256, params->rxPaclenBytes);
            m_effectivePaclen = std::min(m_effectivePaclen, transmitPaclen());
        }
        if (frame.command) {
            sendXidFrame(/*pollFinal=*/frame.pollFinal, /*command=*/false);
        }
        break;
    }
    case FrameType::TEST: {
        if (frame.command) {
            Frame reply = Frame::makeU(frame.src, m_local, FrameType::TEST,
                                       frame.pollFinal, /*command=*/false);
            reply.info = frame.info;
            transmitWithVia(std::move(reply),
                            m_state == State::Disconnected ? reverseViaPath(frame.via) : m_via);
        }
        break;
    }
    case FrameType::FRMR: {
        ++m_stats.frmrRcvd;
        // Protocol error reported by peer: re-establish by tearing down.
        if (m_state != State::Disconnected) {
            sendUFrame(FrameType::DM, /*pollFinal=*/false, /*command=*/false);
            enterDisconnected(/*byPeer=*/true);
        }
        break;
    }
    case FrameType::UI:
    case FrameType::Unknown:
        break; // UI handled elsewhere (beacons / monitor); ignore here.
    }

    // Safety net: never sit idle with data still queued (unless peer is busy).
    if (m_state == State::Connected && !m_peerBusy
        && !m_sendBuffer.isEmpty() && outstanding() < transmitWindow()) {
        pumpOutbound();
    }

    // Single choke point for idle detection: every state change reachable from
    // the air arrives through this switch, so arming here catches them all
    // (including the transitions that end the session, where it stops T3).
    armT3IfIdle();
}

void Ax25Connection::ackUpTo(int nr)
{
    nr &= 7;
    // A valid N(R) acknowledges somewhere in [V(A), V(S)]. Reject an N(R) that
    // claims frames we never sent — applying it would walk V(A) past V(S) around
    // the mod-8 ring and corrupt the send window.
    const int toAck = (nr - m_va + 8) % 8;
    if (toAck > outstanding()) {
        ++m_stats.invalidNr;
        emit activity(QStringLiteral("Ignoring invalid N(R)=%1 (V(A)=%2 V(S)=%3)")
            .arg(nr).arg(m_va).arg(m_vs));
        return;
    }
    // Free acknowledged I-frame slots in the range [V(A), nr).
    while (m_va != nr) {
        const bool cleanFirstTry = !m_iFrameResent[m_va];
        recordRttSample(m_va);
        if (cleanFirstTry) {
            updateAdaptivePaclenOnCleanAck();
        }
        m_iFrameValid[m_va] = false;
        m_iFrameSentMs[m_va] = -1;
        m_iFrameResent[m_va] = false;
        m_sentIFrames[m_va].clear();
        m_va = (m_va + 1) % 8;
    }
    // The window actually moved: the peer received something new. That is the
    // one unambiguous proof of progress, and clears retry/REJ counters.
    if (toAck > 0) {
        noteLinkProgress();
    }
    if (outstanding() == 0) {
        // T1 also polls a busy peer that still has data coming from us.
        if (!m_peerBusy || m_sendBuffer.isEmpty()) {
            stopT1();
        }
    } else if (toAck > 0 && !m_t1PendingTx) {
        // Only a real acknowledgement re-arms T1; stale N(R) must never postpone it.
        startT1();
    }
    armT3IfIdle();
}

void Ax25Connection::sendData(const QByteArray& data)
{
    if (m_state != State::Connected || data.isEmpty()) {
        return;
    }
    m_sendBuffer.append(data);
    if (m_peerBusy) {
        if (!m_t1->isActive()) {
            startT1(); // poll busy peer rather than sitting silent until T3
        }
        return;
    }
    pumpOutbound();
}

void Ax25Connection::pumpOutbound()
{
    if (m_state != State::Connected || m_peerBusy) {
        return;
    }
    while (!m_sendBuffer.isEmpty() && outstanding() < transmitWindow()) {
        const int segLimit = m_adaptivePaclenEnabled
            ? std::min(m_effectivePaclen, transmitPaclen()) : transmitPaclen();
        const QByteArray segment = m_sendBuffer.left(segLimit);
        m_sendBuffer.remove(0, segment.size());
        const int ns = m_vs;
        // Poll on the frame that fills the window or empties our buffer (for the
        // default window=1, that's every frame). P=1 obliges the half-duplex peer
        // to acknowledge immediately rather than deferring its ack.
        const bool poll = m_sendBuffer.isEmpty() || (outstanding() + 1) >= transmitWindow();
        Frame iFrame = Frame::makeI(m_remote, m_local, ns, m_vr,
                                    /*pollFinal=*/poll, segment);
        m_iFrameValid[ns] = true;
        // First transmission of this slot — the only stamp that yields a usable
        // round-trip sample (see recordRttSample / Karn's algorithm).
        m_iFrameSentMs[ns] = m_clock.elapsed();
        m_iFrameResent[ns] = false;
        m_stats.infoBytesSent += static_cast<quint64>(segment.size());
        m_vs = (m_vs + 1) % 8;
        // Store the exact bytes sent (digipeater path included) for retransmit.
        m_sentIFrames[ns] = transmit(iFrame);
        // The I-frame carries N(R) = V(R), so it acknowledges everything we have
        // received — no separate RR needed.
        ackPiggybacked();
        startT1(m_sentIFrames[ns]);
    }
}

void Ax25Connection::retransmitUnacked()
{
    // Resend every unacknowledged I-frame, polling on the last to solicit an ack.
    int seq = m_va;
    int count = outstanding();
    int sent = 0;
    QByteArray lastQueued;
    while (count-- > 0) {
        if (m_iFrameValid[seq]) {
            QByteArray raw = m_sentIFrames[seq];
            // Update N(R) and set poll on the final retransmitted frame.
            auto decoded = Frame::decode(raw);
            if (decoded) {
                decoded->nr = m_vr;
                decoded->pollFinal = (count == 0);
                raw = decoded->encode();
                m_sentIFrames[seq] = raw;
            }
            lastQueued = raw;
            emit sendFrame(raw);
            ++sent;
            ++m_stats.iResent;
            // Poison this slot's RTT sample: once two copies are on the air we
            // cannot tell which one an ack answers (Karn's algorithm).
            m_iFrameResent[seq] = true;
        }
        seq = (seq + 1) % 8;
    }
    if (sent == 0) {
        // Nothing to resend; poll the peer to checkpoint.
        lastQueued = sendSupervisory(FrameType::RR, /*pollFinal=*/true, /*command=*/true);
    } else {
        // Retransmitted I-frames carry updated N(R) = V(R), so cancel any
        // deferred standalone RR that would otherwise collide on half-duplex.
        ackPiggybacked();
    }
    emit activity(QStringLiteral("T1 retransmit (%1 frame(s), try %2/%3)")
        .arg(sent).arg(m_retryCount).arg(m_n2));
    startT1(lastQueued);
}

bool Ax25Connection::retransmitSingle(int seq, bool pollFinal)
{
    seq &= 7;
    const int offset = (seq - m_va + 8) % 8;
    if (offset >= outstanding() || !m_iFrameValid[seq]) {
        return false;
    }
    QByteArray raw = m_sentIFrames[seq];
    auto decoded = Frame::decode(raw);
    if (decoded) {
        decoded->nr = m_vr;
        decoded->pollFinal = pollFinal;
        raw = decoded->encode();
        m_sentIFrames[seq] = raw;
    }
    emit sendFrame(raw);
    ++m_stats.iResent;
    m_iFrameResent[seq] = true;
    ackPiggybacked();
    emit activity(QStringLiteral("SREJ retransmit NS=%1 (try %2/%3)")
        .arg(seq).arg(m_retryCount).arg(m_n2));
    startT1(raw);
    return true;
}

void Ax25Connection::onT1Timeout()
{
    if (m_state == State::Disconnected) {
        return;
    }
    m_t1PendingTx = false;
    ++m_stats.t1Timeouts;

    // The diagnostic that tells a mis-sized timer apart from a bad channel. If
    // the round trips we have actually measured are longer than T1, no channel
    // improvement can help — the timer fires before the ack can physically
    // arrive, which is precisely how HF connected mode was broken.
    const qint64 avgRtt = m_stats.averageRttMs();
    const bool t1TooShort = (m_stats.rttSamples > 0 && avgRtt >= m_t1Ms)
        || m_t1Ms < expectedRoundTripMs();
    qCInfo(lcAx25Link).noquote()
        << QStringLiteral("link t1-expired peer=%1 state=%2 t1Ms=%3 retry=%4/%5 "
                          "outstanding=%6 avgRttMs=%7 samples=%8 modelRttMs=%9%10")
               .arg(m_remote.toString())
               .arg(m_state == State::Connecting ? QStringLiteral("connecting")
                    : m_state == State::Disconnecting ? QStringLiteral("disconnecting")
                                                      : QStringLiteral("connected"))
               .arg(m_t1Ms)
               .arg(m_retryCount)
               .arg(m_n2)
               .arg(outstanding())
               .arg(avgRtt)
               .arg(m_stats.rttSamples)
               .arg(expectedRoundTripMs())
               .arg(t1TooShort ? QStringLiteral(" T1_TOO_SHORT") : QString());

    if (m_retryCount >= m_n2) {
        if (m_state == State::Connecting) {
            emit activity(QStringLiteral("Connect failed: no response from %1 after %2 retries")
                .arg(m_remote.toString()).arg(m_n2));
            emit connectFailed(m_remote, QStringLiteral("no response"));
            enterDisconnected(/*byPeer=*/true);
            return;
        }
        emit activity(QStringLiteral("Link failure: no response after %1 retries").arg(m_n2));
        if (m_state == State::Connected || m_state == State::Disconnecting) {
            sendUFrame(FrameType::DM, /*pollFinal=*/false, /*command=*/false);
            enterDisconnected(/*byPeer=*/true);
        }
        return;
    }
    ++m_retryCount;

    if (m_state == State::Connecting) {
        emit activity(QStringLiteral("SABM retry %1/%2").arg(m_retryCount).arg(m_n2));
        startT1(sendUFrame(FrameType::SABM, /*pollFinal=*/true, /*command=*/true));
        return;
    }

    if (m_state == State::Disconnecting) {
        startT1(sendUFrame(FrameType::DISC, /*pollFinal=*/true, /*command=*/true));
        return;
    }

    // Peer reported RNR (busy): never blast I-frames; poll with RR(P=1) to
    // check whether the busy condition cleared.
    if (m_peerBusy) {
        startT1(sendSupervisory(FrameType::RR, /*pollFinal=*/true, /*command=*/true));
        return;
    }

    if (outstanding() > 0) {
        updateAdaptivePaclenOnRetry();
        // AX.25 v2.2 State 4 (Timer Recovery): send a short RR(P=1) checkpoint
        // probe first only when resending would cost meaningful airtime (a
        // multi-frame window or >= 64 B I-frame payload). For a single short
        // command (< 64 B like "r 20326"), retransmitting the I-frame directly
        // with P=1 both polls the peer and delivers the command in one burst.
        constexpr int kMinPayloadBytesForTimerRecoveryProbe = 64;
        int unackedPayloadBytes = 0;
        for (int i = 0; i < outstanding(); ++i) {
            const int seq = (m_va + i) % 8;
            if (m_iFrameValid[seq]) {
                const auto decoded = Frame::decode(m_sentIFrames[seq]);
                if (decoded) {
                    unackedPayloadBytes += decoded->info.size();
                }
            }
        }
        const bool worthProbing =
            (outstanding() > 1) || (unackedPayloadBytes >= kMinPayloadBytesForTimerRecoveryProbe);
        if (m_timerRecoveryEnabled && worthProbing && !m_timerRecovery) {
            m_timerRecovery = true;
            ++m_stats.timerRecoveryPolls;
            emit activity(QStringLiteral("Timer recovery probe RR(P=1) (try %1/%2)")
                .arg(m_retryCount).arg(m_n2));
            startT1(sendSupervisory(FrameType::RR, /*pollFinal=*/true, /*command=*/true));
            return;
        }
        m_timerRecovery = false;
    }
    retransmitUnacked();
}

void Ax25Connection::disconnect()
{
    if (m_state == State::Disconnected)
        return;

    // A second disconnect request while we are ALREADY tearing down means the
    // operator wants out now — not a politer retry. The old code restarted the
    // teardown unconditionally, including `m_retryCount = 0`, so every press of
    // BYE handed the DISC retransmissions a fresh N2 budget: the command that
    // was supposed to stop the transmissions was the thing keeping them going.
    // Drop the link silently instead (enterDisconnected() sends nothing).
    if (m_state == State::Disconnecting) {
        emit activity(QStringLiteral(
            "Disconnect forced — dropping the link without waiting for a UA"));
        enterDisconnected(/*byPeer=*/false);
        return;
    }

    m_state = State::Disconnecting;
    m_retryCount = 0;
    m_sendBuffer.clear();
    startT1(sendUFrame(FrameType::DISC, /*pollFinal=*/true, /*command=*/true));
}

void Ax25Connection::reset()
{
    if (m_state != State::Disconnected) {
        enterDisconnected(/*byPeer=*/false);
    } else {
        stopT1();
        stopT2();
        stopT3();
    }
}

} // namespace AetherSDR
