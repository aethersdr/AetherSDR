#include "PanadapterStream.h"
#include "core/backends/flex/FlexReceiveData.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/LogManager.h"
#include "core/NetworkSettings.h"
#include "core/OpusCodec.h"
#include "core/SpeakerFrameQueue.h"
#include "core/PerfTelemetry.h"
#include "RadioConnection.h"
#include "LanBindAddress.h"
#include "core/VitaTileFrequency.h"

#include <QNetworkDatagram>
#include <QHostAddress>
#include <QStringList>
#include <QtEndian>
#include <QSet>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

namespace AetherSDR {

namespace {

constexpr QAbstractSocket::BindMode kLanVitaBindMode = QAbstractSocket::DontShareAddress;
constexpr float kMinSpectrumDbm = -180.0f;
constexpr int kAudioSampleRate = AudioEngine::DEFAULT_SAMPLE_RATE;
constexpr int kOpusFramesPerPacket = 240;
constexpr int kWanRegisterIntervalMs = 50;
constexpr int kWanKeepaliveIntervalMs = 5000;
constexpr int kLanKeepaliveIntervalMs = 5000;
// The radio sends LAN VITA from this port (measured, fw 4.3.16: FLEX-8600 IPv4 and
// IPv6, FLEX-8400 with concurrent multiFLEX clients). Sending to it keeps a
// stateful host firewall's return path open.
constexpr quint16 kLanVitaSourcePort = 4993;

QString streamCategoryName(PanadapterStream::StreamCategory cat)
{
    switch (cat) {
        case PanadapterStream::CatAudio:     return QStringLiteral("audio");
        case PanadapterStream::CatFFT:       return QStringLiteral("FFT");
        case PanadapterStream::CatWaterfall: return QStringLiteral("waterfall");
        case PanadapterStream::CatMeter:     return QStringLiteral("meter");
        case PanadapterStream::CatDAX:       return QStringLiteral("DAX");
        case PanadapterStream::CatCount:     break;
    }
    return QStringLiteral("other");
}

QHostAddress chooseLanBindAddress(const FlexLanEndpoint& endpoint,
                                  QString* chosenReason,
                                  QHostAddress* chosenAddress,
                                  RadioBindMode* bindMode)
{
    if (chosenReason)
        chosenReason->clear();
    if (chosenAddress)
        *chosenAddress = QHostAddress();
    if (bindMode)
        *bindMode = endpoint.requireExplicitLocalBind ? RadioBindMode::Explicit : RadioBindMode::Auto;

    const QHostAddress explicitAddr = endpoint.explicitLocalAddress;
    const QHostAddress sessionAddr = endpoint.preferredLocalAddress;
    const QHostAddress tcpAddr = endpoint.localTcpAddress;

    const LanBindAddress selected = selectLanBindAddress(
        endpoint.remoteAddress, explicitAddr, sessionAddr, tcpAddr);

    if (chosenReason) {
        *chosenReason = selected.reason;
    }
    if (chosenAddress) {
        *chosenAddress = selected.reason.isEmpty() ? QHostAddress() : selected.address;
    }

    return selected.address;
}

} // namespace

// VITA-49 header (28 bytes, big-endian):
//   word 0 packet header (type 3 ExtData, flags, count, size)   word 1 stream ID
//   word 2 class ID OUI   word 3 InformationClassCode | PacketClassCode
//   words 4-6 integer + fractional timestamps   byte 28+ payload
// Every FLEX stream, audio included, is ExtDataWithStream (type 3). PCCs:
//   0x03E3 IF_NARROW float32 stereo BE   0x0123 NARROW_REDUCED_BW int16 mono BE
//   0x8005 Opus   0x8003 panadapter FFT   0x8004 waterfall tile   0x8002 meters

PanadapterStream::PanadapterStream(QObject* parent, std::shared_ptr<FlexReceiveData> receiveData,
                                   std::shared_ptr<SpeakerFrameQueue> speaker)
    : QObject(parent), m_speaker(std::move(speaker)), m_receiveData(std::move(receiveData))
{
    restartSpeakerBinding();
    m_rxReorderClock.start();
    // Socket and timer connections are deferred to init() which runs
    // on the network thread after moveToThread(). (#561)
}

PanadapterStream::~PanadapterStream()
{
    for (auto& route : m_iqStreamIds) { route.active->store(false); }
}

void PanadapterStream::init()
{
    if (m_receiveData) {
        QTimer* telemetryTimer = new QTimer(this);
        telemetryTimer->setInterval(250);
        connect(telemetryTimer, &QTimer::timeout, this, &PanadapterStream::publishReceiveTelemetry);
        telemetryTimer->start();
    }
    if (!m_socket) {
        m_socket = new QUdpSocket(this);
    }
    if (!m_wanRegisterTimer) {
        m_wanRegisterTimer = new QTimer(this);
    }
    if (!m_routedPrimeTimer) {
        m_routedPrimeTimer = new QTimer(this);
    }
    if (!m_lanKeepaliveTimer) {
        m_lanKeepaliveTimer = new QTimer(this);
    }

    if (!m_rxReorderTimer) {
        m_rxReorderTimer = new QTimer(this);
        m_rxReorderTimer->setSingleShot(true);
        m_rxReorderTimer->setTimerType(Qt::PreciseTimer);
        connect(m_rxReorderTimer, &QTimer::timeout, this, &PanadapterStream::flushRxReorder);
    }

    reloadReceivePreferences();

    connect(m_socket, &QUdpSocket::readyRead,
            this, &PanadapterStream::onDatagramReady);

    // FlexLib 4.3.16 Radio.UdpRegistrationLoop uses the same registration
    // payload throughout the WAN session, with a slower cadence after VITA.
    m_wanRegisterTimer->setTimerType(Qt::PreciseTimer);
    connect(m_wanRegisterTimer, &QTimer::timeout,
            this, &PanadapterStream::sendWanUdpRegister, Qt::UniqueConnection);

    connect(m_routedPrimeTimer, &QTimer::timeout, this, [this] {
        if (m_isWanMode || m_hasReceivedPacket || m_radioAddress.isNull())
            return;
        if (!m_routedPrimeElapsed.isValid() || m_routedPrimeElapsed.elapsed() >= 2000) {
            m_routedPrimeTimer->stop();
            return;
        }
        const QByteArray reg(1, '\x00');
        const qint64 sent = writeLanDatagram(reg, m_radioAddress, 4992);
        if (sent > 0)
            m_totalTxBytes.fetch_add(sent);
    });

    m_lanKeepaliveTimer->setInterval(kLanKeepaliveIntervalMs);
    connect(m_lanKeepaliveTimer, &QTimer::timeout,
            this, &PanadapterStream::sendLanKeepalive, Qt::UniqueConnection);
}

bool PanadapterStream::isRunning() const
{
    // Truthful for the demo too: a demo stream binds no socket and runs no timer
    // (SimBackend produces the demo's audio and spectrum), so it is not running.
    if (m_wanBindForTest || m_lanBindForTest)
        return m_wanBoundForTest || m_lanBoundForTest;
    return m_socket && m_socket->state() == QAbstractSocket::BoundState;
}

void PanadapterStream::reloadReceivePreferences()
{
    // A queued live edit may have retired with the previous binding.
    m_plcEnabled.store(AppSettings::instance().value("AudioPacketLossConcealment", "True")
                           .toString() == "True");
    m_desiredRcvBufBytes = NetworkSettings::vitaReceiveBufferBytes();
}

void PanadapterStream::applyReceiveBufferSize()
{
    if (!m_socket)
        return;
    // The VITA-49 streams burst above the OS default receive buffer (~208 KB on
    // Linux); overflow drops datagrams, which show up as sequence gaps and make the
    // adaptive throttle cap pan FPS. Request a larger SO_RCVBUF (operator-adjustable
    // in Radio Setup → Advanced, default 4 MiB) and log the grant, which the kernel
    // caps at net.core.rmem_max (#3810).
    const int requested = m_desiredRcvBufBytes;
    m_socket->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, requested);
    const int granted =
        m_socket->socketOption(QAbstractSocket::ReceiveBufferSizeSocketOption).toInt();
    m_grantedRcvBufBytes.store(granted);
    const int comparable = NetworkSettings::vitaReceiveBufferGrant(granted);
    QString capNote;
    if (comparable > 0 && comparable < requested) {
#ifdef Q_OS_LINUX
        capNote = QStringLiteral("(capped by net.core.rmem_max — raise it for more headroom)");
#else
        capNote = QStringLiteral("(below request)");
#endif
    }
    qCInfo(lcVita49).noquote()
        << "PanadapterStream: VITA UDP receive buffer"
        << QStringLiteral("requested=%1").arg(requested)
        << QStringLiteral("granted=%1").arg(granted)
        << QStringLiteral("effective=%1").arg(comparable)
        << capNote;
    emit receiveBufferApplied(requested, granted);
}

void PanadapterStream::setReceiveBufferSizeBytes(int bytes)
{
    m_desiredRcvBufBytes = bytes;
    // Re-apply live if we already have a bound socket; otherwise the next bind
    // picks it up via applyReceiveBufferSize().
    if (m_socket && m_socket->state() == QAbstractSocket::BoundState)
        applyReceiveBufferSize();
}

void PanadapterStream::applyDscpEf(const QHostAddress& destination, std::initializer_list<quint16> ports)
{
    const VitaDscpResult result = m_dscpApplyForTest
        ? m_dscpApplyForTest(m_socket->socketDescriptor(), destination, ports)
        : m_dscpMarker.apply(m_socket->socketDescriptor(), destination, ports);
    if (result.applied) {
        qCInfo(lcVita49) << "PanadapterStream: VITA UDP DSCP EF configured (DSCP 46, TOS 0xB8):"
                       << result.detail;
    } else {
        qCWarning(lcVita49) << "PanadapterStream: VITA UDP DSCP EF unavailable; streaming continues:"
                          << result.detail;
    }
}

bool PanadapterStream::start(RadioConnection* conn)
{
    const FlexLanEndpoint endpoint{conn ? conn->radioAddress() : QHostAddress(),
        conn ? conn->localAddress() : QHostAddress(), conn ? conn->sessionLocalBindAddress() : QHostAddress(),
        conn ? conn->explicitLocalBindAddress() : QHostAddress(),
        conn && conn->bindMode() == RadioBindMode::Explicit};
    return start(endpoint);
}

bool PanadapterStream::start(const FlexLanEndpoint& endpoint)
{
    if (isRunning()) stop();  // clean up previous session before rebinding (#561)
    restartSpeakerBinding();
    reloadReceivePreferences();

    if (endpoint.synthetic) {
        // An in-memory LAN test transport must never bind UDP.
        return true;
    }

    resetAudioStreamStats();

    m_isWanMode = false;
    m_hasReceivedPacket = false;
    m_speakerFloat32.store(false, std::memory_order_relaxed);

    QHostAddress chosenAddress;
    QString chosenReason;
    RadioBindMode bindMode = RadioBindMode::Auto;
    const QHostAddress bindAddr = chooseLanBindAddress(endpoint, &chosenReason, &chosenAddress, &bindMode);
    const QString bindReason = chosenReason.isEmpty() ? QStringLiteral("auto") : chosenReason;

    const bool bound = m_lanBindForTest ? m_lanBindForTest()
                                        : m_socket->bind(bindAddr, 0, kLanVitaBindMode);
    m_lanBoundForTest = m_lanBindForTest && bound;
    if (bound)
        qCInfo(lcVita49).noquote()
            << "PanadapterStream: LAN VITA UDP bind"
            << QStringLiteral("addr=%1").arg(bindAddr.toString())
            << QStringLiteral("port=%1").arg(m_socket->localPort())
            << QStringLiteral("flags=DontShareAddress")
            << QStringLiteral("reason=%1").arg(bindReason);
    if (!bound) {
        qCWarning(lcVita49) << "PanadapterStream: failed to bind UDP socket:"
                            << m_socket->errorString()
                            << "mode=" << (bindMode == RadioBindMode::Explicit ? "Explicit" : "Auto")
                            << "chosen=" << (chosenAddress.isNull() ? QStringLiteral("<none>")
                                                                    : chosenAddress.toString());
        return false;
    }

    m_routedPrimeElapsed.start();
    if (!m_lanBindForTest) {
        applyReceiveBufferSize();   // #3810 — absorb VITA-49 bursts so they don't drop
        applyDscpEf(endpoint.remoteAddress, {4991, 4992});
    }
    m_localAddress = m_socket->localAddress();
    m_localPort = m_socket->localPort();
    qCDebug(lcVita49) << "PanadapterStream: local UDP endpoint"
                      << m_localAddress.toString() << ":" << m_localPort;

    // Send a one-byte UDP registration datagram to the radio's command port (4992).
    // The radio learns our IP:port from the source address of this datagram.
    // This is required on firmware v1.4.0.0 where the TCP "client udpport"
    // command may return 0x50001000 ("command not supported").
    const QHostAddress radioAddr = endpoint.remoteAddress;
    if (!radioAddr.isNull()) {
        const QByteArray reg(1, '\x00');
        const qint64 sent = writeLanDatagram(reg, radioAddr, 4992);
        if (sent == 1) {
            m_totalTxBytes.fetch_add(sent);
            qCDebug(lcVita49) << "PanadapterStream: sent UDP registration to"
                              << radioAddr.toString() << ":4992";
            m_routedPrimeTimer->start(250);
        } else {
            qCWarning(lcVita49) << "PanadapterStream: UDP registration send failed:"
                                << m_socket->errorString();
        }
    } else {
        qCWarning(lcVita49) << "PanadapterStream: radio address unknown — skipping UDP registration";
    }

    // Store radio address for sendToRadio (DAX TX path)
    m_radioAddress = radioAddr;
    m_radioPort = 4991;

    startLanKeepalive();
    return true;
}

bool PanadapterStream::rebindToEphemeralPort(RadioConnection* conn)
{
    const FlexLanEndpoint endpoint{conn ? conn->radioAddress() : QHostAddress(),
        conn ? conn->localAddress() : QHostAddress(), conn ? conn->sessionLocalBindAddress() : QHostAddress(),
        conn ? conn->explicitLocalBindAddress() : QHostAddress(),
        conn && conn->bindMode() == RadioBindMode::Explicit};
    return rebindToEphemeralPort(endpoint);
}

