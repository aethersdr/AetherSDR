#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/Hl2EmergencyStop.h"
#include "core/LogManager.h"
#include "core/TxChainLatency.h"

#include <QElapsedTimer>
#include <QThread>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QUdpSocket>
#include <QtGlobal>

#include <QDebug>
#include <QLoggingCategory>
#include <QSet>

#include <algorithm>
#include <chrono>
#include <limits>
#include <cmath>
#include <cstring>
#include <mutex>
#include <span>
#include <vector>
#include <memory>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif

namespace AetherSDR::hl2 {

namespace {

const QString kIoBoardBusBusy = QStringLiteral("the radio's I2C bus was busy");

std::uint32_t configBus2Bits(const Cc& config) noexcept
{
    return (std::uint32_t(config[2] & 0xFE) << 8) | std::uint32_t(config[3] & 0x28);
}

struct Cl1RecoveryRegistry {
    std::mutex mutex;
    QSet<QString> serials;
};

Cl1RecoveryRegistry& cl1RecoveryRegistry()
{
    static Cl1RecoveryRegistry registry;
    return registry;
}

std::span<const std::uint8_t> asBytes(const QByteArray& d) noexcept
{
    return {reinterpret_cast<const std::uint8_t*>(d.constData()), static_cast<std::size_t>(d.size())};
}

template <std::size_t N>
qint64 sendTo(QUdpSocket& s, const std::array<std::uint8_t, N>& buf,
              const QHostAddress& host, quint16 port)
{
    return s.writeDatagram(reinterpret_cast<const char*>(buf.data()),
                           static_cast<qint64>(N), host, port);
}

void enableBroadcast(QUdpSocket& s) noexcept
{
    const qintptr fd = s.socketDescriptor();
    if (fd < 0)
        return;
    const int on = 1;
#ifdef Q_OS_WIN
    ::setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_BROADCAST,
                 reinterpret_cast<const char*>(&on), sizeof(on));
#else
    ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
#endif
}

}

MetisClient::MetisClient(QObject* parent) : QObject(parent) {
    m_controlClock.start();

    qRegisterMetaType<AetherSDR::hl2::Hl2Telemetry>("AetherSDR::hl2::Hl2Telemetry");
    qRegisterMetaType<AetherSDR::hl2::MetisClient::LinkCounters>(
        "AetherSDR::hl2::MetisClient::LinkCounters");
    qRegisterMetaType<AetherSDR::hl2::Ep4Stats>("AetherSDR::hl2::Ep4Stats");
    qRegisterMetaType<QList<float>>("QList<float>");

    m_bandscopeTimer = new QTimer(this);
    m_bandscopeTimer->setInterval(kBandscopeSampleMs);
    m_bandscopeTimer->setTimerType(Qt::CoarseTimer);
    connect(m_bandscopeTimer, &QTimer::timeout, this, &MetisClient::onBandscopeTick);
    m_bsSamples.reserve(static_cast<std::size_t>(kEp4BlockSamples));
    m_bandscopeGuard = new QTimer(this);
    m_bandscopeGuard->setSingleShot(true);
    connect(m_bandscopeGuard, &QTimer::timeout, this, &MetisClient::onBandscopeGuardTimeout);

    m_ccConfig = ccConfig(m_params.sampleRate, 1, m_params.ocFilterByte,
                          m_params.ditherBit, m_params.randomBit);
    m_ccGain = ccRxGain(m_params.lnaGainDb);
    m_ccTxLnaGain = ccTxLnaGain(m_params.lnaGainDb, m_params.pureSignal);
    m_ccRxFreq.assign(1, ccRxFreq(0, m_params.rxFrequencyHz));
    m_ccTxFreq = ccTxFreq(m_params.rxFrequencyHz);
    m_ccTxDrive = ccTxDrive(0, false);

    m_ep2Timer = new QTimer(this);
    m_ep2Timer->setInterval(kEp2PacerTickMs);
    m_ep2Timer->setTimerType(Qt::PreciseTimer);
    connect(m_ep2Timer, &QTimer::timeout, this, &MetisClient::onEp2PacerTick);

    m_watchdogTimer = new QTimer(this);
    m_watchdogTimer->setInterval(kWatchdogTickMs);
    connect(m_watchdogTimer, &QTimer::timeout, this, &MetisClient::onWatchdogTick);

    m_restartTimer = new QTimer(this);
    m_restartTimer->setSingleShot(true);
    m_restartTimer->setTimerType(Qt::PreciseTimer);
    connect(m_restartTimer, &QTimer::timeout, this,
            &MetisClient::advanceReceiverCountRestart);

    m_startRetryTimer = new QTimer(this);
    m_startRetryTimer->setInterval(kStartRetryMs);
    connect(m_startRetryTimer, &QTimer::timeout, this, [this] {
        if (!m_running || !m_socket) {
            m_startRetryTimer->stop();
            return;
        }
        if (m_sinceLastEp6.isValid() && m_sinceLastEp6.elapsed() < kEp6FlowingWithinMs) {
            m_startRetryTimer->stop();
            return;
        }
        if (m_startAttempts >= kMaxStartAttempts) {
            m_startRetryTimer->stop();
            return;
        }
        ++m_startAttempts;
        countTx(sendTo(*m_socket,
                       metisRunCommand(m_bsState != BandscopeState::Idle,
                                       m_watchdogEnabled),
                       m_host, m_port));
    });

    m_connectWatchdog = new QTimer(this);
    m_connectWatchdog->setSingleShot(true);
    connect(m_connectWatchdog, &QTimer::timeout, this, [this] {
        if (!m_linkUp)
            emit connectFailed(QStringLiteral(
                "no IQ stream from the radio within %1 ms of start")
                    .arg(kConnectTimeoutMs));
    });
}

MetisClient::~MetisClient()
{
    stop();
}

QList<MetisClient::Discovered> MetisClient::discover(int timeoutMs, const QHostAddress& broadcast,
                                                     quint16 port)
{
    QList<Discovered> found;
    const auto req = discoveryRequest();

    std::vector<QHostAddress> localAddresses;
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!discoveryWalksInterface(flags.testFlag(QNetworkInterface::IsUp)
                                         && flags.testFlag(QNetworkInterface::IsRunning),
                                     flags.testFlag(QNetworkInterface::IsLoopBack), broadcast)) {
            continue;
        }
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol)
                localAddresses.push_back(entry.ip());
        }
    }
    if (localAddresses.empty())
        localAddresses.push_back(QHostAddress::AnyIPv4);

    std::vector<std::unique_ptr<QUdpSocket>> sockets;
    sockets.reserve(localAddresses.size());
    for (const QHostAddress& local : localAddresses) {
        auto socket = std::make_unique<QUdpSocket>();
        if (!socket->bind(local, 0))
            continue;
        enableBroadcast(*socket);
        socket->writeDatagram(reinterpret_cast<const char*>(req.data()),
                              static_cast<qint64>(req.size()), broadcast, port);
        sockets.push_back(std::move(socket));
    }
    if (sockets.empty())
        return found;

    QList<QByteArray> seenMacs;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        bool received = false;
        for (const auto& socket : sockets) {
            if (!socket->hasPendingDatagrams())
                socket->waitForReadyRead(
                    std::max(1, timeoutMs - static_cast<int>(timer.elapsed())));
            while (socket->hasPendingDatagrams()) {
                received = true;
                const QNetworkDatagram dg = socket->receiveDatagram();
                const auto reply = parseDiscoveryReply(asBytes(dg.data()));
                if (!reply)
                    continue;
                const QByteArray mac(reinterpret_cast<const char*>(reply->mac.data()),
                                     static_cast<qsizetype>(reply->mac.size()));
                if (seenMacs.contains(mac))
                    continue;
                seenMacs.append(mac);
                found.append(Discovered{*reply, dg.senderAddress(), socket->localAddress()});
            }
        }
        if (!received && timer.elapsed() >= timeoutMs)
            break;
    }
    return found;
}

bool MetisClient::discoveryWalksInterface(bool upAndRunning, bool isLoopbackInterface,
                                          const QHostAddress& target)
{
    return upAndRunning && isLoopbackInterface == target.isLoopback();
}

QHostAddress MetisClient::sessionBindAddress(const QHostAddress& host, const QHostAddress& requested)
{
    return sessionBindAddress(host, requested, QNetworkInterface::allAddresses());
}

QHostAddress MetisClient::sessionBindAddress(const QHostAddress& host, const QHostAddress& requested,
                                             const QList<QHostAddress>& hostAddresses)
{
    bool isIPv4 = false;
    const QHostAddress v4(host.toIPv4Address(&isIPv4));
    if (isIPv4 && v4.isLoopback())
        return QHostAddress(QHostAddress::LocalHost);
    if (isIPv4 && hostAddresses.contains(v4))
        return v4;
    return requested.isNull() ? QHostAddress(QHostAddress::AnyIPv4) : requested;
}

int MetisClient::effectiveNumRx(const Params& p)
{
    int n = p.numRx < 1 ? 1 : p.numRx;
    if (p.boardMaxRx > 0 && n > p.boardMaxRx)
        n = p.boardMaxRx;
    if (n > kMaxTunableRx)
        n = kMaxTunableRx;
    if (p.pureSignal && n < 4 && (p.boardMaxRx <= 0 || p.boardMaxRx >= 4))
        n = 4;
    return n;
}

bool MetisClient::start(const Params& params)
{
    if (m_running)
        stop();
    clearRadioPtt();

    m_params = params;
    resetGatedBanks();
    m_host = params.host;
    m_port = params.port;
    m_ccConfig = ccConfig(m_params.sampleRate, effectiveNumRx(), m_params.ocFilterByte,
                          m_params.ditherBit, m_params.randomBit);
    m_lastConfigBus2Sent = kConfigBus2Unknown;
    m_ccGain = ccRxGain(m_params.lnaGainDb);
    m_ccTxLnaGain = ccTxLnaGain(m_params.lnaGainDb, m_params.pureSignal);
    m_ccRxFreq.clear();
    for (int rx = 0; rx < effectiveNumRx(); ++rx)
        m_ccRxFreq.push_back(ccRxFreq(rx, m_params.rxFrequencyHz));
    applyPureSignalNcos();
    m_txSeq = 0;
    m_roundRobin = 0;
    m_haveRxSeq = false;
    m_drops = 0;
    m_haveEp4Seq = false;
    m_expectedEp4Seq = 0;
    m_ep4Drops = 0;
    m_ep4Rewinds = 0;
    m_bsBlocks = 0;
    m_bsTimeouts = 0;
    m_bsConsecutiveTimeouts = 0;
    m_speakerAudio.clear();
    m_atuTune = false;
    resetTxDriveForSession();
    resetBandscopeGate();
    failPendingBandscopeFrame(QStringLiteral("the session restarted"));
    m_params.bandscope = false;
    m_linkUp = false;
    m_adcWindowSamples = 0;
    m_adcWindowOverload = 0;
    m_psGeneration = 0;
    m_psAdcWindowGeneration = 0;
    m_telemetry.adcSamples = 0;
    m_telemetry.adcOverloadSamples = 0;
    m_telemetry.adcWindowMs = 0;
    m_fwdWindow.clear();
    m_telemetry.forwardPowerPeakRaw.reset();
    m_telemetry.forwardPowerSamples = 0;
    m_telemetry.forwardPowerSkipped = 0;
    m_telemetry.reversePowerPeakRaw.reset();
    m_ioBoardTxFreqSent = false;
    m_ioBoardTxFreqHz = 0;

    if (m_startTransportForTest)
        return m_startTransportForTest(params);

    m_socket = new QUdpSocket(this);
    const QHostAddress bindAddress = sessionBindAddress(m_host, params.localAddress);
    if (!m_socket->bind(bindAddress, 0)) {
        m_socket->deleteLater();
        m_socket = nullptr;
        return false;
    }
    m_socket->setReadBufferSize(1 << 21);
    connect(m_socket, &QUdpSocket::readyRead, this, &MetisClient::onReadyRead);

    m_link = LinkCounters{};
    m_link.localEndpoint = QStringLiteral("*:%1").arg(m_socket->localPort());
    m_linkEndpointResolved = false;
    m_linkWindowClock.restart();
    m_sinceLastWakeup.invalidate();
    m_linkWindowWakeups = 0;
    m_linkWindowGapSumUs = 0;
    m_linkWindowGapMaxUs = 0;

    m_running = true;

    armEmergencyStop(m_socket->socketDescriptor(), m_host, m_port,
                     metisStop(m_watchdogEnabled));

    sendPrimingBurst(3);
    countTx(sendTo(*m_socket, metisStart(m_watchdogEnabled), m_host, m_port));
    sendPrimingBurst(3);

    m_ep2IntervalUs = static_cast<qint64>(kTxSamplesPerPacket) * 1'000'000
                    / kEp2AudioRateHz;
    m_ep2Sent = 0;
    m_ep2Clock.restart();
    flushCwSchedule();
    resetCwShift();
    m_cwAnchor = std::chrono::steady_clock::now();
    m_cwFrameSample = 0;
    m_ep2Timer->start();
    m_sinceLastEp6.restart();
    m_watchdogTimer->start();
    m_connectWatchdog->start(kConnectTimeoutMs);
    armStartRetry();

    if (m_params.cl1RefClock || cl1RecoveryPending()) {
        queueCl1Sequence(m_params.cl1RefClock);
    }
    return true;
}

