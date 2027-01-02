#include "RemoteEngineBackend.h"
#include "RemoteEngineMapping.h"

#include "core/control/ControlProtocolCodec.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QUrl>
#include <QPointer>
#include <QSet>
#include <algorithm>
#include <QWebSocket>

#include <climits>
#include <cmath>

Q_LOGGING_CATEGORY(lcRemoteEngine, "aether.backend.aetherd")

namespace AetherSDR::aetherd {

namespace {

const QString kRadioSession = QStringLiteral("radio-1");
constexpr qint64 kFreshMs = 1500; // MeterModel::kVitalsFreshMs
// Hardware vitals can arrive 2.4 s apart. Preserve the last display only,
// never a new receipt or an extension of the model's qualified freshness.
constexpr qint64 kVitalDisplayMs = 3000;
constexpr qsizetype kRecentMethodLimit = 512;

QList<RemoteEngineBackend::InterfaceAddress> upNetworkInterfaces()
{
    QList<RemoteEngineBackend::InterfaceAddress> addresses;
    for (const QNetworkInterface& candidate : QNetworkInterface::allInterfaces()) {
        if (!candidate.flags().testFlag(QNetworkInterface::IsUp)) { continue; }
        for (const QNetworkAddressEntry& entry : candidate.addressEntries()) {
            addresses.append({candidate.name(), candidate.humanReadableName(), entry.ip(), entry.prefixLength()});
        }
    }
    return addresses;
}

// The certificate problems a self-made, pinned certificate always has. Any
// other error (an expired certificate, a broken chain signature) is not ours
// to wave through even when the digest matches.
bool pinnableError(QSslError::SslError error)
{
    switch (error) {
    case QSslError::SelfSignedCertificate:
    case QSslError::SelfSignedCertificateInChain:
    case QSslError::HostNameMismatch:
    case QSslError::CertificateUntrusted:
    case QSslError::UnableToGetLocalIssuerCertificate:
    case QSslError::UnableToVerifyFirstCertificate:
        return true;
    default:
        return false;
    }
}

int priority(const QString& type)
{
    if (type == QLatin1String("radioSession")) { return 0; }
    if (type == QLatin1String("panadapter")) { return 1; }
    if (type == "slice") { return 2; }
    return 3;
}

} // namespace

RemoteEngineBackend::RemoteEngineBackend(QObject* parent)
    : RemoteEngineBackend(Options{}, parent)
{
}

RemoteEngineBackend::Options RemoteEngineBackend::withDefaults(Options options)
{
    if (!options.clockMs) {
        auto timer = std::make_shared<QElapsedTimer>();
        timer->start();
        options.clockMs = [timer] { return timer->elapsed(); };
    }
    if (!options.networkInterfaces) {
        options.networkInterfaces = upNetworkInterfaces;
    }
    return options;
}

RemoteEngineBackend::RemoteEngineBackend(Options options, QObject* parent)
    : IRadioBackend(parent), m_options(withDefaults(std::move(options))),
      m_scheduler(m_options.clockMs)
{
    m_expiry.setTimerType(Qt::PreciseTimer);
    m_expiry.setSingleShot(true);
    connect(&m_expiry, &QTimer::timeout, this, &RemoteEngineBackend::expireMeters);
    m_pumpTimer.setSingleShot(true);
    connect(&m_pumpTimer, &QTimer::timeout, this, [this] { pump(); });
}

RemoteEngineBackend::~RemoteEngineBackend()
{
    if (m_epoch) { m_epoch->active = false; }
    // Rule 5: no signal after this point; the socket is torn down quietly.
    ++m_generation;
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket.reset();
    }
}

std::optional<RemoteEngineRecord> RemoteEngineBackend::recordFor(const RadioConnectRequest& request)
{
    const std::optional<RemoteEngineRecord> record =
        RemoteEngineCredentials::session(RemoteEngineCredentials::engineIdOf(request.serial));
    if (!record || !record->usable()) { return std::nullopt; }
    return record;
}

bool RemoteEngineBackend::tailnetPathAdmitted(const QHostAddress& localAddress,
    const QHostAddress& peerAddress, InterfaceNaming naming, const QList<InterfaceAddress>& interfaces)
{
    if (localAddress.isNull() || peerAddress.isNull()) { return false; }
    for (const InterfaceAddress& candidate : interfaces) {
        if (!candidate.address.isEqual(localAddress, QHostAddress::ConvertV4MappedToIPv4)) { continue; }
        if (isTailscaleInterface(naming, candidate.name, candidate.humanReadableName, candidate.address)) {
            // A Tailscale exit node also carries traffic to off-tailnet destinations.
            return isTailnetAddress(peerAddress);
        }
        return naming == InterfaceNaming::Linux && candidate.name.startsWith(QLatin1String("wg"))
            && candidate.prefixLength > 0 && peerAddress.protocol() == candidate.address.protocol()
            && !peerAddress.isEqual(candidate.address, QHostAddress::ConvertV4MappedToIPv4)
            && peerAddress.isInSubnet(candidate.address, candidate.prefixLength);
    }
    return false;
}

QString RemoteEngineBackend::fingerprintOf(const QByteArray& certificateDer)
{
    return QString::fromLatin1(QCryptographicHash::hash(certificateDer, QCryptographicHash::Sha256).toHex());
}

RadioCapabilities RemoteEngineBackend::capabilities() const
{
    const auto session = m_cache.constFind(resourceKey(QStringLiteral("radioSession"), {}, kRadioSession));
    auto caps = capabilitiesFrom(session == m_cache.constEnd() ? QJsonObject{} : session->value, m_agcMode);
    caps.hasSupplyVoltageTelemetry = m_support.supply;
    caps.hasPaTemperatureTelemetry = m_support.temperature;
    if (m_support.overload) { caps.frontEndOverloadObservation.emplace(); }
    return caps;
}

void RemoteEngineBackend::connectRadio(const RadioConnectRequest& request)
{
    if (m_phase != Phase::Idle) { finish(); }
    const std::optional<RemoteEngineRecord> record = recordFor(request);
    if (!record) {
        emit connectionError(tr("This remote engine is not paired on this machine. Pair it again "
                                "from the Remote engine section."));
        return;
    }
    // The token goes only to the address it was paired at, or to the tailnet
    // address stored in the same engine's record; the entry's serial says which.
    const bool tailnet = RemoteEngineCredentials::tailnetSerial(request.serial);
    if (tailnet && record->tailnetUrl.isEmpty()) {
        emit connectionError(tr("This engine has no tailnet address."));
        return;
    }
    openSocket(*record, tailnet);
}

