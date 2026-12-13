#include "core/backends/hl2/Hl2Discovery.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/discovery/DirectedDiscoveryAddress.h"

#include <QJsonObject>
#include "core/backends/hl2/MetisProtocol.h"

#include <QHash>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QNetworkAddressEntry>
#include <QRegularExpression>
#include <QTimer>
#include <QUdpSocket>

#include <utility>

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

void dropSocket(QUdpSocket* s)
{
    s->close();
    s->deleteLater();
}

}

void DiscoveryNotices::bindFailed(const QString& interfaceName,
                                  const QHostAddress& address,
                                  const QString& error)
{
    const QString key = interfaceName + QLatin1Char(' ') + address.toString();
    if (m_bindFailures.contains(key))
        return;
    m_bindFailures.insert(key);
    qCWarning(lcDiscovery).noquote()
        << QStringLiteral("HL2 discovery: cannot bind %1 %2: %3")
               .arg(interfaceName, address.toString(), error);
}

void DiscoveryNotices::bindSucceeded(const QString& interfaceName,
                                     const QHostAddress& address)
{
    m_bindFailures.remove(interfaceName + QLatin1Char(' ') + address.toString());
    m_interfaceOf.insert(address.toString(), interfaceName);
}

void DiscoveryNotices::endRefresh(int socketCount)
{
    if (socketCount > 0) {
        m_noSocketReported = false;
    } else if (!m_noSocketReported) {
        m_noSocketReported = true;
        qCWarning(lcDiscovery).noquote()
            << QStringLiteral("HL2 discovery: no usable IPv4 interface; no probe can be sent");
    }
}

void DiscoveryNotices::sendFailed(const QHostAddress& local, const QString& error)
{
    const QString key = local.toString();
    if (m_sendFailures.contains(key))
        return;
    m_sendFailures.insert(key);
    qCWarning(lcDiscovery).noquote()
        << QStringLiteral("HL2 discovery: cannot send a probe from %1: %2").arg(key, error);
}

void DiscoveryNotices::sendSucceeded(const QHostAddress& local)
{
    const QString key = local.toString();
    m_sendFailures.remove(key);
    m_sentInterfaces.insert(m_interfaceOf.value(key, key));
}

void DiscoveryNotices::sweepClosed(bool answered)
{
    const int sentFrom = static_cast<int>(std::exchange(m_sentInterfaces, {}).size());
    if (answered) {
        m_silentSweeps = 0;
        return;
    }
    if (sentFrom == 0)
        return;
    if (++m_silentSweeps != kSilentSweepsBeforeWarning)
        return;
    qCInfo(lcDiscovery).noquote()
        << QStringLiteral("HL2 discovery: no Hermes-Lite 2 answered %1 sweeps on %2 %3")
               .arg(kSilentSweepsBeforeWarning)
               .arg(sentFrom)
               .arg(sentFrom == 1 ? QStringLiteral("interface")
                                  : QStringLiteral("interfaces"));
}

void DiscoveryNotices::reset()
{
    *this = DiscoveryNotices{};
}

QString Hl2Discovery::macToSerial(const std::array<std::uint8_t, 6>& mac)
{
    QStringList parts;
    parts.reserve(6);
    for (const std::uint8_t b : mac)
        parts << QStringLiteral("%1").arg(b, 2, 16, QLatin1Char('0')).toUpper();
    return parts.join(QLatin1Char(':'));
}

QString Hl2Discovery::nicknameSettingsKey(const QString& serial)
{
    static const QRegularExpression kIllegal(QStringLiteral("[^A-Za-z0-9_]"));
    return QStringLiteral("Hl2Nickname_")
         + QString(serial).replace(kIllegal, QStringLiteral("_"));
}

namespace {

QString identityFamily(const QString& family)
{
    return family.isEmpty() ? QStringLiteral("hl2") : family.toLower();
}

constexpr char kIdentityFeature[] = "Identity";
constexpr char kNicknameField[] = "nickname";

}

