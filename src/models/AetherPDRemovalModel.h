#pragma once
#include "core/AetherPDInstallationCoordinator.h"
#include "core/RadioSettingsScope.h"
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

namespace AetherSDR {
class RadioModel;
class AetherPDInstallationModel;
class AetherPDInstallationRead;
class AetherPDServiceClient;
// Removal has no RF authority. Only approve() may deliver the fixed worker.
class AetherPDRemovalModel final : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Preparing, AwaitingApproval, Saving, Running, Removed, Failed };
    Q_ENUM(State)
    AetherPDRemovalModel(RadioModel& radio, AetherPDInstallationModel& installation);
    ~AetherPDRemovalModel() override;
    bool prepare(const RadioControlSession& session);
    bool approve(const QByteArray& displayedPlan);
    void cancelPreparation();
    bool active() const;
    bool pending() const;
    bool available() const;
    State state() const { return m_state; }
    QString detail() const { return m_detail; }
    QByteArray plan() const { return m_plan; }
signals:
    void changed();
    void confirmationReady();
private:
    bool current() const;
    void fail(const QString& message);
    void preparePackage(const QString& id, const QByteArray& nonce);
    void start();
    void finished(AetherPDInstallationCoordinator::Outcome outcome, bool cleaned);
    QPointer<RadioModel> m_radio;
    AetherPDInstallationModel& m_installation;
    RadioSettingsScope m_scope;
    RadioControlSession m_session{};
    QHostAddress m_address;
    QString m_serial, m_firmware, m_token, m_detail;
    QByteArray m_plan;
    quint64 m_generation{0};
    State m_state{State::Idle};
    std::unique_ptr<AetherPDInstallationRead> m_read;
    std::unique_ptr<AetherPDServiceClient> m_status;
    std::unique_ptr<AetherPDInstallationCoordinator> m_job;
    std::optional<AetherPDInstallationCoordinator::Prepared> m_prepared;
    std::shared_ptr<void> m_lease;
    QTimer m_deadline;
};
}
