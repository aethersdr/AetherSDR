#pragma once

#include "core/AetherPDOwnerKeyTransaction.h"

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <optional>

namespace AetherSDR {

// UI-facing state for the local service's owner credential, independent of
// authentication to a private IQ session. No credential is exposed to widgets.
class AetherPDOwnerKeyModel final : public QObject {
    Q_OBJECT
public:
    explicit AetherPDOwnerKeyModel(QObject* parent = nullptr);
    AetherPDOwnerKeyModel(QNetworkAccessManager& network, QObject* parent = nullptr);
    AetherPDOwnerKeyModel(QNetworkAccessManager& network, AetherPDOwnerKeyTransaction::Credentials credentials,
                         AetherPDOwnerKeyTransaction::Acquire acquire, AetherPDOwnerKeyTransaction::Generate generate,
                         QObject* parent = nullptr);
    ~AetherPDOwnerKeyModel() override;
    void setContext(const QString& serial, const QHostAddress& address, std::function<bool()> current,
                    std::function<bool()> idle);
    void reconcile();
    bool refresh();
    bool begin(bool resume);
    bool busy() const;
    bool canReplace() const;
    bool canResume() const;
    QString unavailableReason(bool resume) const;
    QString summary() const { return m_summary; }
    QString receipt() const { return m_receipt; }
    QString installationId() const { return m_status ? m_status->installationId : QString{}; }
signals:
    void changed();
    // Local readers must abandon the old credential after a request that may
    // have changed ownership. This signal never starts or restores a session.
    void credentialMayHaveChanged();
private:
    void initialize();
    bool current() const;
    void reset();
    void inspectKeys();
    AetherPDServiceClient m_statusClient;
    QPointer<QNetworkAccessManager> m_network;
    AetherPDOwnerKeyTransaction::Credentials m_credentials;
    AetherPDOwnerKeyTransaction::Acquire m_acquire;
    AetherPDOwnerKeyTransaction::Generate m_generate;
    QPointer<AetherPDOwnerKeyTransaction> m_transaction;
    QTimer m_checkDeadline;
    std::optional<AetherPDServiceStatus> m_status;
    QString m_serial, m_candidateId, m_summary, m_receipt;
    QHostAddress m_address;
    std::function<bool()> m_current, m_idle;
    quint64 m_generation{0};
    bool m_checking{false}, m_keysKnown{false}, m_haveOwner{false}, m_haveCandidate{false}, m_badCandidate{false};
    bool m_injectedNetwork{false};
};
} // namespace AetherSDR
