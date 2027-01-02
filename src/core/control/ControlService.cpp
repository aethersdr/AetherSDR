#include "ControlService.h"

#include <QJsonArray>
#include <QSet>
#include <QThread>

#include <cmath>
#include <limits>
#include <utility>

namespace AetherSDR::control {
namespace {

constexpr qsizetype kMaxSelectorsPerSubscription = 64;
constexpr const char* kDisplayMethods[] = {"display.local.open", "display.local.ready", "display.local.close"};

std::optional<ProtocolError> onlyKeys(
    const QJsonObject& object, const QSet<QString>& allowed)
{
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (!allowed.contains(it.key())) {
            return ProtocolError{QStringLiteral("request.invalid_params"),
                                 QStringLiteral("unknown parameter"),
                                 {{QStringLiteral("field"), it.key()}}, false};
        }
    }
    return std::nullopt;
}

std::optional<ProtocolError> parseSelector(
    const QJsonValue& value, bool wildcardAllowed, ResourceSelector* selector)
{
    if (!selector || !value.isObject()) {
        return ProtocolError{QStringLiteral("request.invalid_params"),
                             QStringLiteral("resource selector must be an object"), {}, false};
    }
    const QJsonObject object = value.toObject();
    if (const std::optional<ProtocolError> keyError = onlyKeys(
            object, {QStringLiteral("type"), QStringLiteral("radioSession"),
                     QStringLiteral("id")})) {
        return keyError;
    }

    const QJsonValue typeValue = object.value(QStringLiteral("type"));
    if (!typeValue.isString()) {
        return ProtocolError{QStringLiteral("request.invalid_params"),
                             QStringLiteral("resource type must be a string"), {}, false};
    }
    const QString type = typeValue.toString();
    const QSet<QString> supportedTypes{
        QStringLiteral("server"), QStringLiteral("radioSession"),
        QStringLiteral("radioCatalogue"),
        QStringLiteral("slice"), QStringLiteral("panadapter"),
        QStringLiteral("meter"), QStringLiteral("transmitState"),
        QStringLiteral("frontEndOverload")};
    if (!supportedTypes.contains(type)) {
        return ProtocolError{QStringLiteral("request.invalid_params"),
                             QStringLiteral("unsupported resource type"),
                             {{QStringLiteral("type"), type}}, false};
    }

    const QJsonValue radioSessionValue = object.value(QStringLiteral("radioSession"));
    const QJsonValue idValue = object.value(QStringLiteral("id"));
    const auto validOptionalId = [](const QJsonValue& field) {
        return field.isUndefined()
            || (field.isString() && !field.toString().isEmpty()
                && field.toString().size() <= ProtocolLimits::kMaxRequestIdChars);
    };
    if (!validOptionalId(radioSessionValue) || !validOptionalId(idValue)) {
        return ProtocolError{QStringLiteral("request.invalid_params"),
                             QStringLiteral("resource identifiers must be bounded non-empty strings"),
                             {}, false};
    }

    const QString radioSession = radioSessionValue.toString();
    const QString id = idValue.toString();
    if (type == QStringLiteral("server") || type == QStringLiteral("radioCatalogue")) {
        if (!radioSessionValue.isUndefined() || !idValue.isUndefined()) {
            return ProtocolError{QStringLiteral("request.invalid_params"),
                                 QStringLiteral("singleton selector takes only type"), {}, false};
        }
    } else if (type == QStringLiteral("radioSession")) {
        if (!radioSessionValue.isUndefined() || (!wildcardAllowed && id.isEmpty())) {
            return ProtocolError{QStringLiteral("request.invalid_params"),
                                 QStringLiteral("radioSession selector requires id only"), {}, false};
        }
    } else if (type == QStringLiteral("transmitState")) {
        if (radioSession.isEmpty() || !idValue.isUndefined()) {
            return ProtocolError{QStringLiteral("request.invalid_params"),
                                 QStringLiteral("transmitState requires radioSession only"), {}, false};
        }
    } else if (type == QStringLiteral("frontEndOverload")) {
        if (radioSession.isEmpty() || !idValue.isUndefined()) {
            return ProtocolError{QStringLiteral("request.invalid_params"),
                                 QStringLiteral("frontEndOverload requires radioSession only"), {}, false};
        }
    } else if (radioSession.isEmpty() || (!wildcardAllowed && id.isEmpty())) {
        return ProtocolError{QStringLiteral("request.invalid_params"),
                             QStringLiteral("child resource selectors require radioSession and id"),
                             {}, false};
    }

    *selector = ResourceSelector{type, radioSession, id};
    return std::nullopt;
}

ResourceAddress exactAddress(const ResourceSelector& selector)
{
    return {selector.type, selector.radioSession, selector.id};
}

DiscoveredRadio catalogueRadio(const QJsonObject& entry)
{
    DiscoveredRadio radio;
    radio.family = entry.value(QStringLiteral("family")).toString();
    radio.serial = entry.value(QStringLiteral("serial")).toString();
    radio.name = entry.value(QStringLiteral("name")).toString();
    radio.model = entry.value(QStringLiteral("model")).toString();
    radio.nickname = entry.value(QStringLiteral("nickname")).toString();
    radio.version = entry.value(QStringLiteral("version")).toString();
    radio.transport = entry.value(QStringLiteral("transport")).toString();
    radio.address = entry.value(QStringLiteral("address")).toString();
    radio.port = static_cast<quint16>(entry.value(QStringLiteral("port")).toInt());
    return radio;
}

} // namespace

ControlService::ControlService(ControlResourceStore* resources,
                               RadioConnectionTarget* connectionTarget,
                               SliceFrequencyTarget* frequencyTarget)
    : m_resources(resources), m_connectionTarget(connectionTarget),
      m_targetBound(connectionTarget != nullptr), m_frequencyTarget(frequencyTarget),
      m_frequencyTargetBound(frequencyTarget != nullptr)
{
    Q_ASSERT(m_resources);
}

bool ControlService::bindConnectionTarget(RadioConnectionTarget* target)
{
    if (m_resources->thread() != QThread::currentThread()
        || !target || target->thread() != QThread::currentThread()) {
        return false;
    }
    if (m_targetBound || m_dispatchStarted) {
        return false;
    }
    m_connectionTarget = target;
    m_targetBound = true;
    return true;
}