void RemoteEngineBackend::openSocket(const RemoteEngineRecord& record, bool tailnet)
{
    const QUrl url(tailnet ? record.tailnetUrl : record.lanUrl);
    if (!url.isValid() || url.scheme() != (tailnet ? QLatin1String("ws") : QLatin1String("wss"))) {
        emit connectionError(tailnet
            ? tr("The tailnet address must be a ws:// address.")
            : tr("The paired address must be a wss:// address."));
        return;
    }
    const quint64 generation = ++m_generation;
    m_tailnet = tailnet;
    m_coverage = Coverage::All;
    m_publishedSupport = {};
    m_staging = false;
    m_retired.clear();
    m_serial.clear();
    m_family.clear();
    m_model.clear();
    m_pin = record.engineId;
    m_token = record.token;
    m_sessionId.clear();
    m_lastSequence = -1;
    m_snapshotReady = false;
    m_subscribePending = false;
    m_pending.clear();
    m_cache.clear();
    m_sentMethods.clear();
    m_helloSent = false;
    m_agcMode.clear();
    m_capabilityJson = {};
    m_scheduler.clear();
    m_scheduler.setLimits({});
    m_socket = std::make_unique<QWebSocket>(QStringLiteral("aethersdr"), QWebSocketProtocol::VersionLatest);
    QWebSocket* socket = m_socket.get();
    if (tailnet) { socket->setProxy(QNetworkProxy::NoProxy); }
    socket->setMaxAllowedIncomingFrameSize(control::ProtocolLimits::kMaxMessageBytes);
    socket->setMaxAllowedIncomingMessageSize(control::ProtocolLimits::kMaxMessageBytes);
    connect(socket, &QWebSocket::connected, this, [this, generation] {
        if (generation == m_generation) { onSocketConnected(); }
    });
    connect(socket, &QWebSocket::textMessageReceived, this, [this, generation](const QString& text) {
        if (generation == m_generation) { onText(text); }
    });
    connect(socket, &QWebSocket::disconnected, this, [this, generation] {
        if (generation == m_generation) { finish(); }
    });
    connect(socket, &QWebSocket::errorOccurred, this, [this, generation, socket](QAbstractSocket::SocketError) {
        if (generation == m_generation && m_phase != Phase::Live) { fail(socket->errorString()); }
    });
    connect(socket, &QWebSocket::sslErrors, this, [this, generation, socket](const QList<QSslError>& errors) {
        if (generation != m_generation) { return; }
        const QString seen = fingerprintOf(socket->sslConfiguration().peerCertificate().toDer());
        if (seen != m_pin) {
            fail(tr("The engine's certificate changed (paired %1…, now %2…). Nothing was sent. "
                    "Pair again on the radio's LAN.").arg(m_pin.left(12), seen.left(12)));
            return;
        }
        for (const QSslError& error : errors) {
            if (!pinnableError(error.error())) {
                fail(tr("The engine's certificate is unusable: %1").arg(error.errorString()));
                return;
            }
        }
        socket->ignoreSslErrors(errors);
    });
    m_phase = Phase::Opening;
    socket->open(url);
}

void RemoteEngineBackend::onSocketConnected()
{
    if (m_tailnet) {
        if (!tailnetPathAdmitted(m_socket->localAddress(), m_socket->peerAddress(),
                                 hostInterfaceNaming(), m_options.networkInterfaces())) {
            fail(tr("The address is outside the connected Tailscale or WireGuard network. "
                    "The token was not sent."));
            return;
        }
    } else {
        // A certificate a CA happens to vouch for raises no sslErrors: pin here too.
        const QString seen = fingerprintOf(m_socket->sslConfiguration().peerCertificate().toDer());
        if (seen != m_pin) {
            fail(tr("The engine's certificate changed (paired %1…, now %2…). Nothing was sent. "
                    "Pair again on the radio's LAN.").arg(m_pin.left(12), seen.left(12)));
            return;
        }
    }
    m_phase = Phase::Hello;
    sendNow(Pending::Kind::Hello, QStringLiteral("hello"), QJsonObject{
        {QStringLiteral("versions"), QJsonArray{1}},
        {QStringLiteral("auth"), QJsonObject{{QStringLiteral("scheme"), QStringLiteral("bearer")},
                                             {QStringLiteral("token"), m_token}}}});
}

void RemoteEngineBackend::sendNow(Pending::Kind kind, const QString& method, const QJsonObject& params,
                                  const QString& resourceKey, bool retried)
{
    if (!m_socket) { return; }
    const QString id = QString::number(++m_nextId);
    QJsonObject request{{QStringLiteral("v"), 1}, {QStringLiteral("id"), id},
                        {QStringLiteral("method"), method}, {QStringLiteral("params"), params}};
    if (kind != Pending::Kind::Hello) {
        request.insert(QStringLiteral("sessionId"), m_sessionId);
        if (m_sentMethods.size() == kRecentMethodLimit) { m_sentMethods.removeFirst(); }
        m_sentMethods.append(method);
    } else {
        m_helloSent = true;
    }
    m_pending.insert(id, Pending{kind, resourceKey, method, params, retried});
    m_socket->sendTextMessage(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact)));
}

void RemoteEngineBackend::schedulePump()
{
    if (m_phase != Phase::Live || !m_socket) { return; }
    const std::optional<qint64> wait = m_scheduler.msUntilReady();
    if (!wait) { return; }
    if (*wait == 0) {
        pump();
        return;
    }
    if (!m_pumpTimer.isActive()) { m_pumpTimer.start(int(std::min<qint64>(*wait, 1000))); }
}