void MetisClient::sendPrimingBurst(int countPerBank)
{
    sendPrimingBank(countPerBank);
    QThread::msleep(kPrimingBankSpacingMs);
    sendPrimingBank(countPerBank);
    QThread::msleep(kPrimingBankSpacingMs);
}

void MetisClient::sendPrimingBank(int countPerBank)
{
    for (int i = 0; i < countPerBank; ++i)
        sendControlPacket();
}

qint64 MetisClient::sendCommandDatagram(const std::array<std::uint8_t, 64>& cmd)
{
    if (m_commandSinkForTest)
        return m_commandSinkForTest(cmd);
    if (!m_socket)
        return -1;
    return sendTo(*m_socket, cmd, m_host, m_port);
}

void MetisClient::armStartRetry()
{
    m_startAttempts = 1;
    if (m_startRetryTimer)
        m_startRetryTimer->start(kStartRetryMs);
}

void MetisClient::onEp2PacerTick()
{
    if (!m_running || (!m_socket && !m_packetSinkForTest) || m_ep2IntervalUs <= 0)
        return;
    const qint64 elapsedUs = m_ep2Clock.nsecsElapsed() / 1000;
    const quint64 due = static_cast<quint64>(elapsedUs / m_ep2IntervalUs);
    int burst = 0;
    while (m_ep2Sent < due && burst < kEp2MaxBurstPerTick) {
        m_cwFrameSample = static_cast<std::int64_t>(m_ep2Sent) * kTxSamplesPerPacket;
        sendControlPacket();
        ++m_ep2Sent;
        ++burst;
    }
}

void MetisClient::onWatchdogTick()
{
    if (!m_running || !m_linkUp)
        return;
    if (restartAwaitingStart())
        return;
    if (m_sinceLastEp6.isValid() && m_sinceLastEp6.elapsed() > kSilenceTimeoutMs) {
        const qint64 silentMs = m_sinceLastEp6.elapsed();
        m_psAdcWindowGeneration = 0;
        clearRadioPtt();
        if (!m_silenceRecoveryArmed && m_socket && m_startRetryTimer) {
            if (m_silenceProbeAsking)
                return;
            if (!m_silenceProbeCleared) {
                beginSilenceProbe();
                return;
            }
            m_silenceProbeCleared = false;
            m_silenceRecoveryArmed = true;
            ++m_link.silenceRecoveryAttempts;
            emit linkCountersUpdated(m_link);
            qInfo() << "MetisClient: no EP6 for" << silentMs
                    << "ms — re-sending the run command before declaring link loss"
                       " (this one, then up to" << kStartResendsAfterArm
                    << "re-sends at" << kStartRetryMs << "ms)";
            resetBandscopeGate();
            countTx(sendTo(*m_socket,
                           metisRunCommand(false, m_watchdogEnabled),
                           m_host, m_port));
            armStartRetry();
            return;
        }
        if (m_startRetryTimer && m_startRetryTimer->isActive())
            return;

        m_linkUp = false;
        m_silenceRecoveryArmed = false;
        dropControlRequest();
        if (m_bsState != BandscopeState::Idle)
            bandscopeDisarm(m_bsState != BandscopeState::Arming);
        resetBandscopeGate();
        failPendingBandscopeFrame(QStringLiteral("the link went down"));
        m_params.bandscope = false;
        emit linkDown();
    }
}

void MetisClient::dropControlRequest()
{
    publishControlVerdict();
    const auto st = m_ccRequest.state();
    if (st == Hl2ControlRequest::State::Queued
        || st == Hl2ControlRequest::State::Awaiting) {
        publishControlFailure(m_ccRequest.outstanding().addr, false);
    }
    m_ccRequest.reset();
    m_requestOnBuiltPacket = false;
}

void MetisClient::stop()
{
    stopSession(true);
}

void MetisClient::abandon()
{
    stopSession(false);
}

void MetisClient::beginSilenceProbe()
{
    if (!m_socket) {
        onSilenceProbeAnswer(std::nullopt);
        return;
    }
    m_silenceProbeAsking = true;
    if (!m_silenceProbeTimer) {
        m_silenceProbeTimer = new QTimer(this);
        m_silenceProbeTimer->setSingleShot(true);
        connect(m_silenceProbeTimer, &QTimer::timeout, this,
                [this] { onSilenceProbeAnswer(std::nullopt); });
    }
    countTx(sendTo(*m_socket, discoveryRequest(), m_host, m_port));
    m_silenceProbeTimer->start(kSilenceProbeMs);
}

void MetisClient::onSilenceProbeAnswer(std::optional<bool> streaming)
{
    if (!m_silenceProbeAsking)
        return;
    m_silenceProbeAsking = false;
    if (m_silenceProbeTimer)
        m_silenceProbeTimer->stop();
    if (!m_running)
        return;
    if (!streaming) {
        qInfo() << "MetisClient: the radio does not answer this session (another host"
                   " has it, or our link is gone); ending this session without a stop";
        abandon();
        return;
    }
    m_silenceProbeCleared = true;
}