bool PanadapterStream::rebindToEphemeralPort(const FlexLanEndpoint& endpoint)
{
    if (!m_socket) {
        qCWarning(lcVita49) << "PanadapterStream: cannot rebind UDP socket before init";
        return false;
    }
    if (m_wanRegisterTimer) {
        m_wanRegisterTimer->stop();
    }
    m_wanClientHandle = 0;
    m_wanRegistered = false;
    // Rotate the epoch only once the rebind is actually going ahead. Starting
    // above the guard revoked every queued frame and reset continuity on a
    // stream that then kept running unchanged.
    restartSpeakerBinding();
    {
        QMutexLocker lock(&m_streamMutex);
        m_daxPcm.clear();
        for (auto& route : m_daxRoutes) { route = ++m_daxRouteGeneration; }
        for (auto& route : m_iqStreamIds) { route.retire(); }
    }
    if (m_receiveData) { m_receiveData->rebind(); }
    reloadReceivePreferences();
    if (m_rxReorderTimer) { m_rxReorderTimer->stop(); }
    restartAllStreamSequences();
    {
        // A partial row cannot be assembled from two different bindings.
        QMutexLocker lock(&m_streamMutex);
        m_frames.clear();
        m_wfFrames.clear();
    }

    if (m_routedPrimeTimer)
        m_routedPrimeTimer->stop();
    if (m_lanKeepaliveTimer)
        m_lanKeepaliveTimer->stop();

    m_dscpMarker.reset();
    if (m_socket->state() != QAbstractSocket::UnconnectedState)
        m_socket->close();

    // After close, even a failed rebind must not advertise the previous socket.
    m_localAddress = QHostAddress();
    m_localPort = 0;
    m_grantedRcvBufBytes.store(0);
    resetAudioStreamStats();
    m_isWanMode = false;
    m_hasReceivedPacket = false;

    QHostAddress chosenAddress;
    QString chosenReason;
    RadioBindMode bindMode = RadioBindMode::Auto;
    const QHostAddress bindAddr = chooseLanBindAddress(endpoint, &chosenReason, &chosenAddress, &bindMode);
    const QString bindReason = chosenReason.isEmpty() ? QStringLiteral("auto") : chosenReason;

    const bool bound = m_lanBindForTest ? m_lanBindForTest()
                                        : m_socket->bind(bindAddr, 0, kLanVitaBindMode);
    m_lanBoundForTest = m_lanBindForTest && bound;
    if (!bound) {
        qCWarning(lcVita49) << "PanadapterStream: failed to rebind UDP socket after port collision:"
                            << m_socket->errorString()
                            << "mode=" << (bindMode == RadioBindMode::Explicit ? "Explicit" : "Auto")
                            << "chosen=" << (chosenAddress.isNull() ? QStringLiteral("<none>")
                                                                    : chosenAddress.toString());
        return false;
    }

    m_routedPrimeElapsed.start();
    if (!m_lanBindForTest) {
        applyReceiveBufferSize();   // #3810 — absorb VITA-49 bursts so they don't drop
        applyDscpEf(endpoint.remoteAddress, {4991, 4992});
    }
    m_localAddress = m_socket->localAddress();
    m_localPort = m_socket->localPort();
    m_radioAddress = endpoint.remoteAddress;
    m_radioPort = 4991;

    qCWarning(lcVita49).noquote()
        << "PanadapterStream: LAN VITA UDP bind"
        << QStringLiteral("addr=%1").arg(bindAddr.toString())
        << QStringLiteral("port=%1").arg(m_localPort)
        << QStringLiteral("flags=DontShareAddress")
        << QStringLiteral("reason=%1").arg(bindReason);

    if (!m_radioAddress.isNull()) {
        const QByteArray reg(1, '\x00');
        const qint64 sent = writeLanDatagram(reg, m_radioAddress, 4992);
        if (sent == 1) {
            m_totalTxBytes.fetch_add(sent);
            qCDebug(lcVita49) << "PanadapterStream: sent UDP registration to"
                              << m_radioAddress.toString() << ":4992";
            m_routedPrimeTimer->start(250);
        } else {
            qCWarning(lcVita49) << "PanadapterStream: UDP registration send failed after rebind:"
                                << m_socket->errorString();
        }
    } else {
        qCWarning(lcVita49) << "PanadapterStream: radio address unknown - skipping UDP registration after rebind";
    }

    startLanKeepalive();
    return true;
}

qint64 PanadapterStream::writeLanDatagram(const QByteArray& data, const QHostAddress& to,
                                          quint16 port)
{
    return m_lanWriteForTest ? m_lanWriteForTest(data, to, port)
                             : m_socket->writeDatagram(data, to, port);
}

void PanadapterStream::startLanKeepalive()
{
    if (m_isWanMode || m_radioAddress.isNull())
        return;
    m_lanKeepaliveFailed = false;
    qCDebug(lcVita49) << "PanadapterStream: LAN keepalive to"
                      << m_radioAddress.toString() << ":" << kLanVitaSourcePort;
    sendLanKeepalive();
    m_lanKeepaliveTimer->start();
}

// Without this, a host firewall that drops unsolicited UDP (UFW, firewalld)
// sees radio VITA as a new inbound flow and drops it while TCP stays up.
void PanadapterStream::sendLanKeepalive()
{
    if (m_isWanMode || m_radioAddress.isNull())
        return;
    const QByteArray ping(1, '\x00');
    const qint64 sent = writeLanDatagram(ping, m_radioAddress, kLanVitaSourcePort);
    if (sent > 0) {
        m_totalTxBytes.fetch_add(sent);
        m_lanKeepaliveFailed = false;
    } else if (!m_lanKeepaliveFailed) {
        m_lanKeepaliveFailed = true;
        qCWarning(lcVita49) << "PanadapterStream: LAN keepalive send to"
                            << m_radioAddress.toString() << ":" << kLanVitaSourcePort
                            << "failed:" << m_socket->errorString();
    }
}

bool PanadapterStream::startWan(const QHostAddress& radioAddr, quint16 radioUdpPort)
{
    stop();
    restartSpeakerBinding();
    reloadReceivePreferences();

    resetAudioStreamStats();

    // For WAN: bind to any port. The actual UDP registration happens later
    // in startWanUdpRegister() once the client handle is known.
    const bool bound = m_wanBindForTest ? m_wanBindForTest()
                                      : m_socket->bind(QHostAddress::AnyIPv4, 0);
    m_wanBoundForTest = m_wanBindForTest && bound;
    if (!bound) {
        qCWarning(lcVita49) << "PanadapterStream: WAN — failed to bind UDP socket:"
                   << m_socket->errorString();
        return false;
    }

    m_routedPrimeElapsed.start();
    if (!m_wanBindForTest) {
        applyReceiveBufferSize();   // #3810 — absorb VITA-49 bursts so they don't drop
        applyDscpEf(radioAddr, {radioUdpPort});
        m_localPort = m_socket->localPort();
        m_localAddress = m_socket->localAddress();
    }
    m_radioAddress = radioAddr;
    m_radioPort = radioUdpPort;
    m_isWanMode = true;
    m_wanRegistered = false;
    m_hasReceivedPacket = false;
    m_speakerFloat32.store(false, std::memory_order_relaxed);

    qCDebug(lcVita49) << "PanadapterStream: WAN — bound to UDP port" << m_localPort
             << "radio=" << radioAddr.toString() << ":" << radioUdpPort;

    return true;
}

void PanadapterStream::startWanUdpRegister(quint32 clientHandle)
{
    if (!m_isWanMode || !isRunning()) {
        return;
    }
    m_wanRegisterTimer->stop();
    m_wanClientHandle = clientHandle;
    m_wanRegistered = false;
    if (clientHandle == 0 || m_radioAddress.isNull() || m_radioPort == 0) {
        return;
    }

    const QString hex = QString::number(clientHandle, 16).toUpper()
                            .rightJustified(8, QLatin1Char('0'));
    qCDebug(lcVita49) << "PanadapterStream: WAN — starting UDP registration,"
                    << "handle=0x" + hex
                    << "sending to" << m_radioAddress.toString() << ":" << m_radioPort;
    sendWanUdpRegister();
    m_wanRegisterTimer->setTimerType(Qt::PreciseTimer);
    m_wanRegisterTimer->start(kWanRegisterIntervalMs);
}

void PanadapterStream::sendWanUdpRegister()
{
    if (!m_isWanMode || !isRunning() || m_radioAddress.isNull()
        || m_radioPort == 0 || m_wanClientHandle == 0) {
        return;
    }
    // ClientHandleHelper.ToStatusString in published FlexLib 4.3.16.
    const QString hex = QString::number(m_wanClientHandle, 16).toUpper()
                            .rightJustified(8, QLatin1Char('0'));
    const QByteArray cmd = QStringLiteral("client udp_register handle=0x%1").arg(hex).toLatin1();
    const qint64 sent = m_wanWriteForTest
        ? m_wanWriteForTest(cmd, m_radioAddress, m_radioPort)
        : m_socket->writeDatagram(cmd, m_radioAddress, m_radioPort);
    if (sent > 0) {
        m_totalTxBytes.fetch_add(sent);
    }
}

void PanadapterStream::confirmWanRegistration(const QByteArray& data)
{
    if (!m_isWanMode || !isRunning() || m_wanRegistered || m_wanClientHandle == 0
        || data.size() < 16) {
        return;
    }
    const auto* raw = reinterpret_cast<const uchar*>(data.constData());
    const quint32 header = qFromBigEndian<quint32>(raw);
    const quint32 type = header >> 28;
    const bool hasClass = (header & 0x08000000u) != 0;
    const bool hasStream = type == 1 || type == 3;
    const bool hasIntegerTimestamp = (header & 0x00C00000u) != 0;
    const bool hasFractionalTimestamp = (header & 0x00300000u) != 0;
    const int classOffset = 4 + (hasStream ? 4 : 0);
    const int preambleBytes = classOffset + 8 + (hasIntegerTimestamp ? 4 : 0)
                                            + (hasFractionalTimestamp ? 8 : 0);
    // FlexLib 4.3.16 qualifies the parsed preamble's OUI before dispatch.
    // Its preamble parser does not validate payload size or read the trailer.
    if (!hasClass || data.size() < preambleBytes
        || (qFromBigEndian<quint32>(raw + classOffset) & 0x00FFFFFFu) != 0x001C2Du) {
        return;
    }
    m_wanRegistered = true;
    m_wanRegisterTimer->setTimerType(Qt::CoarseTimer);
    m_wanRegisterTimer->setInterval(kWanKeepaliveIntervalMs);
    qCDebug(lcVita49) << "PanadapterStream: WAN — first VITA-49 packet received!"
                    << data.size() << "bytes — UDP registration confirmed";
}

void PanadapterStream::stop()
{
    if (m_rxReorderTimer) {
        m_rxReorderTimer->stop();
    }
    m_audioPlc.clear();
    m_audioPlcGenerations.clear();
    m_opusCodecs.clear();
    restartAllStreamSequences();
    {
        QMutexLocker lock(&m_statsMutex);
        m_pcmProducer.invalidate();
    }
    {
        QMutexLocker lock(&m_streamMutex);
        m_daxPcm.clear();
        for (auto& route : m_daxRoutes) { route = ++m_daxRouteGeneration; }
        for (auto& route : m_iqStreamIds) { route.retire(); }
    }
    if (m_wanRegisterTimer) {
        m_wanRegisterTimer->stop();
    }
    if (m_routedPrimeTimer) {
        m_routedPrimeTimer->stop();
    }
    if (m_lanKeepaliveTimer) {
        m_lanKeepaliveTimer->stop();
    }
    m_wanBoundForTest = false;
    m_lanBoundForTest = false;
    m_isWanMode = false;
    m_wanRegistered = false;
    m_wanClientHandle = 0;
    m_hasReceivedPacket = false;
    m_speakerFloat32.store(false, std::memory_order_relaxed);
    m_routedPrimeElapsed.invalidate();
    m_dscpMarker.reset();
    if (m_socket) {
        m_socket->close();
    }
    m_grantedRcvBufBytes.store(0);
    m_radioAddress = QHostAddress();
    m_radioPort = 0;
    m_localAddress = QHostAddress();
    m_localPort = 0;
    resetAudioStreamStats();
}

// ─── Datagram reception ───────────────────────────────────────────────────────

void PanadapterStream::publishReceiveTelemetry()
{
    if (!m_receiveData) { return; }
    ReceiveTelemetry snapshot;
    snapshot.lease = m_receiveData->sessionLease();
    if (!snapshot.current()) { return; }
    snapshot.receipt = ReceiveReceipt::now();
    snapshot.rxBytes = totalRxBytes();
    snapshot.txBytes = totalTxBytes();
    snapshot.packets = packetTotalCount();
    snapshot.errors = packetErrorCount();
    snapshot.breaks = packetSequenceBreakCount();
    snapshot.gapMs = audioPacketGapMs();
    snapshot.gapMaxMs = audioPacketGapMaxMs();
    snapshot.jitterMs = audioPacketJitterMs();
    snapshot.firstPacketSeen = hasReceivedPackets();
    if (!m_localAddress.isNull() && m_localPort != 0) {
        const QString address = m_localAddress.toString();
        snapshot.localEndpoint = m_localAddress.protocol() == QAbstractSocket::IPv6Protocol
            ? QStringLiteral("[%1]:%2").arg(address).arg(m_localPort)
            : QStringLiteral("%1:%2").arg(address).arg(m_localPort);
    }
    for (int i = 0; i < CatCount; ++i) {
        const CategoryStats counters = categoryStats(static_cast<StreamCategory>(i));
        snapshot.categories[i] = {counters.bytes, counters.packets, counters.errors,
                                  counters.late, counters.reordered, counters.breaks};
    }
    m_receiveData->telemetry(std::move(snapshot));
}