void RemoteEngineBackend::pump()
{
    if (m_phase != Phase::Live) { return; }
    while (std::optional<RemoteEngineScheduler::Frame> frame = m_scheduler.takeNext()) {
        Pending::Kind kind = Pending::Kind::Intent;
        QString key = frame->resourceKey;
        if (frame->method == QLatin1String("resource.subscribe")) {
            kind = Pending::Kind::Subscribe;
        } else if (frame->method == QLatin1String("resource.get")) {
            kind = Pending::Kind::Get;
            key = resourceKey(frame->params.value(QStringLiteral("resource")).toObject());
        } else {
            // The revision is read now, not at submit: a reply to our previous
            // request may have advanced it in the meantime.
            const auto cachedResource = m_cache.constFind(key);
            if (cachedResource == m_cache.constEnd()) {
                m_scheduler.completed(key);
                continue;
            }
            frame->params.insert(QStringLiteral("expectedRevision"), qint64(cachedResource->revision));
        }
        sendNow(kind, frame->method, frame->params, key, frame->retried);
    }
    schedulePump();
}

void RemoteEngineBackend::subscribe()
{
    if (m_phase != Phase::Live || m_subscribePending) { return; }
    m_subscribePending = true;
    QJsonArray selectors{QJsonObject{{"type", "radioSession"}},
                         QJsonObject{{"type", "slice"}, {"radioSession", kRadioSession}},
                         QJsonObject{{"type", "panadapter"}, {"radioSession", kRadioSession}}};
    if (m_coverage != Coverage::Core) {
        selectors.append(QJsonObject{{"type", "meter"}, {"radioSession", kRadioSession}});
    }
    if (m_coverage == Coverage::All) {
        selectors.append(QJsonObject{{"type", "frontEndOverload"}, {"radioSession", kRadioSession}});
    }
    m_scheduler.enqueuePlain(QStringLiteral("resource.subscribe"), {{"resources", selectors}});
    schedulePump();
}

void RemoteEngineBackend::onText(const QString& text)
{
    const QJsonObject message = QJsonDocument::fromJson(text.toUtf8()).object();
    if (message.value("v") != 1 || (message.contains("event") && message.contains("id"))) { return; }
    if (message.contains(QStringLiteral("event"))) {
        onEvent(message);
    } else if (message.contains(QStringLiteral("id"))) {
        onResponse(message);
    }
}

void RemoteEngineBackend::onResponse(const QJsonObject& message)
{
    if (message.contains("sessionId") && message.value("sessionId") != m_sessionId) { return; }
    const auto found = m_pending.find(message.value(QStringLiteral("id")).toString());
    if (found == m_pending.end()) { return; }
    QPointer<RemoteEngineBackend> owner(this);
    const quint64 socketGeneration = m_generation;
    const Pending pending = *found;
    m_pending.erase(found);
    const QJsonObject error = message.value(QStringLiteral("error")).toObject();
    const QString code = error.value(QStringLiteral("code")).toString();
    const QJsonObject result = message.value(QStringLiteral("result")).toObject();

    switch (pending.kind) {
    case Pending::Kind::Hello:
        if (!code.isEmpty()) {
            if (code.startsWith(QLatin1String("auth."))) {
                fail(tr("The engine no longer accepts this machine's pairing (%1). "
                        "Pair again on the radio's screen.").arg(code));
            } else if (code == QLatin1String("transport.limit_exceeded")) {
                fail(tr("The engine is already serving its maximum number of remote clients."));
            } else {
                fail(tr("The engine refused the connection (%1).").arg(code));
            }
            return;
        }
        m_sessionId = result.value(QStringLiteral("sessionId")).toString();
        if (m_sessionId.isEmpty()) { fail(tr("Missing remote session identity.")); return; }
        m_scheduler.setLimits(RemoteEngineScheduler::clientLimits(
            result.value(QStringLiteral("limits")).toObject()));
        m_phase = Phase::Live;
        m_connected = true;
        {
            QPointer<RemoteEngineBackend> self(this);
            const auto generation = m_generation;
            emit connected();
            if (self && generation == m_generation) { subscribe(); }
        }
        return;
    case Pending::Kind::Subscribe: {
        m_subscribePending = false;
        if (!code.isEmpty()) {
            const QString reason = error.value("message").toString();
            const QString type = error.value("data").toObject().value("type").toString();
            const bool unsupported = code == "request.invalid_params" && reason == "unsupported resource type"
                && (type == "meter" || (type == "frontEndOverload" && m_coverage == Coverage::All));
            const bool oversized = code == "transport.limit_exceeded"
                && reason == "subscription baseline is too large; narrow selectors";
            if (m_coverage != Coverage::Core && (unsupported || oversized)) {
                m_coverage = m_coverage == Coverage::All ? Coverage::Meters : Coverage::Core;
                subscribe();
                return;
            }
            fail(tr("The engine refused the subscription (%1).").arg(code));
            return;
        }
        const qint64 sequence = result.value("sequence").toInteger(-1);
        QPointer<RemoteEngineBackend> self(this);
        const auto generation = m_generation;
        if (sequence < 0 || !result.value("resources").isArray()
            || !applyBaseline(result.value("resources").toArray())) {
            if (self && generation == m_generation) { fail(tr("Invalid remote engine snapshot.")); }
            return;
        }
        m_lastSequence = sequence;
        m_snapshotReady = true;
        refreshCapabilities();
        if (self && generation == m_generation) { schedulePump(); }
        return;
    }
    case Pending::Kind::Get: {
        const qint64 revision = result.value(QStringLiteral("revision")).toInteger(-1);
        if (code.isEmpty() && revision > 0 && m_retryIntents.contains(pending.resourceKey)
            && resourceKey(result.value("resource").toObject()) == pending.resourceKey) {
            applyResource(result.value(QStringLiteral("resource")).toObject(),
                          quint64(revision),
                          result.value(QStringLiteral("value")).toObject());
            if (!owner || socketGeneration != m_generation) { return; }
        }
        // The conflicted intent this re-read serves is retried once, unless a
        // newer intent for the same method is already queued (latest wins).
        const std::pair<QString, QJsonObject> retry = m_retryIntents.take(pending.resourceKey);
        m_scheduler.completed(pending.resourceKey);
        if (code.isEmpty() && revision >= 0 && !retry.first.isEmpty()
            && !m_scheduler.hasQueuedIntent(pending.resourceKey, retry.first)) {
            m_scheduler.submitIntent(pending.resourceKey, retry.first, retry.second, true);
        }
        break;
    }
    case Pending::Kind::Intent:
        if (code == QLatin1String("request.conflict") && !pending.retried) {
            // Hold the resource while it is re-read; the Get's reply retries.
            QJsonObject params = pending.params;
            params.remove(QStringLiteral("expectedRevision"));
            const auto cachedResource = m_cache.constFind(pending.resourceKey);
            if (cachedResource == m_cache.constEnd()) {
                m_scheduler.completed(pending.resourceKey);
                break;
            }
            const QJsonObject getParams{{QStringLiteral("resource"), cachedResource->address}};
            m_scheduler.enqueuePlain(QStringLiteral("resource.get"), getParams);
            // Remember which intent the re-read serves.
            m_retryIntents.insert(pending.resourceKey, {pending.method, params});
            break;
        }
        if (!code.isEmpty()) {
            qCInfo(lcRemoteEngine) << "remote engine refused" << pending.method << code
                                   << error.value(QStringLiteral("message")).toString();
        }
        m_scheduler.completed(pending.resourceKey);
        break;
    }
    // A settled resource shows the engine's value again, including any clamp.
    if (!pending.resourceKey.isEmpty()) {
        const QStringList parts = pending.resourceKey.split(QLatin1Char('/'));
        if (parts.size() == 3) {
            if (const Cached* resource = cached(parts.at(0), parts.at(2))) {
                const Cached copy = *resource;
                if (parts.at(0) == QLatin1String("slice")) { publishSlice(copy); }
                else if (parts.at(0) == QLatin1String("panadapter")) { publishPan(copy); }
                else if (parts.at(0) == QLatin1String("radioSession")) { publishSession(copy); }
            }
        }
    }
    if (owner && socketGeneration == m_generation) { schedulePump(); }
}