bool ControlService::bindFrequencyTarget(SliceFrequencyTarget* target)
{
    if (m_resources->thread() != QThread::currentThread()
        || !target || target->thread() != QThread::currentThread()
        || m_frequencyTargetBound || m_dispatchStarted) {
        return false;
    }
    m_frequencyTarget = target;
    m_frequencyTargetBound = true;
    return true;
}

bool ControlService::bindReceiveTarget(ReceiveControlTarget* target)
{
    if (m_resources->thread() != QThread::currentThread() || !target
        || target->thread() != QThread::currentThread()
        || m_receiveTargetBound || m_dispatchStarted) {
        return false;
    }
    m_receiveTarget = target;
    m_receiveTargetBound = true;
    return true;
}

bool ControlService::bindLocalDisplays(LocalDisplayFactory factory)
{
    if (m_dispatchStarted || !factory || m_localDisplays || !m_resources
        || m_resources->thread() != QThread::currentThread()) { return false; }
    m_localDisplays = std::move(factory);
    return true;
}

bool ControlService::bindCredentials(ControlCredentials* credentials)
{
    if (m_resources->thread() != QThread::currentThread() || !credentials
        || credentials->thread() != QThread::currentThread()
        || m_credentialsBound || m_dispatchStarted) {
        return false;
    }
    m_credentials = credentials;
    m_credentialsBound = true;
    return true;
}

bool ControlService::bindTransmitTarget(TransmitControlTarget* target)
{
    if (m_resources->thread() != QThread::currentThread() || !target
        || target->thread() != QThread::currentThread() || !target->grants()
        || target->grants()->thread() != QThread::currentThread()
        || m_transmit || m_dispatchStarted || !m_credentials) {
        return false;
    }
    m_transmit = std::make_unique<TransmitControlService>(target);
    return true;
}