void PanadapterStream::registerPanStream(quint32 streamId)
{
    QMutexLocker lock(&m_streamMutex);
    if (!streamId || (m_receiveData && !m_receiveData->registerStream(streamId, false))) { return; }
    m_knownPanStreams.insert(streamId);
    m_everRegisteredPanStreams.insert(streamId);   // arms leak detection (#3856)
    m_orphanStreams.remove(streamId);              // reclaim drops stale orphan
    qCDebug(lcVita49) << "PanadapterStream: registered pan stream 0x" + QString::number(streamId, 16);
}

void PanadapterStream::registerWfStream(quint32 streamId)
{
    QMutexLocker lock(&m_streamMutex);
    if (!streamId || (m_receiveData && !m_receiveData->registerStream(streamId, true))) { return; }
    m_knownWfStreams.insert(streamId);
    m_everRegisteredWfStreams.insert(streamId);    // arms leak detection (#3856)
    m_orphanStreams.remove(streamId);              // reclaim drops stale orphan
    qCDebug(lcVita49) << "PanadapterStream: registered wf stream 0x" + QString::number(streamId, 16);
}

void PanadapterStream::unregisterPanStream(quint32 streamId)
{
    {
        QMutexLocker lock(&m_streamMutex);
        if (m_receiveData) { m_receiveData->unregisterStream(streamId, false); }
        m_knownPanStreams.remove(streamId);
        m_yPixels.remove(streamId);
        m_dbmRanges.remove(streamId);
        m_dbmRangeGenerations.remove(streamId);
        m_pendingDbmRanges.remove(streamId);
        m_frames.remove(streamId);
    }
    restartStreamSequence(streamId);
}

void PanadapterStream::unregisterWfStream(quint32 streamId)
{
    {
        QMutexLocker lock(&m_streamMutex);
        if (m_receiveData) { m_receiveData->unregisterStream(streamId, true); }
        m_knownWfStreams.remove(streamId);
        m_wfFrames.remove(streamId);
    }
    restartStreamSequence(streamId);
}

void PanadapterStream::setSpeakerPlayback(std::weak_ptr<SpeakerFrameQueue> playback)
{
    QMutexLocker lock(&m_statsMutex);
    m_playback = std::move(playback);
}

void PanadapterStream::selectSpeakerStream(quint32 id)
{
    QMutexLocker lock(&m_statsMutex);
    if (id == m_speakerId) {
        return;
    }
    // Invalidate now, before asynchronous cleanup. Only the worker starts
    // the next producer, and a repeated status preserves its sample cursor.
    m_pcmProducer.invalidate();
    if (auto it = m_streamStats.find(m_speakerId); it != m_streamStats.end() && it->category == CatAudio) {
        restartStreamLocked(m_speakerId, it.value());
    }
    m_speakerId = id;
    m_speakerRestart = id != 0;
}

void PanadapterStream::restartSpeakerBinding()
{
    QMutexLocker lock(&m_statsMutex);
    if (auto it = m_streamStats.find(m_speakerId); it != m_streamStats.end() && it->category == CatAudio) {
        restartStreamLocked(m_speakerId, it.value());
    }
    m_pcmProducer.start();
    m_speakerRestart = false;
}

void PanadapterStream::restartStreamLocked(quint32 streamId, StreamStats& stats)
{
    m_pendingRxStreams.remove(streamId);
    m_queuedAudioBytes -= stats.reorder.queuedBytes();
    stats.reorder.reset();
    stats.generation = ++m_streamOrdinal;
    stats.lastSeq = -1;
    stats.started = false;
}

PanadapterStream::StreamStats& PanadapterStream::streamStatsForPacketLocked(quint32 streamId)
{
    const quint64 use = ++m_streamOrdinal;
    auto current = m_streamStats.find(streamId);
    if (current == m_streamStats.end()) {
        if (m_streamStats.size() >= kMaxTrackedStreams) {
            auto oldest = std::min_element(m_streamStats.begin(), m_streamStats.end(),
                [](const StreamStats& a, const StreamStats& b) { return a.lastUse < b.lastUse; });
            const quint32 retiredId = oldest.key();
            m_pendingRxStreams.remove(retiredId);
            m_queuedAudioBytes -= oldest->reorder.queuedBytes();
            m_audioStreamStats.remove(retiredId);
            m_audioPlc.remove(retiredId);
            m_audioPlcGenerations.remove(retiredId);
            m_opusCodecs.erase(retiredId);
            m_streamStats.erase(oldest);
        }
        current = m_streamStats.insert(streamId, StreamStats{});
        current->generation = use;
    }
    current->lastUse = use;
    return current.value();
}

void PanadapterStream::restartStreamSequence(quint32 streamId)
{
    QMutexLocker statsLock(&m_statsMutex);
    m_audioStreamStats.remove(streamId);
    m_pendingRxStreams.remove(streamId);
    const auto it = m_streamStats.find(streamId);
    if (it != m_streamStats.end()) {
        restartStreamLocked(streamId, it.value());
    }
}

void PanadapterStream::restartAllStreamSequences()
{
    QMutexLocker statsLock(&m_statsMutex);
    m_pendingRxStreams.clear();
    for (auto it = m_streamStats.begin(); it != m_streamStats.end(); ++it) {
        restartStreamLocked(it.key(), it.value());
    }
}

void PanadapterStream::retireDisplaySession()
{
    QMutexLocker lock(&m_streamMutex);
    for (quint32 id : std::as_const(m_knownPanStreams)) { restartStreamSequence(id); }
    for (quint32 id : std::as_const(m_knownWfStreams)) { restartStreamSequence(id); }
    clearDisplaysLocked();
}

void PanadapterStream::clearDisplaysLocked()
{
    m_frames.clear();
    m_wfFrames.clear();
    if (m_receiveData) { m_receiveData->clearStreams(); }
    m_knownPanStreams.clear();
    m_knownWfStreams.clear();
    m_yPixels.clear();
    m_displaySwap = {};
    m_dbmRanges.clear();
    m_dbmRangeGenerations.clear();
    m_pendingDbmRanges.clear();
    m_orphanStreams.clear();
    m_everRegisteredPanStreams.clear();
    m_everRegisteredWfStreams.clear();
}

void PanadapterStream::clearRegisteredStreams()
{
    QMutexLocker lock(&m_streamMutex);
    clearDisplaysLocked();
    m_daxPcm.clear();
    m_daxStreamIds.clear();
    m_daxRoutes.clear();
    for (auto& route : m_iqStreamIds) { route.active->store(false); }
    m_iqStreamIds.clear();
    m_loggedDaxPacketStreams.clear();
    m_loggedIqPacketStreams.clear();
    // PLC is worker-owned; sequence generations retire its state on the next
    // delivery, and stop() clears it on the worker during disconnect.
    resetAudioStreamStats();
    // Sequence tracking is keyed by stream id too, and a reconnect can reuse
    // an id: without this, its first packet is measured against the previous
    // session's last count and logged as a sequence error.
    restartAllStreamSequences();
    qCDebug(lcVita49) << "PanadapterStream: cleared all registered streams";
}

ReceiveDisplays PanadapterStream::registeredDisplays() const
{
    QMutexLocker lock(&m_streamMutex);
    return {m_knownPanStreams, m_knownWfStreams};
}

ReceiveStreamDiagnostics PanadapterStream::streamDiagnostics() const
{
    QMutexLocker lock(&m_streamMutex);
    ReceiveStreamDiagnostics snapshot;
    snapshot.registered = {m_knownPanStreams, m_knownWfStreams};
    snapshot.kernelReceiveBufferBytes = grantedReceiveBufferBytes();
    const qint64 now = m_orphanClock.isValid() ? m_orphanClock.elapsed() : 0;
    snapshot.orphans.reserve(m_orphanStreams.size());
    for (auto it = m_orphanStreams.cbegin(); it != m_orphanStreams.cend(); ++it) {
        snapshot.orphans.push_back({it.key(), it->waterfall, it->packets, now - it->lastSeenMs});
    }
    return snapshot;
}

void PanadapterStream::resetOrphanStreams()
{
    QMutexLocker lock(&m_streamMutex);
    m_orphanStreams.clear();
}

SpectrumDecodeScale PanadapterStream::setDbmRange(quint32 streamId, float minDbm, float maxDbm, bool waitForEcho)
{
    if (!std::isfinite(minDbm) || !std::isfinite(maxDbm)) { return {}; }
    minDbm = std::max(minDbm, kMinSpectrumDbm);
    maxDbm = std::max(maxDbm, minDbm + 10.0f);

    QMutexLocker lock(&m_streamMutex);
    if (m_receiveData && !m_knownPanStreams.contains(streamId)) { return {}; }
    const auto currentScale = [&]() {
        const QPair<float, float> range = m_dbmRanges.value(streamId, {-130.0f, -40.0f});
        return SpectrumDecodeScale{range.first, range.second, m_dbmRangeGenerations.value(streamId)};
    };
    const auto applyScale = [&]() {
        if (!m_dbmRanges.contains(streamId)
            || m_dbmRanges.value(streamId) != QPair<float, float>{minDbm, maxDbm}) {
            m_dbmRangeGenerations[streamId] = ++m_nextDbmRangeGeneration;
        }
        m_dbmRanges[streamId] = {minDbm, maxDbm};
    };
    if (waitForEcho) {
        m_pendingDbmRanges[streamId] = {minDbm, maxDbm};
        applyScale();
        qCDebug(lcVita49) << "PanadapterStream: pending dBm range for 0x" + QString::number(streamId, 16)
                 << minDbm << "->" << maxDbm;
        return currentScale();
    } else {
        const auto pendingIt = m_pendingDbmRanges.constFind(streamId);
        if (pendingIt != m_pendingDbmRanges.constEnd()) {
            const bool matchesPending = std::abs(minDbm - pendingIt->first) < 0.01f
                && std::abs(maxDbm - pendingIt->second) < 0.01f;
            if (!matchesPending) {
                qCDebug(lcVita49) << "PanadapterStream: ignored stale dBm range for 0x"
                         + QString::number(streamId, 16)
                         << minDbm << "->" << maxDbm;
                return currentScale();
            }
            m_pendingDbmRanges.remove(streamId);
        }
    }
    applyScale();
    qCDebug(lcVita49) << "PanadapterStream: dBm range for 0x" + QString::number(streamId, 16)
             << minDbm << "->" << maxDbm;
    return currentScale();
}

bool PanadapterStream::cancelPendingDbmRange(quint32 streamId)
{
    QMutexLocker lock(&m_streamMutex);
    const bool removed = m_pendingDbmRanges.remove(streamId) > 0;
    if (removed) {
        qCDebug(lcVita49) << "PanadapterStream: cancelled pending dBm range for 0x"
                         + QString::number(streamId, 16);
    }
    return removed;
}

void PanadapterStream::swapDisplay(const DisplaySwap& swap)
{
    QMutexLocker lock(&m_streamMutex);
    // The other stream counts its frames on its own: against the last one of
    // this stream all of them could be taken for late.
    for (const DisplaySwap& each : {m_displaySwap, swap}) {
        m_frames.remove(each.pan);
        m_wfFrames.remove(each.waterfall);
    }
    m_displaySwap = swap;
}

quint32 PanadapterStream::shownStreamLocked(quint32 streamId, bool waterfall) const
{
    const quint32 shown = waterfall ? m_displaySwap.waterfall : m_displaySwap.pan;
    const quint32 source = waterfall ? m_displaySwap.sourceWaterfall : m_displaySwap.sourcePan;
    if (!shown || !source) { return streamId; }
    return streamId == source ? shown : streamId == shown ? 0 : streamId;
}

void PanadapterStream::setYPixels(quint32 streamId, int yPixels)
{
    QMutexLocker lock(&m_streamMutex);
    if (m_receiveData && !m_knownPanStreams.contains(streamId)) { return; }
    m_yPixels[streamId] = yPixels;
}


void PanadapterStream::onDatagramReady()
{
    auto& perf = PerfTelemetry::instance();
    const bool perfEnabled = perf.enabled();
    const qint64 batchStartNs = perfEnabled ? PerfTelemetry::nowNs() : 0;
    int batchDatagrams = 0;
    qint64 batchBytes = 0;

    while (m_socket && m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram dg = m_socket->receiveDatagram();
        if (!dg.isNull()) {
            batchDatagrams++;
            batchBytes += dg.data().size();
            handleReceivedDatagram(dg);
        }
    }

    if (perfEnabled && batchDatagrams > 0) {
        perf.recordUdpBatch(batchDatagrams, batchBytes,
                            static_cast<double>(PerfTelemetry::nowNs() - batchStartNs) / 1000000.0);
    }
}

void PanadapterStream::handleReceivedDatagram(const QNetworkDatagram& dg)
{
    const QByteArray payload = dg.data();
    if (!m_hasReceivedPacket) {
        m_hasReceivedPacket = true;
        if (m_routedPrimeTimer) {
            m_routedPrimeTimer->stop();
        }
        const qint64 afterMs = m_routedPrimeElapsed.isValid()
            ? m_routedPrimeElapsed.elapsed()
            : -1;
        qCInfo(lcVita49).noquote()
            << "PanadapterStream: first UDP packet received"
            << QStringLiteral("after_ms=%1").arg(afterMs)
            << QStringLiteral("local_port=%1").arg(m_localPort)
            << QStringLiteral("from=%1:%2").arg(dg.senderAddress().toString()).arg(dg.senderPort());
    }
    confirmWanRegistration(payload);
    m_totalRxBytes.fetch_add(payload.size());
    processDatagram(payload);
}