void RemoteEngineBackend::onEvent(const QJsonObject& message)
{
    const qint64 sequence = message.value("sequence").toInteger(-1);
    if (m_phase != Phase::Live || !m_snapshotReady || message.value("v") != 1
        || message.value("sessionId") != m_sessionId || sequence <= m_lastSequence) { return; }
    const QString event = message.value("event").toString();
    if (event == "resource.resyncRequired") {
        if (!message.value("subscriptionsInvalidated").toBool()) { return; }
        m_snapshotReady = false;
        m_lastSequence = sequence;
        // A fresh baseline can reuse a slice ID for a different receiver.
        // Do not replay queued writes or retries against that new target.
        m_pending.clear();
        m_retryIntents.clear();
        m_scheduler.clear();
        QPointer<RemoteEngineBackend> self(this);
        const auto generation = m_generation;
        resetTelemetry(true);
        if (self && m_generation == generation) { subscribe(); }
        return;
    }
    const QJsonObject address = message.value("resource").toObject();
    const qint64 revision = message.value("revision").toInteger(-1);
    if ((event != "resource.changed" && event != "resource.removed")
        || revision <= 0 || !validAddress(address) || quint64(revision) <= lastRevision(address)) {
        return;
    }
    if (event == "resource.changed" && address.value("type") != "meter"
        && address.value("type") != "frontEndOverload"
        && message.value("value").toObject().value("id") != address.value("id")) { return; }
    // Sequence gaps are normal when complete observations coalesce.
    m_lastSequence = sequence;
    if (event == "resource.removed") {
        retire(address, quint64(revision), Retirement::Removed);
    } else {
        applyResource(address, quint64(revision), message.value("value").toObject());
    }
}

bool RemoteEngineBackend::applyBaseline(const QJsonArray& resources)
{
    QList<QJsonObject> ordered;
    QSet<QString> present;
    for (const QJsonValue& item : resources) {
        const auto entry = item.toObject();
        const auto address = entry.value("resource").toObject();
        const auto key = resourceKey(address);
        const auto revision = entry.value("revision").toInteger(-1);
        // A locally hidden resource may remain in the snapshot unchanged.
        // Only a removal from the engine rules out that exact revision.
        const Retired retired = m_retired.value(key);
        if (!validAddress(address) || present.contains(key) || revision <= 0
            || !entry.value("value").isObject() || quint64(revision) < lastRevision(address)
            || (retired.reason == Retirement::Removed && quint64(revision) == retired.revision)) {
            return false;
        }
        const auto type = address.value("type").toString();
        if (type != "meter" && type != "frontEndOverload"
            && entry.value("value").toObject().value("id") != address.value("id")) { return false; }
        ordered.append(entry);
        present.insert(key);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const QJsonObject& a, const QJsonObject& b) {
        return priority(a.value("resource").toObject().value("type").toString())
            < priority(b.value("resource").toObject().value("type").toString());
    });
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    m_staging = true;
    m_observations.removeIf([&present](const auto& item) {
        return !present.contains(resourceKey("meter", kRadioSession, QString::number(item.key())));
    });
    const auto entries = m_cache.values();
    for (const Cached& entry : entries) {
        if (!present.contains(resourceKey(entry.address))) {
            retire(entry.address, entry.revision);
            if (!self || generation != m_generation) { return false; }
        }
    }
    for (const QJsonObject& entry : ordered) {
        const auto address = entry.value("resource").toObject();
        applyResource(address, quint64(entry.value("revision").toInteger()), entry.value("value").toObject());
        if (!self || generation != m_generation) { return false; }
    }
    m_staging = false;
    reconcileMeters();
    return self && generation == m_generation;
}

void RemoteEngineBackend::applyResource(const QJsonObject& address, quint64 revision,
                                        const QJsonObject& value)
{
    const QString key = resourceKey(address);
    if (!validAddress(address) || (!m_staging && revision <= lastRevision(address))) { return; }
    const QString type = address.value("type").toString();
    if (type == "meter") {
        updateMeter(address.value("id").toString().toInt(), revision, value);
        return;
    }
    if (type == "frontEndOverload") {
        if (m_epoch) {
            m_overloadRevision = revision;
            setOverload(overloadFrom(value));
        }
        return;
    }
    if (value.value("id") != address.value("id")) { return; }
    if (type == "radioSession" && !updateRadioLifetime(value)) { return; }
    const Cached entry{address, revision, value};
    m_cache.insert(key, entry);
    if (type == "slice") {
        QPointer<RemoteEngineBackend> self(this);
        const auto epoch = m_epoch;
        publishSlice(entry);
        if (self && epoch && epoch->current()) { reconcileMeters(); }
    } else if (type == "panadapter") { publishPan(entry); }
    else if (type == "radioSession") { publishSession(entry); }
}

