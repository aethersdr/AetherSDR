#include "core/backends/hl2/Hl2TelemetryPoller.h"

#include "core/backends/hl2/Hl2TelemetryCadence.h"

#include <QDebug>
#include <QNetworkDatagram>
#include <QTimer>
#include <QUdpSocket>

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

Hl2TelemetryPoller::Hl2TelemetryPoller(QObject* parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
{
    m_timer->setTimerType(Qt::CoarseTimer);
    connect(m_timer, &QTimer::timeout, this, &Hl2TelemetryPoller::onPollTimer);
}

Hl2TelemetryPoller::~Hl2TelemetryPoller() = default;

void Hl2TelemetryPoller::setAllowBroadcastFallback(bool allow)
{
    if (m_allowBroadcast == allow)
        return;
    m_allowBroadcast = allow;
    applyCadence();
}

void Hl2TelemetryPoller::setTarget(const QHostAddress& addr)
{
    if (m_target == addr)
        return;
    m_target = addr;
    m_lastResponder = QHostAddress();
    m_latchedMac.reset();
    m_unanswered = 0;
    applyCadence();
}

void Hl2TelemetryPoller::setLinkState(LinkState s)
{
    if (m_state == s)
        return;
    m_state = s;
    m_unanswered = 0;
    applyCadence();
}

void Hl2TelemetryPoller::setSurfaceVisible(bool visible)
{
    if (m_surfaceVisible == visible)
        return;
    m_surfaceVisible = visible;
    applyCadence();
}

QHostAddress Hl2TelemetryPoller::pollDestination() const
{
    if (!m_target.isNull())
        return m_target;
    if (!m_lastResponder.isNull())
        return m_lastResponder;
    if (m_allowBroadcast)
        return QHostAddress(QHostAddress::Broadcast);
    return QHostAddress();
}

int Hl2TelemetryPoller::currentIntervalMs() const
{
    if (pollDestination().isNull())
        return 0;
    return hl2PollIntervalMs(m_state, m_surfaceVisible);
}

void Hl2TelemetryPoller::applyCadence()
{
    const int interval = currentIntervalMs();

    if (interval <= 0) {
        m_timer->stop();
        if (m_socket) {
            m_socket->deleteLater();
            m_socket = nullptr;
        }
        return;
    }

    if (!m_socket) {
        m_socket = new QUdpSocket(this);
        connect(m_socket, &QUdpSocket::readyRead, this, &Hl2TelemetryPoller::onReadyRead);
        if (!m_socket->bind(QHostAddress::AnyIPv4, 0, QUdpSocket::ShareAddress)) {
            qWarning()
                << "HL2 telemetry: cannot bind a local UDP port"
                << m_socket->errorString()
                << "- the offline probe stays silent rather than counting "
                   "unanswered polls it never sent";
            m_socket->deleteLater();
            m_socket = nullptr;
            m_timer->stop();
            return;
        }
        enableBroadcast(*m_socket);
    }

    m_timer->start(interval);
    onPollTimer();
}

void Hl2TelemetryPoller::onPollTimer()
{
    if (!m_socket)
        return;

    const QHostAddress dest = pollDestination();
    if (dest.isNull()) {
        m_sinceRequest.invalidate();
        return;
    }

    if (m_sinceRequest.isValid()) {
        ++m_unanswered;
        emit pollUnanswered(m_unanswered);
    }

    const auto pkt = discoveryRequest();
    m_socket->writeDatagram(reinterpret_cast<const char*>(pkt.data()),
                            static_cast<qint64>(pkt.size()),
                            dest, kAltPort);
    m_sinceRequest.restart();
}

void Hl2TelemetryPoller::onReadyRead()
{
    while (m_socket && m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram dg = m_socket->receiveDatagram();
        if (!m_target.isNull() && dg.senderAddress() != m_target)
            continue;

        const QByteArray data = dg.data();
        const auto reply = parseDiscoveryReply(
            {reinterpret_cast<const std::uint8_t*>(data.constData()),
             static_cast<std::size_t>(data.size())});
        if (!reply)
            continue;
        const auto verdict = acceptReply(reply->isHermesLite2(), reply->mac,
                                         m_latchedMac);
        if (verdict.latch)
            m_latchedMac = verdict.latch;
        if (!verdict.accept)
            continue;
        m_lastResponder = dg.senderAddress();

        const qint64 age = m_sinceRequest.isValid() ? m_sinceRequest.elapsed() : 0;
        m_sinceRequest.invalidate();
        m_unanswered = 0;
        emit readingReceived(*reply, age);
    }
}

}