void PanadapterStream::processDatagram(const QByteArray& data)
{
    if (data.size() < VITA49_HEADER_BYTES) return;

    const auto* raw = reinterpret_cast<const uchar*>(data.constData());

    const quint32 word0    = qFromBigEndian<quint32>(raw);
    const quint32 streamId = qFromBigEndian<quint32>(raw + 4);
    const bool    hasTrailer = (word0 & 0x04000000u) != 0;

    // PacketClassCode is in the lower 16 bits of word 3 (bytes 12-15).
    const quint16 pcc = static_cast<quint16>(qFromBigEndian<quint32>(raw + 12) & 0xFFFFu);
    const int vitaSeq = (word0 >> 16) & 0x0F;

    // Log the first occurrence of each unique stream ID.
    static QSet<quint32> seenIds;
    if (!seenIds.contains(streamId)) {
        seenIds.insert(streamId);
        qCDebug(lcVita49) << "PanadapterStream: new stream" << data.size()
                 << "bytes, word0=0x" + QString::number(word0, 16)
                 << "streamId=0x" + QString::number(streamId, 16)
                 << "pcc=0x" + QString::number(pcc, 16)
                 << "trailer=" << hasTrailer;
    }

    // Check if this stream ID is a DAX stream — route separately
    // Lock for stream ID lookups (written from main thread) (#502)
    int daxChannel = -1, iqChannel = -1;
    quint64 daxRoute = 0;
    std::shared_ptr<std::atomic_bool> iqLease;
    bool isPan = false, isWf = false;
    quint32 shownId = streamId;  // whose picture it is, 0: nobody's
    bool logFirstDaxPacket = false;
    bool logFirstIqPacket = false;
    {
        QMutexLocker lock(&m_streamMutex);
        if (m_daxStreamIds.contains(streamId)) {
            daxChannel = m_daxStreamIds.value(streamId);
            daxRoute = m_daxRoutes.value(streamId);
        }
        const auto iq = m_iqStreamIds.constFind(streamId);
        if (iq != m_iqStreamIds.cend()) {
            iqChannel = iq->channel;
            iqLease = iq->active;
        }
        if (daxChannel >= 0 && !m_loggedDaxPacketStreams.contains(streamId)) {
            m_loggedDaxPacketStreams.insert(streamId);
            logFirstDaxPacket = true;
        }
        if (iqChannel >= 0 && !m_loggedIqPacketStreams.contains(streamId)) {
            m_loggedIqPacketStreams.insert(streamId);
            logFirstIqPacket = true;
        }
        isPan = m_knownPanStreams.isEmpty() || m_knownPanStreams.contains(streamId);
        isWf  = m_knownWfStreams.isEmpty() || m_knownWfStreams.contains(streamId);
        if (pcc == PCC_FFT || pcc == PCC_WATERFALL) {
            shownId = shownStreamLocked(streamId, pcc == PCC_WATERFALL);
            if (shownId != streamId) {
                isPan = m_knownPanStreams.contains(shownId);
                isWf = m_knownWfStreams.contains(shownId);
            }
        }

        // #3856 Layer A leak detector: a display packet for a stream we ONCE
        // registered but no longer own is a stream the radio is still sending
        // after we let it go — e.g. a waterfall left alive by a panafall close
        // that omitted "display panafall remove". Keying off "ever-registered
        // AND not-now-registered" keeps the leak detectable even after the live
        // set empties (`pan close all`), and never flags a freshly-created
        // stream still in its registration-lag window. DAX/IQ are excluded.
        if (daxChannel < 0 && iqChannel < 0) {
            const bool wfOrphan  = pcc == PCC_WATERFALL
                                   && m_everRegisteredWfStreams.contains(streamId)
                                   && !m_knownWfStreams.contains(streamId);
            const bool fftOrphan = pcc == PCC_FFT
                                   && m_everRegisteredPanStreams.contains(streamId)
                                   && !m_knownPanStreams.contains(streamId);
            if (wfOrphan || fftOrphan) {
                if (!m_orphanClock.isValid())
                    m_orphanClock.start();
                auto it = m_orphanStreams.find(streamId);
                if (it == m_orphanStreams.end()) {
                    // At capacity, evict the least-recently-seen entry rather
                    // than dropping the new one: a live leak keeps updating its
                    // lastSeenMs so it's never the stalest, while a long-quiet
                    // (already-stopped) orphan is the right one to discard. This
                    // keeps an actively-streaming leak from being lost behind 32
                    // transient entries. (#3856 review)
                    if (m_orphanStreams.size() >= kMaxOrphanStreams) {
                        auto stalest = m_orphanStreams.begin();
                        for (auto e = m_orphanStreams.begin(); e != m_orphanStreams.end(); ++e)
                            if (e->lastSeenMs < stalest->lastSeenMs)
                                stalest = e;
                        m_orphanStreams.erase(stalest);
                    }
                    it = m_orphanStreams.insert(streamId, OrphanRec{});
                }
                it->waterfall  = wfOrphan;
                it->packets   += 1;
                it->lastSeenMs = m_orphanClock.elapsed();
            }
        }
    }

    if (logFirstDaxPacket || logFirstIqPacket) {
        const QStringList fields = {
            QStringLiteral("kind=%1").arg(logFirstDaxPacket ? QStringLiteral("rx") : QStringLiteral("iq")),
            QStringLiteral("stream=0x%1").arg(QString::number(streamId, 16)),
            QStringLiteral("channel=%1").arg(logFirstDaxPacket ? daxChannel : iqChannel),
            QStringLiteral("pcc=0x%1").arg(QString::number(pcc, 16).rightJustified(4, QLatin1Char('0'))),
            QStringLiteral("bytes=%1").arg(data.size()),
            QStringLiteral("seq=%1").arg(vitaSeq),
            QStringLiteral("trailer=%1").arg(hasTrailer ? 1 : 0)
        };
        qCDebug(lcDax).noquote()
            << "PanadapterStream: first DAX packet" << fields.join(QLatin1Char(' '));
        qCDebug(lcCat).noquote()
            << "PanadapterStream: first DAX packet" << fields.join(QLatin1Char(' '));
    }

    // Determine category for per-stream-type stats (#455)
    StreamCategory cat = CatCount;  // CatCount = uncategorized
    if (daxChannel >= 0 || iqChannel >= 0)
        cat = CatDAX;
    else if (pcc == PCC_IF_NARROW || pcc == PCC_IF_NARROW_REDUCED || pcc == PCC_OPUS)
        cat = CatAudio;
    else if (pcc == PCC_FFT && isPan)
        cat = CatFFT;
    else if (pcc == PCC_WATERFALL && isWf)
        cat = CatWaterfall;
    else if (pcc == PCC_METER)
        cat = CatMeter;

    // Per-category byte/packet/sequence tracking.
    // Only track owned/routed streams — skip uncategorized packets. (#455)
    VitaRxReorder::Result reordered;
    quint64 audioGeneration = 0;
    QStringList sequenceWarnings;
    if (cat == CatAudio) {
        const int payloadBytes = data.size() - VITA49_HEADER_BYTES - (hasTrailer ? 4 : 0);
        if (data.size() > VitaRxReorder::kMaxPacketBytes || payloadBytes <= 0
            || (pcc == PCC_IF_NARROW && (payloadBytes % 8 != 0
                || payloadBytes / 8 > PcmFrame::kMaxFrames))
            || (pcc == PCC_IF_NARROW_REDUCED && (payloadBytes % 2 != 0
                || payloadBytes / 2 > PcmFrame::kMaxFrames))) {
            return;
        }
    }
    if (cat != CatCount) {
        QMutexLocker statsLock(&m_statsMutex);
        if (cat == CatAudio && m_speaker) {
            if (m_speakerId == 0 || streamId != m_speakerId) {
                return;
            }
            if (m_speakerRestart) {
                if (!m_pcmProducer.start()) {
                    return;
                }
                m_speakerRestart = false;
            }
        }
        m_catStats[cat].bytes += data.size();
        m_catStats[cat].packets++;
        StreamStats& stats = streamStatsForPacketLocked(streamId);
        if (stats.packetClassCode != 0
            && (stats.packetClassCode != pcc || stats.category != cat)) {
            // Compression can change without replacing the numeric ID.
            // Retire the previous encoding before publishing the new one.
            if (m_speaker && cat == CatAudio && stats.category == CatAudio
                && stats.started && !m_pcmProducer.start()) {
                return;
            }
            m_audioStreamStats.remove(streamId);
            restartStreamLocked(streamId, stats);
        }
        stats.packetClassCode = pcc;
        stats.category = cat;
        stats.totalCount++;
        if (!stats.started) {
            stats.started = true;
            stats.startErrorCount = stats.errorCount;
            stats.startTotalCount = stats.totalCount - 1;
            if (!m_seqLossClock.isValid()) {
                m_seqLossClock.start();
            }
            stats.lossLog.start(m_seqLossClock.elapsed());
        }
        if (cat == CatAudio) {
            const int payloadBytes = data.size() - VITA49_HEADER_BYTES - (hasTrailer ? 4 : 0);
            recordAudioStreamPacketLocked(streamId, pcc, payloadBytes);
            if (m_audioPacketTimerStarted) {
                const int gapMs = static_cast<int>(m_audioPacketTimer.restart());
                m_audioPacketGapMs.store(gapMs);
                m_audioPacketGapMaxMs.store(std::max(m_audioPacketGapMaxMs.load(), gapMs));
                if (m_previousAudioPacketGapMs > 0) {
                    const double variation = std::abs(gapMs - m_previousAudioPacketGapMs);
                    m_audioPacketJitterEstimateMs +=
                        (variation - m_audioPacketJitterEstimateMs) / 8.0;
                    m_audioPacketJitterMs.store(
                        static_cast<int>(std::lround(m_audioPacketJitterEstimateMs)));
                }
                m_previousAudioPacketGapMs = gapMs;
            } else {
                m_audioPacketTimer.start();
                m_audioPacketTimerStarted = true;
            }
        }
        if (cat == CatDAX) {
            // DAX is delivered in arrival order, so a break remains a disruption.
            if (stats.lastSeq >= 0 && vitaSeq != ((stats.lastSeq + 1) & 0x0F)) {
                reordered.lost = 1;
                reordered.breaks = 1;
            }
            stats.lastSeq = vitaSeq;
        } else {
            const qsizetype queuedBefore = stats.reorder.queuedBytes();
            reordered = stats.reorder.add(vitaSeq, rxPacketKey(data, pcc), rxReorderNowMs(),
                cat == CatAudio ? data : QByteArray{},
                std::max(qsizetype{0}, kMaxQueuedAudioBytes - m_queuedAudioBytes + queuedBefore));
            if (stats.reorder.deadlineMs() >= 0) {
                m_pendingRxStreams.insert(streamId);
            } else {
                m_pendingRxStreams.remove(streamId);
            }
            m_queuedAudioBytes += stats.reorder.queuedBytes() - queuedBefore;
            m_catStats[cat].reordered += reordered.reordered ? 1 : 0;
        }
        audioGeneration = stats.generation;
        recordRxLossLocked(stats, streamId, reordered.lost, reordered.breaks,
                           m_seqLossClock.elapsed(), sequenceWarnings);
    }
    for (const QString& warning : sequenceWarnings) {
        qCWarning(lcVita49).noquote() << warning;
    }
    if (cat == CatAudio) {
        deliverRxAudio(streamId, audioGeneration, reordered);
        scheduleRxReorderFlush();
        return;
    }
    if (cat != CatDAX && cat != CatCount) {
        scheduleRxReorderFlush();
    }
    if ((cat == CatFFT || cat == CatWaterfall) && PerfTelemetry::instance().enabled()) {
        PerfTelemetry::instance().recordStreamPacket(
            cat == CatWaterfall ? PerfTelemetry::FrameKind::Waterfall
                                : PerfTelemetry::FrameKind::Panadapter,
            reordered.lost);
    }

    if (daxChannel >= 0) {
        int channel = daxChannel;
        QByteArray pcm;
        if (pcc == PCC_IF_NARROW) {
            // Float32 stereo big-endian from radio → native float32 stereo
            const int payloadStart = VITA49_HEADER_BYTES;
            const int payloadBytes = data.size() - payloadStart - (hasTrailer ? 4 : 0);
            if (payloadBytes < 8 || payloadBytes % 8 != 0
                || payloadBytes / 8 > PcmFrame::kMaxFrames) {
                return;
            }
            const int numFloats = payloadBytes / 4;
            const uchar* src = raw + payloadStart;
            pcm.resize(numFloats * static_cast<int>(sizeof(float)));
            auto* dst = reinterpret_cast<float*>(pcm.data());
            for (int i = 0; i < numFloats; ++i) {
                const quint32 u = qFromBigEndian<quint32>(src + i * 4);
                std::memcpy(&dst[i], &u, 4);
                if (!std::isfinite(dst[i])) {
                    return;
                }
            }
        } else if (pcc == PCC_IF_NARROW_REDUCED) {
            const int payloadStart = VITA49_HEADER_BYTES;
            const int payloadBytes = data.size() - payloadStart - (hasTrailer ? 4 : 0);
            if (payloadBytes < 2 || payloadBytes % 2 != 0
                || payloadBytes / 2 > PcmFrame::kMaxFrames) {
                return;
            }
            const int monoSamples = payloadBytes / 2;
            const uchar* src = raw + payloadStart;
            pcm.resize(monoSamples * 2 * static_cast<int>(sizeof(float)));
            auto* dst = reinterpret_cast<float*>(pcm.data());
            for (int i = 0; i < monoSamples; ++i) {
                const float s = qFromBigEndian<qint16>(src + i * 2) / 32768.0f;
                dst[i * 2]     = s;
                dst[i * 2 + 1] = s;
            }
        } else {
            return;
        }
        publishDaxAudio(streamId, channel, daxRoute, pcm);
        return;
    }

    // Check if this stream ID is a DAX IQ stream — route to worker thread
    if (iqChannel >= 0) {
        static constexpr quint16 PCC_IQ_24K  = 0x02E3;
        static constexpr quint16 PCC_IQ_48K  = 0x02E4;
        static constexpr quint16 PCC_IQ_96K  = 0x02E5;
        static constexpr quint16 PCC_IQ_192K = 0x02E6;
        int rate = 0;
        switch (pcc) {
        case PCC_IQ_24K:  rate = 24000;  break;
        case PCC_IQ_48K:  rate = 48000;  break;
        case PCC_IQ_96K:  rate = 96000;  break;
        case PCC_IQ_192K: rate = 192000; break;
        default: return;
        }
        int channel = iqChannel;
        const int payloadStart = VITA49_HEADER_BYTES;
        const int payloadBytes = data.size() - payloadStart - (hasTrailer ? 4 : 0);
        if (payloadBytes < 8 || payloadBytes % 8 != 0 || payloadBytes > 65536) { return; }
        DaxIqFrame frame;
        frame.channel = channel;
        frame.streamId = streamId;
        frame.sampleRate = rate;
        frame.producedNs = PcmFrame::clockNs();
        // Seconds, and picoseconds within the second (TSF type 2, real time).
        const quint32 header = qFromBigEndian<quint32>(raw);
        if ((header & 0x00C00000u) != 0 && (header & 0x00300000u) == 0x00200000u) {
            frame.radioTimeNs = qint64{qFromBigEndian<quint32>(raw + 16)} * 1'000'000'000
                + static_cast<qint64>(qFromBigEndian<quint64>(raw + 20) / 1000);
        }
        frame.samples.resize(payloadBytes / 4);
        // Flex IQ is float32le, unlike the network-order audio packets.
        for (qsizetype i = 0; i < frame.samples.size(); ++i) {
            const quint32 bits = qFromLittleEndian<quint32>(raw + payloadStart + i * 4);
            std::memcpy(&frame.samples[i], &bits, sizeof(bits));
            if (!std::isfinite(frame.samples[i])) { return; }
        }
        {
            QMutexLocker lock(&m_streamMutex);
            auto it = m_iqStreamIds.find(streamId);
            if (it == m_iqStreamIds.end() || it->active != iqLease) { return; }
            if (it->packetRate != rate) {
                it->retire();
                it->packetRate = rate;
            }
            frame.active = it->active;
            frame.discontinuity = it->lastSequence < 0 || ((it->lastSequence + 1) & 15) != vitaSeq;
            it->lastSequence = vitaSeq;
        }
        ++m_iqBlocks;
        emit iqDataReady(frame);
        return;
    }

    // Display assembly already accepts fragments in any arrival order.
    switch (pcc) {
    case PCC_FFT:
        if (!isPan) return;
        decodeFFT(raw, data.size(), hasTrailer, shownId);
        return;
    case PCC_WATERFALL:
        if (!isWf) return;
        decodeWaterfallTile(raw, data.size(), hasTrailer, shownId);
        return;
    case PCC_METER:
        decodeMeterData(raw, data.size(), hasTrailer);
        return;
    default:
        break;
    }
}