void RemoteEngineBackend::removeResource(const QJsonObject& address)
{
    const QString key = resourceKey(address);
    const QString type = address.value("type").toString();
    const QString id = address.value("id").toString();
    if (type == "meter") {
        if (m_observations.remove(id.toInt())) { reconcileMeters(); }
        return;
    }
    if (type == "frontEndOverload") {
        setOverload(std::nullopt);
        return;
    }
    if (!m_cache.remove(key)) { return; }
    m_scheduler.completed(key);
    m_retryIntents.remove(key);
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    if (type == "slice") {
        const int slice = id.toInt();
        for (auto& observation : m_observations) {
            const auto& def = observation.meter.definition;
            if (def.name == "LEVEL" && def.sourceIndex == slice) {
                observation.pending = false;
                observation.sampledAt = m_options.clockMs() - kFreshMs;
            }
        }
        reconcileMeters();
        if (self && generation == m_generation) { emit sliceRemoved(slice); }
    } else if (type == "panadapter") {
        emit panRemoved(id);
    } else if (type == "radioSession" && updateRadioLifetime({}) && m_snapshotReady) {
        refreshCapabilities();
    }
}

bool RemoteEngineBackend::validAddress(const QJsonObject& address) const
{
    const QString type = address.value("type").toString();
    const QString id = address.value("id").toString();
    if (type == "radioSession") {
        return address.size() == 2 && id == kRadioSession;
    }
    if (address.value("radioSession") != kRadioSession) { return false; }
    if (type == "frontEndOverload") {
        return m_coverage == Coverage::All && address.size() == 2;
    }
    if (address.size() != 3) { return false; }
    if (type == "meter") { return m_coverage != Coverage::Core && canonicalMeterId(id).has_value(); }
    if (type == "slice") { return canonicalSliceId(id).has_value(); }
    return type == "panadapter" && !id.isEmpty() && !id.contains('/');
}

quint64 RemoteEngineBackend::lastRevision(const QJsonObject& address) const
{
    const QString key = resourceKey(address);
    const QString type = address.value("type").toString();
    quint64 revision = m_retired.value(key).revision;
    if (type == "meter") {
        const auto it = m_observations.constFind(address.value("id").toString().toInt());
        if (it != m_observations.cend()) { revision = std::max(revision, it->revision); }
    } else if (type == "frontEndOverload") {
        revision = std::max(revision, m_overloadRevision);
    } else if (const auto it = m_cache.constFind(key); it != m_cache.cend()) {
        revision = std::max(revision, it->revision);
    }
    return revision;
}

void RemoteEngineBackend::retire(const QJsonObject& address, quint64 revision, Retirement reason)
{
    const QString key = resourceKey(address);
    m_retired.insert(key, {revision, reason});
    if (m_retired.size() > 128) {
        m_retired.erase(std::min_element(m_retired.begin(), m_retired.end(),
            [](const Retired& a, const Retired& b) { return a.revision < b.revision; }));
    }
    removeResource(address);
}

bool RemoteEngineBackend::updateRadioLifetime(const QJsonObject& session)
{
    const QJsonObject identity = session.value("identity").toObject();
    const QString serial = identity.value("serial").toString();
    const QString model = identity.value("model").toString();
    const QString family = session.value("family").toString();
    const auto changed = [](const QString& before, const QString& after) {
        return !before.isEmpty() && !after.isEmpty() && before != after;
    };
    const bool online = session.value("connected").toBool();
    // A model label can be refined after identification on the same connection.
    // Revoke telemetry on any identity change, but retain that receiver's topology.
    const bool replaced = !online || changed(m_serial, serial) || changed(m_family, family);
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    if (replaced || changed(m_model, model)) {
        resetTelemetry(false);
        if (!self || generation != m_generation) { return false; }
    }
    if (replaced) {
        m_serial.clear();
        m_model.clear();
        m_family.clear();
        const auto entries = m_cache.values();
        for (const auto& entry : entries) {
            if (entry.address.value("type") != "radioSession") {
                retire(entry.address, entry.revision);
                if (!self || generation != m_generation) { return false; }
            }
        }
    }
    if (online) {
        if (!serial.isEmpty()) { m_serial = serial; }
        if (!family.isEmpty()) { m_family = family; }
        if (!model.isEmpty()) { m_model = model; }
        if (!m_epoch) {
            m_epoch = std::make_shared<ReceiveDataEpoch>();
        }
    }
    return true;
}

void RemoteEngineBackend::setOverload(std::optional<FrontEndOverload> state)
{
    if (m_overload == state) { return; }
    m_overload = state;
    m_support.overload = state.has_value();
    QPointer<RemoteEngineBackend> self(this);
    const auto epoch = m_epoch;
    if (m_snapshotReady) { refreshCapabilities(); }
    if (self && m_epoch == epoch && m_overload == state) {
        emit frontEndOverloadChanged(state.value_or(FrontEndOverload{}));
    }
}

void RemoteEngineBackend::resetTelemetry(bool preserveSamples)
{
    m_expiry.stop();
    if (m_epoch) { m_epoch->active = false; }
    m_epoch.reset();
    if (!preserveSamples) { m_observations.clear(); }
    m_overloadRevision = 0;
    const bool hadOverload = m_overload.has_value();
    m_overload.reset();
    m_support = {};
    const QList<int> ids = m_instruments.keys();
    m_instruments.clear();
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    for (const int id : ids) {
        emit meterRemoved(id);
        if (!self || generation != m_generation || m_epoch) { return; }
    }
    if (hadOverload) { emit frontEndOverloadChanged({}); }
}

namespace {
bool sameInstrument(const MeterDef& a, const MeterDef& b)
{
    return a.source == b.source && a.sourceIndex == b.sourceIndex && a.name == b.name
        && a.unit == b.unit && a.low == b.low && a.high == b.high && a.description == b.description;
}
} // namespace

