#include "core/backends/anan/P2Client.h"

#include <QLoggingCategory>
#include <QNetworkDatagram>
#include <QStringList>
#include <QTimer>
#include <QUdpSocket>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

Q_LOGGING_CATEGORY(lcAnanP2, "aether.anan.p2")

namespace AetherSDR::anan {

namespace {

std::span<const std::uint8_t> asBytes(const QByteArray& d) noexcept
{
    return {reinterpret_cast<const std::uint8_t*>(d.constData()),
           static_cast<std::size_t>(d.size())};
}

template <std::size_t N>
qint64 sendTo(QUdpSocket& s, const std::array<std::uint8_t, N>& buf,
             const QHostAddress& host, quint16 port, quint64& txAccum)
{
    const qint64 sent = s.writeDatagram(reinterpret_cast<const char*>(buf.data()),
                                        static_cast<qint64>(N), host, port);
    if (sent > 0)
        txAccum += static_cast<quint64>(sent);
    return sent;
}

}

P2Client::P2Client(QObject* parent) : QObject(parent)
{
    m_keepaliveTimer = new QTimer(this);
    m_keepaliveTimer->setInterval(kKeepaliveMs);
    connect(m_keepaliveTimer, &QTimer::timeout, this, &P2Client::onKeepaliveTick);

    m_connectTimeoutTimer = new QTimer(this);
    m_connectTimeoutTimer->setSingleShot(true);
    connect(m_connectTimeoutTimer, &QTimer::timeout, this, &P2Client::onConnectTimeout);

    m_speakerDrainTimer = new QTimer(this);
    m_speakerDrainTimer->setInterval(kSpeakerDrainMs);
    m_speakerDrainTimer->setTimerType(Qt::PreciseTimer);
    connect(m_speakerDrainTimer, &QTimer::timeout, this, &P2Client::onSpeakerDrainTick);

    m_linkCountersTimer = new QTimer(this);
    m_linkCountersTimer->setInterval(kLinkCountersMs);
    connect(m_linkCountersTimer, &QTimer::timeout, this, &P2Client::publishLinkCounters);
}

P2Client::~P2Client()
{
    stop();
}

bool P2Client::start(const Params& params, int connectTimeoutMs)
{
    if (m_running)
        stop();

    m_host = QHostAddress(params.host);
    if (m_host.isNull())
        return false;

    const std::vector<DdcConfig> requested = params.activeDdcs.empty()
        ? std::vector<DdcConfig>{DdcConfig{.ddc = kRx1Route.ddc,
                                           .rateKsps = params.rx1RateKsps,
                                           .adcIndex = params.rx1AdcIndex}}
        : params.activeDdcs;
    ActiveDdcSet resolved = resolveActiveDdcs(requested);
    if (resolved.ddcs.empty())
        return false;

    m_ddcFreqWords.fill(0);
    m_bypassAdc0Filters = params.bypassAdc0Filters;
    m_bypassAdc1Filters = params.bypassAdc1Filters;
    m_adc0AttenuationDb = params.adc0AttenuationDb;
    m_adc1AttenuationDb = params.adc1AttenuationDb;
    m_speakerAudioEnabled = params.speakerAudioEnabled;
    m_bandFiltersEnabled = params.bandFiltersEnabled;
    m_speakerAmpMuted = params.speakerAmpMuted;
    m_ddcFreqHz.fill(0.0);
    m_speakerPending.clear();
    m_speakerPacer.reset();
    m_speakerSequence = 0;
    m_speakerOverflowLogged = false;
    m_speakerUnderflowReports = 0;
    m_lastSpeakerFifoLevel = 0;
    m_expectedSeq.fill(std::nullopt);
    m_drops = 0;
    m_rxBytes = 0;
    m_rxPackets = 0;
    m_txBytes = 0;
    m_warnedUnexpectedPorts.clear();
    m_warnedForeignSender = false;
    m_linkUp = false;
    m_discoveryInfoSent = false;
    m_lastRxClock.invalidate();

    m_socket = new QUdpSocket(this);
    if (!m_socket->bind(QHostAddress::AnyIPv4, 0)) {
        m_socket->deleteLater();
        m_socket = nullptr;
        return false;
    }
    connect(m_socket, &QUdpSocket::readyRead, this, &P2Client::onReadyRead);

    m_running = true;

    sendTo(*m_socket, buildDiscovery(), m_host, kRadioPort, m_txBytes);
    sendTo(*m_socket, buildGeneral(), m_host, kRadioPort, m_txBytes);

    m_enabledDdcs = resolved.mask;
    m_linkDdc = resolved.ddcs.front().ddc;
    m_activeDdcs = std::move(resolved.ddcs);
    m_ditherEnabled = params.ditherEnabled;
    m_randomEnabled = params.randomEnabled;

    sendTo(*m_socket, ddcSpecificPacket(), m_host, kDdcSpecificPort, m_txBytes);
    sendRunningHighPriority();

    m_keepaliveTimer->start();
    m_linkCountersTimer->start();
    if (m_speakerAudioEnabled) {
        m_speakerClock.restart();
        m_speakerDrainTimer->start();
    }
    m_activeConnectTimeoutMs = connectTimeoutMs;
    m_connectTimeoutTimer->start(connectTimeoutMs);
    return true;
}

void P2Client::stop()
{
    teardown(true);
}

void P2Client::checkStreamSilence(qint64 silentMs)
{
    if (!m_running || !m_linkUp || silentMs < kStreamSilenceMs)
        return;
    qCWarning(lcAnanP2).nospace() << "ANAN: nothing from the radio for " << silentMs
        << " ms; another client has it, or the link is gone. Ending this session"
           " without a stop packet.";
    teardown(false);
}

void P2Client::teardown(bool sendStopPacket)
{
    m_keepaliveTimer->stop();
    m_linkCountersTimer->stop();
    m_connectTimeoutTimer->stop();
    m_speakerDrainTimer->stop();
    m_speakerPending.clear();
    m_speakerPacer.reset();
    m_speakerSequence = 0;
    m_speakerOverflowLogged = false;
    m_speakerUnderflowReports = 0;
    m_lastSpeakerFifoLevel = 0;
    if (m_socket && sendStopPacket) {
        sendTo(*m_socket,
              buildHighPriority(false, 0, m_bypassAdc0Filters, m_bypassAdc1Filters,
                                m_adc0AttenuationDb, m_adc1AttenuationDb),
              m_host, kHighPriorityPort, m_txBytes);
    }
    if (m_socket) {
        m_socket->close();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    m_running = false;
    if (m_linkUp) {
        m_linkUp = false;
        emit linkDown();
    }
}

void P2Client::publishLinkCounters()
{
    LinkCounters c;
    c.rxBytes = m_rxBytes;
    c.rxPackets = m_rxPackets;
    c.txBytes = m_txBytes;
    c.drops = m_drops;
    c.localEndpoint = localEndpoint();
    emit linkCountersUpdated(c);
}

QString P2Client::localEndpoint() const
{
    if (!m_socket || m_socket->state() == QAbstractSocket::UnconnectedState)
        return {};
    const quint16 port = m_socket->localPort();
    if (port == 0)
        return {};
    return QStringLiteral("%1:%2").arg(m_socket->localAddress().toString())
                                  .arg(port);
}

void P2Client::noteSpeakerFifoStatus(const HighPriorityStatus& status)
{
    m_lastSpeakerFifoLevel = status.speakerFifoLevel;
    if (m_speakerAudioEnabled) {
        qCDebug(lcAnanP2).nospace()
            << "ANAN: speaker FIFO level " << status.speakerFifoLevel
            << " (FIFO locations), underflow reports so far "
            << m_speakerUnderflowReports << ", queued "
            << (m_speakerPending.size() / (kSpeakerFramesPerPacket * kSpeakerChannels))
            << " packets" << (m_speakerPacer.catchingUp() ? ", CATCHING UP" : "");
    } else {
        qCDebug(lcAnanP2).nospace()
            << "ANAN: speaker FIFO level " << status.speakerFifoLevel
            << " (FIFO locations), stream disabled -- this is the radio's idle level";
    }
    if (!status.speakerUnderflow) {
        return;
    }
    ++m_speakerUnderflowReports;
    if (!m_speakerAudioEnabled) {
        return;
    }
    if (m_speakerUnderflowReports == 1) {
        qCWarning(lcAnanP2).nospace()
            << "ANAN: the radio's speaker FIFO underflowed -- audio to the radio "
               "is arriving too slowly and will click or stutter. FIFO level "
            << status.speakerFifoLevel
            << " (FIFO locations, not samples). Further reports are counted, not "
               "logged; read speakerUnderflowReports().";
    } else {
        qCDebug(lcAnanP2).nospace()
            << "ANAN: speaker FIFO underflow report " << m_speakerUnderflowReports
            << ", level " << status.speakerFifoLevel;
    }
}

void P2Client::enqueueSpeakerAudio(const QByteArray& interleavedInt16)
{
    if (!m_speakerAudioEnabled || !m_running || interleavedInt16.isEmpty()) {
        return;
    }
    const auto count = static_cast<std::size_t>(interleavedInt16.size())
        / sizeof(std::int16_t);
    const auto* samples = reinterpret_cast<const std::int16_t*>(interleavedInt16.constData());

    constexpr std::size_t kPacketSamples =
        kSpeakerFramesPerPacket * kSpeakerChannels;
    const std::size_t cap = kMaxQueuedSpeakerPackets * kPacketSamples;
    if (m_speakerPending.size() + count > cap) {
        const std::size_t overflow = m_speakerPending.size() + count - cap;
        const std::size_t drop = std::min(overflow, m_speakerPending.size());
        m_speakerPending.erase(m_speakerPending.begin(),
                               m_speakerPending.begin() + static_cast<std::ptrdiff_t>(drop));
        if (!m_speakerOverflowLogged) {
            m_speakerOverflowLogged = true;
            qCWarning(lcAnanP2) << "ANAN: speaker audio queue overflowed, dropping oldest"
                              << drop << "samples -- audio to the radio will have a gap."
                              << "Logged once per session.";
        }
    }
    m_speakerPending.insert(m_speakerPending.end(), samples, samples + count);
}

void P2Client::onSpeakerDrainTick()
{
    if (!m_speakerAudioEnabled || !m_running || !m_socket) {
        return;
    }
    constexpr std::size_t kPacketSamples =
        kSpeakerFramesPerPacket * kSpeakerChannels;

    const qint64 elapsedNs = m_speakerClock.nsecsElapsed();
    m_speakerClock.restart();
    m_speakerPacer.advance(static_cast<double>(elapsedNs) * 1.0e-9);

    const int queued = static_cast<int>(m_speakerPending.size() / kPacketSamples);
    m_speakerPacer.setBacklog(queued, kMaxQueuedSpeakerPackets);
    int toSend = m_speakerPacer.packetsToSend(queued);
    std::size_t consumed = 0;
    for (; toSend > 0; --toSend) {
        const std::span<const std::int16_t> block(m_speakerPending.data() + consumed,
                                                  kPacketSamples);
        const auto pkt = buildSpeakerAudio(m_speakerSequence, block);
        const qint64 sent = m_socket->writeDatagram(
            reinterpret_cast<const char*>(pkt.data()),
            static_cast<qint64>(pkt.size()), m_host, kSpeakerAudioPort);
        if (sent != static_cast<qint64>(pkt.size())) {
            break;
        }
        m_txBytes += static_cast<quint64>(sent);
        ++m_speakerSequence;
        m_speakerPacer.onPacketSent();
        consumed += kPacketSamples;
    }
    if (consumed > 0) {
        m_speakerPending.erase(m_speakerPending.begin(),
                               m_speakerPending.begin() + static_cast<std::ptrdiff_t>(consumed));
    }
}

void P2Client::setDdcFrequencyHz(int ddcIndex, double hz)
{
    if (!isEnabledDdc(ddcIndex)) {
        return;
    }
    const auto slot = static_cast<std::size_t>(ddcIndex);
    m_ddcFreqWords[slot] = phaseWord(hz);
    m_ddcFreqHz[slot] = hz;
    if (m_running && m_socket) {
        sendRunningHighPriority();
    }
}

void P2Client::setStepAttenuationDb(int adcIndex, int db)
{
    if (adcIndex == 0) {
        m_adc0AttenuationDb = db;
    } else if (adcIndex == 1) {
        m_adc1AttenuationDb = db;
    } else {
        return;
    }
    if (m_running && m_socket) {
        sendRunningHighPriority();
    }
}

void P2Client::setBandFiltersEnabled(bool on)
{
    m_bandFiltersEnabled = on;
    if (m_running && m_socket) {
        sendRunningHighPriority();
    }
}

void P2Client::setSpeakerAudioEnabled(bool on)
{
    if (on == m_speakerAudioEnabled) {
        return;
    }
    m_speakerAudioEnabled = on;
    m_speakerPending.clear();
    m_speakerPacer.reset();
    m_speakerUnderflowReports = 0;
    m_speakerOverflowLogged = false;
    m_lastSpeakerFifoLevel = 0;
    if (!m_running) {
        return;
    }
    if (on) {
        m_speakerClock.restart();
        m_speakerDrainTimer->start();
    } else {
        m_speakerDrainTimer->stop();
    }
}

void P2Client::setSpeakerAmpMuted(bool on)
{
    m_speakerAmpMuted = on;
    if (m_running && m_socket) {
        sendRunningHighPriority();
    }
}

HighPriorityOptions P2Client::highPriorityOptions() const
{
    HighPriorityOptions opts;
    opts.muteSpeakerAmp = m_speakerAmpMuted;
    if (m_bandFiltersEnabled) {
        const std::array<double, 2> hz = bandFilterFrequenciesHz(m_activeDdcs, m_ddcFreqHz);
        opts.adc0Filter = alexRxFilterFor(hz[0]);
        opts.adc1Filter = alexRxFilterFor(hz[1]);
    }
    return opts;
}

std::array<std::uint8_t, 1444> P2Client::ddcSpecificPacket() const
{
    return buildDdcSpecific(m_activeDdcs, 2, m_ditherEnabled, m_randomEnabled);
}

std::array<std::uint8_t, 1444> P2Client::runningHighPriorityPacket() const
{
    return buildHighPriority(true, m_ddcFreqWords,
                             m_bypassAdc0Filters, m_bypassAdc1Filters,
                             m_adc0AttenuationDb, m_adc1AttenuationDb,
                             highPriorityOptions());
}

void P2Client::sendRunningHighPriority()
{
    sendTo(*m_socket, runningHighPriorityPacket(), m_host, kHighPriorityPort, m_txBytes);
}

bool P2Client::setDdcRateLive(int ddcIndex, int rateKsps)
{
    if (!m_running || !m_socket || !isEnabledDdc(ddcIndex))
        return false;
    const auto slot = std::find_if(m_activeDdcs.begin(), m_activeDdcs.end(),
                                   [ddcIndex](const DdcConfig& ddc) { return ddc.ddc == ddcIndex; });
    if (slot == m_activeDdcs.end())
        return false;

    const bool rateChanged = slot->rateKsps != rateKsps;
    slot->rateKsps = rateKsps;
    sendTo(*m_socket, ddcSpecificPacket(), m_host, kDdcSpecificPort, m_txBytes);

    if (rateChanged) {
        m_expectedSeq[static_cast<std::size_t>(ddcIndex)].reset();
    }
    return true;
}

bool P2Client::setActiveDdcsLive(const std::vector<DdcConfig>& ddcs)
{
    if (!m_running || !m_socket)
        return false;
    ActiveDdcSet resolved = resolveLiveDdcs(ddcs, m_activeDdcs);
    if (resolved.ddcs.empty() || resolved.ddcs.front().ddc != m_linkDdc)
        return false;
    const std::uint8_t wasMask = m_enabledDdcs;

    for (int ddc = 0; ddc < kMaxDdcs; ++ddc) {
        const auto slot = static_cast<std::size_t>(ddc);
        const bool wasOn = isEnabledDdc(ddc);
        const bool isOn = (resolved.mask & (1u << ddc)) != 0;
        if (isOn && !wasOn) {
            m_expectedSeq[slot].reset();
        } else if (wasOn && !isOn) {
            m_ddcFreqWords[slot] = 0;
            m_ddcFreqHz[slot] = 0.0;
            m_warnedUnexpectedPorts.insert(static_cast<quint16>(kDdc0DefaultPort + ddc));
        }
    }
    m_enabledDdcs = resolved.mask;
    m_activeDdcs = std::move(resolved.ddcs);
    sendTo(*m_socket, ddcSpecificPacket(), m_host, kDdcSpecificPort, m_txBytes);
    if (highPriorityWithDdcChange(wasMask, m_enabledDdcs, m_ddcFreqHz))
        sendRunningHighPriority();
    return true;
}

void P2Client::onKeepaliveTick()
{
    if (m_lastRxClock.isValid())
        checkStreamSilence(m_lastRxClock.elapsed());
    if (!m_running || !m_socket)
        return;
    sendRunningHighPriority();
}

void P2Client::onConnectTimeout()
{
    if (!m_linkUp)
        emit connectionError(QStringLiteral(
            "no IQ from the radio's DDC%1 within %2 ms of start")
            .arg(m_linkDdc).arg(m_activeConnectTimeoutMs));
}

void P2Client::onReadyRead()
{
    while (m_socket && m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram dg = m_socket->receiveDatagram();
        handleDatagramFrom(dg.senderAddress(), asBytes(dg.data()),
                           static_cast<quint16>(dg.senderPort()));
    }
}

void P2Client::handleDatagramFrom(const QHostAddress& sender,
                                  std::span<const std::uint8_t> bytes, quint16 senderPort)
{
    if (!sender.isEqual(m_host, QHostAddress::TolerantConversion)) {
        if (!m_warnedForeignSender) {
            m_warnedForeignSender = true;
            qCWarning(lcAnanP2).nospace()
                << "ANAN: ignoring datagram from " << sender.toString()
                << " (the radio is " << m_host.toString()
                << ") -- further foreign senders this session are not logged";
        }
        return;
    }
    handleDatagram(bytes, senderPort);
}

void P2Client::handleDatagram(std::span<const std::uint8_t> bytes, quint16 senderPort)
{
    m_rxBytes += static_cast<quint64>(bytes.size());
    m_lastRxClock.restart();

    const auto frame = parseDdcFrame(bytes);
    if (!frame) {
        if (const auto reply = parseDiscoveryReply(bytes)) {
            if (!m_discoveryInfoSent) {
                m_discoveryInfoSent = true;
                emit discoveryInfoReceived(reply->boardId, reply->firmwareVer,
                                           reply->numDdc);
            }
            return;
        }
        if (const auto status = parseHighPriorityStatus(bytes)) {
            noteSpeakerFifoStatus(*status);
            emit supplyRailSampled(status->supplyRailCounts);
        }
        return;
    }

    const auto ddcIndex = ddcIndexForSenderPort(
        static_cast<std::uint16_t>(senderPort), kMaxDdcs);
    if (!ddcIndex || !isEnabledDdc(*ddcIndex)) {
        if (!m_warnedUnexpectedPorts.contains(senderPort)) {
            m_warnedUnexpectedPorts.insert(senderPort);
            QStringList expected;
            for (int n = 0; n < kMaxDdcs; ++n) {
                if (isEnabledDdc(n))
                    expected << QString::number(kDdc0DefaultPort + n);
            }
            qCWarning(lcAnanP2).nospace()
                << "ANAN: dropping DDC-shaped datagram from unexpected "
                   "sender port " << senderPort << " (expected "
                << expected.join(QLatin1Char('/'))
                << " for this session's DDCs) -- not counted as a drop";
        }
        return;
    }
    const std::size_t slot = static_cast<std::size_t>(*ddcIndex);
    ++m_rxPackets;

    if (m_expectedSeq[slot] && frame->seq != *m_expectedSeq[slot]) {
        ++m_drops;
        emit dropsUpdated(m_drops);
        emit ddcSequenceGap(*ddcIndex);
    }
    m_expectedSeq[slot] = frame->seq + 1;

    if (!m_linkUp && *ddcIndex == m_linkDdc) {
        m_linkUp = true;
        m_connectTimeoutTimer->stop();
        emit linkUp();
    }

    m_decodeScratch.clear();
    decodeIq(*frame, m_decodeScratch);
    emit ddcIqReady(*ddcIndex, m_decodeScratch);
}

}