bool ControlService::bindPairing(PairingBinding binding)
{
    if (m_resources->thread() != QThread::currentThread() || !binding.issuer || !binding.nowMs
        || binding.certificateSha256.size() != 64 || m_pairingBinding || m_dispatchStarted) {
        return false;
    }
    for (const QChar c : binding.certificateSha256) {
        if (!((c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f'))) { return false; }
    }
    m_pairingBinding = std::move(binding);
    return true;
}

ServiceReply ControlService::beginPairing(const ProtocolRequest& request,
    const ControlSession& session) const
{
    if (session.isNetwork() || !session.canControl()) {
        return failure(request.id, {QStringLiteral("auth.grant_denied"),
            QStringLiteral("pairing starts only on the local control socket"), {}, false});
    }
    if (!m_pairingBinding) {
        return failure(request.id, {QStringLiteral("capability.unavailable"),
            QStringLiteral("no secure remote listener is configured"), {}, false});
    }
    if (!request.params.isEmpty()) {
        return failure(request.id, {QStringLiteral("request.invalid_params"),
            QStringLiteral("pairing.begin takes no parameters"), {}, false});
    }
    const ControlPairing::Opened opened =
        m_pairing.begin(m_pairingBinding->certificateSha256, m_pairingBinding->nowMs());
    return {ControlProtocolCodec::successResponse(request.id, {
        {QStringLiteral("code"), opened.code},
        {QStringLiteral("expiresInMs"), double(opened.expiresInMs)},
        {QStringLiteral("certificateSha256"), opened.certificateSha256}}), false};
}

ServiceReply ControlService::completePairing(const ProtocolRequest& request,
    ControlSession* session) const
{
    // Every answer closes the connection, so one connection makes one attempt;
    // the pairing's own attempt limit bounds a client that reconnects.
    const auto refuse = [&](const char* code, const char* message) {
        return failure(request.id, {QString::fromLatin1(code), QString::fromLatin1(message), {}, false}, true);
    };
    if (!m_pairingBinding || !session->pairingAllowed()) {
        return refuse("capability.unavailable", "pairing is not available on this listener");
    }
    const QJsonValue code = request.params.value(QStringLiteral("code"));
    const QJsonValue name = request.params.value(QStringLiteral("clientName"));
    // A code that is not ten digits is malformed, not wrong: it uses up no attempt.
    if (request.params.size() != 2 || !code.isString() || !ControlPairing::digitsOf(code.toString())
        || !name.isString() || name.toString().trimmed().isEmpty()
        || !ControlCredentials::validName(name.toString())) {
        return refuse("request.invalid_params",
                      "pairing.complete takes a ten-digit code and clientName (1 to 32 bytes of UTF-8)");
    }
    switch (m_pairing.attempt(code.toString(), m_pairingBinding->nowMs())) {
    case ControlPairing::Attempt::Accepted:
        break;
    case ControlPairing::Attempt::Wrong:
        return refuse("auth.invalid", "pairing code rejected");
    case ControlPairing::Attempt::NotOpen:
    case ControlPairing::Attempt::Expired:
        return refuse("capability.unavailable", "no pairing is open on the radio");
    }
    const QString id = request.id;
    PairingIssuer* issuer = m_pairingBinding->issuer;
    const QString clientName = name.toString().trimmed();
    return deferReply(session, true, [issuer, clientName, id](Answer answer) {
        issuer->issue(clientName, [answer, id](std::optional<PairingIssuer::Issued> issued) {
            answer(issued
                ? ControlProtocolCodec::successResponse(id, {
                      {QStringLiteral("credentialId"), issued->credentialId},
                      {QStringLiteral("token"), issued->token}})
                : ControlProtocolCodec::errorResponse(id, {QStringLiteral("engine.failed"),
                      QStringLiteral("the credential could not be stored"), {}, false}));
        });
    });
}

ServiceReply ControlService::deferReply(ControlSession* session, bool closeAfterWrite,
    const std::function<void(Answer)>& start)
{
    // An operation may answer before start() returns (an early refusal). That
    // answer becomes this call's ordinary reply: the pump only waits for a
    // deferred one after handle() has returned.
    struct Pending {
        bool starting{true};
        std::optional<QJsonObject> early;
    };
    const auto pending = std::make_shared<Pending>();
    const QPointer<ControlSession> target(session);
    start([target, pending, closeAfterWrite](const QJsonObject& message) {
        if (pending->starting) {
            pending->early = message;
            return;
        }
        if (target) { (void)target->completeDeferred(message, closeAfterWrite); }
    });
    pending->starting = false;
    if (pending->early) {
        return {*pending->early, closeAfterWrite};
    }
    ServiceReply reply;
    reply.deferred = true;
    return reply;
}

bool ControlService::bindRemoteClientAdmin(RemoteClientAdmin* admin)
{
    if (m_resources->thread() != QThread::currentThread() || !admin || m_remoteClients
        || m_dispatchStarted) {
        return false;
    }
    m_remoteClients = admin;
    return true;
}

ServiceReply ControlService::handleRemoteClients(const ProtocolRequest& request,
    ControlSession* session) const
{
    const auto reject = [&request](const char* code, const char* message) {
        return failure(request.id, {QString::fromLatin1(code), QString::fromLatin1(message), {}, false});
    };
    if (session->isNetwork() || !session->canControl()) {
        return reject("auth.grant_denied", "paired clients are managed only on the local control socket");
    }
    if (!m_remoteClients) {
        return reject("capability.unavailable", "remote clients are not enabled");
    }
    if (request.method == QStringLiteral("remoteClients.list")) {
        if (!request.params.isEmpty()) {
            return reject("request.invalid_params", "remoteClients.list takes no parameters");
        }
        QJsonArray clients;
        for (const RemoteClientAdmin::Client& c : m_remoteClients->clients()) {
            clients.append(QJsonObject{{QStringLiteral("credentialId"), c.credentialId},
                                       {QStringLiteral("name"), c.name},
                                       {QStringLiteral("scope"), c.scope}});
        }
        return {ControlProtocolCodec::successResponse(request.id, {{QStringLiteral("clients"), clients}}), false};
    }
    const QJsonValue id = request.params.value(QStringLiteral("credentialId"));
    const auto credentialIdShape = [](const QString& text) {   // 32 lowercase hex digits
        if (text.size() != 32) { return false; }
        for (const QChar c : text) {
            if (!((c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f'))) { return false; }
        }
        return true;
    };
    if (request.params.size() != 1 || !id.isString() || !credentialIdShape(id.toString())) {
        return reject("request.invalid_params", "remoteClients.revoke takes credentialId (32 hex digits)");
    }
    RemoteClientAdmin* admin = m_remoteClients;
    const QString requestId = request.id;
    return deferReply(session, false, [admin, credentialId = id.toString(), requestId](Answer answer) {
        admin->revoke(credentialId, [answer, requestId](RemoteClientAdmin::RevokeResult result) {
            switch (result) {
            case RemoteClientAdmin::RevokeResult::Revoked:
                answer(ControlProtocolCodec::successResponse(requestId, {{QStringLiteral("revoked"), true}}));
                return;
            case RemoteClientAdmin::RevokeResult::NotFound:
                answer(ControlProtocolCodec::errorResponse(requestId, {QStringLiteral("resource.not_found"),
                    QStringLiteral("no paired client has that id"), {}, false}));
                return;
            case RemoteClientAdmin::RevokeResult::Failed:
                answer(ControlProtocolCodec::errorResponse(requestId, {QStringLiteral("engine.failed"),
                    QStringLiteral("the credential store did not confirm the removal; the client stays paired until it does"), {}, false}));
                return;
            }
        });
    });
}

ServiceReply ControlService::handle(
    const QByteArray& bytes, ControlSession* session) const
{
    if (!session || session->thread() != QThread::currentThread()
        || m_resources->thread() != QThread::currentThread()
        || (m_connectionTarget && m_connectionTarget->thread() != QThread::currentThread())
        || (m_frequencyTarget && m_frequencyTarget->thread() != QThread::currentThread())
        || (m_receiveTarget && m_receiveTarget->thread() != QThread::currentThread())) {
        return failure({}, {QStringLiteral("engine.failed"),
                            QStringLiteral("service owning thread required"), {}, false}, true);
    }
    m_dispatchStarted = true;
    if (session->isRevoked()) {
        return failure({},
                       {QStringLiteral("auth.invalid"),
                        QStringLiteral("session authorization is unavailable"), {}, false},
                       true);
    }
    // Charge every post-handshake frame before parsing or semantic refusal.
    // Otherwise malformed JSON, repeated hello and wrong session IDs bypass
    // the advertised budget. This transport-level error deliberately has no id.
    if (session->isNegotiated() && !session->consumeRequest()) {
        return failure({}, {QStringLiteral("transport.limit_exceeded"),
                            QStringLiteral("request rate exceeded"), {}, false}, true);
    }
    const ParseResult parsed = ControlProtocolCodec::parseRequest(bytes);
    if (!parsed.ok()) {
        return failure(parsed.requestId,
                       parsed.error.value_or(ProtocolError{
                           QStringLiteral("protocol.invalid_envelope"),
                           QStringLiteral("request could not be parsed"), {}, false}),
                       !session->isNegotiated());
    }

    const ProtocolRequest& request = *parsed.request;
    if (!session->isNegotiated() && request.isPairingComplete() && session->isNetwork()
        && !session->isAuthenticated()) {
        return completePairing(request, session);
    }
    if (!session->isNegotiated()) {
        ControlCredentials::Principal principal;
        QJsonObject helloParams = request.params;
        if (request.isHello() && m_credentials && helloParams.contains(QStringLiteral("auth"))) {
            principal = m_credentials->verify(helloParams.value(QStringLiteral("auth")));
            if (!principal.valid()) {
                return failure(request.id, {QStringLiteral("auth.invalid"),
                    QStringLiteral("credential rejected"), {}, false}, true);
            }
            helloParams.remove(QStringLiteral("auth"));
        }
        if (!session->isAuthenticated() && !principal.valid()) {
            return failure(request.id,
                           {QStringLiteral("auth.required"),
                            QStringLiteral("authenticated transport context required"), {}, false},
                           true);
        }
        if (!request.isHello()) {
            return failure(request.id,
                           {QStringLiteral("protocol.invalid_envelope"),
                            QStringLiteral("hello must be the first request"), {}, false},
                           true);
        }
        if (const std::optional<ProtocolError> validationError =
                validateHelloParams(helloParams)) {
            return failure(request.id, *validationError, true);
        }
        if (!acceptsVersionOne(helloParams)) {
            return failure(request.id,
                           {QStringLiteral("protocol.version_unsupported"),
                            QStringLiteral("no mutually supported protocol version"),
                            {{QStringLiteral("supported"), QJsonArray{1}}}, false},
                           true);
        }

        if (principal.valid() && !session->bindPrincipal(principal)) {
            return failure(request.id, {QStringLiteral("auth.invalid"),
                QStringLiteral("credential binding failed"), {}, false}, true);
        }
        if (!session->isAuthenticated()) {   // a network session without a remote scope
            return failure(request.id, {QStringLiteral("auth.invalid"),
                QStringLiteral("credential rejected"), {}, false}, true);
        }
        session->completeNegotiation();
        // Network sessions never reach transmit (aetherd-remote-clients.md).
        if (m_transmit && !session->isNetwork() && !m_transmit->attach(session)) {
            session->endAuthorization();
            return failure(request.id, {QStringLiteral("auth.grant_denied"),
                QStringLiteral("client lifetime registration failed"), {}, false}, true);
        }
        return {ControlProtocolCodec::successResponse(
                    request.id, capabilities(*session)), false};
    }

    if (request.isHello()) {
        return failure(request.id,
                       {QStringLiteral("protocol.invalid_envelope"),
                        QStringLiteral("hello may only be sent once"), {}, false});
    }
    if (request.sessionId != session->sessionId()) {
        return failure(request.id,
                       {QStringLiteral("session.invalid"),
                        QStringLiteral("session does not belong to this connection"), {}, false});
    }
    if (request.method == QStringLiteral("capabilities.get")) {
        if (!request.params.isEmpty()) {
            return failure(request.id,
                           {QStringLiteral("request.invalid_params"),
                            QStringLiteral("capabilities.get takes no parameters"), {}, false});
        }
        return {ControlProtocolCodec::successResponse(
                    request.id, capabilities(*session)), false};
    }
    if (m_transmit && (request.method.startsWith(QLatin1String("tx."))
        || request.method.startsWith(QLatin1String("txAdmin.")))) {
        if (session->isNetwork()) {
            return failure(request.id, {QStringLiteral("auth.grant_denied"),
                QStringLiteral("transmit is not available to network sessions"), {}, false});
        }
        return {m_transmit->handle(request, session), false};
    }
    for (const char* method : kDisplayMethods) {
        if (request.method != QLatin1String(method)) { continue; }
        if (session->isNetwork() || !session->canObserve()) {
            return failure(request.id, {"auth.grant_denied", "local observation required", {}, false});
        }
        if (!m_localDisplays || session->m_resyncRequired) {
            return failure(request.id, {"capability.unavailable", "local display unavailable", {}, false});
        }
        if (!session->m_displays) { session->m_displays = m_localDisplays(*session); }
        if (!session->m_displays) {
            return failure(request.id, {"capability.unavailable", "display source unavailable", {}, false});
        }
        QJsonObject result;
        if (const auto error = session->m_displays->handle(request, result)) {
            return failure(request.id, *error);
        }
        return {ControlProtocolCodec::successResponse(request.id, result), false};
    }
    if (request.method == QStringLiteral("pairing.begin")) {
        return beginPairing(request, *session);
    }
    if (request.method == QStringLiteral("remoteClients.list")
        || request.method == QStringLiteral("remoteClients.revoke")) {
        return handleRemoteClients(request, session);
    }
    if (request.method == QStringLiteral("radio.connect")
        || request.method == QStringLiteral("radio.disconnect")) {
        return handleConnection(request, *session);
    }
    if (request.method == QStringLiteral("slice.setFrequency")) {
        return handleFrequency(request, *session);
    }
    for (const auto& [operation, method] : kReceiveMethods) {
        if (request.method == QLatin1String(method)) {
            return handleReceive(request, *session, operation);
        }
    }
    if (request.method == QStringLiteral("resource.get")) {
        if (const std::optional<ProtocolError> error = session->observationError()) {
            return failure(request.id, *error);
        }
        if (const std::optional<ProtocolError> keyError = onlyKeys(
                request.params, {QStringLiteral("resource")})) {
            return failure(request.id, *keyError);
        }
        ResourceSelector selector;
        if (const std::optional<ProtocolError> selectorError = parseSelector(
                request.params.value(QStringLiteral("resource")), false, &selector)) {
            return failure(request.id, *selectorError);
        }
        const std::optional<ResourceSnapshot> snapshot =
            m_resources->get(exactAddress(selector));
        if (!snapshot) {
            return failure(request.id,
                           {QStringLiteral("resource.not_found"),
                            QStringLiteral("resource does not exist"), {}, false});
        }
        return {ControlProtocolCodec::successResponse(request.id, snapshot->toJson()), false};
    }
    if (request.method == QStringLiteral("resource.subscribe")) {
        if (const std::optional<ProtocolError> error = session->observationError()) {
            return failure(request.id, *error);
        }
        if (const std::optional<ProtocolError> keyError = onlyKeys(
                request.params, {QStringLiteral("resources")})) {
            return failure(request.id, *keyError);
        }
        const QJsonValue resourcesValue = request.params.value(QStringLiteral("resources"));
        if (!resourcesValue.isArray() || resourcesValue.toArray().isEmpty()
            || resourcesValue.toArray().size() > kMaxSelectorsPerSubscription) {
            return failure(request.id,
                           {QStringLiteral("request.invalid_params"),
                            QStringLiteral("resources must contain between 1 and 64 selectors"),
                            {}, false});
        }
        QList<ResourceSelector> selectors;
        const QJsonArray resourceArray = resourcesValue.toArray();
        selectors.reserve(resourceArray.size());
        for (const QJsonValue& value : resourceArray) {
            ResourceSelector selector;
            if (const std::optional<ProtocolError> selectorError =
                    parseSelector(value, true, &selector)) {
                return failure(request.id, *selectorError);
            }
            selectors.append(selector);
        }
        QJsonObject result;
        if (const std::optional<ProtocolError> subscribeError =
                session->subscribe(selectors, &result)) {
            return failure(request.id, *subscribeError);
        }
        return {ControlProtocolCodec::successResponse(request.id, result), false};
    }
    if (request.method == QStringLiteral("resource.unsubscribe")) {
        if (const std::optional<ProtocolError> error = session->observationError()) {
            return failure(request.id, *error);
        }
        if (const std::optional<ProtocolError> keyError = onlyKeys(
                request.params, {QStringLiteral("subscription")})) {
            return failure(request.id, *keyError);
        }
        const QJsonValue subscriptionValue =
            request.params.value(QStringLiteral("subscription"));
        if (!subscriptionValue.isString() || subscriptionValue.toString().isEmpty()
            || subscriptionValue.toString().size() > ProtocolLimits::kMaxRequestIdChars) {
            return failure(request.id,
                           {QStringLiteral("request.invalid_params"),
                            QStringLiteral("subscription must be a bounded non-empty string"),
                            {}, false});
        }
        QJsonObject result;
        if (const std::optional<ProtocolError> unsubscribeError =
                session->unsubscribe(subscriptionValue.toString(), &result)) {
            return failure(request.id, *unsubscribeError);
        }
        return {ControlProtocolCodec::successResponse(request.id, result), false};
    }

    return failure(request.id,
                   {QStringLiteral("request.unknown_method"),
                    QStringLiteral("method is not in the v1 registry"),
                    {{QStringLiteral("method"), request.method}}, false});
}

ServiceReply ControlService::handleConnection(
    const ProtocolRequest& request, const ControlSession& session) const
{
    const auto reject = [&request](const QString& code, const QString& message) {
        return failure(request.id, {code, message, {}, false});
    };
    // Do not let observers probe the target, catalogue, or lifecycle state.
    if (!session.canControl()) {
        return reject(QStringLiteral("auth.grant_denied"), QStringLiteral("control grant required"));
    }
    if (!m_connectionTarget) {
        return reject(QStringLiteral("capability.unavailable"), QStringLiteral("connection control unavailable"));
    }
    const bool connecting = request.method == QStringLiteral("radio.connect");
    const QSet<QString> keys = connecting
        ? QSet<QString>{QStringLiteral("radioSession"), QStringLiteral("radioId"),
                        QStringLiteral("catalogueRevision")}
        : QSet<QString>{QStringLiteral("radioSession")};
    if (const std::optional<ProtocolError> error = onlyKeys(request.params, keys)) {
        return failure(request.id, *error);
    }
    const QJsonValue radioSession = request.params.value(QStringLiteral("radioSession"));
    if (!radioSession.isString()) {
        return reject(QStringLiteral("request.invalid_params"), QStringLiteral("radioSession must be a string"));
    }
    // v1 deliberately exposes only the daemon's one engine session; the exact
    // match bounds the value. A resource inserted for another session cannot
    // redirect this target.
    if (radioSession.toString() != QStringLiteral("radio-1")
        || !m_resources->get({QStringLiteral("radioSession"), {}, radioSession.toString()})) {
        return reject(QStringLiteral("resource.not_found"), QStringLiteral("radio session unavailable"));
    }
    if (!connecting) {
        m_connectionTarget->disconnectRadio();
        return {ControlProtocolCodec::successResponse(request.id,
                    {{QStringLiteral("accepted"), true}}), false};
    }

    const QJsonValue id = request.params.value(QStringLiteral("radioId"));
    const QJsonValue revision = request.params.value(QStringLiteral("catalogueRevision"));
    const double revisionNumber = revision.toDouble();
    if (!id.isString() || id.toString().size() != 64
        || !revision.isDouble() || !std::isfinite(revisionNumber)
        || revisionNumber < 1 || revisionNumber > 9007199254740991.0
        || std::floor(revisionNumber) != revisionNumber) {
        return reject(QStringLiteral("request.invalid_params"), QStringLiteral("radioId and catalogueRevision are required"));
    }
    const std::optional<ResourceSnapshot> catalogue =
        m_resources->get({QStringLiteral("radioCatalogue"), {}, {}});
    if (!catalogue || !catalogue->value.value(QStringLiteral("running")).toBool()) {
        return reject(QStringLiteral("capability.unavailable"), QStringLiteral("radio catalogue unavailable"));
    }
    if (catalogue->revision != static_cast<quint64>(revisionNumber)) {
        return reject(QStringLiteral("request.conflict"), QStringLiteral("radio catalogue changed; refresh selection"));
    }
    QJsonObject selected;
    const QJsonArray entries = catalogue->value.value(QStringLiteral("entries")).toArray();
    for (const QJsonValue& value : entries) {
        const QJsonObject entry = value.toObject();
        if (entry.value(QStringLiteral("id")) == id) {
            selected = entry;
            break;
        }
    }
    if (selected.isEmpty()) {
        return reject(QStringLiteral("resource.not_found"), QStringLiteral("radio is no longer available"));
    }
    if (selected.value(QStringLiteral("inUse")).toBool()
        || m_connectionTarget->state() != RadioConnectionTarget::State::Idle) {
        return reject(QStringLiteral("request.conflict"), QStringLiteral("radio or engine session is busy"));
    }
    // These fields come exclusively from the bounded catalogue's validated
    // observations. None can be overridden by the requesting client.
    const DiscoveredRadio radio = catalogueRadio(selected);
    if (!m_connectionTarget->supports(radio)) {
        return reject(QStringLiteral("capability.unavailable"), QStringLiteral("radio connection is unsupported"));
    }
    m_connectionTarget->connectRadio(radio);
    return {ControlProtocolCodec::successResponse(request.id,
                {{QStringLiteral("accepted"), true}}), false};
}

ServiceReply ControlService::handleFrequency(
    const ProtocolRequest& request, const ControlSession& session) const
{
    const auto reject = [&request](const char* code, const char* message) {
        return failure(request.id, {QString::fromLatin1(code),
                                   QString::fromLatin1(message), {}, false});
    };
    if (!session.canControl()) {
        return reject("auth.grant_denied", "control grant required");
    }
    if (!m_frequencyTarget) {
        return reject("capability.unavailable", "slice frequency control unavailable");
    }
    if (const std::optional<ProtocolError> error = onlyKeys(
            request.params, {QStringLiteral("radioSession"), QStringLiteral("slice"),
                             QStringLiteral("expectedRevision"), QStringLiteral("hz")})) {
        return failure(request.id, *error);
    }
    const QJsonValue radioSession = request.params.value(QStringLiteral("radioSession"));
    const QJsonValue slice = request.params.value(QStringLiteral("slice"));
    const QJsonValue revision = request.params.value(QStringLiteral("expectedRevision"));
    const QJsonValue frequency = request.params.value(QStringLiteral("hz"));
    const auto positiveInteger = [](const QJsonValue& value) {
        const double number = value.toDouble();
        return value.isDouble() && std::isfinite(number)
            && number >= 1 && number <= 9'007'199'254'740'991.0
            && std::floor(number) == number;
    };
    bool idOk = false;
    const int sliceId = slice.toString().toInt(&idOk);
    if (!radioSession.isString() || !slice.isString()
        || !idOk || sliceId < 0 || QString::number(sliceId) != slice.toString()
        || !positiveInteger(revision) || !positiveInteger(frequency)) {
        return reject("request.invalid_params", "session, canonical slice id, integer revision and hz required");
    }
    if (radioSession.toString() != QStringLiteral("radio-1")
        || !m_resources->get({QStringLiteral("radioSession"), {}, radioSession.toString()})) {
        return reject("resource.not_found", "radio session unavailable");
    }
    const std::optional<ResourceSnapshot> snapshot = m_resources->get(
        {QStringLiteral("slice"), radioSession.toString(), slice.toString()});
    if (!snapshot) {
        return reject("resource.not_found", "slice unavailable");
    }
    if (snapshot->revision != static_cast<quint64>(revision.toDouble())) {
        return reject("request.conflict", "slice changed; refresh before deciding whether to retry");
    }
    if (const std::optional<ProtocolError> error = m_frequencyTarget->setFrequency(
            sliceId, static_cast<qint64>(frequency.toDouble()))) {
        return failure(request.id, *error);
    }
    return {ControlProtocolCodec::successResponse(request.id,
                {{QStringLiteral("accepted"), true}}), false};
}

ServiceReply ControlService::handleReceive(const ProtocolRequest& request,
    const ControlSession& session, ReceiveOperation operation) const
{
    const auto reject = [&request](const char* code, const char* message) {
        return failure(request.id, {QString::fromLatin1(code), QString::fromLatin1(message), {}, false});
    };
    if (!session.canControl()) {
        return reject("auth.grant_denied", "control grant required");
    }
    if (!m_receiveTarget) {
        return reject("capability.unavailable", "receive control unavailable");
    }
    const bool pan = operation == ReceiveOperation::PanCenter || operation == ReceiveOperation::PanBandwidth
        || operation == ReceiveOperation::PanRfGain;
    const bool sessionScoped = operation == ReceiveOperation::CwPitch
        || operation == ReceiveOperation::RadioSpeaker;
    const QString idKey = pan ? QStringLiteral("panadapter") : QStringLiteral("slice");
    QSet<QString> keys{QStringLiteral("radioSession"), QStringLiteral("expectedRevision")};
    if (!sessionScoped) {
        keys.insert(idKey);
    }
    switch (operation) {
    case ReceiveOperation::Mode: keys.insert(QStringLiteral("mode")); break;
    case ReceiveOperation::Filter:
        keys.insert(QStringLiteral("lowHz")); keys.insert(QStringLiteral("highHz")); break;
    case ReceiveOperation::AudioGain: keys.insert(QStringLiteral("gain")); break;
    case ReceiveOperation::AudioMute: keys.insert(QStringLiteral("muted")); break;
    case ReceiveOperation::PanCenter:
    case ReceiveOperation::PanBandwidth:
    case ReceiveOperation::CwPitch: keys.insert(QStringLiteral("hz")); break;
    case ReceiveOperation::AgcThreshold: keys.insert(QStringLiteral("threshold")); break;
    case ReceiveOperation::NoiseBlanker:
    case ReceiveOperation::NoiseReduction:
    case ReceiveOperation::RadioSpeaker: keys.insert(QStringLiteral("enabled")); break;
    case ReceiveOperation::Rit:
        keys.insert(QStringLiteral("enabled")); keys.insert(QStringLiteral("offsetHz")); break;
    case ReceiveOperation::PanRfGain: keys.insert(QStringLiteral("gainDb")); break;
    }
    if (const auto error = onlyKeys(request.params, keys)) {
        return failure(request.id, *error);
    }
    for (const QString& key : keys) {
        if (!request.params.contains(key)) {
            return reject("request.invalid_params", "missing receive-control parameter");
        }
    }
    const auto integer = [](const QJsonValue& value, double minimum, double maximum) {
        const double number = value.toDouble();
        return value.isDouble() && std::isfinite(number) && number >= minimum
            && number <= maximum && std::floor(number) == number;
    };
    const QJsonValue sessionId = request.params.value(QStringLiteral("radioSession"));
    const QJsonValue id = request.params.value(idKey);
    const QJsonValue revision = request.params.value(QStringLiteral("expectedRevision"));
    bool canonicalSlice = false;
    const int sliceId = id.toString().toInt(&canonicalSlice);
    if (!sessionId.isString() || (!sessionScoped && (!id.isString() || id.toString().isEmpty()
        || id.toString().size() > ProtocolLimits::kMaxRequestIdChars))
        || (!pan && !sessionScoped && (!canonicalSlice || sliceId < 0 || QString::number(sliceId) != id.toString()))
        || !integer(revision, 1, 9'007'199'254'740'991.0)) {
        return reject("request.invalid_params", "canonical resource identity and integer revision required");
    }
    const QJsonValue mode = request.params.value(QStringLiteral("mode"));
    const QJsonValue low = request.params.value(QStringLiteral("lowHz"));
    const QJsonValue high = request.params.value(QStringLiteral("highHz"));
    const QJsonValue gain = request.params.value(QStringLiteral("gain"));
    const QJsonValue muted = request.params.value(QStringLiteral("muted"));
    const QJsonValue hz = request.params.value(QStringLiteral("hz"));
    const QJsonValue threshold = request.params.value(QStringLiteral("threshold"));
    const QJsonValue enabled = request.params.value(QStringLiteral("enabled"));
    const QJsonValue offsetHz = request.params.value(QStringLiteral("offsetHz"));
    const QJsonValue gainDb = request.params.value(QStringLiteral("gainDb"));
    constexpr double kIntMin = std::numeric_limits<int>::min();
    constexpr double kIntMax = std::numeric_limits<int>::max();
    bool valid = true;
    switch (operation) {
    case ReceiveOperation::Mode:
        valid = mode.isString() && !mode.toString().isEmpty() && mode.toString().size() <= 32;
        for (const QChar c : mode.toString()) {
            valid = valid && ((c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
                              || (c >= QLatin1Char('0') && c <= QLatin1Char('9')));
        }
        break;
    case ReceiveOperation::Filter:
        valid = integer(low, std::numeric_limits<int>::min(), std::numeric_limits<int>::max())
            && integer(high, std::numeric_limits<int>::min(), std::numeric_limits<int>::max());
        break;
    case ReceiveOperation::AudioGain:
        valid = integer(gain, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()); break;
    case ReceiveOperation::AudioMute: valid = muted.isBool(); break;
    case ReceiveOperation::PanCenter:
    case ReceiveOperation::PanBandwidth: valid = integer(hz, 1, 9'007'199'254'740'991.0); break;
    case ReceiveOperation::CwPitch:
        valid = integer(hz, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()); break;
    case ReceiveOperation::AgcThreshold: valid = integer(threshold, kIntMin, kIntMax); break;
    case ReceiveOperation::NoiseBlanker:
    case ReceiveOperation::NoiseReduction:
    case ReceiveOperation::RadioSpeaker: valid = enabled.isBool(); break;
    case ReceiveOperation::Rit: valid = enabled.isBool() && integer(offsetHz, kIntMin, kIntMax); break;
    case ReceiveOperation::PanRfGain: valid = integer(gainDb, kIntMin, kIntMax); break;
    }
    if (!valid) {
        return reject("request.invalid_params", "invalid typed receive-control value");
    }
    if (sessionId.toString() != QStringLiteral("radio-1")
        || !m_resources->get({QStringLiteral("radioSession"), {}, sessionId.toString()})) {
        return reject("resource.not_found", "radio session unavailable");
    }
    const auto snapshot = sessionScoped
        ? m_resources->get({QStringLiteral("radioSession"), {}, sessionId.toString()})
        : m_resources->get({pan ? QStringLiteral("panadapter") : QStringLiteral("slice"),
                            sessionId.toString(), id.toString()});
    if (!snapshot) {
        return reject("resource.not_found", "receive resource unavailable");
    }
    if (snapshot->revision != static_cast<quint64>(revision.toDouble())) {
        return reject("request.conflict", "resource changed; refresh before deciding whether to retry");
    }
    std::optional<ProtocolError> error;
    switch (operation) {
    case ReceiveOperation::Mode: error = m_receiveTarget->setMode(sliceId, mode.toString()); break;
    case ReceiveOperation::Filter: error = m_receiveTarget->setFilter(sliceId, low.toInt(), high.toInt()); break;
    case ReceiveOperation::AudioGain: error = m_receiveTarget->setAudioGain(sliceId, gain.toInt()); break;
    case ReceiveOperation::AudioMute: error = m_receiveTarget->setAudioMute(sliceId, muted.toBool()); break;
    case ReceiveOperation::PanCenter: error = m_receiveTarget->setPanCenter(id.toString(), hz.toInteger()); break;
    case ReceiveOperation::PanBandwidth: error = m_receiveTarget->setPanBandwidth(id.toString(), hz.toInteger()); break;
    case ReceiveOperation::CwPitch: error = m_receiveTarget->setCwPitch(hz.toInt()); break;
    case ReceiveOperation::AgcThreshold:
        error = m_receiveTarget->setAgcThreshold(sliceId, threshold.toInt()); break;
    case ReceiveOperation::NoiseBlanker:
        error = m_receiveTarget->setNoiseBlanker(sliceId, enabled.toBool()); break;
    case ReceiveOperation::NoiseReduction:
        error = m_receiveTarget->setNoiseReduction(sliceId, enabled.toBool()); break;
    case ReceiveOperation::Rit:
        error = m_receiveTarget->setRit(sliceId, enabled.toBool(), offsetHz.toInt()); break;
    case ReceiveOperation::PanRfGain: error = m_receiveTarget->setPanRfGain(id.toString(), gainDb.toInt()); break;
    case ReceiveOperation::RadioSpeaker: error = m_receiveTarget->setRadioSpeaker(enabled.toBool()); break;
    }
    return error ? failure(request.id, *error) : ServiceReply{
        ControlProtocolCodec::successResponse(request.id, {{QStringLiteral("accepted"), true}}), false};
}

QJsonObject ControlService::capabilities(const ControlSession& session) const
{
    const bool observe = session.canObserve();
    QJsonArray grants = observe ? QJsonArray{QStringLiteral("observe")} : QJsonArray{};
    if (session.canControl()) {
        grants.append(QStringLiteral("control"));
    }
    QJsonArray available = observe ? QJsonArray{
        QStringLiteral("server.read"),
        QStringLiteral("radioSession.read"),
        QStringLiteral("slice.read"),
        QStringLiteral("panadapter.read"),
        QStringLiteral("resource.get"),
        QStringLiteral("resource.subscribe"),
        QStringLiteral("resource.unsubscribe")} : QJsonArray{};
    if (observe && !session.isNetwork() && m_localDisplays) {
        for (const char* method : kDisplayMethods) { available.append(QLatin1String(method)); }
    }
    if (observe && m_resources->get({QStringLiteral("radioCatalogue"), {}, {}})) {
        available.append(QStringLiteral("radioCatalogue.read"));
    }
    if (observe && m_resources->get({QStringLiteral("transmitState"), QStringLiteral("radio-1"), {}})) {
        available.append(QStringLiteral("transmitState.read"));
    }
    if (observe && m_resources->get({QStringLiteral("frontEndOverload"), QStringLiteral("radio-1"), {}})) {
        available.append(QStringLiteral("frontEndOverload.read"));
    }
    if (observe && !m_resources->snapshot({{QStringLiteral("meter"), QStringLiteral("radio-1"), {}}}).isEmpty()) {
        available.append(QStringLiteral("meter.read"));
    }
    if (session.canControl() && m_connectionTarget) {
        if (m_connectionTarget->state() == RadioConnectionTarget::State::Idle) {
            const std::optional<ResourceSnapshot> catalogue =
                m_resources->get({QStringLiteral("radioCatalogue"), {}, {}});
            if (catalogue && catalogue->value.value(QStringLiteral("running")).toBool()) {
                const QJsonArray entries = catalogue->value.value(QStringLiteral("entries")).toArray();
                for (const QJsonValue& entry : entries) {
                    if (!entry.toObject().value(QStringLiteral("inUse")).toBool()
                        && m_connectionTarget->supports(catalogueRadio(entry.toObject()))) {
                        available.append(QStringLiteral("radio.connect"));
                        break;
                    }
                }
            }
        } else {
            available.append(QStringLiteral("radio.disconnect"));
        }
    }
    if (session.canControl() && m_frequencyTarget && m_frequencyTarget->available()) {
        available.append(QStringLiteral("slice.setFrequency"));
    }
    if (session.canControl() && m_receiveTarget) {
        for (const auto& [operation, method] : kReceiveMethods) {
            if (m_receiveTarget->available(operation)) {
                available.append(QString::fromLatin1(method));
            }
        }
    }
    if (m_pairingBinding && session.canControl() && !session.isNetwork()) {
        available.append(QStringLiteral("pairing.begin"));
    }
    if (m_remoteClients && session.canControl() && !session.isNetwork()) {
        available.append(QStringLiteral("remoteClients.list"));
        available.append(QStringLiteral("remoteClients.revoke"));
    }
    if (m_transmit && !session.isNetwork()) {
        for (const QJsonValue& method : m_transmit->methods(session)) {
            available.append(method);
        }
    }
    return {
        {QStringLiteral("sessionId"), session.sessionId()},
        {QStringLiteral("version"), 1},
        {QStringLiteral("server"), QJsonObject{
             {QStringLiteral("name"), QStringLiteral("aetherd")},
             {QStringLiteral("version"), QStringLiteral(AETHERSDR_VERSION)}}},
        {QStringLiteral("grants"), grants},
        {QStringLiteral("capabilities"), available},
        {QStringLiteral("limits"), QJsonObject{
             {QStringLiteral("maxMessageBytes"), ProtocolLimits::kMaxMessageBytes},
             {QStringLiteral("maxSubscriptions"), ControlSession::kMaxSubscriptions},
             {QStringLiteral("requestsPerSecond"), ControlSession::kRequestsPerSecond},
             {QStringLiteral("requestBurst"), ControlSession::kRequestBurst},
             {QStringLiteral("maxSelectorsPerSubscription"),
              kMaxSelectorsPerSubscription},
             {QStringLiteral("maxQueuedOutputBytes"),
              session.maxQueuedOutputBytes()}}}
    };
}

std::optional<ProtocolError> ControlService::validateHelloParams(
    const QJsonObject& params)
{
    const QSet<QString> allowedKeys = {
        QStringLiteral("client"), QStringLiteral("versions"), QStringLiteral("auth")};
    for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
        if (!allowedKeys.contains(it.key())) {
            return ProtocolError{
                QStringLiteral("request.invalid_params"),
                QStringLiteral("unknown hello parameter"),
                {{QStringLiteral("field"), it.key()}}, false};
        }
    }

    const QJsonValue versionsValue = params.value(QStringLiteral("versions"));
    if (!versionsValue.isArray() || versionsValue.toArray().isEmpty()) {
        return ProtocolError{
            QStringLiteral("request.invalid_params"),
            QStringLiteral("versions must be a non-empty array"), {}, false};
    }
    const QJsonArray versions = versionsValue.toArray();
    for (const QJsonValue& value : versions) {
        if (!value.isDouble() || !std::isfinite(value.toDouble())
            || value.toDouble() < 1.0 || std::floor(value.toDouble()) != value.toDouble()) {
            return ProtocolError{
                QStringLiteral("request.invalid_params"),
                QStringLiteral("versions entries must be positive integers"), {}, false};
        }
    }

    const QJsonValue clientValue = params.value(QStringLiteral("client"));
    if (!clientValue.isUndefined()) {
        if (!clientValue.isObject()) {
            return ProtocolError{
                QStringLiteral("request.invalid_params"),
                QStringLiteral("client must be an object"), {}, false};
        }
        const QJsonObject client = clientValue.toObject();
        const QSet<QString> clientKeys = {
            QStringLiteral("name"), QStringLiteral("version")};
        for (auto it = client.constBegin(); it != client.constEnd(); ++it) {
            if (!clientKeys.contains(it.key())) {
                return ProtocolError{
                    QStringLiteral("request.invalid_params"),
                    QStringLiteral("unknown client parameter"),
                    {{QStringLiteral("field"), QStringLiteral("client.%1").arg(it.key())}},
                    false};
            }
        }
        const QString name = client.value(QStringLiteral("name")).toString();
        const QString version = client.value(QStringLiteral("version")).toString();
        if (!client.value(QStringLiteral("name")).isString() || name.isEmpty()
            || name.size() > 128 || !client.value(QStringLiteral("version")).isString()
            || version.isEmpty() || version.size() > 64) {
            return ProtocolError{
                QStringLiteral("request.invalid_params"),
                QStringLiteral("client requires bounded non-empty name and version strings"),
                {}, false};
        }
    }

    if (params.contains(QStringLiteral("auth"))) {
        return ProtocolError{
            QStringLiteral("auth.invalid"),
            QStringLiteral("authentication is not accepted by this local endpoint"),
            {}, false};
    }
    return std::nullopt;
}

ServiceReply ControlService::failure(
    const QString& id, ProtocolError protocolError, bool closeAfterWrite)
{
    return {ControlProtocolCodec::errorResponse(id, protocolError), closeAfterWrite};
}

bool ControlService::acceptsVersionOne(const QJsonObject& params)
{
    const QJsonValue versionsValue = params.value(QStringLiteral("versions"));
    if (!versionsValue.isArray()) {
        return false;
    }
    const QJsonArray versions = versionsValue.toArray();
    for (const QJsonValue& value : versions) {
        if (value.isDouble() && value.toDouble() == 1.0) {
            return true;
        }
    }
    return false;
}

} // namespace AetherSDR::control
