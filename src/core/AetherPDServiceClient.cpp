#include "AetherPDServiceClient.h"
#include "AetherPDCredentialPersistence.h"
#include "AetherPDTransportPolicy.h"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <utility>

namespace AetherSDR {
namespace aetherpd {
bool supportsOwnerKeyReplacement(const AetherPDServiceStatus& status)
{
    return status.state == QLatin1String("ready") && status.controlVersion == 1
        && status.ownerKeyVersion == 1 && ownerKeyBody(status.installationId, QString(64, u'1')).has_value();
}
bool supportsServiceRestart(const AetherPDServiceStatus& status)
{
    return status.state == QLatin1String("ready") && status.controlVersion == 1
        && ownerKeyBody(status.installationId, QString(64, u'1')).has_value() && status.serviceRestartVersion == 1
        && ownerKeyBody(status.controlInstance, QString(64, u'1')).has_value();
}
QByteArray credentialFingerprint(const QString& token)
{
    return token.isEmpty() ? QByteArray{} : QCryptographicHash::hash("Bearer " + token.toUtf8(), QCryptographicHash::Sha256);
}
QString suggestedHostname(const QString& nickname)
{
    QString name = nickname.toLower();
    name.replace(QRegularExpression(QStringLiteral("[^a-z0-9-]+")), QStringLiteral("-"));
    name = name.left(50);
    while (name.startsWith(u'-')) { name.remove(0, 1); }
    while (name.endsWith(u'-')) { name.chop(1); }
    return name.isEmpty() ? QStringLiteral("aetherpd-radio") : QStringLiteral("aetherpd-") + name;
}
} // namespace aetherpd
AetherPDServiceClient::AetherPDServiceClient(QObject* parent)
    : QObject(parent), m_network(&m_ownedNetwork) { initialize(); }
AetherPDServiceClient::AetherPDServiceClient(QNetworkAccessManager& network, QObject* parent)
    : QObject(parent), m_network(&network) { initialize(); }
void AetherPDServiceClient::initialize()
{
    m_ownedNetwork.setProxy(QNetworkProxy::NoProxy);
    m_deadline.setParent(this);
    m_deadline.setSingleShot(true);
    m_deadline.setInterval(8000);
}
AetherPDServiceClient::~AetherPDServiceClient() { retirePendingReplies(); }
void AetherPDServiceClient::setRadioAddress(const QHostAddress& address)
{
    retirePendingReplies();
    m_address = address;
}
void AetherPDServiceClient::retirePendingReplies()
{
    m_deadline.stop();
    disconnect(&m_deadline, nullptr, this, nullptr);
    const QPointer<QNetworkReply> reply = std::exchange(m_reply, {});
    if (reply) { disconnect(reply, nullptr, this, nullptr); reply->abort(); reply->deleteLater(); }
    m_body.clear();
}
std::shared_ptr<void> AetherPDServiceClient::acquireProvisioningLease(const QString& serial)
{
    if (serial.isEmpty() || serial != serial.trimmed() || serial.toUtf8().size() > 512) { return {}; }
    return aetherpd::CredentialPersistence::systemAuthority()(QStringLiteral("AetherPD/Control/") + serial);
}
void AetherPDServiceClient::fetchStatus() { send(QStringLiteral("status")); }
bool AetherPDServiceClient::replaceOwnerKey(const QString& installation, const QString& candidate, const QString& owner)
{
    const auto body = aetherpd::ownerKeyBody(installation, candidate);
    if (!body || !aetherpd::validAdminToken(owner)) { return false; }
    const aetherpd::OwnerKeyReceipt expected{installation,
        QCryptographicHash::hash(candidate.toLatin1(), QCryptographicHash::Sha256)};
    return send(QStringLiteral("owner-key"), *body, owner, expected);
}
bool AetherPDServiceClient::restartService(const AetherPDServiceStatus& expected, const QString& owner)
{
    if (!aetherpd::supportsServiceRestart(expected) || !aetherpd::validAdminToken(owner)) { return false; }
    const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("installation_id"), expected.installationId},
        {QStringLiteral("control_instance"), expected.controlInstance}}).toJson(QJsonDocument::Compact);
    return send(QStringLiteral("restart"), body, owner, std::nullopt, expected);
}
bool AetherPDServiceClient::send(const QString& operation, const QByteArray& body, const QString& token,
                                std::optional<aetherpd::OwnerKeyReceipt> expected,
                                std::optional<AetherPDServiceStatus> restart)
{
    if (!m_network || m_reply || !aetherpd::lanAddress(m_address)) { return false; }
    QUrl url;
    url.setScheme(QStringLiteral("http")); url.setHost(m_address.toString()); url.setPort(kAetherPDApiPort);
    url.setPath(operation == QLatin1String("status") ? QStringLiteral("/v1/status")
        : restart ? QStringLiteral("/v1/service/restart") : QStringLiteral("/v1/owner-key"));
    QNetworkRequest request(url);
    request.setTransferTimeout(8000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!token.isEmpty()) { request.setRawHeader("Authorization", "Bearer " + token.toLatin1()); }
    m_body.clear();
    m_reply = operation == QLatin1String("status") ? m_network->get(request) : m_network->post(request, body);
    m_reply->setReadBufferSize(2049);
    const QPointer<QNetworkReply> reply(m_reply);
    const QByteArray fingerprint = aetherpd::credentialFingerprint(token);
    const auto fail = [this, reply, operation, fingerprint](bool unauthorized) {
        if (!reply || reply != m_reply) { return; }
        retirePendingReplies();
        emit requestFailed(operation, tr("AetherPD local control did not return a valid reply."), unauthorized, fingerprint);
    };
    connect(&m_deadline, &QTimer::timeout, this, [fail] { fail(false); });
    connect(reply, &QIODevice::readyRead, this, [this, reply, fail] {
        if (!reply || reply != m_reply) { return; }
        m_body += reply->read(2049 - m_body.size());
        if (m_body.size() > 2048 || reply->bytesAvailable()) { fail(false); }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, operation, expected, restart, fail] {
        if (!reply || reply != m_reply) { return; }
        m_body += reply->read(2049 - m_body.size());
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (code != (restart ? 202 : 200) || reply->error() != QNetworkReply::NoError || m_body.size() > 2048 || reply->bytesAvailable()) {
            fail(code == 401 || code == 403); return;
        }
        if (restart) {
            const QJsonDocument doc = QJsonDocument::fromJson(m_body);
            const QJsonObject object = doc.object();
            if (!doc.isObject() || object.value(QStringLiteral("state")).toString() != QLatin1String("restart_requested")
                || object.value(QStringLiteral("installation_id")).toString() != restart->installationId
                || object.value(QStringLiteral("control_instance")).toString() != restart->controlInstance) {
                fail(false); return;
            }
            retirePendingReplies(); emit restartAccepted(); return;
        }
        if (expected) {
            const auto receipt = aetherpd::parseOwnerKeyReceipt(m_body);
            if (!receipt || *receipt != *expected) { fail(false); return; }
            retirePendingReplies(); emit ownerKeyConfirmed(*receipt); return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(m_body);
        const QJsonObject object = doc.object();
        AetherPDServiceStatus status{object.value(QStringLiteral("version")).toString(),
            object.value(QStringLiteral("state")).toString(), object.value(QStringLiteral("installation_id")).toString(),
            object.value(QStringLiteral("control_version")).toInt(), object.value(QStringLiteral("owner_key_version")).toInt(), 0, {}};
        status.serviceRestartVersion = object.value(QStringLiteral("service_restart_version")).toInt();
        status.controlInstance = object.value(QStringLiteral("control_instance")).toString();
        if (status.controlInstance.size() > 64) { fail(false); return; }
        if (!doc.isObject() || object.value(QStringLiteral("service")).toString() != QLatin1String("aetherpd")
            || status.version.size() > 64 || status.controlVersion != 1
            || (status.state != QLatin1String("ready") && status.state != QLatin1String("unavailable"))
            || (status.state == QLatin1String("ready") && !aetherpd::ownerKeyBody(status.installationId, QString(64, u'1')))) {
            fail(false); return;
        }
        retirePendingReplies(); emit statusReceived(status);
    });
    m_deadline.start();
    return true;
}
} // namespace AetherSDR
