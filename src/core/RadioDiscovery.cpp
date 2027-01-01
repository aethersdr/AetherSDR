#include "RadioDiscovery.h"
#include "LogManager.h"
#include "TailnetAddress.h"

#include <QNetworkDatagram>
#include <QDateTime>
#include <QStringList>

#include <algorithm>

namespace AetherSDR {

namespace {

QString cleanDiscoveryValue(QString value, bool decodeDelSpaces = false)
{
    if (decodeDelSpaces) {
        value.replace(QChar(0x7f), QLatin1Char(' '));
    }

    QString cleaned;
    cleaned.reserve(value.size());
    for (const QChar ch : value) {
        const char16_t code = ch.unicode();
        if (code < 0x20 || code == 0x7f) {
            continue;
        }
        cleaned.append(ch);
    }
    return cleaned.trimmed();
}

QStringList splitDiscoveryListValue(QString value, bool decodeDelSpaces = false)
{
    value = cleanDiscoveryValue(value, decodeDelSpaces);

    QStringList values;
    for (const QString& item : value.split(',', Qt::SkipEmptyParts)) {
        const QString trimmed = item.trimmed();
        if (!trimmed.isEmpty()) {
            values << trimmed;
        }
    }
    return values;
}

// Whether `then` is less than `windowMs` ago. A clock set back makes the age
// negative, which counts as expired so that no address is held until it catches up.
bool isWithin(qint64 then, qint64 now, qint64 windowMs)
{
    const qint64 age = now - then;
    return age >= 0 && age < windowMs;
}

} // namespace

RadioDiscovery::RadioDiscovery(QObject* parent)
    : QObject(parent)
{
    connect(&m_socket, &QUdpSocket::readyRead, this, &RadioDiscovery::onReadyRead);

    m_staleTimer.setInterval(STALE_TIMEOUT_MS / 2);
    connect(&m_staleTimer, &QTimer::timeout, this, &RadioDiscovery::onStaleCheck);

    m_bindRetryTimer.setInterval(BIND_RETRY_MS);
    m_bindRetryTimer.setSingleShot(true);
    connect(&m_bindRetryTimer, &QTimer::timeout, this, &RadioDiscovery::onBindRetry);

    // Periodic re-bind: handles the case where bind() succeeds but the socket
    // is stale (e.g. no network interface at launch, macOS consent silently
    // dropping packets).  Stops once the first discovery packet arrives,
    // the connection lifecycle pauses it (see setConnected), or the retry
    // budget runs out (#3420).
    m_rebindTimer.setInterval(REBIND_INTERVAL_MS);
    connect(&m_rebindTimer, &QTimer::timeout, this, [this]() {
        if (m_rebindAttempts >= MAX_REBIND_RETRIES) {
            m_rebindTimer.stop();
            qCWarning(lcDiscovery) << "RadioDiscovery: giving up re-bind after"
                                   << MAX_REBIND_RETRIES << "attempts (no broadcasts received)";
            return;
        }
        ++m_rebindAttempts;
        qCDebug(lcDiscovery) << "RadioDiscovery: no packets yet, re-binding socket (attempt"
                             << m_rebindAttempts << "/" << MAX_REBIND_RETRIES << ")";
        startListening();
    });
}

RadioDiscovery::~RadioDiscovery()
{
    stopListening();
}

void RadioDiscovery::startListening()
{
    // Close any previous socket state before (re-)binding
    m_socket.close();

    if (!m_socket.bind(QHostAddress::AnyIPv4, DISCOVERY_PORT,
                       QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        qCWarning(lcDiscovery) << "RadioDiscovery: bind failed on UDP port" << DISCOVERY_PORT
                               << "–" << m_socket.errorString();

        if (m_bindRetryCount < MAX_BIND_RETRIES) {
            ++m_bindRetryCount;
            qCDebug(lcDiscovery) << "RadioDiscovery: scheduling retry"
                                 << m_bindRetryCount << "/" << MAX_BIND_RETRIES;
            m_bindRetryTimer.start();
        } else {
            qCWarning(lcDiscovery) << "RadioDiscovery: giving up after"
                                   << MAX_BIND_RETRIES << "retries";
        }
        return;
    }

    if (m_bindRetryCount > 0) {
        qCDebug(lcDiscovery) << "RadioDiscovery: bind succeeded after"
                             << m_bindRetryCount << "retries";
    }
    m_bindRetryCount = 0;
    m_staleTimer.start();

    // Keep re-binding periodically until we actually receive a discovery packet.
    // Covers: no network at launch, macOS consent blocking packets, interface changes.
    // Skipped while a radio is connected — routed/VPN sessions cannot receive
    // broadcasts by design, and local sessions don't need the churn (#3420).
    // Bounded by MAX_REBIND_RETRIES so it self-terminates even without a
    // connection event.
    if (!m_connected && !m_receivedAny && m_rebindAttempts < MAX_REBIND_RETRIES) {
        m_rebindTimer.start();
    }

    qCDebug(lcDiscovery) << "RadioDiscovery: listening on UDP" << DISCOVERY_PORT;
}

void RadioDiscovery::stopListening()
{
    m_bindRetryTimer.stop();
    m_rebindTimer.stop();
    m_bindRetryCount = 0;
    m_rebindAttempts = 0;
    m_receivedAny = false;
    m_staleTimer.stop();
    m_socket.close();
}

void RadioDiscovery::setConnected(bool connected, bool remote)
{
    if (m_connected == connected)
        return;
    m_connected = connected;

    if (connected) {
        // Active radio session: always stop the 5-second re-bind churn.
        m_rebindTimer.stop();
        if (remote) {
            // Routed/VPN/SmartLink: local UDP broadcasts cannot reach us by
            // design, so keeping the socket bound buys nothing.  Fully quiesce
            // — stop the stale sweep and release the socket — so discovery is
            // completely idle for the rest of the session (#3420).
            m_staleTimer.stop();
            m_socket.close();
            qCDebug(lcDiscovery) << "RadioDiscovery: remote radio connected — discovery fully paused";
        } else {
            // Local session: keep the socket bound and the stale sweep running
            // so Multi-Flex / other-GUI-client broadcasts still refresh the
            // radio list passively; only the re-bind churn stops.
            qCDebug(lcDiscovery) << "RadioDiscovery: local radio connected — pausing re-bind loop";
        }
    } else {
        // Disconnected: resume normal discovery so the next connect (possibly a
        // different local radio) can be found.  startListening() re-binds the
        // socket if we released it, restarts the stale sweep, and re-arms the
        // re-bind loop with a fresh retry budget when no broadcast has arrived.
        m_rebindAttempts = 0;
        qCDebug(lcDiscovery) << "RadioDiscovery: radio disconnected — resuming discovery";
        startListening();
    }
}

void RadioDiscovery::onBindRetry()
{
    startListening();
}

// SmartSDR discovery packets are ASCII key=value pairs separated by spaces.
// Example:
//   name=my-flex model=FLEX-6600 serial=1234ABCD version=3.3.28.0
//   ip=192.168.1.50 port=4992 status=Available max_licensed_version=3
RadioInfo RadioDiscovery::parseDiscoveryPacket(const QByteArray& data) const
{
    RadioInfo info;
    const QString text = QString::fromUtf8(data).trimmed();

    for (const QString& token : text.split(' ', Qt::SkipEmptyParts)) {
        const int eq = token.indexOf('=');
        if (eq < 0) {
            continue;
        }

        const QString key      = cleanDiscoveryValue(token.left(eq)).toLower();
        const QString rawValue = token.mid(eq + 1);
        const QString value    = cleanDiscoveryValue(rawValue);

        if (key == "name") {
            info.name = value;
        } else if (key == "model") {
            info.model = value;
        } else if (key == "serial") {
            info.serial = value;
        } else if (key == "version") {
            info.version = value;
        } else if (key == "ip") {
            info.address = QHostAddress(value);
        } else if (key == "port") {
            info.port = value.toUShort();
        } else if (key == "status") {
            info.status = value;
        } else if (key == "nickname") {
            info.nickname = value;
        } else if (key == "callsign") {
            info.callsign = value;
        } else if (key == "inuse") {
            info.inUse = (value == "1");
        } else if (key == "mf_enable") {
            info.multiFlexEnabled = (value != "0");
        } else if (key == "max_slices") {
            info.maxSlices = value.toInt();
        } else if (key == "max_panadapters") {
            // The radio's own capacity. Deliberately NOT available_panadapters,
            // which is the free count and would read as a capacity that shrinks
            // every time any client opens a panadapter. (#5594 item 3)
            info.maxPanadapters = value.toInt();
        } else if (key == "max_licensed_version") {
            info.maxLicensedVersion = value.toInt();
        } else if (key == "is_system_model") {
            info.isSystemModel = (value == "1");
        } else if (key == "turf_region") {
            info.turfRegion = value;
        } else if (key == "bands") {
            info.bands = value;
        } else if (key == "gui_client_stations") {
            info.guiClientStations = splitDiscoveryListValue(rawValue, true);
        } else if (key == "gui_client_handles") {
            info.guiClientHandles = splitDiscoveryListValue(rawValue);
        } else if (key == "gui_client_programs") {
            info.guiClientPrograms = splitDiscoveryListValue(rawValue, true);
        } else if (key == "gui_client_ips") {
            info.guiClientIps = splitDiscoveryListValue(rawValue);
        } else if (key == "gui_client_hosts") {
            info.guiClientHosts = splitDiscoveryListValue(rawValue, true);
        }
    }
    return info;
}

void RadioDiscovery::onReadyRead()
{
    while (m_socket.hasPendingDatagrams()) {
        QNetworkDatagram datagram = m_socket.receiveDatagram();
        if (datagram.isNull()) continue;

        // First packet received — stop the periodic re-bind, socket is healthy
        if (!m_receivedAny) {
            m_receivedAny = true;
            m_rebindTimer.stop();
            qCDebug(lcDiscovery) << "RadioDiscovery: first packet received, re-bind timer stopped";
        }

        RadioInfo info = parseDiscoveryPacket(datagram.data());

        // Fall back to sender address if the packet didn't include an IP field
        if (info.address.isNull())
            info.address = datagram.senderAddress();

        if (info.serial.isEmpty()) {
            qCWarning(lcDiscovery) << "RadioDiscovery: received packet without serial, ignoring";
            continue;
        }

        handleAnnouncement(info, QDateTime::currentMSecsSinceEpoch());
    }
}

void RadioDiscovery::handleAnnouncement(const RadioInfo& info, qint64 now)
{
    m_lastSeen[info.serial] = now;
    if (!yieldsToLanAddress(info, now)) {
        upsertRadio(info);
    }
}

// A radio running the tailnet shim can be heard twice a second: its own LAN
// broadcast, and the shim's copy naming its tailnet address. The list has one
// entry per serial, so the LAN address wins for as long as it is announced
// (#8192). Judged by the announced address, not the sender: the shim's discovery
// helper rebroadcasts the tailnet copy locally.
bool RadioDiscovery::yieldsToLanAddress(const RadioInfo& info, qint64 now)
{
    if (!isTailnetAddress(info.address)) {
        m_lastLanSeen[info.serial] = now;
        m_tailnetHeldSince.remove(info.serial);
        return false;
    }

    const auto lan = m_lastLanSeen.constFind(info.serial);
    if (lan != m_lastLanSeen.cend() && isWithin(*lan, now, STALE_TIMEOUT_MS)) {
        return true;
    }

    const bool listed = std::any_of(m_radios.cbegin(), m_radios.cend(),
        [&](const RadioInfo& r) { return r.serial == info.serial; });
    if (listed) {
        return false;
    }

    // Auto-connect acts on the first radioDiscovered, so don't let a tailnet
    // copy that merely arrived first decide the address.
    const auto held = m_tailnetHeldSince.constFind(info.serial);
    if (held == m_tailnetHeldSince.cend()) {
        m_tailnetHeldSince.insert(info.serial, now);
        return true;
    }
    if (isWithin(*held, now, TAILNET_HOLD_MS)) {
        return true;
    }
    m_tailnetHeldSince.remove(info.serial);
    return false;
}

void RadioDiscovery::upsertRadio(const RadioInfo& info)
{
    for (int i = 0; i < m_radios.size(); ++i) {
        if (m_radios[i].serial == info.serial) {
            m_radios[i] = info;
            emit radioUpdated(info);
            return;
        }
    }
    m_radios.append(info);
    qCDebug(lcDiscovery) << "RadioDiscovery: found" << info.displayName();
    emit radioDiscovered(info);
}

void RadioDiscovery::onStaleCheck()
{
    removeStale(QDateTime::currentMSecsSinceEpoch());
}

void RadioDiscovery::removeStale(qint64 now)
{
    QStringList lost;

    for (auto it = m_lastSeen.cbegin(); it != m_lastSeen.cend(); ++it) {
        if (now - it.value() > STALE_TIMEOUT_MS)
            lost.append(it.key());
    }

    for (const QString& serial : lost) {
        m_lastSeen.remove(serial);
        m_lastLanSeen.remove(serial);
        m_tailnetHeldSince.remove(serial);
        if (m_radios.removeIf([&](const RadioInfo& r){ return r.serial == serial; }) == 0) {
            continue;  // held back and never listed
        }
        qCDebug(lcDiscovery) << "RadioDiscovery: lost radio" << serial;
        emit radioLost(serial);
    }
}

} // namespace AetherSDR