QString Hl2Discovery::effectiveNickname(const QString& family,
                                        const QString& serial,
                                        const QString& fallback)
{
    auto& settings = AppSettings::instance();
    const QString fam = identityFamily(family);
    QString custom = settings
                         .radioFeature(fam, serial,
                                       QString::fromLatin1(kIdentityFeature))
                         .value(QLatin1String(kNicknameField))
                         .toString()
                         .trimmed();
    if (custom.isEmpty()) {
        const QString legacyKey = nicknameSettingsKey(serial);
        custom = settings.value(legacyKey).toString().trimmed();
        if (!custom.isEmpty()) {
            setNickname(fam, serial, custom);
        }
    }
    return custom.isEmpty() ? fallback : custom;
}

void Hl2Discovery::setNickname(const QString& family, const QString& serial,
                               const QString& name)
{
    auto& settings = AppSettings::instance();
    const QString fam = identityFamily(family);
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        settings.removeRadioFeature(fam, serial,
                                    QString::fromLatin1(kIdentityFeature));
    } else {
        settings.setRadioFeature(
            fam, serial, QString::fromLatin1(kIdentityFeature), 1,
            QJsonObject{{QLatin1String(kNicknameField), trimmed}});
    }
    settings.remove(nicknameSettingsKey(serial));
    settings.save();
}

bool Hl2Discovery::hasCustomNickname(const QString& family, const QString& serial)
{
    return !effectiveNickname(family, serial, QString()).isEmpty();
}

bool Hl2Discovery::nicknameLivesOnRadio(const RadioInfo& info)
{
    return info.family.isEmpty()
        || info.family.compare(QLatin1String("flex"), Qt::CaseInsensitive) == 0;
}

Hl2Discovery::Hl2Discovery(QObject* parent) : QObject(parent)
{
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &Hl2Discovery::onSweepTimer);
}

Hl2Discovery::~Hl2Discovery() = default;

bool Hl2Discovery::isRunning() const noexcept
{
    return m_timer && m_timer->isActive();
}

void Hl2Discovery::start(int intervalMs)
{
    m_timer->start(intervalMs);
    sweepNow();
}

void Hl2Discovery::stop()
{
    if (m_timer)
        m_timer->stop();
    for (QUdpSocket* socket : std::as_const(m_sockets))
        dropSocket(socket);
    m_sockets.clear();
    m_seen.clear();
    m_notices.reset();
    m_answered = false;
}

void Hl2Discovery::setDirectedTargets(const QList<QHostAddress>& targets)
{
    m_directedTargets.clear();
    for (const QHostAddress& target : targets) {
        if (discovery::isDirectedDiscoveryAddress(target)
            && !m_directedTargets.contains(target)) {
            m_directedTargets.append(target);
        }
    }
}

void Hl2Discovery::sweepNow()
{
    refreshSockets();
    if (m_sockets.isEmpty())
        return;
    const auto pkt = discoveryRequest();
    QList<QUdpSocket*> broken;
    for (QUdpSocket* socket : std::as_const(m_sockets)) {
        const QHostAddress local = socket->localAddress();
        QHostAddress directedBroadcast;
        for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
            for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
                if (entry.ip() == local) {
                    directedBroadcast = entry.broadcast();
                    break;
                }
            }
            if (!directedBroadcast.isNull())
                break;
        }

        bool sent = false;
        QString error;
        const auto probe = [&](const QHostAddress& to) {
            if (socket->writeDatagram(reinterpret_cast<const char*>(pkt.data()),
                                      static_cast<qint64>(pkt.size()),
                                      to, kMetisPort) >= 0) {
                sent = true;
            } else {
                error = socket->errorString();
            }
        };
        if (!directedBroadcast.isNull()) {
            probe(directedBroadcast);
        }
        if (directedBroadcast != QHostAddress::Broadcast) {
            probe(QHostAddress::Broadcast);
        }
        for (const QHostAddress& target : std::as_const(m_directedTargets)) {
            probe(target);
        }
        if (sent) {
            m_notices.sendSucceeded(local);
        } else {
            m_notices.sendFailed(local, error);
            broken.append(socket);
        }
    }
    for (QUdpSocket* socket : std::as_const(broken)) {
        m_sockets.removeOne(socket);
        dropSocket(socket);
    }
}

