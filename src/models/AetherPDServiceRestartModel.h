#pragma once
#include "core/AetherPDServiceClient.h"
#include <QObject>
#include <QTimer>
#include <functional>
#include <memory>

namespace AetherSDR {
// Restart carries no operating-session intent. Completion requires a fresh
// process identity at the original installation and radio connection.
class AetherPDServiceRestartModel final : public QObject {
    Q_OBJECT
public:
    using Loader = std::function<void(const QString&, QObject*, std::function<void(const QString&)>)>;
    explicit AetherPDServiceRestartModel(QObject* parent = nullptr);
    AetherPDServiceRestartModel(QNetworkAccessManager& network, Loader loader, QObject* parent = nullptr);
    void setContext(const QString& serial, const QHostAddress& address,
                    std::function<bool()> current, std::function<bool()> idle);
    bool refresh();
    QString confirmationTarget() const;
    bool restart(const QString& confirmedTarget);
    bool busy() const;
    bool canRestart() const;
    QString detail() const;
    QString notice() const { return busy() || m_outcome ? m_detail : QString{}; }
signals:
    void changed();
private:
    void initialize();
    bool current() const;
    void finish(const QString& detail);
    void poll();
    void status(const AetherPDServiceStatus& status);
    enum class Phase { Idle, Checking, LoadingKey, Sending, Confirming };
    AetherPDServiceClient m_client;
    Loader m_load;
    std::function<bool()> m_current, m_idle;
    QString m_serial, m_detail;
    QHostAddress m_address;
    std::optional<AetherPDServiceStatus> m_status;
    std::optional<AetherPDServiceStatus> m_previous;
    Phase m_phase{Phase::Idle};
    bool m_outcome{false};
    quint64 m_generation{0};
    std::shared_ptr<void> m_lease;
    QTimer m_poll, m_deadline;
};
}