void MetisClient::stopSession(bool sendStopPacket)
{
    cancelReceiverCountRestart();
    if (m_startRetryTimer) m_startRetryTimer->stop();
    if (m_ep2Timer)        m_ep2Timer->stop();
    if (m_watchdogTimer)   m_watchdogTimer->stop();
    if (m_connectWatchdog) m_connectWatchdog->stop();
    if (m_silenceProbeTimer) m_silenceProbeTimer->stop();
    m_silenceProbeAsking = false;
    m_silenceProbeCleared = false;
    if (m_socket) {
        if (sendStopPacket)
            countTx(sendTo(*m_socket, metisStop(m_watchdogEnabled), m_host, m_port));
        disarmEmergencyStop();
        m_socket->close();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    m_running = false;
    m_mox = false;
    flushCwSchedule();
    resetCwShift();
    m_silenceRecoveryArmed = false;
    resetBandscopeGate();
    failPendingBandscopeFrame(QStringLiteral("the radio stopped streaming"));
    m_params.bandscope = false;
    std::erase_if(m_oneShot, [](const Cc& bank) {
        const bool ioBoardWrite = bank[0] == kC0I2c2 && bank[1] == kI2cCookieWrite
                               && bank[2] == (kI2cStopAtEnd | kIoBoardI2cAddr);
        return ioBoardWrite || bank[0] == kC0TxDrive
            || bank[0] == kC0CwConfig || bank[0] == kC0CwHangPitch || bank[0] == kC0CwKeyer;
    });
    m_ioBoardTxFreqSent = false;
    dropQueuedCl1Banks();
    m_speakerAudio.clear();
    dropControlRequest();
    clearRadioPtt();
    if (m_linkUp) {
        m_linkUp = false;
        emit linkDown();
    }
}

void MetisClient::setRxFrequencyHz(std::uint32_t hz)
{
    setRxFrequencyHz(0, hz);
}

void MetisClient::setRxFrequencyHz(int rxIndex, std::uint32_t hz)
{
    if (rxIndex < 0 || rxIndex >= static_cast<int>(m_ccRxFreq.size()))
        return;
    if (rxIndex == 0)
        m_params.rxFrequencyHz = hz;
    qCDebug(lcHl2) << "HL2: RX" << rxIndex << "NCO <-" << hz << "Hz (commanded)";
    m_ccRxFreq[static_cast<std::size_t>(rxIndex)] = ccRxFreq(rxIndex, hz);
    queueOneShotIfRunning(m_ccRxFreq[static_cast<std::size_t>(rxIndex)]);
}

void MetisClient::queueOneShotIfRunning(const Cc& bank)
{
    if (!m_running) {
        return;
    }
    m_oneShot.push_back(bank);
}

void MetisClient::setSampleRate(SampleRate rate)
{
    m_params.sampleRate = rate;
    m_ccConfig = ccConfig(rate, effectiveNumRx(), m_params.ocFilterByte,
                          m_params.ditherBit, m_params.randomBit);
}

void MetisClient::setReceiverCount(int count)
{
    const int before = effectiveNumRx();
    Params next = m_params;
    next.numRx = count;
    const int after = effectiveNumRx(next);
    m_params.numRx = count;
    if (after == before)
        return;

    relayoutReceivers(before);
}

void MetisClient::setPureSignal(bool enabled, quint64 generation)
{
    if (generation != m_psGeneration) {
        m_psAdcWindowGeneration = 0;
        m_psGeneration = generation;
    }
    if (enabled == m_params.pureSignal)
        return;
    const int before = effectiveNumRx();
    m_params.pureSignal = enabled;
    qInfo() << "MetisClient: PureSignal" << (enabled ? "on" : "off");
    if (effectiveNumRx() != before)
        relayoutReceivers(before);
    else
        applyPureSignalNcos();
    applyTxLnaGain(true);
}

void MetisClient::setPureSignalTxGainDb(int db)
{
    db = std::clamp(db, kLnaGainMinDb, kLnaGainMaxDb);
    if (db == m_psTxGainDb)
        return;
    m_psTxGainDb = db;
    if (m_params.pureSignal && m_mox && m_txAllowed)
        queueOneShotIfRunning(currentGainBank());
}

Cc MetisClient::currentGainBank() const noexcept
{
    if (!m_params.pureSignal)
        return m_ccGain;
    const bool keyed = m_mox && m_txAllowed;
    return ccGain(keyed ? m_psTxGainDb : m_params.lnaGainDb, true);
}

void MetisClient::applyPureSignalNcos()
{
    if (!m_params.pureSignal || m_ccRxFreq.size() < 4)
        return;
    const Cc& tx = m_ccTxFreq;
    const std::uint32_t hz = (std::uint32_t(tx[1]) << 24) | (std::uint32_t(tx[2]) << 16)
                           | (std::uint32_t(tx[3]) << 8)  |  std::uint32_t(tx[4]);
    for (int i = 2; i < 4; ++i) {
        const Cc bank = ccRxFreq(i, hz);
        if (m_ccRxFreq[static_cast<std::size_t>(i)] == bank)
            continue;
        m_ccRxFreq[static_cast<std::size_t>(i)] = bank;
        queueOneShotIfRunning(bank);
    }
}

void MetisClient::relayoutReceivers(int before)
{
    const int after = effectiveNumRx();

    std::vector<std::uint32_t> keptHz;
    keptHz.reserve(m_ccRxFreq.size());
    for (const Cc& bank : m_ccRxFreq) {
        keptHz.push_back((std::uint32_t(bank[1]) << 24) | (std::uint32_t(bank[2]) << 16)
                       | (std::uint32_t(bank[3]) << 8)  |  std::uint32_t(bank[4]));
    }

    if (!m_running || !hasCommandTransport()) {
        m_ccConfig = ccConfig(m_params.sampleRate, after, m_params.ocFilterByte,
                              m_params.ditherBit, m_params.randomBit);
        m_ccRxFreq.assign(static_cast<std::size_t>(after),
                          ccRxFreq(0, m_params.rxFrequencyHz));
        for (int i = 0; i < after; ++i) {
            const std::uint32_t hz = (static_cast<std::size_t>(i) < keptHz.size())
                                         ? keptHz[static_cast<std::size_t>(i)]
                                         : m_params.rxFrequencyHz;
            m_ccRxFreq[static_cast<std::size_t>(i)] = ccRxFreq(i, hz);
        }
        applyPureSignalNcos();
        return;
    }

    qInfo() << "MetisClient: receiver count" << before << "->" << after
                  << "— restarting the EP6 stream so the payload layout"
                     " changes on a hard edge";

    m_psAdcWindowGeneration = 0;
    countTx(sendCommandDatagram(metisStop(m_watchdogEnabled)));

    m_ccConfig = ccConfig(m_params.sampleRate, after, m_params.ocFilterByte,
                          m_params.ditherBit, m_params.randomBit);
    m_ccRxFreq.clear();
    for (int i = 0; i < after; ++i) {
        const std::uint32_t hz = (static_cast<std::size_t>(i) < keptHz.size())
                                     ? keptHz[static_cast<std::size_t>(i)]
                                     : m_params.rxFrequencyHz;
        m_ccRxFreq.push_back(ccRxFreq(i, hz));
    }
    applyPureSignalNcos();
    cancelReceiverCountRestart();
    flushCwSchedule();
    if (m_startRetryTimer)
        m_startRetryTimer->stop();
    resetBandscopeGate();
    m_sinceLastEp6.restart();
    m_silenceRecoveryArmed = false;
    m_restartStalePackets = 0;

    sendPrimingBank(kPrimingFramesPerBank);
    m_restartStep = RestartStep::PrimeBeforeStart;
    scheduleReceiverCountRestartStep();
}

void MetisClient::scheduleReceiverCountRestartStep()
{
    m_restartStepClock.restart();
    if (m_restartTimer)
        m_restartTimer->start(kPrimingBankSpacingMs);
}

void MetisClient::cancelReceiverCountRestart() noexcept
{
    if (m_restartTimer)
        m_restartTimer->stop();
    m_restartStep = RestartStep::Idle;
}

void MetisClient::advanceReceiverCountRestart()
{
    if (m_restartStep == RestartStep::Idle)
        return;
    if (!m_running || !hasCommandTransport()) {
        cancelReceiverCountRestart();
        return;
    }
    const qint64 remainingMs = kPrimingBankSpacingMs - m_restartStepClock.elapsed();
    if (remainingMs > 0) {
        if (m_restartTimer)
            m_restartTimer->start(static_cast<int>(remainingMs));
        return;
    }

    switch (m_restartStep) {
    case RestartStep::Idle:
        return;

    case RestartStep::PrimeBeforeStart:
        sendPrimingBank(kPrimingFramesPerBank);
        m_restartStep = RestartStep::Start;
        scheduleReceiverCountRestartStep();
        return;

    case RestartStep::Start: {
        while (m_socket && m_socket->hasPendingDatagrams()) {
            m_socket->receiveDatagram();
            ++m_restartStalePackets;
        }
        if (m_restartStalePackets > 0)
            qInfo() << "MetisClient: discarded" << m_restartStalePackets
                    << "datagram(s) received between the restart's stop and start"
                       " (old-layout EP6, plus any EP4 or stray reply)";

        m_blocks.clear();

        m_haveRxSeq = false;
        m_expectedRxSeq = 0;
        m_havePttFence = false;
        m_pttStaleRun = 0;
        m_radioPttArmed = false;
        m_haveEp4Seq = false;
        m_expectedEp4Seq = 0;
        resetBandscopeGate();
        failPendingBandscopeFrame(QStringLiteral("the receiver count changed"));
        m_sinceLastEp6.restart();
        m_silenceRecoveryArmed = false;

        m_restartStep = RestartStep::PrimeAfterStart;
        countTx(sendCommandDatagram(metisStart(m_watchdogEnabled)));
        sendPrimingBank(kPrimingFramesPerBank);
        scheduleReceiverCountRestartStep();
        return;
    }

    case RestartStep::PrimeAfterStart:
        sendPrimingBank(kPrimingFramesPerBank);
        m_restartStep = RestartStep::Finish;
        scheduleReceiverCountRestartStep();
        return;

    case RestartStep::Finish:
        m_restartStep = RestartStep::Idle;
        armStartRetry();

        if (m_params.bandscope)
            applyBandscopeGate();
        return;
    }
}

void MetisClient::setLnaGainDb(int db)
{
    m_params.lnaGainDb = db;
    m_ccGain = ccRxGain(db);
    applyTxLnaGain();
}

void MetisClient::applyTxLnaGain(bool alsoGainBank)
{
    const Cc bank = ccTxLnaGain(m_params.lnaGainDb, m_params.pureSignal);
    if (bank == m_ccTxLnaGain) {
        if (alsoGainBank)
            queueOneShotIfRunning(currentGainBank());
        return;
    }
    m_ccTxLnaGain = bank;
    const bool releasing = (bank[3] & 0x80) == 0;
    if (releasing)
        queueOneShotIfRunning(currentGainBank());
    queueOneShotIfRunning(bank);
    if (!releasing && alsoGainBank)
        queueOneShotIfRunning(currentGainBank());
}

void MetisClient::setBandFilter(int ocFilterByte)
{
    const std::uint8_t oc = static_cast<std::uint8_t>(ocFilterByte & 0x7F);
    if (oc == m_params.ocFilterByte)
        return;
    m_params.ocFilterByte = oc;
    m_ccConfig = ccConfig(m_params.sampleRate, effectiveNumRx(), oc,
                          m_params.ditherBit, m_params.randomBit);
}

void MetisClient::setDitherRandomBits(bool dither, bool random)
{
    if (dither == m_params.ditherBit && random == m_params.randomBit)
        return;
    m_params.ditherBit = dither;
    m_params.randomBit = random;
    m_ccConfig = ccConfig(m_params.sampleRate, effectiveNumRx(),
                          m_params.ocFilterByte, dither, random);
}

void MetisClient::setLocalCodec(bool present)
{
    if (present == m_params.hasCodec)
        return;
    m_params.hasCodec = present;
    if (!present) {
        m_speakerAudio.clear();
        m_codecMicPending.clear();
        m_codecMicDecimator.reset();
    }
}

void MetisClient::setCodecMicCapture(bool on)
{
    if (on == m_codecMicCapture) {
        return;
    }
    m_codecMicCapture = on;
    m_codecMicPending.clear();
    m_codecMicRounds.clear();
    m_codecMicDecimator.reset();
}

void MetisClient::setCodecMicBoost(bool codecMicInput, bool on)
{
    on = codecMicInput && on;
    if (codecMicInput == m_params.codecMicInput && on == m_params.codecMicBoost) {
        return;
    }
    m_params.codecMicInput = codecMicInput;
    m_params.codecMicBoost = on;
    m_ccTxDrive = txDriveBank();
    queueOneShotIfRunning(m_ccTxDrive);
}

void MetisClient::setGatewareSidetone(bool present, int volume, int pitchHz, int cwHangTimeMs)
{
    const bool switchedOn = present && !m_params.gatewareSidetone;
    const bool volumeChanged = switchedOn || volume != m_params.sidetoneVolume;
    const bool hangPitchChanged = switchedOn
        || ccCwSidetonePitch(pitchHz, cwHangTimeMs)
            != ccCwSidetonePitch(m_params.sidetonePitchHz, m_params.cwHangTimeMs);
    m_params.gatewareSidetone = present;
    m_params.sidetoneVolume = volume;
    m_params.sidetonePitchHz = pitchHz;
    m_params.cwHangTimeMs = cwHangTimeMs;
    if (volumeChanged)
        markGatedChanged(kC0CwConfig);
    if (hangPitchChanged)
        markGatedChanged(kC0CwHangPitch);
    if (!present) {
        resetGatedBanks();
        std::erase_if(m_oneShot, [](const Cc& bank) {
            return bank[0] == kC0CwConfig || bank[0] == kC0CwHangPitch;
        });
        return;
    }
    if (volumeChanged)
        queueOneShotIfRunning(ccCwSidetoneVolume(volume));
    if (hangPitchChanged) {
        std::erase_if(m_oneShot, [](const Cc& bank) { return bank[0] == kC0CwHangPitch; });
        queueOneShotIfRunning(ccCwSidetonePitch(pitchHz, cwHangTimeMs));
    }
}

void MetisClient::setGatewareKeyer(bool present, const CwKeyerSettings& keyer)
{
    const bool changed = (present && !m_params.gatewareKeyer) || !(keyer == m_params.keyer);
    m_params.gatewareKeyer = present;
    m_params.keyer = keyer;
    if (changed)
        markGatedChanged(kC0CwKeyer);
    if (!present) {
        m_gated[static_cast<std::size_t>(gatedIndex(kC0CwKeyer))] = GatedBank{std::nullopt, m_pttReports};
        std::erase_if(m_oneShot, [](const Cc& bank) { return bank[0] == kC0CwKeyer; });
        return;
    }
    if (changed) {
        queueOneShotIfRunning(ccCwKeyer(keyer));
    }
}

void MetisClient::submitSpeakerAudio(const QByteArray& interleavedInt16)
{
    if (!m_params.hasCodec)
        return;
    const auto n = static_cast<std::size_t>(interleavedInt16.size()) / sizeof(std::int16_t);
    if (n == 0)
        return;
    const char* raw = interleavedInt16.constData();
    for (std::size_t i = 0; i < n; ++i) {
        std::int16_t v = 0;
        std::memcpy(&v, raw + i * sizeof(std::int16_t), sizeof(v));
        m_speakerAudio.push_back(v);
    }
    static_assert(kSpeakerAudioCapSamples % 2 == 0,
                  "the cap counts samples, so it must hold whole L/R frames");
    while (m_speakerAudio.size() > kSpeakerAudioCapSamples)
        m_speakerAudio.pop_front();
}

void MetisClient::clearSpeakerAudio()
{
    m_speakerAudio.clear();
}

void MetisClient::setCl1RefClock(bool externalRef)
{
    m_params.cl1RefClock = externalRef;
    if (!m_running) {
        return;
    }
    queueCl1Sequence(externalRef);
}

bool MetisClient::cl1RecoveryPendingFor(const QString& serial) noexcept
{
    if (serial.isEmpty()) {
        return false;
    }
    Cl1RecoveryRegistry& registry = cl1RecoveryRegistry();
    const std::lock_guard lock(registry.mutex);
    return registry.serials.contains(serial);
}

bool MetisClient::isCl1Bank(const Cc& bank) noexcept
{
    return bank[0] == kC0I2c1 && bank[1] == kI2cCookieWrite
        && bank[2] == (kI2cStopAtEnd | kVersaClockI2cAddr);
}

void MetisClient::queueCl1Sequence(bool externalRef)
{
    dropQueuedCl1Banks();
    if (externalRef) {
        if (m_params.radioSerial.isEmpty()) {
            qCWarning(lcHl2) << "HL2: switching CL1 on for a radio with no serial —"
                             << "this session cannot offer to switch it back";
        } else {
            Cl1RecoveryRegistry& registry = cl1RecoveryRegistry();
            const std::lock_guard lock(registry.mutex);
            registry.serials.insert(m_params.radioSerial);
        }
    }
    m_cl1SequenceRadio = m_params.radioSerial;
    m_cl1SequenceIsOff = !externalRef;
    m_cl1BanksUnsent = static_cast<int>(kVersaClockCl1Banks);
    for (const Cc& bank : versaClockCl1Banks(externalRef)) {
        m_oneShot.push_back(bank);
    }
    qCInfo(lcHl2) << "HL2: CL1 reference clock ->"
                  << (externalRef ? "external 10 MHz" : "onboard crystal")
                  << "— queued" << kVersaClockCl1Banks << "VersaClock writes";
}

void MetisClient::dropQueuedCl1Banks()
{
    std::erase_if(m_oneShot, isCl1Bank);
    m_cl1BanksUnsent = 0;
    m_cl1BankOnBuiltPacket = false;
    m_cl1SequenceRadio.clear();
    m_cl1SequenceIsOff = false;
}

void MetisClient::setAtuTuneRequest(bool request)
{
    if (!m_running) {
        qCDebug(lcHl2) << "HL2: ATU tune request refused — no session is running";
        return;
    }
    if (request == m_atuTune)
        return;
    m_atuTune = request;
    m_ccTxDrive = txDriveBank();
    queueOneShotIfRunning(m_ccTxDrive);
}

void MetisClient::setIoBoardTxFrequencyHz(quint64 hz)
{
    if (!m_running)
        return;
    if (m_ioBoardTxFreqSent && hz == m_ioBoardTxFreqHz)
        return;
    m_ioBoardTxFreqSent = true;
    m_ioBoardTxFreqHz = hz;
    qCInfo(lcHl2).nospace()
        << "HL2 IO board: TX frequency -> "
        << QString::number(static_cast<double>(hz) / 1.0e6, 'f', 6)
        << " MHz (I2C2 chip 0x1D, 5 banks)";
    for (const Cc& bank : ccIoBoardTxFrequency(hz))
        m_oneShot.push_back(bank);
}

void MetisClient::requestPipelineReset()
{
}

bool MetisClient::requestRegister(int addr, quint32 data, bool subsystemRead)
{
    static constexpr int kRequestableAddresses[] = {
        kC0AdcGain >> 1,
        kC0AdcAssignOrTxGain >> 1,
    };
    if (std::find(std::begin(kRequestableAddresses), std::end(kRequestableAddresses), addr)
        == std::end(kRequestableAddresses))
        return false;

    if (subsystemRead)
        return false;

    if (!m_running || !m_linkUp)
        return false;

    Hl2ControlRequest::Request r;
    r.addr = addr;
    r.data = data;
    r.echo = Hl2ControlRequest::Echo::Exact;
    return m_ccRequest.arm(r);
}

void MetisClient::requestIoBoardStatus()
{
    if (!m_running || !m_linkUp) {
        emit ioBoardStatusFailed(QStringLiteral("the radio is not streaming"));
        return;
    }
    Hl2ControlRequest::Request r;
    r.addr = kC0I2c2 >> 1;
    r.data = kIoBoardStatusReadData;
    r.echo = Hl2ControlRequest::Echo::SubsystemRead;
    if (!m_ccRequest.arm(r)) {
        emit ioBoardStatusFailed(
            QStringLiteral("another control request is outstanding or quarantined"));
    }
}

void MetisClient::publishControlVerdict()
{
    const auto reply = m_ccRequest.takeReply();
    if (!reply)
        return;
    if (reply->outcome != Hl2ControlRequest::Outcome::Answered) {
        publishControlFailure(reply->addr,
                              reply->outcome == Hl2ControlRequest::Outcome::Refused);
    } else if (reply->addr == (kC0I2c2 >> 1)) {
        if (reply->data == kIoBoardStatusReadData) {
            emit ioBoardStatusFailed(kIoBoardBusBusy);
        } else {
            emit ioBoardStatusReady(reply->data);
        }
    } else {
        emit controlReplyReady(reply->addr, reply->data);
    }
}

void MetisClient::publishControlFailure(int addr, bool refused)
{
    if (addr == (kC0I2c2 >> 1)) {
        emit ioBoardStatusFailed(refused ? kIoBoardBusBusy
                                         : QStringLiteral("the radio did not answer"));
        return;
    }
    emit controlRequestFailed(addr, refused);
}

qint64 MetisClient::controlNowMs() const noexcept
{
    return m_controlClock.isValid() ? m_controlClock.elapsed() : 0;
}

void MetisClient::tickControlRequest(qint64 nowMs)
{
    m_ccRequest.onEp6Frame(nowMs);
    publishControlVerdict();
}

void MetisClient::ingestControlResponse(const Ep6Response& resp)
{
    m_ccRequest.onResponse(resp);
    publishControlVerdict();
}

bool MetisClient::setMox(bool keyed, const TxCoordinator::Operation& operation)
{
    return setMoxImpl(keyed, operation, false);
}

bool MetisClient::setCwMox(bool keyed, const TxCoordinator::Operation& operation)
{
    return setMoxImpl(keyed, operation, true);
}

bool MetisClient::setCwKeyDownRaisingMox(const TxCoordinator::Operation& operation,
                                         std::chrono::steady_clock::time_point scheduledAt,
                                         std::chrono::steady_clock::time_point releaseAt,
                                         const TxCoordinator::Completion& completion)
{
    if (!setCwKeyDown(true, operation, scheduledAt, releaseAt, completion)) {
        return false;
    }
    if (m_mox && m_moxOperation.permitsDispatch(TxCoordinator::monotonicMs())) {
        return false;
    }
    return setCwMox(true, operation);
}

bool MetisClient::setMoxImpl(bool keyed, const TxCoordinator::Operation& operation, bool cwBreakIn)
{
    if (!TxCoordinator::Command{operation, keyed}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return false;
    }
    const bool newOver = keyed && m_overFlushOwed && !m_moxOperation.sameOperation(operation);
    if (newOver) {
        flushTxIq();
    }
    const bool was = m_mox;
    if (keyed && (!m_txAllowed || !m_running)) {
        keyed = false;
    }
    m_mox = keyed;
    if (m_mox != was || newOver) {
        m_psAdcWindowGeneration = 0;
    }
    m_overFlushOwed = m_overFlushOwed || m_mox;
    m_moxOperation = keyed
        ? (cwBreakIn ? operation.heldCwKeying() : operation.heldKeying()) : operation;
    if (m_mox == was && !(newOver && m_mox))
        return newOver;

    if (m_params.pureSignal)
        queueOneShotIfRunning(currentGainBank());

    m_keyDownReportPending = m_mox;
    if (m_mox) {
        m_keyDownUnderflowBase = m_txUnderflowSamples;
        m_keyDownPrimeHoldBase = m_txPrimeHoldPackets;
    }

    if (m_mox) {
        armTxIqPrime();
        if (m_bsState != BandscopeState::Idle)
            bandscopeDisarm(m_bsState != BandscopeState::Arming);
        failPendingBandscopeFrame(QStringLiteral("the radio started transmitting"));
    } else {
        m_sinceUnkey.restart();
    }
    return newOver;
}

void MetisClient::setTxFrequencyHz(std::uint32_t hz)
{
    qCDebug(lcHl2) << "HL2: TX NCO <-" << hz << "Hz (commanded)";
    m_ccTxFreq = ccTxFreq(hz);
    queueOneShotIfRunning(m_ccTxFreq);
    applyPureSignalNcos();
}

void MetisClient::setTxDriveLevel(int level)
{
    if (!m_txAllowed)
        level = 0;
    m_txDriveLevel = std::clamp(level, 0, kTxDriveMax);
    m_ccTxDrive = txDriveBank();
    queueOneShotIfRunning(m_ccTxDrive);
}

void MetisClient::resetTxDriveForSession()
{
    m_txRoute = m_params.txRoute;
    m_txDriveLevel = 0;
    m_txRouteInRotation = m_txRoute != TxRoute::Ant;
    m_ccTxDrive = txDriveBank();
}

Cc MetisClient::txDriveBank() const noexcept
{
    return ccTxDriveForRoute(m_txRoute, m_txDriveLevel, m_txAllowed, m_atuTune,
                             m_params.codecMicBoost);
}

bool MetisClient::txRouteChangeBlocked() const noexcept
{
    return m_mox || m_telemetry.ptt
        || (m_sinceUnkey.isValid() && m_sinceUnkey.elapsed() < kTxRouteUnkeyHoldMs);
}

void MetisClient::setTxRoute(int route, int level)
{
    const bool known = route == static_cast<int>(TxRoute::Ant)
                    || route == static_cast<int>(TxRoute::Rf1);
    const TxRoute next = known ? static_cast<TxRoute>(route) : m_txRoute;
    if (known && next == m_txRoute) {
        setTxDriveLevel(level);
        return;
    }
    if (!known || txRouteChangeBlocked()) {
        qCInfo(lcHl2) << "HL2: TX route change refused —"
                      << (known ? "transmitting or in the unkey tail" : "unknown route");
        emit txRouteRefused(static_cast<int>(m_txRoute));
        return;
    }
    m_txRoute = next;
    m_params.txRoute = next;
    if (next != TxRoute::Ant) {
        m_txRouteInRotation = true;
    }
    qCInfo(lcHl2) << "HL2: TX route <-" << (next == TxRoute::Rf1 ? "RF1" : "ANT");
    setTxDriveLevel(level);
}

bool MetisClient::setCwKeyDown(bool down, const TxCoordinator::Operation& operation,
                               std::chrono::steady_clock::time_point scheduledAt,
                               std::chrono::steady_clock::time_point releaseAt,
                               const TxCoordinator::Completion& completion)
{
    if (!TxCoordinator::Command{operation, down}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return false;
    }
    if (down && !m_txAllowed) {
        return false;
    }
    const bool scheduled = scheduledAt != std::chrono::steady_clock::time_point{} && m_running;
    if (!scheduled) {
        flushCwSchedule();
    }
    if (!down && !m_cwMode && m_cwScheduleCount == 0) {
        return false;
    }
    if (down && scheduled && m_cwOverRefused) {
        ++m_cwRefusedDowns;
        return false;
    }
    if (down) {
        enterCwMode(operation);
    }
    if (!scheduled) {
        if (down) {
            addCwHold(operation);
        } else {
            m_cwKeyDown = false;
            releaseCwHolds();
        }
        m_cwOperation = down ? operation.heldCwKeying() : operation;
        return down;
    }
    std::int64_t target = cwSampleAt(scheduledAt) + m_cwEdgeLeadSamples + m_cwShiftSamples;
    if (!down) {
        if (m_cwReleaseOwed) {
            m_cwReleaseOwed = false;
            std::size_t at = m_cwScheduleCount;
            while (at > 0 && !(m_cwSchedule[at - 1].release && !m_cwSchedule[at - 1].down)) {
                --at;
            }
            if (at == 0) {
                if (m_cwMode && !m_cwKeyDown && m_cwEnvelope > 0.0) {
                    m_cwFallCompletion = completion;
                }
                return false;
            }
            if (target >= m_cwSchedule[at - 1].sample) {
                m_cwSchedule[at - 1].completion = completion;
                return false;
            }
            for (std::size_t i = at; i < m_cwScheduleCount; ++i) {
                m_cwSchedule[i - 1] = std::move(m_cwSchedule[i]);
            }
            m_cwSchedule[--m_cwScheduleCount] = {};
        }
        scheduleCwKeyUp(target, operation, false, completion);
        return false;
    }
    if (target < m_cwFrameSample) {
        const std::int64_t shift = m_cwShiftSamples + (m_cwFrameSample - target);
        if (shift > kCwMaxEdgeShiftSamples) {
            m_cwOverRefused = true;
            ++m_cwRefusedDowns;
            flushCwSchedule();
            logCwFailSafe("scheduled key-down later than the shift bound refused; no carrier until the over ends");
            emit cwOverRefused();
            return false;
        }
        m_cwShiftSamples = shift;
        target = m_cwFrameSample;
        ++m_cwShiftedElements;
        logCwFailSafe("late scheduled key-down: the over shifted");
    }
    const bool withRelease = releaseAt > scheduledAt;
    if (m_cwScheduleCount + (withRelease ? 2 : 1) > kCwScheduleCapacity) {
        flushCwSchedule();
        ++m_cwScheduleOverflows;
        logCwFailSafe("scheduled CW edges overflowed; keyed up");
        return false;
    }
    (void)insertCwEdge(CwScheduledEdge{target, true, operation, false});
    m_cwReleaseOwed = withRelease;
    if (withRelease) {
        scheduleCwKeyUp(cwSampleAt(releaseAt) + m_cwEdgeLeadSamples + m_cwShiftSamples, operation, true, {});
    }
    return true;
}

void MetisClient::scheduleCwKeyUp(std::int64_t target, const TxCoordinator::Operation& operation,
                                  bool release, const TxCoordinator::Completion& completion)
{
    if (target < m_cwFrameSample) {
        ++m_cwLateKeyUps;
        m_cwKeyDown = false;
        m_cwForceUpSample = -1;
        m_cwOperation = operation;
        if (!release && m_cwMode && m_cwEnvelope > 0.0) {
            m_cwFallCompletion = completion;
        }
        publishCwUpOnAir(m_cwFrameSample);
        return;
    }
    if (!insertCwEdge(CwScheduledEdge{target, false, operation, release, completion})) {
        flushCwSchedule();
        ++m_cwScheduleOverflows;
        logCwFailSafe("scheduled CW edges overflowed; keyed up");
        return;
    }
    publishCwUpOnAir(target);
}

void MetisClient::publishCwUpOnAir(std::int64_t sample) noexcept
{
    constexpr std::int64_t kNsPerSecond = 1'000'000'000;
    const auto onAir = m_cwAnchor + std::chrono::nanoseconds(
        (sample / kEp2AudioRateHz) * kNsPerSecond + (sample % kEp2AudioRateHz) * kNsPerSecond / kEp2AudioRateHz);
    m_cwUpOnAirTicks.store(std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                               onAir.time_since_epoch()).count(),
                           std::memory_order_release);
}