void Hl2Discovery::refreshSockets()
{
    QList<QHostAddress> wanted;
    QHash<QHostAddress, QString> ifaceNameOf;
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp)
            || !flags.testFlag(QNetworkInterface::IsRunning)
            || flags.testFlag(QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            const QHostAddress local = entry.ip();
            if (local.protocol() != QAbstractSocket::IPv4Protocol
                || wanted.contains(local)) {
                continue;
            }
            wanted.append(local);
            ifaceNameOf.insert(local, iface.humanReadableName());
        }
    }

    QList<QUdpSocket*> kept;
    for (QUdpSocket* socket : std::as_const(m_sockets)) {
        const QHostAddress local = socket->localAddress();
        if (socket->state() == QAbstractSocket::BoundState
            && wanted.removeOne(local)) {
            kept.append(socket);
            m_notices.bindSucceeded(ifaceNameOf.value(local), local);
        } else {
            dropSocket(socket);
        }
    }
    m_sockets = kept;

    for (const QHostAddress& local : std::as_const(wanted)) {
        const QString ifaceName = ifaceNameOf.value(local);
        auto* socket = new QUdpSocket(this);
        if (!socket->bind(local, 0)) {
            m_notices.bindFailed(ifaceName, local, socket->errorString());
            socket->deleteLater();
            continue;
        }
        enableBroadcast(*socket);
        connect(socket, &QUdpSocket::readyRead,
                this, &Hl2Discovery::onReadyRead);
        m_sockets.append(socket);
        m_notices.bindSucceeded(ifaceName, local);
    }
    m_notices.endRefresh(static_cast<int>(m_sockets.size()));
}

void Hl2Discovery::onSweepTimer()
{
    m_notices.sweepClosed(m_answered);
    m_answered = false;

    for (auto it = m_seen.begin(); it != m_seen.end();) {
        if (++it.value().missedSweeps > kMissedSweepsBeforeLost) {
            const QString serial = it.key();
            it = m_seen.erase(it);
            emit radioLost(serial);
        } else {
            ++it;
        }
    }
    sweepNow();
}

void Hl2Discovery::onReadyRead()
{
    auto* socket = qobject_cast<QUdpSocket*>(sender());
    if (!socket)
        return;

    while (socket->hasPendingDatagrams()) {
        const QNetworkDatagram dg = socket->receiveDatagram();
        const QByteArray data = dg.data();
        const auto reply = parseDiscoveryReply(
            {reinterpret_cast<const std::uint8_t*>(data.constData()),
             static_cast<std::size_t>(data.size())});
        if (!reply || !reply->isHermesLite2())
            continue;
        m_answered = true;

        RadioInfo info;
        info.family   = QStringLiteral("hl2");
        info.address  = dg.senderAddress();
        info.port     = kMetisPort;
        info.model    = QStringLiteral("Hermes-Lite 2");
        info.name     = info.model;
        info.serial   = macToSerial(reply->mac);
        info.nickname = effectiveNickname(QStringLiteral("hl2"), info.serial, info.model);
        info.version  = QString::fromStdString(gatewareVersionText(*reply));
        info.versionLabel = QString::fromStdString(gatewareVersionLabel(*reply));
        info.inUse    = reply->streaming;
        info.status   = reply->streaming ? QStringLiteral("In_Use")
                                         : QStringLiteral("Available");

        auto it = m_seen.find(info.serial);
        if (it == m_seen.end()) {
            m_seen.insert(info.serial, Seen{info, 0});
            emit radioDiscovered(info);
        } else {
            it.value().missedSweeps = 0;
            const RadioInfo& prev = it.value().info;
            const bool changed = prev.address != info.address
                              || prev.status  != info.status
                              || prev.version != info.version
                              || prev.nickname != info.nickname;
            it.value().info = info;
            if (changed)
                emit radioUpdated(info);
        }
    }
}

}