void RemoteEngineBackend::updateMeter(int id, quint64 revision, const QJsonObject& value)
{
    if (!m_epoch || (!m_observations.contains(id) && m_observations.size() >= 64)) { return; }
    const auto meter = remoteMeterFrom(id, value);
    if (!meter) {
        if (m_observations.contains(id)) {
            retire({{"type", "meter"}, {"radioSession", kRadioSession}, {"id", QString::number(id)}}, revision);
        }
        return;
    }
    const qint64 now = m_options.clockMs();
    const qint64 sampledAt = now - meter->ageMs;
    ReceiveReceipt receipt = ReceiveReceipt::now();
    receipt.monotonicNs -= meter->ageMs * 1'000'000LL;
    receipt.utcMs -= meter->ageMs;
    Observation next{*meter, revision, sampledAt, receipt, meter->value.has_value()};
    auto prior = m_observations.find(id);
    const bool same = prior != m_observations.end()
        && sameInstrument(prior->meter.definition, meter->definition);
    if (same && meter->ageMs == 2001 && meter->definition.name != "LEVEL"
        && meter->observation == prior->meter.observation && m_instruments.contains(id)) {
        // A capped age-only update carries null. Never replay the old number
        // into a new baseline or a different instrument.
        prior->revision = revision;
        prior->sampledAt = std::min(prior->sampledAt, sampledAt);
        reconcileMeters();
        return;
    }
    if (same && prior->meter.value && meter->value) {
        const bool numbered = prior->meter.observation > 0;
        constexpr qint64 kHalfRange = qint64{1} << 52;
        const qint64 distance = meter->observation - prior->meter.observation;
        const bool advanced = meter->observation > 0
            && ((distance > 0 && distance < kHalfRange) || distance < -kHalfRange);
        const bool newSample = numbered ? advanced : meter->observation > 0 || prior->meter.value != meter->value;
        if (!newSample || sampledAt < prior->sampledAt || revision == prior->revision) {
            next = *prior;
            next.revision = revision;
            if (!newSample && prior->meter.observation == meter->observation
                && sampledAt < next.sampledAt) {
                next.sampledAt = sampledAt;
                next.receipt = receipt;
            }
            if (m_staging) { next.pending = true; }
        }
    }
    m_observations.insert(id, next);
    if (!m_staging) { reconcileMeters(); }
}

void RemoteEngineBackend::expireMeters()
{
    reconcileMeters();
}

void RemoteEngineBackend::reconcileMeters()
{
    if (!m_epoch || m_staging) { return; }
    const auto epoch = m_epoch;
    const qint64 now = m_options.clockMs();
    QPointer<RemoteEngineBackend> self(this);
    QHash<int, int> routes;
    QSet<int> eligible;
    qint64 nextExpiry = kVitalDisplayMs;
    for (auto it = m_observations.cbegin(); it != m_observations.cend(); ++it) {
        const MeterDef& def = it->meter.definition;
        const int route = def.name == "LEVEL" ? def.sourceIndex : def.name == "PATEMP" ? -2 : -1;
        if (route >= 0 && !cached("slice", QString::number(route))) { continue; }
        if (routes.contains(route)) {
            eligible.remove(routes.value(route));
            continue;
        }
        routes.insert(route, it.key());
        const qint64 lifetime = route >= 0 ? kFreshMs : kVitalDisplayMs;
        const qint64 remaining = lifetime - (now - it->sampledAt);
        if (it->meter.value && remaining > 0) {
            eligible.insert(it.key());
            nextExpiry = std::min(nextExpiry, remaining);
        }
    }
    // Wake once at the earliest deadline. A delayed timer says nothing about
    // the age of newly received samples after the event loop resumes.
    if (eligible.isEmpty()) {
        m_expiry.stop();
    } else if (!m_expiry.isActive() || m_expiry.remainingTime() > nextExpiry) {
        m_expiry.start(static_cast<int>(nextExpiry));
    }
    m_support.supply = routes.contains(-1);
    m_support.temperature = routes.contains(-2);
    const auto ids = m_instruments.keys();
    QList<int> withdrawn;
    for (int id : ids) {
        if (!eligible.contains(id)
            || !sameInstrument(m_instruments.value(id).definition, m_observations.value(id).meter.definition)) {
            m_instruments.take(id).epoch->active = false;
            withdrawn.append(id);
        }
    }
    for (int id : withdrawn) {
        emit meterRemoved(id);
        if (!self || !epoch->current()) { return; }
    }
    if (m_publishedSupport != m_support) {
        refreshCapabilities();
        if (!self || !epoch->current()) { return; }
    }
    for (int id : eligible) {
        if (m_instruments.contains(id) || !m_observations.contains(id)) { continue; }
        const MeterDef def = m_observations.value(id).meter.definition;
        auto lease = std::make_shared<ReceiveDataEpoch>();
        lease->session = epoch;
        m_instruments.insert(id, Instrument{def, lease});
        m_observations[id].pending = true;
        emit meterDefined(def);
        if (!self || !epoch->current()) { return; }
    }
    for (int id : eligible) {
        const auto lease = m_instruments.value(id).epoch;
        if (!lease || !lease->current() || !m_observations.contains(id)) { continue; }
        const Observation sample = m_observations.value(id);
        const qint64 cutoff = sample.meter.definition.name == "LEVEL" ? kFreshMs : 2001;
        if (!sample.pending || !sample.meter.value || m_options.clockMs() - sample.sampledAt >= cutoff) {
            continue;
        }
        m_observations[id].pending = false;
        emit receiveMetersReady(ReceiveMeterBatch{{{quint16(id), *sample.meter.value, lease}},
                                                 sample.receipt, epoch});
        if (!self || !epoch->current()) { return; }
    }
}

bool RemoteEngineBackend::outstanding(const QString& key, const QString& method) const
{
    return m_scheduler.intentOutstanding(key, method) || m_retryIntents.value(key).first == method;
}