bool MetisClient::insertCwEdge(const CwScheduledEdge& edge)
{
    if (m_cwScheduleCount == kCwScheduleCapacity) {
        return false;
    }
    std::size_t at = m_cwScheduleCount;
    while (at > 0 && m_cwSchedule[at - 1].sample > edge.sample) {
        m_cwSchedule[at] = std::move(m_cwSchedule[at - 1]);
        --at;
    }
    m_cwSchedule[at] = edge;
    ++m_cwScheduleCount;
    return true;
}

std::int64_t MetisClient::cwSampleAt(std::chrono::steady_clock::time_point t) const noexcept
{
    constexpr std::int64_t kNsPerSecond = 1'000'000'000;
    const std::int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t - m_cwAnchor).count();
    if (ns == std::numeric_limits<std::int64_t>::min()) {
        return std::numeric_limits<std::int64_t>::min() / 2;
    }
    const std::int64_t mag = ns < 0 ? -ns : ns;
    const std::int64_t part = (mag % kNsPerSecond) * kEp2AudioRateHz;
    const std::int64_t whole = (mag / kNsPerSecond) * kEp2AudioRateHz + part / kNsPerSecond;
    return ns < 0 ? -(whole + (part % kNsPerSecond != 0 ? 1 : 0)) : whole;
}

