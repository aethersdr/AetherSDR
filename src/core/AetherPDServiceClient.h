#pragma once

#include "AetherPDProtocol.h"
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

class QNetworkReply;

namespace AetherSDR {
inline constexpr quint16 kAetherPDApiPort = 48995;
struct AetherPDServiceStatus {
    QString version;
    QString state;
    QString installationId;
    int controlVersion{0};
    int ownerKeyVersion{0};
    int serviceRestartVersion{0};
    QString controlInstance;
};
namespace aetherpd {
bool supportsOwnerKeyReplacement(const AetherPDServiceStatus& status);
bool supportsServiceRestart(const AetherPDServiceStatus& status);
QByteArray credentialFingerprint(const QString& token);
QString suggestedHostname(const QString& nickname);
}

// Only local AetherPD ownership/status. It exposes no enrollment or relay API.
class AetherPDServiceClient final : public QObject {
    Q_OBJECT
public:
    explicit AetherPDServiceClient(QObject* parent = nullptr);
    AetherPDServiceClient(QNetworkAccessManager& network, QObject* parent = nullptr);
    ~AetherPDServiceClient() override;
    void setRadioAddress(const QHostAddress& address);
    void retirePendingReplies();
    void fetchStatus();
    bool replaceOwnerKey(const QString& installationId, const QString& candidate, const QString& owner);
    bool restartService(const AetherPDServiceStatus& expected, const QString& owner);
    static std::shared_ptr<void> acquireProvisioningLease(const QString& radioSerial);
signals:
    void statusReceived(const AetherSDR::AetherPDServiceStatus& status);
    void ownerKeyConfirmed(const AetherSDR::aetherpd::OwnerKeyReceipt& receipt);
    void restartAccepted();
    void requestFailed(const QString& operation, const QString& message, bool unauthorized, const QByteArray& credential);
private:
    void initialize();
    bool send(const QString& operation, const QByteArray& body = {}, const QString& token = {},
              std::optional<aetherpd::OwnerKeyReceipt> expected = std::nullopt,
              std::optional<AetherPDServiceStatus> restart = std::nullopt);
    QNetworkAccessManager m_ownedNetwork;
    QPointer<QNetworkAccessManager> m_network;
    QHostAddress m_address;
    QPointer<QNetworkReply> m_reply;
    QTimer m_deadline;
    QByteArray m_body;
};
} // namespace AetherSDR