void RemoteEngineBackend::publishSlice(const Cached& slice)
{
    const QString id = slice.address.value(QStringLiteral("id")).toString();
    const std::optional<int> sliceId = canonicalSliceId(id);
    if (!sliceId) { return; }
    const QString key = resourceKey(slice.address);
    const RadioCapabilities caps = capabilities();
    SliceDelta delta = sliceDeltaFrom(slice.value,
        caps.receiveModeControl ? caps.receiveModeControl->modes : QStringList{});
    // Our own intent is still in flight: keep the operator's value on screen
    // rather than the engine's older one (it is shown again once settled).
    if (outstanding(key, QStringLiteral("slice.setFrequency"))) { delta.frequency.reset(); }
    if (outstanding(key, QStringLiteral("slice.setMode"))) { delta.mode.reset(); }
    if (outstanding(key, QStringLiteral("slice.setFilter"))) { delta.filterLow.reset(); delta.filterHigh.reset(); }
    if (outstanding(key, QStringLiteral("slice.setAgcThreshold"))) { delta.agcThreshold.reset(); }
    if (outstanding(key, QStringLiteral("slice.setAudioGain"))) { delta.audioGain.reset(); }
    if (outstanding(key, QStringLiteral("slice.setAudioMute"))) { delta.audioMute.reset(); }
    if (outstanding(key, QStringLiteral("slice.setNoiseBlanker"))) { delta.nb.reset(); }
    if (outstanding(key, QStringLiteral("slice.setNoiseReduction"))) { delta.nr.reset(); }
    if (outstanding(key, QStringLiteral("slice.setRit"))) { delta.ritOn.reset(); delta.ritFreq.reset(); }
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    emit sliceChanged(*sliceId, delta);
    if (!self || generation != m_generation) { return; }
    // The AGC selectors offer only the running mode (v1 has no AGC-mode method).
    if (delta.agcMode && (slice.value.value(QStringLiteral("active")).toBool() || m_agcMode.isEmpty())
        && *delta.agcMode != m_agcMode) {
        m_agcMode = *delta.agcMode;
        if (m_snapshotReady) { emit capabilitiesChanged(); }
    }
}

void RemoteEngineBackend::publishPan(const Cached& pan)
{
    const std::optional<PanState> state = panStateFrom(pan.value);
    if (!state) { return; }
    const QString panId = pan.address.value(QStringLiteral("id")).toString();
    const QString key = resourceKey(pan.address);
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    if (state->minimumBandwidthMhz && state->maximumBandwidthMhz) {
        emit panBandwidthLimitsChanged(panId, *state->minimumBandwidthMhz, *state->maximumBandwidthMhz);
        if (!self || generation != m_generation) { return; }
    }
    if (!outstanding(key, QStringLiteral("panadapter.setCenter"))
        && !outstanding(key, QStringLiteral("panadapter.setBandwidth"))) {
        emit panCenterBandwidthChanged(panId, state->centerMhz, state->bandwidthMhz);
        if (!self || generation != m_generation) { return; }
    }
    if (state->rfGain && !outstanding(key, QStringLiteral("panadapter.setRfGain"))) {
        emit panRfGainChanged(panId, *state->rfGain);
    }
}

void RemoteEngineBackend::publishSession(const Cached& session)
{
    RadioDelta delta;
    delta.model = session.value.value(QStringLiteral("identity")).toObject()
                      .value(QStringLiteral("model")).toString();
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    emit radioChanged(delta);
    if (!self || generation != m_generation) { return; }
    const QJsonObject speaker = session.value.value(QStringLiteral("receiveObservation")).toObject()
                                    .value(QStringLiteral("radioSpeaker")).toObject();
    if (speaker.value(QStringLiteral("known")).toBool() && speaker.value(QStringLiteral("enabled")).isBool()
        && !outstanding(resourceKey(session.address), QStringLiteral("radioSession.setRadioSpeaker"))) {
        emit radioSpeakerAudioReported(speaker.value(QStringLiteral("enabled")).toBool());
    }
    if (self && generation == m_generation && m_snapshotReady) { refreshCapabilities(); }
}

void RemoteEngineBackend::refreshCapabilities()
{
    const auto session = m_cache.constFind(resourceKey(QStringLiteral("radioSession"), {}, kRadioSession));
    const QJsonObject caps = session == m_cache.constEnd()
        ? QJsonObject{} : session->value.value(QStringLiteral("capabilities")).toObject();
    if (caps == m_capabilityJson && m_support == m_publishedSupport
        && m_snapshotReady && !m_capabilityJson.isEmpty()) { return; }
    m_publishedSupport = m_support;
    m_capabilityJson = caps;
    emit capabilitiesChanged();
}

const RemoteEngineBackend::Cached* RemoteEngineBackend::cached(const QString& type, const QString& id) const
{
    const auto it = m_cache.constFind(resourceKey(type, type == QLatin1String("radioSession") ? QString() : kRadioSession, id));
    return it == m_cache.constEnd() ? nullptr : &it.value();
}

bool RemoteEngineBackend::submit(const QString& type, const QString& id, const QString& method, QJsonObject params)
{
    // Rule 1: nothing goes to the engine before its state has been seen once;
    // a verb the model pushes while connecting is dropped, never replayed.
    if (m_phase != Phase::Live || !m_snapshotReady) { return false; }
    const Cached* resource = cached(type, id);
    if (!resource) { return false; }
    params.insert(QStringLiteral("radioSession"), kRadioSession);
    if (type == QLatin1String("slice")) { params.insert(QStringLiteral("slice"), id); }
    else if (type == QLatin1String("panadapter")) { params.insert(QStringLiteral("panadapter"), id); }
    m_scheduler.submitIntent(resourceKey(resource->address), method, params);
    schedulePump();
    return true;
}

void RemoteEngineBackend::setSliceFrequency(int sliceId, double hz)
{
    if (!std::isfinite(hz) || hz < 1.0) { return; }
    submit(QStringLiteral("slice"), QString::number(sliceId), QStringLiteral("slice.setFrequency"),
           {{QStringLiteral("hz"), qint64(std::llround(hz))}});
}

void RemoteEngineBackend::setSliceMode(int sliceId, const QString& mode)
{
    submit(QStringLiteral("slice"), QString::number(sliceId), QStringLiteral("slice.setMode"),
           {{QStringLiteral("mode"), mode.toUpper()}});
}

void RemoteEngineBackend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
    submit(QStringLiteral("slice"), QString::number(sliceId), QStringLiteral("slice.setFilter"),
           {{QStringLiteral("lowHz"), lowHz}, {QStringLiteral("highHz"), highHz}});
}