void MetisClient::enterCwMode(const TxCoordinator::Operation& operation)
{
    if (!m_cwMode) {
        abandonTxIq();
        m_cwEnvelope = 0.0;
        reportTxUnderflowRun();
    }
    m_cwMode = true;
    m_cwOperation = operation.heldCwKeying();
}

void MetisClient::applyDueCwEdges(std::int64_t sample, qint64 nowMs)
{
    while (m_cwScheduleCount > 0 && m_cwSchedule[0].sample <= sample) {
        CwScheduledEdge edge = std::move(m_cwSchedule[0]);
        for (std::size_t i = 1; i < m_cwScheduleCount; ++i) {
            m_cwSchedule[i - 1] = std::move(m_cwSchedule[i]);
        }
        m_cwSchedule[--m_cwScheduleCount] = {};
        if (!edge.down) {
            m_cwFallCompletion = std::move(edge.completion);
            m_cwKeyDown = false;
            m_cwForceUpSample = -1;
            pruneCwHolds(nowMs);
            if (m_cwMode && !edge.release && m_cwScheduleCount == 0) {
                m_cwOperation = edge.operation;
            }
        } else if (m_txAllowed && edge.operation.permitsDispatch(nowMs)) {
            enterCwMode(edge.operation);
            m_cwKeyDown = true;
            m_cwForceUpSample = edge.sample + kCwMaxScheduledElementSamples;
        }
    }
    if (m_cwKeyDown && m_cwForceUpSample >= 0 && sample >= m_cwForceUpSample) {
        m_cwKeyDown = false;
        m_cwForceUpSample = -1;
        ++m_cwForcedKeyUps;
        logCwFailSafe("scheduled key-down held past the element cap; forced up");
    }
}

void MetisClient::flushCwSchedule() noexcept
{
    for (std::size_t i = 0; i < m_cwScheduleCount; ++i) {
        m_cwSchedule[i] = {};
    }
    if (m_cwScheduleCount > 0 || m_cwForceUpSample >= 0) {
        m_cwKeyDown = false;
    }
    m_cwScheduleCount = 0;
    m_cwForceUpSample = -1;
    m_cwReleaseOwed = false;
    m_cwFallCompletion = {};
    m_cwUpOnAirTicks.store(0, std::memory_order_release);
}

void MetisClient::resetCwShift() noexcept
{
    m_cwShiftSamples = 0;
    m_cwOverRefused = false;
    m_cwEdgeLeadSamples = cwLeadSamplesOfMs(m_cwEdgeLeadRequestedMs);
    m_cwEdgeLeadMsInForce.store(m_cwEdgeLeadRequestedMs, std::memory_order_release);
}

void MetisClient::setCwEdgeLeadMs(int ms)
{
    m_cwEdgeLeadRequestedMs = Hl2Settings::clampCwEdgeLeadMs(ms);
    if (!m_cwMode && m_cwScheduleCount == 0) {
        m_cwEdgeLeadSamples = cwLeadSamplesOfMs(m_cwEdgeLeadRequestedMs);
        m_cwEdgeLeadMsInForce.store(m_cwEdgeLeadRequestedMs, std::memory_order_release);
    }
}

void MetisClient::logCwFailSafe(const char* what)
{
    if (m_cwFailSafeLogClock.isValid() && m_cwFailSafeLogClock.elapsed() < 1000) {
        return;
    }
    m_cwFailSafeLogClock.restart();
    qCWarning(lcHl2) << "HL2 CW:" << what << "(shift" << m_cwShiftSamples << "samples; totals: shifted"
                     << m_cwShiftedElements << "refused downs" << m_cwRefusedDowns << "late ups" << m_cwLateKeyUps
                     << "overflows" << m_cwScheduleOverflows << "forced ups" << m_cwForcedKeyUps << ")";
}

void MetisClient::addCwHold(const TxCoordinator::Operation& operation)
{
    pruneCwHolds(TxCoordinator::monotonicMs());
    if (m_cwHoldCount == kCwHoldCapacity) {
        std::move(m_cwHolds.begin() + 1, m_cwHolds.end(), m_cwHolds.begin());
        --m_cwHoldCount;
    }
    m_cwHolds[m_cwHoldCount++] = operation;
}

void MetisClient::pruneCwHolds(qint64 nowMs)
{
    std::size_t kept = 0;
    for (std::size_t i = 0; i < m_cwHoldCount; ++i) {
        if (m_cwHolds[i].permitsDispatch(nowMs)) {
            if (kept != i) {
                m_cwHolds[kept] = std::move(m_cwHolds[i]);
            }
            ++kept;
        }
    }
    for (std::size_t i = kept; i < m_cwHoldCount; ++i) {
        m_cwHolds[i] = {};
    }
    m_cwHoldCount = kept;
}

void MetisClient::releaseCwHolds() noexcept
{
    for (std::size_t i = 0; i < m_cwHoldCount; ++i) {
        m_cwHolds[i] = {};
    }
    m_cwHoldCount = 0;
}

void MetisClient::clearCwKeying()
{
    flushCwSchedule();
    resetCwShift();
    releaseCwHolds();
    m_cwMode = false;
    m_cwKeyDown = false;
    m_cwEnvelope = 0.0;
    abandonTxIq();
    reportTxUnderflowRun();
}

void MetisClient::queueTxIq(std::span<const std::complex<float>> iq, const TxCoordinator::Context& context)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_txIqContext.sameContext(context)) {
        abandonTxIq();
        m_txIqContext = context;
    }
    for (const auto& s : iq)
        m_txIq.push_back(s);
    while (m_txIq.size() > kTxQueueMax) {
        m_txIq.pop_front();
        ++m_txOverflowSamples;
    }
}