qint64 PanadapterStream::rxReorderNowMs() const
{
    return m_rxReorderNowForTest >= 0 ? m_rxReorderNowForTest : m_rxReorderClock.elapsed();
}

VitaRxReorder::Key PanadapterStream::rxPacketKey(const QByteArray& data, quint16 pcc)
{
    const auto* raw = reinterpret_cast<const uchar*>(data.constData());
    if (pcc == PCC_OPUS) {
        const quint32 word0 = qFromBigEndian<quint32>(raw);
        const quint32 seconds = qFromBigEndian<quint32>(raw + 16);
        const quint64 fraction = qFromBigEndian<quint64>(raw + 20);
        // FlexLib RXAudioStream orders Opus by its VITA timestamp. PCM firmware
        // can repeat placeholder timestamps, so its ordering uses only the count.
        return {seconds, fraction, ((word0 >> 22) & 3) != 0
            && ((word0 >> 20) & 3) != 0 && (seconds != 0 || fraction != 0), true,
            VitaRxReorder::Key::Kind::OpusTimestamp};
    }
    if (pcc == PCC_FFT && data.size() >= VITA49_HEADER_BYTES + 12) {
        return {qFromBigEndian<quint32>(raw + VITA49_HEADER_BYTES + 8),
                qFromBigEndian<quint16>(raw + VITA49_HEADER_BYTES), true, false,
                VitaRxReorder::Key::Kind::DisplayFrame};
    }
    if (pcc == PCC_WATERFALL && data.size() >= VITA49_HEADER_BYTES + 36) {
        return {qFromBigEndian<quint32>(raw + VITA49_HEADER_BYTES + 24),
                qFromBigEndian<quint16>(raw + VITA49_HEADER_BYTES + 34), true, false,
                VitaRxReorder::Key::Kind::DisplayFrame};
    }
    return {};
}

void PanadapterStream::recordRxLossLocked(StreamStats& stats, quint32 streamId,
                                          int lost, int breaks, qint64 nowMs,
                                          QStringList& warnings)
{
    if (lost <= 0) {
        return;
    }
    const StreamCategory category = static_cast<StreamCategory>(stats.category);
    stats.errorCount += lost;
    m_catStats[category].errors += lost;
    m_catStats[category].breaks += breaks;
    if (category == CatAudio) {
        m_audioStreamStats[streamId].sequenceErrors += lost;
    }
    const bool mayReport = !stats.lossLog.due(nowMs) || m_seqLossBudget.allow(nowMs);
    if (stats.lossLog.recordError(nowMs, mayReport, lost)) {
        const int heldBack = m_seqLossBudget.takeSuppressed();
        if (heldBack > 0) {
            warnings.append(formatVitaSequenceLossSuppressed(heldBack));
        }
        warnings.append(formatVitaSequenceLoss(streamCategoryName(category), streamId,
            stats.lossLog.reportErrors(), stats.lossLog.reportWindowMs(),
            stats.errorCount - stats.startErrorCount, stats.totalCount - stats.startTotalCount));
    }
}

void PanadapterStream::deliverRxAudio(quint32 streamId, quint64 generation,
                                      const VitaRxReorder::Result& result)
{
    for (int i = 0; i < result.count; ++i) {
        {
            QMutexLocker lock(&m_statsMutex);
            const auto current = m_streamStats.constFind(streamId);
            if (current == m_streamStats.cend() || current->generation != generation) {
                return;
            }
        }
        if (m_audioPlcGenerations.value(streamId) != generation) {
            m_audioPlc.remove(streamId);
            m_opusCodecs.erase(streamId);
            m_audioPlcGenerations[streamId] = generation;
        }
        const auto& delivery = result.ready[i];
        if (delivery.missed > 0 && m_plcEnabled.load()) {
            auto& plc = m_audioPlc[streamId];
            plc.pendingMissed = std::min(plc.pendingMissed + delivery.missed, kMaxConcealPackets);
        }
        const QByteArray& packet = delivery.packet;
        const auto* raw = reinterpret_cast<const uchar*>(packet.constData());
        const quint16 pcc = static_cast<quint16>(qFromBigEndian<quint32>(raw + 12) & 0xFFFFu);
        const bool trailer = (qFromBigEndian<quint32>(raw) & 0x04000000u) != 0;
        m_speakerFloat32.store(pcc == PCC_IF_NARROW, std::memory_order_relaxed);
        switch (pcc) {
        case PCC_IF_NARROW: decodeNarrowAudio(raw, packet.size(), trailer, streamId); break;
        case PCC_IF_NARROW_REDUCED: decodeReducedBwAudio(raw, packet.size(), trailer, streamId); break;
        case PCC_OPUS: decodeOpusAudio(raw, packet.size(), trailer, streamId); break;
        default: break;
        }
    }
}

void PanadapterStream::scheduleRxReorderFlush()
{
    if (!m_rxReorderTimer) {
        return;
    }
    qint64 next = -1;
    {
        QMutexLocker lock(&m_statsMutex);
        for (quint32 streamId : std::as_const(m_pendingRxStreams)) {
            const auto stats = m_streamStats.constFind(streamId);
            if (stats == m_streamStats.cend()) {
                continue;
            }
            const qint64 deadline = stats->reorder.deadlineMs();
            if (deadline >= 0 && (next < 0 || deadline < next)) {
                next = deadline;
            }
        }
    }
    if (next < 0) {
        m_rxReorderTimer->stop();
        return;
    }
    const int delay = static_cast<int>(std::max(qint64{1}, next - rxReorderNowMs()));
    if (!m_rxReorderTimer->isActive() || m_rxReorderTimer->remainingTime() > delay) {
        m_rxReorderTimer->start(delay);
    }
}

void PanadapterStream::flushRxReorder()
{
    struct ReadyAudio {
        quint32 streamId;
        quint64 generation;
        VitaRxReorder::Result result;
    };
    QVector<ReadyAudio> audio;
    QStringList warnings;
    std::array<int, 2> displayLosses{};
    {
        QMutexLocker lock(&m_statsMutex);
        for (auto pending = m_pendingRxStreams.begin(); pending != m_pendingRxStreams.end();) {
            const auto it = m_streamStats.find(*pending);
            if (it == m_streamStats.end()) {
                pending = m_pendingRxStreams.erase(pending);
                continue;
            }
            const qsizetype queuedBefore = it->reorder.queuedBytes();
            VitaRxReorder::Result result = it->reorder.expire(rxReorderNowMs());
            m_queuedAudioBytes += it->reorder.queuedBytes() - queuedBefore;
            if (it->reorder.deadlineMs() < 0) {
                pending = m_pendingRxStreams.erase(pending);
            } else {
                ++pending;
            }
            if (result.count == 0) {
                continue;
            }
            recordRxLossLocked(it.value(), it.key(), result.lost, result.breaks,
                               m_seqLossClock.elapsed(), warnings);
            if (it->category == CatAudio) {
                audio.append({it.key(), it->generation, std::move(result)});
            } else if (it->category == CatFFT || it->category == CatWaterfall) {
                displayLosses[it->category == CatWaterfall ? 1 : 0] += result.lost;
            }
        }
    }
    PerfTelemetry::instance().recordStreamLoss(PerfTelemetry::FrameKind::Panadapter, displayLosses[0]);
    PerfTelemetry::instance().recordStreamLoss(PerfTelemetry::FrameKind::Waterfall, displayLosses[1]);
    for (const QString& warning : warnings) {
        qCWarning(lcVita49).noquote() << warning;
    }
    for (const ReadyAudio& ready : audio) {
        deliverRxAudio(ready.streamId, ready.generation, ready.result);
    }
    scheduleRxReorderFlush();
}

// ─── FFT decode ──────────────────────────────────────────────────────────────

void PanadapterStream::decodeFFT(const uchar* raw, int totalBytes, bool hasTrailer, quint32 streamId)
{
    static constexpr int FFT_SUBHEADER_BYTES = 12;
    if (totalBytes < VITA49_HEADER_BYTES + FFT_SUBHEADER_BYTES) return;

    const uchar* sub = raw + VITA49_HEADER_BYTES;
    const quint16 startBin   = qFromBigEndian<quint16>(sub + 0);
    const quint16 numBins    = qFromBigEndian<quint16>(sub + 2);
    const quint16 binSize    = qFromBigEndian<quint16>(sub + 4);
    const quint16 totalBins  = qFromBigEndian<quint16>(sub + 6);
    const quint32 frameIndex = qFromBigEndian<quint32>(sub + 8);

    if (numBins == 0 || binSize == 0 || totalBins == 0) return;

    const int binDataOffset = VITA49_HEADER_BYTES + FFT_SUBHEADER_BYTES;
    const int available = totalBytes - binDataOffset - (hasTrailer ? 4 : 0);
    // FLEX FFT samples are uint16. A short datagram must not be read past its
    // payload or counted as complete; wait for coverage of the missing bins.
    if (binSize != sizeof(quint16)) return;
    const int binsToRead = boundedVitaPayloadBinCount(
        numBins, binSize, available);
    if (binsToRead <= 0) return;

    const uchar* binData = raw + binDataOffset;

    QMutexLocker streamLock(&m_streamMutex);
    if (m_receiveData && !m_knownPanStreams.contains(streamId)) { return; }
    const ReceiveDataLease lease = m_receiveData ? m_receiveData->streamLease(streamId, false) : ReceiveDataLease{};
    const ReceiveReceipt receipt = ReceiveReceipt::now();
    // Per-stream frame assembly. A completed frame is copied out so the
    // lock is not held for the dBm conversion or the emit.
    QVector<quint16> frameBins;
    int floorFilledSuffixStart = -1;
    bool latePacket = false;
    {
        auto& frame = m_frames[streamId];
        // A late packet from an already-replaced frame must not restart
        // assembly and throw away the frame now in progress; FlexLib drops it
        // (reference/FlexLib/FlexLib/Panadapter.cs:805, v4.3.16), whatever its
        // width, so a resize's last old-width packet cannot break the first
        // new-width frame (#6883).
        latePacket = frame.totalBins > 0
            && isLateVitaFrame(frame.frameIndex, frameIndex);
        if (!latePacket) {
            const bool startsNewFrame =
                frameIndex != frame.frameIndex || totalBins != frame.totalBins;
            if (startsNewFrame) {
                if (frame.totalBins > 0 && !frame.isComplete())
                    PerfTelemetry::instance().recordFrameRestart(PerfTelemetry::FrameKind::Panadapter);
                frame.reset(frameIndex, totalBins);
            }

            if (static_cast<int>(startBin) + binsToRead > frame.buf.size())
                return;
            if (frame.isComplete())
                return;
            if (!frame.coverage.markRange(startBin, binsToRead))
                return;

            for (int i = 0; i < binsToRead; ++i)
                frame.buf[startBin + i] = qFromBigEndian<quint16>(binData + i * 2);

            if (!frame.isComplete()) return;

            // On an x_pixels grow, firmware 4.2.18 can complete one expanded
            // frame with the old-width prefix followed by zero-filled new bins.
            // Zero means max dBm in the radio's vertical pixel encoding. Reject
            // that placeholder before it reaches FFT averaging or retained 3D
            // history; the previous complete FFT remains live until the first
            // valid expanded frame arrives.
            const bool zeroFilledGrowth = hasZeroFilledFftGrowthSuffix(
                frame.buf, frame.lastAcceptedTotalBins);
            const FftGrowthSuffixAction growthAction =
                frame.growthSuffixGuard.observe(zeroFilledGrowth, frame.totalBins);
            if (growthAction == FftGrowthSuffixAction::Reject) {
                return;
            }
            if (growthAction == FftGrowthSuffixAction::EmitWithFloorSuffix) {
                floorFilledSuffixStart = frame.lastAcceptedTotalBins;
            } else {
                frame.lastAcceptedTotalBins = frame.totalBins;
            }
            frameBins = frame.buf;
        }
    }
    if (latePacket) {
        recordLatePacket(CatFFT);
        return;
    }

    // Convert to dBm using per-stream range
    QPair<float,float> dbmRange;
    SpectrumDecodeScale decodeScale;
    int yPixVal;
    {
        dbmRange = m_dbmRanges.value(streamId, {-130.0f, -40.0f});
        // A stream whose range was never written (status matched the -130/-40
        // default) still needs a nonzero generation, or its frames can't be told
        // apart from a later write's and the release guard is bypassed.
        quint64& generation = m_dbmRangeGenerations[streamId];
        if (generation == 0) {
            generation = ++m_nextDbmRangeGeneration;
        }
        decodeScale = {dbmRange.first, dbmRange.second, generation};
        yPixVal = m_yPixels.value(streamId, 700);
    }
    streamLock.unlock();
    auto [minDbm, maxDbm] = dbmRange;
    const float range = maxDbm - minDbm;
    if (range <= 0.0f) return;

    const int   count = frameBins.size();
    QVector<float> bins(count);

    // The radio's configured y_pixels is the encoding scale. Values at or
    // beyond y_pixels are bottom-clipped samples, not evidence that the frame
    // silently switched to a taller scale. Inferring a different height from
    // each frame makes a clipped floor look like valid, rescaled FFT data.
    const float yPix = static_cast<float>(std::max(yPixVal, 2));

    for (int i = 0; i < count; ++i) {
        // If firmware repeats its resize placeholder, keep the panadapter live
        // after a bounded wait without ever interpreting the zero-filled suffix
        // as max dBm. A later populated growth frame is still detected against
        // lastAcceptedTotalBins and replaces this floor extension normally.
        const bool floorFillSuffix = floorFilledSuffixStart >= 0
            && i >= floorFilledSuffixStart;
        const float pixel = floorFillSuffix
            ? yPix - 1.0f
            : std::clamp(
                static_cast<float>(frameBins[i]), 0.0f, yPix - 1.0f);
        const float dbm = maxDbm - (pixel / (yPix - 1.0f)) * range;
        bins[i] = std::clamp(dbm, minDbm, maxDbm);
    }

    const qint64 emittedNs = PerfTelemetry::instance().enabled() ? PerfTelemetry::nowNs() : 0;
    if (m_receiveData) {
        m_receiveData->spectrum({streamId, std::move(bins), decodeScale, emittedNs, receipt, lease});
    } else {
        emit spectrumReady(streamId, bins, emittedNs, decodeScale);
    }
}