void RemoteEngineBackend::setSliceAgc(int sliceId, const QString& mode, int thresholdDb)
{
    const Cached* slice = cached(QStringLiteral("slice"), QString::number(sliceId));
    if (!slice) { return; }
    const QJsonObject agc = slice->value.value(QStringLiteral("receive")).toObject()
                                .value(QStringLiteral("agc")).toObject();
    const QString current = agc.value(QStringLiteral("mode")).toString();
    if (!mode.isEmpty() && mode.compare(current, Qt::CaseInsensitive) != 0) {
        // v1 has no AGC-mode method; the selectors never offer another mode.
        qCInfo(lcRemoteEngine) << "remote engine: AGC mode" << mode << "dropped; the engine runs" << current;
        return;
    }
    if (agc.value(QStringLiteral("threshold")).toInt(INT_MIN) == thresholdDb
        && !outstanding(resourceKey(slice->address), QStringLiteral("slice.setAgcThreshold"))) {
        return;
    }
    submit(QStringLiteral("slice"), QString::number(sliceId), QStringLiteral("slice.setAgcThreshold"),
           {{QStringLiteral("threshold"), thresholdDb}});
}

ReceiveDispatch RemoteEngineBackend::requestSliceDsp(int sliceId, const SliceDspRequest& request)
{
    if (request.field != SliceDspRequest::Field::Enabled) { return ReceiveDispatch::Unsupported; }
    QString method;
    if (request.feature == SliceDspRequest::Feature::Nb) { method = QStringLiteral("slice.setNoiseBlanker"); }
    else if (request.feature == SliceDspRequest::Feature::Nr) { method = QStringLiteral("slice.setNoiseReduction"); }
    else { return ReceiveDispatch::Unsupported; }
    return submit(QStringLiteral("slice"), QString::number(sliceId), method,
                  {{QStringLiteral("enabled"), request.enabled}})
        ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
}

ReceiveDispatch RemoteEngineBackend::requestSliceAudio(int sliceId, const SliceAudioRequest& request)
{
    if (!request.valid() || request.origin != SliceAudioRequest::Origin::Operator) {
        return ReceiveDispatch::Unsupported;
    }
    bool sent = false;
    switch (request.field) {
    case SliceAudioRequest::Field::Gain:
        sent = submit(QStringLiteral("slice"), QString::number(sliceId), QStringLiteral("slice.setAudioGain"),
                      {{QStringLiteral("gain"), request.value}});
        break;
    case SliceAudioRequest::Field::Mute:
        sent = submit(QStringLiteral("slice"), QString::number(sliceId), QStringLiteral("slice.setAudioMute"),
                      {{QStringLiteral("muted"), request.value != 0}});
        break;
    case SliceAudioRequest::Field::Pan:
        break;
    }
    return sent ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
}

ReceiveDispatch RemoteEngineBackend::requestSliceControl(int sliceId, const SliceControlRequest& request)
{
    if (request.valid() && request.field == SliceControlRequest::Field::Rit) {
        const IncrementalTuning tuning = std::get<IncrementalTuning>(request.value);
        return submit(QStringLiteral("slice"), QString::number(sliceId), QStringLiteral("slice.setRit"),
                      {{QStringLiteral("enabled"), tuning.enabled}, {QStringLiteral("offsetHz"), tuning.hz}})
            ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
    }
    return IRadioBackend::requestSliceControl(sliceId, request);
}

ReceiveDispatch RemoteEngineBackend::requestRadioSpeakerAudio(bool on)
{
    return submit(QStringLiteral("radioSession"), kRadioSession, QStringLiteral("radioSession.setRadioSpeaker"),
                  {{QStringLiteral("enabled"), on}})
        ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
}

void RemoteEngineBackend::setCwPitch(int hz)
{
    submit(QStringLiteral("radioSession"), kRadioSession, QStringLiteral("radioSession.setCwPitch"),
           {{QStringLiteral("hz"), hz}});
}

void RemoteEngineBackend::setPanCenter(const QString& panId, double hz, PanCenterIntent intent)
{
    Q_UNUSED(intent);
    if (!std::isfinite(hz) || hz < 1.0) { return; }
    submit(QStringLiteral("panadapter"), panId, QStringLiteral("panadapter.setCenter"),
           {{QStringLiteral("hz"), qint64(std::llround(hz))}});
}

void RemoteEngineBackend::setPanBandwidth(const QString& panId, double hz)
{
    if (!std::isfinite(hz) || hz < 1.0) { return; }
    submit(QStringLiteral("panadapter"), panId, QStringLiteral("panadapter.setBandwidth"),
           {{QStringLiteral("hz"), qint64(std::llround(hz))}});
}

void RemoteEngineBackend::setPanRfGain(const QString& panId, int gainDb)
{
    submit(QStringLiteral("panadapter"), panId, QStringLiteral("panadapter.setRfGain"),
           {{QStringLiteral("gainDb"), gainDb}});
}

void RemoteEngineBackend::setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation,
                                    const AetherSDR::TxCoordinator::Completion& completion)
{
    Q_UNUSED(operation);
    Q_UNUSED(completion);
    // Receive-only by construction: no transmit capability is declared and no
    // protocol TX method exists for a network session. Reaching here keyed
    // means the TX guard above the seam was bypassed.
    if (key) {
        qCWarning(lcRemoteEngine) << "setKeying(true) on the receive-only remote-engine backend; refused";
    }
}

void RemoteEngineBackend::invokeExtension(const QString& ns, const QString& verb,
                                          quint64 requestId, const QVariant& arg)
{
    Q_UNUSED(arg);
    if (requestId != 0) {
        emit extensionError(requestId, QStringLiteral("aetherd: no extension '%1.%2'").arg(ns, verb));
    }
}

void RemoteEngineBackend::fail(const QString& reason)
{
    if (m_phase == Phase::Idle) { return; }
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    emit connectionError(reason);
    if (self && generation == m_generation) { finish(); }
}

void RemoteEngineBackend::finish()
{
    if (m_phase == Phase::Idle) { return; }
    // Rule 2: closing the socket is all a disconnect does. Nothing is sent.
    ++m_generation;
    m_phase = Phase::Idle;
    m_pumpTimer.stop();
    m_scheduler.clear();
    m_pending.clear();
    m_retryIntents.clear();
    m_snapshotReady = false;
    m_subscribePending = false;
    m_token.clear();
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket.release()->deleteLater();
    }
    const bool wasConnected = m_connected;
    m_connected = false;
    m_cache.clear();
    QPointer<RemoteEngineBackend> self(this);
    const auto generation = m_generation;
    resetTelemetry(false);
    if (self && generation == m_generation && wasConnected) { emit disconnected(); }
}

void RemoteEngineBackend::disconnectRadio()
{
    finish();
}

} // namespace AetherSDR::aetherd