void MetisClient::setTxTestTone(double offsetHz, double amplitude, const TxCoordinator::Operation& operation)
{
    if (!TxCoordinator::Command{operation, amplitude > 0.0}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    m_toneOperation = operation;
    m_toneHz = offsetHz;
    m_toneAmp = amplitude < 0.0 ? 0.0 : (amplitude > 1.0 ? 1.0 : amplitude);
    if (m_toneAmp == 0.0)
        m_tonePhase = 0.0;
}

void MetisClient::flushTxIq()
{
    m_overFlushOwed = false;
    abandonTxIq();
    reportTxUnderflowRun();
}

void MetisClient::armTxIqPrime() noexcept
{
    m_txIqPrimeTarget = kTxPrimeTargetSamples;
    m_txIqPrimeHeldPackets = 0;
}

void MetisClient::abandonTxIq()
{
    m_txIq.clear();
    m_txIqTrimArmed = false;
    armTxIqPrime();
}

bool MetisClient::txIqPrimeHolds()
{
    if (m_txIqPrimeTarget == 0)
        return false;
    if (m_txIq.empty())
        return false;
    const bool reached = m_txIq.size() >= m_txIqPrimeTarget;
    const bool expired = m_txIqPrimeHeldPackets >= kTxPrimeMaxHoldPackets;
    if (!reached && !expired) {
        ++m_txIqPrimeHeldPackets;
        ++m_txPrimeHoldPackets;
        return true;
    }
    if (!reached)
        ++m_txPrimeDeadlineReleases;
    qCDebug(lcHl2Tx) << "HL2 tx fifo: prime let go at depth" << m_txIq.size()
                     << "of target" << m_txIqPrimeTarget << "after holding"
                     << m_txIqPrimeHeldPackets << "keyed EP2 packet(s) of silence"
                     << "with samples waiting"
                     << (reached ? "(target reached)."
                                 : "(DEADLINE: the producer stopped short of the target).");
    m_txIqPrimeTarget = 0;
    m_txIqPrimeHeldPackets = 0;
    return false;
}

void MetisClient::trimTxIqAfterUnderflow()
{
    if (!m_txIqTrimArmed || m_txIq.size() <= kTxPrimeTargetSamples + kTxTrimMarginSamples)
        return;
    const std::size_t drop = m_txIq.size() - kTxPrimeTargetSamples;
    m_txIq.erase(m_txIq.begin(), m_txIq.begin() + static_cast<std::ptrdiff_t>(drop));
    m_txTrimSamples += drop;
    ++m_txTrimEvents;
    qCDebug(lcHl2Tx) << "HL2 tx fifo: backlog after a mid-over starvation trimmed by" << drop
                     << "sample(s) to the prime target" << kTxPrimeTargetSamples
                     << "(totals since process start:" << m_txTrimEvents << "trim(s) /"
                     << m_txTrimSamples << "samples).";
}

void MetisClient::reportTxUnderflowRun()
{
    m_txIqTrimArmed = false;
    m_txUnderflowRunQuietPackets = 0;
    if (m_txUnderflowRunPackets == 0)
        return;
    qCDebug(lcHl2Tx) << "HL2 tx fifo: HOST queue starved for"
                     << m_txUnderflowRunPackets << "EP2 packet(s),"
                     << m_txUnderflowRunSamples
                     << "sample(s) of substituted silence on the air"
                     << "(totals SINCE PROCESS START, not since this link came"
                     << "up and not per radio: underflow" << m_txUnderflowPackets
                     << "packets /" << m_txUnderflowSamples << "samples, overflow"
                     << m_txOverflowSamples << "samples, trim" << m_txTrimSamples
                     << "samples)."
                     << "This is the CLIENT's queue, not the radio's DSIQ FIFO:"
                     << "the EP2 frame went out full size on schedule, so the"
                     << "gateware's fill and pacingFault readings are unaffected"
                     << "by it and cannot be used to rule it out.";
    m_txUnderflowRunPackets = 0;
    m_txUnderflowRunSamples = 0;
}

void MetisClient::reportKeyDown()
{
    m_keyDownReportPending = false;
    m_lastKeyDownUnderflowSamples = m_txUnderflowSamples - m_keyDownUnderflowBase;
    m_lastKeyDownPrimeHoldPackets = m_txPrimeHoldPackets - m_keyDownPrimeHoldBase;
    const auto ms = [](double samples) {
        return QString::number(1000.0 * samples / kEp2AudioRateHz, 'f', 2);
    };
    const int chain = TxChainLatency::voiceProcessorFrames();
    const QString chainText = chain >= 0
        ? QStringLiteral("%1 frames (%2 ms)").arg(chain).arg(ms(chain))
        : QStringLiteral("n/a (the transmit audio is not on the microphone path)");
    qCDebug(lcHl2Tx).nospace().noquote()
        << "HL2 tx key-down: first queued IQ after "
        << m_lastKeyDownUnderflowSamples << " samples ("
        << ms(static_cast<double>(m_lastKeyDownUnderflowSamples))
        << " ms) of EMPTY-QUEUE keyed silence (txUnderflowSamples since MOX-on)"
        << " and " << m_lastKeyDownPrimeHoldPackets << " packet(s) ("
        << ms(static_cast<double>(m_lastKeyDownPrimeHoldPackets * kTxSamplesPerPacket))
        << " ms) HELD BY THE PRIME with samples waiting (txPrimeHoldPackets since"
        << " MOX-on); upstream of the queue, TxVoiceProcessor::latencyFrames() = "
        << chainText
        << ". None of these includes the WDSP TXA channel's own delay, which is"
        << " fixed by its configuration and measured offline (hl2_tx_latency_test).";
}

std::array<std::uint8_t, kUsbPacketSize> MetisClient::buildNextControlPacket()
{
    return buildNextControlPacket(controlNowMs());
}

std::array<std::uint8_t, kUsbPacketSize> MetisClient::buildNextControlPacket(qint64 nowMs)
{
    const qint64 now = TxCoordinator::monotonicMs();
    if (!m_moxOperation.permitsDispatch(now)) {
        m_mox = false;
    }
    if (!m_cwOperation.permitsDispatch(now)) {
        releaseCwHolds();
        m_cwMode = false;
        m_cwKeyDown = false;
        m_cwEnvelope = 0.0;
        m_cwForceUpSample = -1;
    }
    if (!m_cwMode && !m_mox) {
        bool liveDownPending = false;
        for (std::size_t i = 0; i < m_cwScheduleCount; ++i) {
            liveDownPending = liveDownPending
                || (m_cwSchedule[i].down && m_cwSchedule[i].operation.permitsDispatch(now));
        }
        if (!liveDownPending) {
            if (m_cwScheduleCount > 0) {
                flushCwSchedule();
            }
            if (m_cwOverRefused || m_cwShiftSamples != 0
                || m_cwEdgeLeadSamples != cwLeadSamplesOfMs(m_cwEdgeLeadRequestedMs)) {
                resetCwShift();
            }
        }
    }
    const std::int64_t cwFrameStart = m_cwFrameSample;
    m_cwFrameSample += kTxSamplesPerPacket;
    if (!m_cwMode && m_cwScheduleCount > 0 && m_cwSchedule[0].down
        && m_cwSchedule[0].sample < m_cwFrameSample && m_txAllowed
        && m_cwSchedule[0].operation.permitsDispatch(now)) {
        enterCwMode(m_cwSchedule[0].operation);
    }
    if (!m_toneOperation.permitsDispatch(now)) {
        m_toneAmp = 0.0;
        m_tonePhase = 0.0;
    }
    if (!m_txIqContext.permitsDispatch(TxCoordinator::monotonicMs())) {
        abandonTxIq();
    }
    m_requestOnBuiltPacket = false;
    m_cl1BankOnBuiltPacket = false;
    m_busReadOnBuiltPacket = false;
    m_i2cWriteOnBuiltPacket = false;
    m_builtAtMs = nowMs;
    m_configBus2OnBuiltPacket = configBus2Bits(m_ccConfig);
    const auto isI2cBank = [](const Cc& bank) {
        return bank[0] == kC0I2c1 || bank[0] == kC0I2c2;
    };
    const bool holdI2cWrite = nowMs - m_lastBusReadSentMs < kI2cBusSpacingMs;
    const bool requestIsBusRead = m_ccRequest.state() == Hl2ControlRequest::State::Queued
        && m_ccRequest.outstanding().addr == (kC0I2c2 >> 1);
    const bool holdBusRead = requestIsBusRead
        && (m_configBus2OnBuiltPacket != m_lastConfigBus2Sent
            || nowMs - m_lastI2cWriteSentMs < kI2cBusSpacingMs);
    std::optional<std::size_t> oneShotPick;
    {
        std::array<bool, std::tuple_size_v<decltype(m_gated)>> heldRegister{};
        for (std::size_t i = 0; i < m_oneShot.size(); ++i) {
            const Cc& bank = m_oneShot[i];
            const int g = gatedIndex(bank[0]);
            if (g < 0) {
                if (!(holdI2cWrite && isI2cBank(bank)))
                    oneShotPick = i;
                break;
            }
            if (!heldRegister[static_cast<std::size_t>(g)] && gatedMayGo(bank, nowMs)) {
                oneShotPick = i;
                break;
            }
            heldRegister[static_cast<std::size_t>(g)] = true;
        }
    }
    Cc b;
    if (oneShotPick) {
        b = m_oneShot[*oneShotPick];
        m_oneShot.erase(m_oneShot.begin() + static_cast<std::ptrdiff_t>(*oneShotPick));
        if (const int g = gatedIndex(b[0]); g >= 0)
            m_gated[static_cast<std::size_t>(g)].applied = b;
        m_cl1BankOnBuiltPacket = isCl1Bank(b);
        m_i2cWriteOnBuiltPacket = isI2cBank(b);
    } else if (const auto rqst = holdBusRead ? std::optional<Cc>{} : m_ccRequest.wireBank()) {
        b = *rqst;
        m_busReadOnBuiltPacket = requestIsBusRead;
        m_requestOnBuiltPacket = true;
    } else {
        const std::size_t nFreq = m_ccRxFreq.size();
        const std::size_t routeSlots = (m_txRouteInRotation || m_params.codecMicInput) ? 1 : 0;
        const std::size_t sidetoneSlots = m_params.gatewareSidetone ? 2 : 0;
        const std::size_t keyerSlots = m_params.gatewareKeyer ? 1 : 0;
        const std::size_t sidetoneAt = nFreq + 2 + routeSlots;
        const std::size_t slotCount = sidetoneAt + sidetoneSlots + keyerSlots;
        const std::size_t slot = m_roundRobin % slotCount;
        if (slot < nFreq)
            b = m_ccRxFreq[slot];
        else if (slot == nFreq)
            b = currentGainBank();
        else if (slot == nFreq + 1)
            b = m_ccTxLnaGain;
        else if (slot == nFreq + 2 && routeSlots != 0)
            b = txDriveBank();
        else if (sidetoneSlots != 0 && slot == sidetoneAt)
            b = gatedRotationBank(ccCwSidetoneVolume(m_params.sidetoneVolume), nowMs)
                    .value_or(currentGainBank());
        else if (sidetoneSlots != 0 && slot == sidetoneAt + 1)
            b = gatedRotationBank(ccCwSidetonePitch(m_params.sidetonePitchHz, m_params.cwHangTimeMs),
                                  nowMs)
                    .value_or(currentGainBank());
        else
            b = gatedRotationBank(ccCwKeyer(m_params.keyer), nowMs).value_or(currentGainBank());
        ++m_roundRobin;
    }
    const bool keyed = m_mox && m_txAllowed;
    auto pkt = ep2Packet(m_txSeq++, withMox(m_ccConfig, keyed), withMox(b, keyed));
    if (!keyed || !m_cwMode) {
        m_cwFallCompletion = {};
    }

    if (keyed && m_cwMode) {
        reportTxUnderflowRun();
        constexpr int kCwRampSamples = 5 * kEp2AudioRateHz / 1000;
        constexpr double kRampStep = 1.0 / static_cast<double>(kCwRampSamples);
        constexpr double kPi = 3.14159265358979323846;
        std::vector<std::complex<float>> block(kTxSamplesPerPacket);
        if (!m_cwKeyDown && m_cwScheduleCount == 0) {
            pruneCwHolds(now);
        }
        for (int n = 0; n < kTxSamplesPerPacket; ++n) {
            applyDueCwEdges(cwFrameStart + n, now);
            if (m_cwKeyDown || m_cwHoldCount > 0) {
                m_cwEnvelope = std::min(1.0, m_cwEnvelope + kRampStep);
            } else {
                m_cwEnvelope = std::max(0.0, m_cwEnvelope - kRampStep);
            }
            if (m_cwEnvelope <= 0.0) {
                m_cwFallCompletion = {};
            }
            const double shaped = 0.5 - 0.5 * std::cos(kPi * m_cwEnvelope);
            block[static_cast<std::size_t>(n)] = {static_cast<float>(kHl2CarrierAmplitude * shaped), 0.0f};
        }
        ep2WriteTxIq(pkt, block);
    } else if (keyed && m_toneAmp > 0.0) {
        reportTxUnderflowRun();
        std::vector<std::complex<float>> block(kTxSamplesPerPacket);
        const double dphi = 2.0 * 3.14159265358979323846 * m_toneHz / kEp2AudioRateHz;
        for (int n = 0; n < kTxSamplesPerPacket; ++n) {
            block[static_cast<std::size_t>(n)] = {
                static_cast<float>(m_toneAmp * std::cos(m_tonePhase)),
                static_cast<float>(-m_toneAmp * std::sin(m_tonePhase))};
            m_tonePhase += dphi;
        }
        while (m_tonePhase > 2.0 * 3.14159265358979323846)
            m_tonePhase -= 2.0 * 3.14159265358979323846;
        ep2WriteTxIq(pkt, block);
    } else if (keyed && txIqPrimeHolds()) {
    } else if (keyed) {
        std::vector<std::complex<float>> block;
        const std::size_t n = std::min<std::size_t>(kTxSamplesPerPacket, m_txIq.size());
        block.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            block.push_back(m_txIq.front());
            m_txIq.pop_front();
        }
        if (n < static_cast<std::size_t>(kTxSamplesPerPacket)) {
            const auto shortBy = static_cast<std::uint64_t>(kTxSamplesPerPacket) - n;
            ++m_txUnderflowPackets;
            m_txUnderflowSamples += shortBy;
            ++m_txUnderflowRunPackets;
            m_txUnderflowRunSamples += shortBy;
            m_txUnderflowRunQuietPackets = 0;
            if (m_txIqPrimeTarget == 0)
                m_txIqTrimArmed = true;
        } else if (m_txUnderflowRunPackets > 0) {
            if (++m_txUnderflowRunQuietPackets >= kUnderflowRunQuietPackets) {
                trimTxIqAfterUnderflow();
                reportTxUnderflowRun();
            }
        }
        if (n > 0 && m_keyDownReportPending)
            reportKeyDown();
        if (n > 0)
            ep2WriteTxIq(pkt, block);
    } else {
        reportTxUnderflowRun();
    }
    applyDueCwEdges(m_cwFrameSample - 1, now);

    if (m_params.hasCodec && !m_speakerAudio.empty()) {
        const std::size_t want = static_cast<std::size_t>(kTxSamplesPerPacket) * 2;
        const std::size_t take = std::min(want, m_speakerAudio.size()) & ~std::size_t{1};
        if (take > 0) {
            std::vector<std::int16_t> block(m_speakerAudio.begin(),
                                            m_speakerAudio.begin()
                                                + static_cast<std::ptrdiff_t>(take));
            m_speakerAudio.erase(m_speakerAudio.begin(),
                                 m_speakerAudio.begin()
                                     + static_cast<std::ptrdiff_t>(take));
            ep2WriteTxAudio(pkt, block);
        }
    }
    return pkt;
}