// Waterfall tile sub-header (36 bytes, big-endian, at byte 28):
//   int64 FrameLowFreq (Hz × 1e6)   int64 BinBandwidth (Hz × 1e6)
//   uint32 LineDurationMS   uint16 Width (bins/row)   uint16 Height (rows)
//   uint32 Timecode (frame index)   uint32 AutoBlackLevel
//   uint16 TotalBinsInFrame   uint16 FirstBinIndex
// Payload: Width × Height uint16 BE, read as int16 / 128 (noise ~96-106, peaks
// ~110-115).

void PanadapterStream::decodeWaterfallTile(const uchar* raw, int totalBytes, bool hasTrailer, quint32 streamId)
{
    static constexpr int TILE_SUBHEADER_BYTES = 36;
    if (totalBytes < VITA49_HEADER_BYTES + TILE_SUBHEADER_BYTES) return;

    const uchar* sub = raw + VITA49_HEADER_BYTES;

    // Extract frequency range from tile sub-header.
    // FrameLowFreq and BinBandwidth are int64 "VitaFrequency" (Hz × 2^20).
    const qint64 frameLowRaw  = qFromBigEndian<qint64>(sub + 0);
    const qint64 binBwRaw     = qFromBigEndian<qint64>(sub + 8);
    const quint16 tileWidth       = qFromBigEndian<quint16>(sub + 20);
    const quint16 tileHeight      = qFromBigEndian<quint16>(sub + 22);
    const quint32 timecode        = qFromBigEndian<quint32>(sub + 24);
    const quint32 autoBlack       = qFromBigEndian<quint32>(sub + 28);
    const quint16 totalBinsInFrame = qFromBigEndian<quint16>(sub + 32);
    const quint16 firstBinIndex   = qFromBigEndian<quint16>(sub + 34);

    if (tileWidth == 0 || tileHeight == 0) return;

    // FrameLowFreq and BinBandwidth are VITA fixed-point values (Hz × 2^20).
    // Decode them unconditionally so a tile that overhangs slightly below DC
    // cannot be mistaken for plain Hz (#4412). See VitaTileFrequency.h.
    const auto tileFreq = AetherSDR::Vita::decodeTileFrequencyMhz(frameLowRaw, binBwRaw);
    const double lowFreqMhz = tileFreq.lowMhz;
    const double binBwMhz   = tileFreq.binBwMhz;
    const double highFreqMhz = lowFreqMhz + binBwMhz * tileWidth;

    const int payloadOffset = VITA49_HEADER_BYTES + TILE_SUBHEADER_BYTES;
    const int payloadBytes  = totalBytes - payloadOffset - (hasTrailer ? 4 : 0);
    if (payloadBytes < tileWidth * 2) return;  // need at least one row of bins

    static bool loggedOnce = false;
    if (!loggedOnce) {
        qCDebug(lcVita49) << "WaterfallTile: width=" << tileWidth << "height=" << tileHeight
                 << "totalBinsInFrame=" << totalBinsInFrame
                 << "firstBinIndex=" << firstBinIndex
                 << "timecode=" << timecode
                 << "lowFreqMhz=" << lowFreqMhz
                 << "binBwMhz=" << binBwMhz
                 << "highFreqMhz=" << highFreqMhz
                 << "fullFrameMhz=" << (lowFreqMhz + binBwMhz * totalBinsInFrame)
                 << "autoBlack=" << autoBlack;
        loggedOnce = true;
    }

    // ── Waterfall frame assembly ─────────────────────────────────────────
    // Start a new frame if timecode changed OR if totalBinsInFrame changed.
    // Without the totalBins check, a spoofed packet that reuses a timecode
    // with an inflated totalBinsInFrame leaves wfFrame.buf undersized
    // relative to the bounds calculation below, and the inner write loop
    // then writes past the buffer's end with attacker-chosen bytes.
    // See GHSA-7gvg-x594-pprq.
    QMutexLocker streamLock(&m_streamMutex);
    if (m_receiveData && !m_knownWfStreams.contains(streamId)) { return; }
    const ReceiveDataLease lease = m_receiveData ? m_receiveData->streamLease(streamId, true) : ReceiveDataLease{};
    const ReceiveReceipt receipt = ReceiveReceipt::now();
    const uchar* tilePayload = raw + payloadOffset;
    WaterfallFrame row;
    bool latePacket = false;
    {
        auto& wfFrame = m_wfFrames[streamId];
        // A late tile from an already-replaced row is dropped rather than
        // restarting assembly and losing the row in progress (#6883).
        latePacket = wfFrame.totalBins > 0
            && isLateVitaFrame(wfFrame.timecode, timecode);
        if (!latePacket) {
            if (timecode != wfFrame.timecode
                || totalBinsInFrame != wfFrame.totalBins) {
                if (wfFrame.totalBins > 0 && !wfFrame.isComplete())
                    PerfTelemetry::instance().recordFrameRestart(PerfTelemetry::FrameKind::Waterfall);
                wfFrame.reset(timecode, totalBinsInFrame, lowFreqMhz, binBwMhz, autoBlack);
            }

            // Copy this fragment's bins into the assembly buffer.
            // Only process the first row (height is typically 1).
            const int binsToRead = qMin(static_cast<int>(tileWidth),
                                        static_cast<int>(totalBinsInFrame) - static_cast<int>(firstBinIndex));
            if (binsToRead <= 0) return;

            // Defense in depth: even with the reset condition above, validate
            // that the upper write index fits the buffer.  Guards against any
            // future refactor that breaks the wfFrame.buf.size() <->
            // wfFrame.totalBins invariant.  GHSA-7gvg-x594-pprq.
            if (firstBinIndex + binsToRead > wfFrame.buf.size()) return;
            if (wfFrame.isComplete()) return;
            if (!wfFrame.coverage.markRange(firstBinIndex, binsToRead)) return;

            for (int i = 0; i < binsToRead; ++i) {
                const auto raw16 = static_cast<qint16>(qFromBigEndian<quint16>(tilePayload + i * 2));
                wfFrame.buf[firstBinIndex + i] = static_cast<float>(raw16) / 128.0f;
            }
            // Only emit when the full frame is assembled
            if (!wfFrame.isComplete()) return;
            row = wfFrame;
        }
    }
    if (latePacket) {
        recordLatePacket(CatWaterfall);
        return;
    }

    const double frameHighMhz = row.lowFreqMhz + row.binBwMhz * row.totalBins;
    const qint64 emittedNs = PerfTelemetry::instance().enabled() ? PerfTelemetry::nowNs() : 0;
    ReceiveWaterfallRow observation{streamId, row.buf, row.lowFreqMhz, frameHighMhz,
        row.timecode, row.autoBlack, emittedNs, receipt, lease};
    streamLock.unlock();
    if (m_receiveData) {
        m_receiveData->waterfall(std::move(observation));
    } else {
        emit waterfallAutoBlackLevel(streamId, row.autoBlack);
        emit waterfallRowReady(streamId, observation.intensity, observation.lowMhz, observation.highMhz, row.timecode, emittedNs);
    }
}

// ─── Audio decode ─────────────────────────────────────────────────────────────

void PanadapterStream::setPacketLossConcealment(bool on)
{
    m_plcEnabled.store(on);
    if (!on) {
        // Only the network worker mutates concealment history. Do not
        // replay a stale tail if the operator enables concealment again.
        m_audioPlc.clear();
    }
}

void PanadapterStream::publishDaxAudio(quint32 streamId, int channel, quint64 route,
                                            const QByteArray& pcm)
{
    std::optional<PcmFrame> frame;
    {
        QMutexLocker lock(&m_streamMutex);
        if (m_daxStreamIds.value(streamId, -1) != channel || m_daxRoutes.value(streamId) != route) {
            return;
        }
        auto it = m_daxPcm.find(streamId);
        if (it == m_daxPcm.end()) {
            if (m_daxPcm.size() >= PcmFrameGate::kMaxStreams) {
                return;
            }
            auto producer = std::make_unique<PcmProducer>();
            // DAX channel identity is supplied alongside the frame. A channel
            // is not a stable slice slot; A4 owns that attribution/conversion.
            producer->start(PcmPurpose::Auxiliary);
            it = m_daxPcm.emplace(streamId, std::move(producer)).first;
        }
        frame = it->second->legacyStereo24(pcm);
    }
    if (frame) {
        ++m_pcmBlocks;
        emit daxPcmReady(channel, *frame);
    }
}

void PanadapterStream::publishLegacyAudio(const QByteArray& pcm)
{
    if (const auto frame = m_pcmProducer.legacyStereo24(pcm)) {
        if (m_speaker) {
            // Display rendering can stall the owner for several packets.
            // Both independent queues retain the very same revocable block.
            std::shared_ptr<SpeakerFrameQueue> playback;
            {
                QMutexLocker lock(&m_statsMutex);
                playback = m_playback.lock();
            }
            if (playback) {
                playback->push(*frame);
            }
            m_speaker->push(*frame);
        } else {
            emit pcmFrameReady(*frame);
        }
    }
}