void MetisClient::onControlPacketSent(qint64 bytesWritten, qint64 nowMs) noexcept
{
    const bool carriedRequest = m_requestOnBuiltPacket;
    m_requestOnBuiltPacket = false;
    if (carriedRequest && bytesWritten > 0)
        m_ccRequest.onRequestSent(nowMs);
    if (bytesWritten > 0) {
        if (m_lastConfigBus2Sent != kConfigBus2Unknown
            && m_configBus2OnBuiltPacket != m_lastConfigBus2Sent)
            m_lastI2cWriteSentMs = m_builtAtMs;
        m_lastConfigBus2Sent = m_configBus2OnBuiltPacket;
        if (m_busReadOnBuiltPacket)
            m_lastBusReadSentMs = m_builtAtMs;
        if (m_i2cWriteOnBuiltPacket)
            m_lastI2cWriteSentMs = m_builtAtMs;
    }
    m_busReadOnBuiltPacket = false;
    m_i2cWriteOnBuiltPacket = false;
    const bool carriedCl1 = m_cl1BankOnBuiltPacket;
    m_cl1BankOnBuiltPacket = false;
    if (carriedCl1 && bytesWritten > 0 && m_cl1BanksUnsent > 0) {
        if (--m_cl1BanksUnsent == 0 && m_cl1SequenceIsOff) {
            Cl1RecoveryRegistry& registry = cl1RecoveryRegistry();
            const std::lock_guard lock(registry.mutex);
            registry.serials.remove(m_cl1SequenceRadio);
            qCInfo(lcHl2) << "HL2: CL1 off sequence complete —"
                          << m_cl1SequenceRadio << "is back on its crystal";
        }
    }
}

void MetisClient::sendControlPacket()
{
    if (!m_socket && !m_packetSinkForTest) {
        return;
    }
    TxCoordinator::Dispatch audioDispatch;
    TxCoordinator::Dispatch keyDispatch = m_moxOperation.beginDispatch(
        TxCoordinator::monotonicMs(), m_mox);
    if (m_mox && !keyDispatch) {
        m_mox = false;
        keyDispatch = m_moxOperation.beginDispatch(TxCoordinator::monotonicMs(), false);
    }
    if (!m_txIq.empty() && !(m_mox && m_txAllowed)) {
        abandonTxIq();
    } else if (!m_txIq.empty()) {
        audioDispatch = m_txIqContext.beginDispatch(TxCoordinator::monotonicMs());
        if (!audioDispatch) {
            abandonTxIq();
        }
    }
    const auto packet = buildNextControlPacket();
    const qint64 written = m_packetSinkForTest ? m_packetSinkForTest(packet)
                                              : sendTo(*m_socket, packet, m_host, m_port);
    if (written > 0 && !m_mox) {
        m_moxOperation = {};
    }
    countTx(written);
    onControlPacketSent(written, controlNowMs());
}

void MetisClient::countTx(qint64 bytesWritten) noexcept
{
    if (bytesWritten <= 0)
        return;
    m_link.txBytes += static_cast<quint64>(bytesWritten);
    ++m_link.txPackets;
}

void MetisClient::accountReceiveWakeup()
{
    if (m_sinceLastWakeup.isValid()) {
        const qint64 gapUs = m_sinceLastWakeup.nsecsElapsed() / 1000;
        ++m_linkWindowWakeups;
        m_linkWindowGapSumUs += gapUs;
        m_linkWindowGapMaxUs = std::max(m_linkWindowGapMaxUs, gapUs);
    }
    m_sinceLastWakeup.restart();
}

void MetisClient::publishLinkCountersIfDue()
{
    if (m_linkWindowClock.isValid() && m_linkWindowClock.elapsed() < kLinkPublishIntervalMs)
        return;

    auto usToMs = [](qint64 us) { return static_cast<int>((us + 500) / 1000); };
    m_link.meanGapMs = m_linkWindowWakeups > 0
                           ? usToMs(m_linkWindowGapSumUs / m_linkWindowWakeups)
                           : -1;
    m_link.maxGapMs = m_linkWindowWakeups > 0 ? usToMs(m_linkWindowGapMaxUs) : -1;
    m_link.bandscopeEnabled = m_params.bandscope;

    emit linkCountersUpdated(m_link);

    m_linkWindowClock.restart();
    m_linkWindowWakeups = 0;
    m_linkWindowGapSumUs = 0;
    m_linkWindowGapMaxUs = 0;
}

void MetisClient::handleDatagram(std::span<const std::uint8_t> bytes)
{
    if (restartAwaitingStart()) {
        ++m_restartStalePackets;
        return;
    }

    m_link.rxBytes += static_cast<quint64>(bytes.size());

    const auto seq = ep6Seq(bytes);
    if (!seq) {
        if (const auto bsSeq = ep4Seq(bytes))
            handleEp4(*bsSeq, bytes);
        return;
    }
    ++m_link.rxPackets;

    m_sinceLastEp6.restart();
    if (m_silenceProbeAsking || m_silenceProbeCleared) {
        if (m_silenceProbeTimer)
            m_silenceProbeTimer->stop();
        m_silenceProbeAsking = false;
        m_silenceProbeCleared = false;
    }
    if (m_silenceRecoveryArmed) {
        m_silenceRecoveryArmed = false;
        ++m_link.silenceRecoveriesCompleted;
        qInfo() << "MetisClient: EP6 resumed after a silence recovery ("
                << m_link.silenceRecoveriesCompleted << "of"
                << m_link.silenceRecoveryAttempts
                << "attempts recovered) — no teardown was needed";
        applyBandscopeGate();
    }
    if (!m_linkUp) {
        m_linkUp = true;
        if (m_connectWatchdog)
            m_connectWatchdog->stop();
        if (m_startRetryTimer)
            m_startRetryTimer->stop();
        emit linkUp();
    }
    if (m_haveRxSeq && *seq != m_expectedRxSeq) {
        const std::uint32_t gap = *seq - m_expectedRxSeq;
        if (gap < 0x80000000u) {
            m_drops += gap;
            m_link.drops = m_drops;
            emit dropsUpdated(m_drops);
        }
        emit rxSequenceGap(gap < 0x80000000u ? gap : 0);
    }
    m_expectedRxSeq = *seq + 1;
    m_haveRxSeq = true;
    const bool ep6Fresh = acceptPttSequence(*seq);

    const std::size_t frameStarts[2] = {8, 8 + kFrameSize};
    bool telemetryChanged = false;
    for (const std::size_t fs : frameStarts) {
        if (bytes.size() < fs + 8)
            break;
        if (const auto resp = parseEp6Response(bytes.data() + fs)) {
            if (resp->ack) {
                ingestControlResponse(*resp);
            } else {
                const bool wasRadioPtt = m_telemetry.ptt;
                m_telemetry.apply(*resp);
                if (!ep6Fresh) {
                    m_telemetry.ptt = wasRadioPtt;
                } else {
                    if (m_telemetry.ptt != wasRadioPtt)
                        onRadioPttEdge(m_telemetry.ptt);
                    if (!m_telemetry.ptt)
                        m_radioPttArmed = true;
                    ++m_pttReports;
                    m_pttLastReportIdle = !m_telemetry.ptt;
                    m_pttLastReportMs = controlNowMs();
                }
                telemetryChanged = true;
                m_fwdWindow.observe(*resp);
                if (resp->raddr == 0x00 && m_telemetry.adcOverload) {
                    ++m_adcWindowSamples;
                    if (!ep6Fresh) {
                        m_psAdcWindowGeneration = 0;
                    }
                    if (*m_telemetry.adcOverload) {
                        ++m_adcWindowOverload;
                        ++m_adcOverloadReports;
                    }
                }
            }
        }
        tickControlRequest(controlNowMs());
    }
    if (telemetryChanged
        && (!m_telemetryEmitClock.isValid()
            || m_telemetryEmitClock.elapsed() >= kTelemetryMinIntervalMs)) {
        m_telemetry.adcWindowMs = m_telemetryEmitClock.isValid()
            ? static_cast<int>(m_telemetryEmitClock.elapsed()) : 0;
        m_telemetryEmitClock.restart();
        m_telemetry.adcSamples = m_adcWindowSamples;
        m_telemetry.adcOverloadSamples = m_adcWindowOverload;
        const bool psKeyed = m_mox && m_params.pureSignal;
        m_telemetry.psAdcGeneration = psKeyed && m_adcWindowSamples > 0
            ? m_psAdcWindowGeneration : 0;
        m_psAdcWindowGeneration = psKeyed ? m_psGeneration : 0;
        m_adcWindowSamples = 0;
        m_adcWindowOverload = 0;
        m_telemetry.forwardPowerPeakRaw = m_fwdWindow.peak;
        m_telemetry.forwardPowerSamples = m_fwdWindow.samples;
        m_telemetry.forwardPowerSkipped = m_fwdWindow.skipped;
        m_telemetry.reversePowerPeakRaw = m_fwdWindow.reversePeak;
        m_fwdWindow.clear();
        emit telemetryUpdated(m_telemetry);
    }

    const std::size_t numRx = m_ccRxFreq.empty() ? 1 : m_ccRxFreq.size();
    if (m_blocks.size() != numRx)
        m_blocks.resize(numRx);
    for (auto& b : m_blocks)
        b.clear();

    if (!m_codecMicCapture || !m_params.hasCodec) {
        if (ep6SamplesMulti(bytes, m_blocks) > 0) {
            emit iqBlockReady(m_blocks[0]);
            emit iqBlocksReady(m_blocks);
        }
        return;
    }
    m_codecMicRounds.clear();
    if (ep6SamplesMulti(bytes, m_blocks, m_codecMicRounds) > 0) {
        emit iqBlockReady(m_blocks[0]);
        emit iqBlocksReady(m_blocks);
    }
    m_codecMicDecimator.setRxRate(sampleRateHz(m_params.sampleRate));
    m_codecMicDecimator.push(m_codecMicRounds, m_codecMicPending);
    if (m_codecMicPending.size() >= kCodecMicEmitSamples) {
        std::vector<float> block;
        block.swap(m_codecMicPending);
        emit codecMicReady(block);
    }
}