void PanadapterStream::decodeNarrowAudio(const uchar* raw, int totalBytes, bool hasTrailer, quint32 streamId)
{
    // One-time: log the RX audio VITA-49 header for comparison with our TX packets
    static bool rxHeaderLogged = false;
    if (!rxHeaderLogged && totalBytes >= 28) {
        rxHeaderLogged = true;
        const quint32* w = reinterpret_cast<const quint32*>(raw);
        qCDebug(lcVita49) << "VITA-49 RX audio header (host-order):"
                 << QString("w0=%1 w1=%2 w2=%3 w3=%4 w4=%5 w5=%6 w6=%7")
                    .arg(qFromBigEndian(w[0]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[1]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[2]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[3]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[4]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[5]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[6]), 8, 16, QChar('0'))
                 << "totalBytes=" << totalBytes;
    }

    // Payload: big-endian float32 stereo interleaved (L, R, L, R, ...).
    // Byte-swap to native float32 and emit directly — no int16 conversion.
    const int payloadStart = VITA49_HEADER_BYTES;
    const int payloadBytes = totalBytes - payloadStart - (hasTrailer ? 4 : 0);
    if (payloadBytes < 8 || payloadBytes % 8 != 0
        || payloadBytes / 8 > PcmFrame::kMaxFrames) {
        return;
    }

    const int numFloats = payloadBytes / 4;
    const uchar* src = raw + payloadStart;

    QByteArray pcm(numFloats * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* dst = reinterpret_cast<float*>(pcm.data());

    for (int i = 0; i < numFloats; ++i) {
        const quint32 u = qFromBigEndian<quint32>(src + i * 4);
        std::memcpy(&dst[i], &u, 4);
        if (!std::isfinite(dst[i])) {
            return;
        }
    }

    auto& plc = m_audioPlc[streamId];
    pcm = applyConcealmentFade(std::move(pcm), plc, m_plcEnabled.load());
    publishLegacyAudio(pcm);
}

void PanadapterStream::decodeReducedBwAudio(const uchar* raw, int totalBytes, bool hasTrailer, quint32 streamId)
{
    // One-time: log the reduced-BW RX audio VITA-49 header
    static bool rxReducedLogged = false;
    if (!rxReducedLogged && totalBytes >= 28) {
        rxReducedLogged = true;
        const quint32* w = reinterpret_cast<const quint32*>(raw);
        qCDebug(lcVita49) << "VITA-49 RX reduced-BW audio header (host-order):"
                 << QString("w0=%1 w1=%2 w2=%3 w3=%4 w4=%5 w5=%6 w6=%7")
                    .arg(qFromBigEndian(w[0]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[1]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[2]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[3]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[4]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[5]), 8, 16, QChar('0'))
                    .arg(qFromBigEndian(w[6]), 8, 16, QChar('0'))
                 << "totalBytes=" << totalBytes;
    }

    // Payload: big-endian int16 mono. Convert to float32 stereo.
    const int payloadStart = VITA49_HEADER_BYTES;
    const int payloadBytes = totalBytes - payloadStart - (hasTrailer ? 4 : 0);
    if (payloadBytes < 2 || payloadBytes % 2 != 0
        || payloadBytes / 2 > PcmFrame::kMaxFrames) {
        return;
    }

    const int monoSamples = payloadBytes / 2;
    const uchar* src = raw + payloadStart;

    QByteArray pcm(monoSamples * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* dst = reinterpret_cast<float*>(pcm.data());

    for (int i = 0; i < monoSamples; ++i) {
        const float s = qFromBigEndian<qint16>(src + i * 2) / 32768.0f;
        dst[i * 2]     = s;  // L
        dst[i * 2 + 1] = s;  // R
    }

    auto& plc = m_audioPlc[streamId];
    pcm = applyConcealmentFade(std::move(pcm), plc, m_plcEnabled.load());
    publishLegacyAudio(pcm);
}

// ─── Meter data decode ───────────────────────────────────────────────────────
//
// VITA-49 meter packet (PCC 0x8002): payload is N × 4-byte pairs:
//   uint16 meter_id  (big-endian)
//   int16  raw_value (big-endian)
//
// Raw values are converted by MeterModel based on the meter's unit type.
// Reference: FlexLib VitaMeterPacket.cs

void PanadapterStream::decodeOpusAudio(const uchar* raw, int totalBytes, bool hasTrailer, quint32 streamId)
{
    const int payloadStart = VITA49_HEADER_BYTES;
    const int payloadBytes = totalBytes - payloadStart - (hasTrailer ? 4 : 0);
    if (payloadBytes <= 0) return;

    // Decoder history belongs to each Opus stream, independently of PCM/DAX.
    // A stream that ends sends nothing more to retire its decoder, so keep
    // only a few; the lowest id is the oldest the radio allocated.
    constexpr std::size_t kMaxOpusDecoders = 4;
    if (!m_opusCodecs.count(streamId) && m_opusCodecs.size() >= kMaxOpusDecoders) {
        m_opusCodecs.erase(m_opusCodecs.begin());
    }
    std::unique_ptr<OpusCodec>& codec = m_opusCodecs[streamId];
    if (!codec) {
        codec = std::make_unique<OpusCodec>();
        if (!codec->isValid()) {
            qCWarning(lcVita49) << "PanadapterStream: Opus codec init failed";
            m_opusCodecs.erase(streamId);
            return;
        }
        qCDebug(lcVita49) << "PanadapterStream: Opus decoder initialized";
    }

    // For each missed packet, synthesize a concealment frame using libopus
    // native PLC before decoding the received frame. Materially better
    // than raw silence for 1–2 dropped frames because the decoder fades
    // from its own internal state. (#2731)
    auto& plc = m_audioPlc[streamId];
    QByteArray int16Concealed;
    if (m_plcEnabled.load() && plc.pendingMissed > 0) {
        const int n = std::min(plc.pendingMissed, kMaxConcealPackets);
        for (int i = 0; i < n; ++i) {
            QByteArray frame = codec->concealLost();
            if (frame.isEmpty()) break;
            int16Concealed.append(frame);
        }
        plc.pendingMissed = 0;
    }

    // Opus payload is raw bytes — no byte-swapping needed
    QByteArray opusFrame(reinterpret_cast<const char*>(raw + payloadStart), payloadBytes);
    QByteArray int16pcm = codec->decode(opusFrame);
    if (int16pcm.isEmpty()) return;

    QByteArray combined = int16Concealed;
    combined.append(int16pcm);

    // Convert combined int16 PCM to float32 stereo
    const int numSamples = combined.size() / static_cast<int>(sizeof(qint16));
    const auto* src = reinterpret_cast<const qint16*>(combined.constData());
    QByteArray pcm(numSamples * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* dst = reinterpret_cast<float*>(pcm.data());
    for (int i = 0; i < numSamples; ++i) {
        dst[i] = src[i] / 32768.0f;
    }
    // Track frame count so a follow-on loss on the uncompressed path (very
    // unusual for a single stream, but keeps state consistent) uses the
    // right fill size. Opus is always stereo at FRAME_SIZE; record frames.
    if (numSamples >= 2) {
        plc.lastFrames = numSamples / 2;
        plc.tailL = dst[numSamples - 2];
        plc.tailR = dst[numSamples - 1];
    }
    publishLegacyAudio(pcm);
}

void PanadapterStream::decodeMeterData(const uchar* raw, int totalBytes, bool hasTrailer)
{
    const ReceiveReceipt receipt = ReceiveReceipt::now();
    const ReceiveDataLease session = m_receiveData ? m_receiveData->sessionLease() : ReceiveDataLease{};
    const int payloadStart = VITA49_HEADER_BYTES;
    const int payloadBytes = totalBytes - payloadStart - (hasTrailer ? 4 : 0);
    if (payloadBytes < 4) return;

    const int numMeters = payloadBytes / 4;
    const uchar* payload = raw + payloadStart;

    QVector<quint16> ids(numMeters);
    QVector<qint16>  vals(numMeters);

    for (int i = 0; i < numMeters; ++i) {
        ids[i]  = qFromBigEndian<quint16>(payload + i * 4);
        vals[i] = qFromBigEndian<qint16>(payload + i * 4 + 2);
    }

    if (m_receiveData) {
        if (session) { m_receiveData->meters(ids, vals, receipt, session); }
    } else {
        emit meterDataReady(ids, vals);
    }
}

int PanadapterStream::audioPayloadFrames(quint16 pcc, int payloadBytes)
{
    if (payloadBytes <= 0) {
        return 0;
    }

    switch (pcc) {
    case PCC_IF_NARROW:
        return payloadBytes / (2 * static_cast<int>(sizeof(float)));
    case PCC_IF_NARROW_REDUCED:
        return payloadBytes / static_cast<int>(sizeof(qint16));
    case PCC_OPUS:
        return kOpusFramesPerPacket;
    default:
        return 0;
    }
}

void PanadapterStream::resetAudioStreamStats()
{
    QMutexLocker statsLock(&m_statsMutex);
    m_audioStreamStats.clear();
    m_audioStreamStatsTimer.restart();
    m_audioPacketGapMs.store(0);
    m_audioPacketGapMaxMs.store(0);
    m_audioPacketJitterMs.store(0);
    m_audioPacketTimerStarted = false;
    m_previousAudioPacketGapMs = 0;
    m_audioPacketJitterEstimateMs = 0.0;
}

void PanadapterStream::resetAudioStreamDiagnostics()
{
    resetAudioStreamStats();
}

void PanadapterStream::recordAudioStreamPacketLocked(quint32 streamId,
                                                     quint16 pcc,
                                                     int payloadBytes)
{
    const int frames = audioPayloadFrames(pcc, payloadBytes);
    if (frames <= 0) {
        return;
    }

    if (!m_audioStreamStatsTimer.isValid()) {
        m_audioStreamStatsTimer.start();
    }

    const qint64 nowMs = m_audioStreamStatsTimer.elapsed();
    AudioStreamTracker& tracker = m_audioStreamStats[streamId];
    tracker.packetClassCode = pcc;
    ++tracker.packets;
    tracker.frames += frames;

    tracker.expectedPacketMs = frames * 1000.0 / kAudioSampleRate;
    if (tracker.lastArrivalMs >= 0) {
        const int gapMs = static_cast<int>(std::max<qint64>(0, nowMs - tracker.lastArrivalMs));
        tracker.lastGapMs = gapMs;
        tracker.maxGapMs = std::max(tracker.maxGapMs, gapMs);

        const double lateThresholdMs =
            std::max(tracker.expectedPacketMs * 2.0, tracker.expectedPacketMs + 5.0);
        if (gapMs > lateThresholdMs) {
            ++tracker.latePackets;
        }
    }
    tracker.lastArrivalMs = nowMs;

    if (tracker.windowStartMs < 0) {
        tracker.windowStartMs = nowMs;
    }
    tracker.windowFrames += frames;

    const qint64 windowMs = std::max<qint64>(1, nowMs - tracker.windowStartMs);
    if (windowMs >= 250) {
        tracker.feedRateHz = tracker.windowFrames * 1000.0 / windowMs;
        const double mediaMs = tracker.windowFrames * 1000.0 / kAudioSampleRate;
        tracker.deficitMs = windowMs - mediaMs;
    }
    if (windowMs >= 1000) {
        tracker.windowStartMs = nowMs;
        tracker.windowFrames = 0;
    }
}

int PanadapterStream::packetErrorCount() const
{
    QMutexLocker lock(&m_statsMutex);
    int total = 0;
    for (const CategoryStats& stats : m_catStats) {
        total += stats.errors;
    }
    return total;
}

int PanadapterStream::packetSequenceBreakCount() const
{
    QMutexLocker lock(&m_statsMutex);
    int total = 0;
    for (const CategoryStats& stats : m_catStats) {
        total += stats.breaks;
    }
    return total;
}

int PanadapterStream::packetTotalCount() const
{
    QMutexLocker lock(&m_statsMutex);
    int total = 0;
    for (const CategoryStats& stats : m_catStats) {
        total += stats.packets;
    }
    return total;
}

void PanadapterStream::recordLatePacket(StreamCategory cat)
{
    QMutexLocker lock(&m_statsMutex);
    m_catStats[cat].late++;
}

PanadapterStream::CategoryStats PanadapterStream::categoryStats(StreamCategory cat) const
{
    if (cat < 0 || cat >= CatCount) {
        return {};
    }
    QMutexLocker lock(&m_statsMutex);
    return m_catStats[cat];
}

QVector<PanadapterStream::AudioStreamDiagnostics> PanadapterStream::audioStreamDiagnostics() const
{
    QMutexLocker lock(&m_statsMutex);
    const qint64 nowMs = m_audioStreamStatsTimer.isValid()
        ? m_audioStreamStatsTimer.elapsed()
        : 0;

    QVector<AudioStreamDiagnostics> snapshot;
    snapshot.reserve(m_audioStreamStats.size());
    for (auto it = m_audioStreamStats.constBegin(); it != m_audioStreamStats.constEnd(); ++it) {
        const AudioStreamTracker& tracker = it.value();
        AudioStreamDiagnostics diag;
        diag.streamId = it.key();
        diag.packetClassCode = tracker.packetClassCode;
        diag.packets = tracker.packets;
        diag.frames = tracker.frames;
        diag.sequenceErrors = tracker.sequenceErrors;
        diag.latePackets = tracker.latePackets;
        diag.lastGapMs = tracker.lastGapMs;
        diag.maxGapMs = tracker.maxGapMs;
        diag.expectedPacketMs = tracker.expectedPacketMs;
        diag.feedRateHz = tracker.feedRateHz;
        diag.deficitMs = tracker.deficitMs;
        if (tracker.windowStartMs >= 0 && tracker.windowFrames > 0) {
            const qint64 windowMs = std::max<qint64>(1, nowMs - tracker.windowStartMs);
            if (windowMs >= 250) {
                diag.feedRateHz = tracker.windowFrames * 1000.0 / windowMs;
                const double mediaMs = tracker.windowFrames * 1000.0 / kAudioSampleRate;
                diag.deficitMs = windowMs - mediaMs;
            }
        }
        diag.lastPacketAgeMs = tracker.lastArrivalMs >= 0
            ? std::max<qint64>(0, nowMs - tracker.lastArrivalMs)
            : 0;
        snapshot.push_back(diag);
    }

    std::sort(snapshot.begin(), snapshot.end(),
              [](const AudioStreamDiagnostics& a, const AudioStreamDiagnostics& b) {
        return a.streamId < b.streamId;
    });
    return snapshot;
}

bool PanadapterStream::registerDaxStream(quint32 streamId, int channel)
{
    if (!streamId || channel < 1 || channel > 8) { return false; }
    QMutexLocker lock(&m_streamMutex);
    auto& st = m_daxChannelStates[channel];
    if (m_daxStreamIds.value(streamId) == channel) {
        return st.managed && !st.holders.isEmpty();
    }
    // Enforce one active stream per channel. A stale stream from a previous
    // session or a duplicate subscription created by another code path would
    // cause daxPcmReady to fire twice per audio period — doubling perceived
    // speed. Remove any prior mapping for this channel before inserting.
    for (auto it = m_daxStreamIds.begin(); it != m_daxStreamIds.end(); ) {
        if (it.value() == channel && it.key() != streamId) {
            qCDebug(lcVita49) << "PanadapterStream: evicting stale DAX stream"
                              << Qt::hex << it.key() << "from channel" << channel;
            m_daxPcm.erase(it.key());
            m_daxRoutes.remove(it.key());
            m_loggedDaxPacketStreams.remove(it.key());
            it = m_daxStreamIds.erase(it);
        } else {
            ++it;
        }
    }
    if (m_daxStreamIds.value(streamId, -1) != channel) {
        m_daxPcm.erase(streamId);
    }
    m_daxRoutes.insert(streamId, ++m_daxRouteGeneration);
    m_daxStreamIds[streamId] = channel;
    restartStreamSequence(streamId);
    m_loggedDaxPacketStreams.remove(streamId);
    // Observation alone grants neither removal nor the legacy slice rebind.
    // A late allocation after the last release still needs one grace timer.
    m_daxCommands[channel - 1] = 0;
    st.managed = st.createPending;
    st.streamId = streamId;
    st.createPending = false;
    st.generation = ++m_daxGenCounter;
    if (st.managed && st.holders.isEmpty()) { scheduleDaxRemovalLocked(channel); }
    return st.managed && !st.holders.isEmpty();
}

quint32 PanadapterStream::daxStreamIdForChannel(int channel) const
{
    QMutexLocker lock(&m_streamMutex);
    for (auto it = m_daxStreamIds.constBegin(); it != m_daxStreamIds.constEnd(); ++it) {
        if (it.value() == channel)
            return it.key();
    }
    return 0;
}

void PanadapterStream::unregisterDaxStream(quint32 streamId)
{
    int channel = 0;
    {
        QMutexLocker lock(&m_streamMutex);
        m_daxPcm.erase(streamId);
        m_daxStreamIds.remove(streamId);
        m_daxRoutes.remove(streamId);
        m_loggedDaxPacketStreams.remove(streamId);
        // Ownership table (#3305): if the radio tore the stream down while
        // consumers still hold the channel (profile load / slice teardown),
        // schedule a re-create. Our own removals erase the entry first, so
        // this only fires for radio-initiated teardown.
        for (auto it = m_daxChannelStates.begin(); it != m_daxChannelStates.end(); ++it) {
            if (it->streamId == streamId) {
                channel = it.key();
                it->streamId = 0;
                it->generation = ++m_daxGenCounter;
                if (!it->holders.isEmpty())
                    scheduleDaxRecreateLocked(it.key());
                else
                    m_daxChannelStates.erase(it);
                break;
            }
        }
        qCDebug(lcVita49) << "PanadapterStream: unregistered DAX stream" << Qt::hex << streamId;
    }
    restartStreamSequence(streamId);
    if (channel)
        emit daxStreamUnregistered(channel, streamId);
}

QList<quint32> PanadapterStream::daxStreamIds() const
{
    QMutexLocker lock(&m_streamMutex);
    return m_daxStreamIds.keys();
}

// ---- Centralized DAX RX channel ownership (#3305) ----

const char* PanadapterStream::daxConsumerName(DaxConsumer who)
{
    switch (who) {
    case DaxConsumer::Bridge: return "bridge";
    case DaxConsumer::Tci:    return "tci";
    case DaxConsumer::Clock:  return "clock";
    case DaxConsumer::CwDecoder: return "cw-decoder";
    case DaxConsumer::RttyDecoder: return "rtty-decoder";
    case DaxConsumer::Ax25Decoder: return "ax25-decoder";
    case DaxConsumer::TuningIndicator: return "tuning-indicator";
    case DaxConsumer::Ft8Decoder: return "ft8-decoder";
    }
    return "?";
}

quint32 PanadapterStream::acquireDaxChannel(int channel, DaxConsumer who, const QObject* subscriber)
{
    if (channel < 1 || channel > 8) return 0;
    quint64 ticket = 0;
    quint32 streamId = 0;
    {
        QMutexLocker lock(&m_streamMutex);
        auto& st = m_daxChannelStates[channel];
        auto& subscribers = st.holders[who];
        const bool alreadyHeld = subscribers.contains(subscriber);
        subscribers.insert(subscriber);
        // Any acquire invalidates a pending deferred removal.
        st.generation = ++m_daxGenCounter;
        if (st.streamId == 0 && !st.createPending) {
            st.createPending = true;
            ticket = m_daxCommands[channel - 1] = ++m_daxCommandSerial;
        }
        streamId = st.streamId;
        if (!alreadyHeld) {
            qCInfo(lcVita49) << "PanadapterStream: DAX ch" << channel
                             << "acquired by" << daxConsumerName(who)
                             << "roles=" << st.holders.size()
                             << (ticket ? "(creating stream)" : "");
        }
    }
    if (ticket)
        emit daxStreamCreateNeeded(channel, ticket);
    return streamId;
}

void PanadapterStream::releaseDaxChannel(int channel, DaxConsumer who, const QObject* subscriber)
{
    if (channel < 1 || channel > 8) return;
    QMutexLocker lock(&m_streamMutex);
    auto it = m_daxChannelStates.find(channel);
    if (it == m_daxChannelStates.end()) return;
    auto role = it->holders.find(who);
    if (role == it->holders.end() || !role->remove(subscriber) || !role->isEmpty()) { return; }
    it->holders.erase(role);
    if (!it->holders.isEmpty()) { return; }
    it->generation = ++m_daxGenCounter;
    qCInfo(lcVita49) << "PanadapterStream: DAX ch" << channel
                     << "released by" << daxConsumerName(who)
                     << "roles=" << it->holders.size();
    if (it->holders.isEmpty()) {
        if (it->streamId != 0) {
            scheduleDaxRemovalLocked(channel);
        } else if (!it->createPending) {
            m_daxChannelStates.erase(it);
        }
        // else: a create is in flight for a channel nobody wants anymore.
        // Keep the entry so registerDaxStream() finds it when the status
        // lands, sees holders==0, and schedules ONE deterministic removal —
        // erasing here would make the registration re-insert a fresh entry
        // and bounce through create→remove churn (review #4017 item 3).
    }
}

bool PanadapterStream::currentDaxRemoval(quint32 id, quint64 session) const
{
    QMutexLocker lock(&m_streamMutex);
    return session == m_daxSession && !m_daxStreamIds.contains(id);
}

bool PanadapterStream::currentDaxCommand(int channel, quint64 ticket) const
{
    QMutexLocker lock(&m_streamMutex);
    return channel >= 1 && channel <= 8 && ticket && m_daxCommands[channel - 1] == ticket;
}

void PanadapterStream::notifyDaxCreateFailed(int channel, quint64 ticket)
{
    if (channel < 1 || channel > 8) return;
    bool retryArmed = false;
    {
        QMutexLocker lock(&m_streamMutex);
        auto it = m_daxChannelStates.find(channel);
        if (it == m_daxChannelStates.end() || it->streamId != 0 || !it->createPending
            || !ticket || m_daxCommands[channel - 1] != ticket) { return; }
        m_daxCommands[channel - 1] = 0;
        it->createPending = false;
        it->generation = ++m_daxGenCounter;
        if (it->holders.isEmpty()) {
            m_daxChannelStates.erase(it);
        } else {
            // Still wanted: retry on a gentle cadence. Each cycle re-enters
            // this method on failure, so a persistent condition (DAX slots
            // exhausted on the radio) costs one command per kDaxCreateRetryMs
            // — and heals the moment a slot frees or the connection is up.
            const quint32 gen = it->generation;
            QTimer::singleShot(kDaxCreateRetryMs, this, [this, channel, gen]() {
                quint64 ticket = 0;
                {
                    QMutexLocker lock(&m_streamMutex);
                    auto it = m_daxChannelStates.find(channel);
                    if (it == m_daxChannelStates.end()) return;
                    if (it->generation != gen) return;
                    if (it->holders.isEmpty() || it->streamId != 0 || it->createPending) return;
                    it->createPending = true;
                    it->generation = ++m_daxGenCounter;
                    ticket = m_daxCommands[channel - 1] = ++m_daxCommandSerial;
                }
                if (ticket) {
                    qCInfo(lcVita49) << "PanadapterStream: retrying DAX ch" << channel
                                     << "stream create after failure (#3305)";
                    emit daxStreamCreateNeeded(channel, ticket);
                }
            });
            retryArmed = true;
        }
    }
    qCWarning(lcVita49) << "PanadapterStream: DAX ch" << channel
                        << "stream create failed/dropped —"
                        << (retryArmed ? "retry armed" : "channel unheld, entry dropped");
}

void PanadapterStream::releaseAllDaxChannels(DaxConsumer who, const QObject* subscriber)
{
    for (int ch = 1; ch <= 8; ++ch)
        releaseDaxChannel(ch, who, subscriber);
}

bool PanadapterStream::daxChannelHeldBy(int channel, DaxConsumer who) const
{
    QMutexLocker lock(&m_streamMutex);
    auto it = m_daxChannelStates.constFind(channel);
    return it != m_daxChannelStates.constEnd() && (it->holders.contains(who));
}

QVector<PanadapterStream::DaxChannelSnapshot> PanadapterStream::daxChannelSnapshot() const
{
    QMutexLocker lock(&m_streamMutex);
    QVector<DaxChannelSnapshot> out;
    out.reserve(m_daxChannelStates.size());
    for (auto it = m_daxChannelStates.constBegin(); it != m_daxChannelStates.constEnd(); ++it) {
        DaxChannelSnapshot s;
        s.channel = it.key();
        s.streamId = it->streamId;
        s.createPending = it->createPending;
        for (DaxConsumer who : {DaxConsumer::Bridge, DaxConsumer::Tci,
                                DaxConsumer::Clock, DaxConsumer::CwDecoder,
                                DaxConsumer::RttyDecoder, DaxConsumer::Ax25Decoder,
                                DaxConsumer::TuningIndicator, DaxConsumer::Ft8Decoder}) {
            if (it->holders.contains(who))
                s.holders << QString::fromLatin1(daxConsumerName(who));
        }
        out.append(s);
    }
    std::sort(out.begin(), out.end(),
              [](const DaxChannelSnapshot& a, const DaxChannelSnapshot& b) {
        return a.channel < b.channel;
    });
    return out;
}

void PanadapterStream::resetDaxChannelsForDisconnect()
{
    QMutexLocker lock(&m_streamMutex);
    // Radio reaps every stream of a disconnected client itself
    // (state-machines.md §4.2) — no removal commands, just forget. Bump every
    // generation via the counter so in-flight deferred lambdas expire.
    ++m_daxGenCounter;
    m_daxChannelStates.clear();
    ++m_daxSession;
    m_daxCommands.fill(0);
    qCDebug(lcVita49) << "PanadapterStream: DAX channel ownership reset for disconnect";
}

// m_streamMutex held. Last holder left: remove the radio-side stream after a
// grace window. The window absorbs the radio's transient unbind/rebind
// dax=0/dax=<ch> status pairs (#3626) — a re-acquire inside the window bumps
// the generation and the removal quietly expires.
void PanadapterStream::scheduleDaxRemovalLocked(int channel)
{
    auto it = m_daxChannelStates.find(channel);
    if (it == m_daxChannelStates.end() || !it->managed) { return; }
    const quint32 gen = it->generation;
    QTimer::singleShot(kDaxRemovalGraceMs, this, [this, channel, gen]() {
        quint32 removeId = 0;
        quint64 ticket = 0;
        {
            QMutexLocker lock(&m_streamMutex);
            auto it = m_daxChannelStates.find(channel);
            if (it == m_daxChannelStates.end()) return;
            if (it->generation != gen) return;      // state changed — expired
            if (!it->holders.isEmpty()) return;           // re-acquired
            removeId = it->streamId;
            if (!removeId || m_daxStreamIds.value(removeId) != channel) { return; }
            ticket = m_daxSession;
            m_daxChannelStates.erase(it);
            m_daxPcm.erase(removeId);
            m_daxStreamIds.remove(removeId);
            m_daxRoutes.remove(removeId);
            m_loggedDaxPacketStreams.remove(removeId);
        }
        if (removeId) {
            qCInfo(lcVita49) << "PanadapterStream: DAX ch" << channel
                             << "unheld past grace — removing stream"
                             << Qt::hex << removeId << "(#3305)";
            restartStreamSequence(removeId);
            emit daxStreamUnregistered(channel, removeId);
            emit daxStreamRemoveNeeded(removeId, channel, ticket);
        }
    });
}

// m_streamMutex held. The radio destroyed a stream we still hold (profile
// load / slice teardown replaces dax_rx streams without a TCI/bridge
// disconnect — the #3476 "switched profile, never came back" failure).
// Re-create after a short backoff so a genuine teardown storm can't turn
// into a create storm.
void PanadapterStream::scheduleDaxRecreateLocked(int channel)
{
    auto it = m_daxChannelStates.find(channel);
    if (it == m_daxChannelStates.end()) return;
    const quint32 gen = it->generation;
    QTimer::singleShot(kDaxRecreateDelayMs, this, [this, channel, gen]() {
        quint64 ticket = 0;
        {
            QMutexLocker lock(&m_streamMutex);
            auto it = m_daxChannelStates.find(channel);
            if (it == m_daxChannelStates.end()) return;
            if (it->generation != gen) return;
            if (it->holders.isEmpty() || it->streamId != 0 || it->createPending) return;
            it->createPending = true;
            it->generation = ++m_daxGenCounter;  // keep the mutation⇒generation-bump invariant
            ticket = m_daxCommands[channel - 1] = ++m_daxCommandSerial;
        }
        if (ticket) {
            qCInfo(lcVita49) << "PanadapterStream: DAX ch" << channel
                             << "still held after radio-side removal — re-creating (#3476)";
            emit daxStreamCreateNeeded(channel, ticket);
        }
    });
}

void PanadapterStream::registerIqStream(quint32 id, int channel, const QString& pan, int rate)
{
    if (!id || channel < 1 || channel > 4) { return; }
    QMutexLocker lock(&m_streamMutex);
    for (auto it = m_iqStreamIds.begin(); it != m_iqStreamIds.end();) {
        if (it->channel == channel && it.key() != id) {
            it->active->store(false);
            m_loggedIqPacketStreams.remove(it.key());
            it = m_iqStreamIds.erase(it);
        } else { ++it; }
    }
    auto& route = m_iqStreamIds[id];
    if (route.channel == channel && route.pan == pan && route.reportedRate == rate) { return; }
    route.retire();
    route.channel = channel;
    route.pan = pan;
    route.reportedRate = rate;
    route.packetRate = 0;
    m_loggedIqPacketStreams.remove(id);
    restartStreamSequence(id);
}

void PanadapterStream::unregisterIqStream(quint32 streamId)
{
    {
        QMutexLocker lock(&m_streamMutex);
        auto it = m_iqStreamIds.find(streamId);
        if (it != m_iqStreamIds.end()) {
            it->active->store(false);
            m_iqStreamIds.erase(it);
        }
        m_loggedIqPacketStreams.remove(streamId);
    }
    restartStreamSequence(streamId);
}

void PanadapterStream::sendToRadio(const QByteArray& packet)
{
    if (m_packetSinkForTest) {
        m_packetSinkForTest(packet);
        return;
    }
    if (m_radioAddress.isNull() || m_radioPort == 0) {
        static int dropCount = 0;
        if (++dropCount <= 5)
            qCWarning(lcVita49) << "PanadapterStream::sendToRadio: no dest! addr="
                       << m_radioAddress.toString() << "port=" << m_radioPort;
        return;
    }
    if (!m_socket) {
        return;
    }
    const qint64 sent = m_socket->writeDatagram(packet, m_radioAddress, m_radioPort);
    if (sent > 0) m_totalTxBytes.fetch_add(sent);
    static int txCount = 0;
    ++txCount;
    if (txCount <= 5 || txCount % 1000 == 0) {
        qCDebug(lcVita49) << "PanadapterStream::sendToRadio #" << txCount
                 << "bytes=" << packet.size()
                 << "sent=" << sent
                 << "to=" << m_radioAddress.toString() << ":" << m_radioPort
                 << "localPort=" << m_socket->localPort();
    }
    if (sent < 0) {
        static int errCount = 0;
        if (++errCount <= 10)
            qCWarning(lcVita49) << "PanadapterStream::sendToRadio ERROR:" << m_socket->errorString();
    }
}

} // namespace AetherSDR