void MetisClient::onReadyRead()
{
    accountReceiveWakeup();

    while (m_socket && m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram dg = m_socket->receiveDatagram();
        if (!m_host.isNull()
            && (!dg.senderAddress().isEqual(m_host, QHostAddress::TolerantConversion)
                || dg.senderPort() != m_port)) {
            continue;
        }
        if (!m_linkEndpointResolved) {
            const QHostAddress dest = dg.destinationAddress();
            if (!dest.isNull()) {
                m_link.localEndpoint = QStringLiteral("%1:%2")
                                           .arg(dest.toString())
                                           .arg(m_socket->localPort());
                m_linkEndpointResolved = true;
            }
        }

        if (m_silenceProbeAsking) {
            const auto bytes = asBytes(dg.data());
            if (bytes.size() >= 11 && bytes.size() < 256
                && (bytes[2] == 0x02 || bytes[2] == 0x03)) {
                if (const auto reply = parseDiscoveryReply(bytes)) {
                    onSilenceProbeAnswer(reply->streaming);
                    continue;
                }
            }
        }
        handleDatagram(asBytes(dg.data()));
    }

    publishLinkCountersIfDue();
}

void MetisClient::handleEp4(std::uint32_t seq, std::span<const std::uint8_t> bytes)
{
    ++m_link.ep4Packets;

    std::uint32_t stepDrops = 0;
    if (m_haveEp4Seq) {
        const Ep4SeqStep step = ep4SeqStep(m_expectedEp4Seq, seq);
        stepDrops = step.drops;
        m_ep4Drops += step.drops;
        if (step.rewind)
            ++m_ep4Rewinds;
    }
    m_expectedEp4Seq = (seq + 1) & (kEp4SeqModulus - 1);
    m_haveEp4Seq = true;

    m_link.ep4Drops = m_ep4Drops;
    m_link.ep4Rewinds = m_ep4Rewinds;

    bandscopeOnPacket(seq, stepDrops, bytes);
}

void MetisClient::bandscopeOnPacket(std::uint32_t seq, std::uint32_t drops,
                                    std::span<const std::uint8_t> bytes)
{
    if (m_bsTrailingPending) {
        m_bsTrailingPending = false;
        return;
    }

    const int phase = static_cast<int>(seq % static_cast<std::uint32_t>(kEp4PacketsPerBlock));

    switch (m_bsState) {
    case BandscopeState::Idle:
        return;

    case BandscopeState::Arming:
        if (phase != 0)
            return;
        m_bsState = BandscopeState::Flushing;
        m_bsPhase = 1;
        return;

    case BandscopeState::Flushing:
        if (drops != 0 || phase != m_bsPhase) {
            m_bsState = BandscopeState::Arming;
            return;
        }
        if (++m_bsPhase == kEp4PacketsPerBlock) {
            m_bsState = BandscopeState::Capturing;
            m_bsPhase = 0;
            m_bsBlock = Ep4Stats{};
            m_bsCaptureSamples = m_bsFrameRequested;
            m_bsSamples.clear();
        }
        return;

    case BandscopeState::Capturing:
        if (drops != 0 || phase != m_bsPhase) {
            m_bsState = BandscopeState::Arming;
            return;
        }
        if (const auto s = ep4Stats(bytes))
            m_bsBlock.merge(*s);
        if (m_bsCaptureSamples)
            ep4Samples(bytes, m_bsSamples);
        if (++m_bsPhase < kEp4PacketsPerBlock)
            return;

        ++m_bsBlocks;
        m_bsConsecutiveTimeouts = 0;
        m_link.bandscopeBlocks = m_bsBlocks;
        emit bandscopeBlockReady(m_bsBlock);
        const bool deliverFrame = m_bsFrameRequested && m_bsCaptureSamples
                                  && m_bsSamples.size()
                                         == static_cast<std::size_t>(kEp4BlockSamples);
        const bool retryFrame = m_bsFrameRequested && !deliverFrame;
        bandscopeDisarm(true);
        if (deliverFrame) {
            m_bsFrameRequested = false;
            m_bsCaptureSamples = false;
            emit bandscopeFrameReady(
                QList<float>(m_bsSamples.begin(), m_bsSamples.end()));
        } else if (retryFrame) {
            bandscopeArm();
            if (m_bsState == BandscopeState::Idle) {
                m_bsFrameRequested = false;
                emit bandscopeFrameFailed(
                    QStringLiteral("the radio is transmitting"));
            }
        }
        return;
    }
}

bool MetisClient::bandscopeInterlocked() const noexcept
{
    if (m_mox)
        return true;
    if (m_telemetry.ptt)
        return true;
    return m_sinceUnkey.isValid() && m_sinceUnkey.elapsed() < kBandscopeUnkeyHoldoffMs;
}

void MetisClient::onRadioPttEdge(bool keyed)
{
    emit radioPttChanged(keyed, keyed && m_radioPttArmed);
    if (keyed) {
        if (m_bsState != BandscopeState::Idle)
            bandscopeDisarm(m_bsState != BandscopeState::Arming);
        failPendingBandscopeFrame(QStringLiteral("the radio started transmitting"));
        return;
    }
    m_sinceUnkey.restart();
}

bool MetisClient::acceptPttSequence(std::uint32_t seq)
{
    if (!m_havePttFence) {
        m_havePttFence = true;
        m_pttFenceSeq = seq;
        m_pttStaleRun = 0;
        return true;
    }
    const std::uint32_t ahead = seq - m_pttFenceSeq;
    if (ahead != 0 && ahead < 0x80000000u) {
        m_pttFenceSeq = seq;
        m_pttStaleRun = 0;
        return true;
    }
    if (++m_pttStaleRun < kPttStaleRunRestart)
        return false;
    clearRadioPtt();
    m_havePttFence = true;
    m_pttFenceSeq = seq;
    return true;
}

void MetisClient::clearRadioPtt()
{
    m_radioPttArmed = false;
    m_havePttFence = false;
    m_pttStaleRun = 0;
    m_pttLastReportIdle = false;
    if (!m_telemetry.ptt) {
        return;
    }
    m_telemetry.ptt = false;
    onRadioPttEdge(false);
}

int MetisClient::gatedIndex(std::uint8_t c0) noexcept
{
    switch (c0 & ~kC0MoxBit) {
    case kC0CwConfig:    return 0;
    case kC0CwHangPitch: return 1;
    case kC0CwKeyer:     return 2;
    default:             return -1;
    }
}

bool MetisClient::keyerIdleSince(std::uint64_t since, qint64 nowMs) const noexcept
{
    return m_pttLastReportIdle && m_pttReports > since
        && nowMs - m_pttLastReportMs <= kKeyerIdleReportMaxAgeMs;
}

bool MetisClient::gatedMayGo(const Cc& bank, qint64 nowMs) const noexcept
{
    const GatedBank& g = m_gated[static_cast<std::size_t>(gatedIndex(bank[0]))];
    return g.applied == bank || keyerIdleSince(g.changedAtReport, nowMs);
}

std::optional<Cc> MetisClient::gatedRotationBank(const Cc& wanted, qint64 nowMs)
{
    GatedBank& g = m_gated[static_cast<std::size_t>(gatedIndex(wanted[0]))];
    if (gatedMayGo(wanted, nowMs))
        g.applied = wanted;
    return g.applied;
}

void MetisClient::markGatedChanged(std::uint8_t c0) noexcept
{
    m_gated[static_cast<std::size_t>(gatedIndex(c0))].changedAtReport = m_pttReports;
}

void MetisClient::resetGatedBanks() noexcept
{
    for (GatedBank& g : m_gated)
        g = GatedBank{std::nullopt, m_pttReports};
}

void MetisClient::sendBandscopeRunByte(bool wideSpectrum)
{
    const auto cmd = metisRunCommand(wideSpectrum, m_watchdogEnabled);
    if (restartAwaitingStart())
        return;
    m_lastBandscopeRunByte = cmd[3];
    if (!hasCommandTransport())
        return;
    countTx(sendCommandDatagram(cmd));
}

int MetisClient::bandscopeGuardIntervalMs() const noexcept
{
    return bandscopeGuardMs(sampleRateHz(m_params.sampleRate), effectiveNumRx());
}

void MetisClient::bandscopeArm()
{
    if (bandscopeInterlocked())
        return;

    m_bsState = BandscopeState::Arming;
    m_bsPhase = 0;
    m_bsBlock = Ep4Stats{};
    sendBandscopeRunByte(true);
    if (m_bandscopeGuard)
        m_bandscopeGuard->start(bandscopeGuardIntervalMs());
}

void MetisClient::bandscopeDisarm(bool expectTrailing)
{
    if (m_bandscopeGuard)
        m_bandscopeGuard->stop();
    m_bsState = BandscopeState::Idle;
    m_bsPhase = 0;
    sendBandscopeRunByte(false);
    m_bsTrailingPending = expectTrailing;
}

void MetisClient::onBandscopeTick()
{
    if (!m_running || !m_params.bandscope)
        return;
    if (m_bsState != BandscopeState::Idle)
        return;
    bandscopeArm();
}

void MetisClient::onBandscopeGuardTimeout()
{
    if (m_bsState == BandscopeState::Idle)
        return;
    ++m_bsTimeouts;
    ++m_bsConsecutiveTimeouts;
    m_link.bandscopeTimeouts = m_bsTimeouts;
    bandscopeDisarm(m_bsState != BandscopeState::Arming);

    if (m_bsConsecutiveTimeouts >= kMaxConsecutiveBandscopeTimeouts
        && m_link.ep4Packets == 0) {
        qCWarning(lcHl2)
            << "HL2: no EP4 datagram in" << m_bsConsecutiveTimeouts
            << "bandscope cycles — this gateware does not answer endpoint 0x04."
            << "Stopping the gate; re-enable it to try again.";
        m_params.bandscope = false;
        applyBandscopeGate();
        failPendingBandscopeFrame(
            QStringLiteral("this gateware does not answer endpoint 0x04"));
        return;
    }
    qCWarning(lcHl2) << "HL2: bandscope block did not complete within"
                     << bandscopeGuardIntervalMs() << "ms; abandoning this cycle";
    failPendingBandscopeFrame(
        QStringLiteral("no bandscope block arrived within %1 ms")
            .arg(bandscopeGuardIntervalMs()));}

void MetisClient::resetBandscopeGate() noexcept
{
    if (m_bandscopeTimer)
        m_bandscopeTimer->stop();
    if (m_bandscopeGuard)
        m_bandscopeGuard->stop();
    m_bsState = BandscopeState::Idle;
    m_bsPhase = 0;
    m_bsBlock = Ep4Stats{};
    m_bsCaptureSamples = false;
    m_bsSamples.clear();
    m_bsTrailingPending = false;
}

void MetisClient::applyBandscopeGate()
{
    if (!m_running || !m_params.bandscope) {
        resetBandscopeGate();
        return;
    }
    if (m_bandscopeTimer)
        m_bandscopeTimer->start(kBandscopeSampleMs);
    if (m_bsState == BandscopeState::Idle)
        bandscopeArm();
}

void MetisClient::failPendingBandscopeFrame(const QString& reason)
{
    if (!m_bsFrameRequested)
        return;
    m_bsFrameRequested = false;
    m_bsCaptureSamples = false;
    emit bandscopeFrameFailed(reason);
}

void MetisClient::requestBandscopeFrame()
{
    if (!m_running) {
        emit bandscopeFrameFailed(QStringLiteral("the radio is not streaming"));
        return;
    }
    if (m_bsFrameRequested)
        return;
    if (bandscopeInterlocked()) {
        emit bandscopeFrameFailed(QStringLiteral("the radio is transmitting"));
        return;
    }
    m_bsFrameRequested = true;
    if (m_bsState == BandscopeState::Idle)
        bandscopeArm();
}

void MetisClient::setBandscopeEnabled(bool on)
{
    if (!m_running) {
        return;
    }
    if (on == m_params.bandscope)
        return;
    m_params.bandscope = on;
    if (!on)
        bandscopeDisarm(m_bsState != BandscopeState::Idle);
    applyBandscopeGate();
    if (!on) {
        failPendingBandscopeFrame(QStringLiteral("the bandscope sampler was disabled"));
    }
    qCInfo(lcHl2) << "HL2: wideband bandscope gate (EP4)"
                  << (on ? "running" : "stopped") << "— one block per"
                  << kBandscopeSampleMs << "ms";
}

}
