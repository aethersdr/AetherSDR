#include "AetherPDServiceRestartModel.h"
#include "core/AetherPDTokenStore.h"
#include "core/AetherPDTransportPolicy.h"
#include <QPointer>
#include <utility>

namespace AetherSDR {
AetherPDServiceRestartModel::AetherPDServiceRestartModel(QObject* parent)
    : QObject(parent), m_load([](const QString& serial, QObject* owner, auto done) {
        AetherPDTokenStore::load(serial, owner, std::move(done));
    }) { initialize(); }
AetherPDServiceRestartModel::AetherPDServiceRestartModel(QNetworkAccessManager& network, Loader loader, QObject* parent)
    : QObject(parent), m_client(network), m_load(std::move(loader)) { initialize(); }
void AetherPDServiceRestartModel::initialize()
{
    m_poll.setParent(this); m_deadline.setParent(this);
    m_poll.setSingleShot(true); m_poll.setInterval(500);
    m_poll.setObjectName(QStringLiteral("pdServiceRestartPoll"));
    m_deadline.setSingleShot(true); m_deadline.setInterval(20000);
    m_deadline.setObjectName(QStringLiteral("pdServiceRestartDeadline"));
    connect(&m_poll, &QTimer::timeout, this, &AetherPDServiceRestartModel::poll);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        finish(tr("AetherPD service restart was not confirmed. Check service status before retrying."));
    });
    connect(&m_client, &AetherPDServiceClient::statusReceived, this, &AetherPDServiceRestartModel::status);
    connect(&m_client, &AetherPDServiceClient::restartAccepted, this, [this] {
        if (m_phase != Phase::Sending) { return; }
        if (!current()) { finish(tr("The radio connection changed; restart confirmation is unavailable.")); return; }
        m_phase = Phase::Confirming;
        m_detail = tr("Restart requested; waiting for AetherPD to return…");
        m_poll.start(); emit changed();
    });
    connect(&m_client, &AetherPDServiceClient::requestFailed, this, [this](const QString&, const QString&, bool, const QByteArray&) {
        if (!current()) { finish(tr("The radio connection changed; restart confirmation is unavailable.")); }
        else if (m_phase == Phase::Confirming) { m_poll.start(); }
        else if (m_phase == Phase::Checking) { finish(tr("Could not check restart support on the installed AetherPD service.")); }
        else { finish(tr("AetherPD service restart could not be confirmed. No automatic retry was sent.")); }
    });
}
bool AetherPDServiceRestartModel::current() const { return m_current && m_current(); }
bool AetherPDServiceRestartModel::busy() const { return m_phase != Phase::Idle; }
bool AetherPDServiceRestartModel::canRestart() const
{
    return !busy() && current() && m_idle && m_idle() && m_status && aetherpd::supportsServiceRestart(*m_status);
}
QString AetherPDServiceRestartModel::detail() const
{
    if (!current()) { return tr("Connect to the original radio to restart AetherPD."); }
    if (busy()) { return m_detail; }
    if (!m_idle || !m_idle()) { return tr("Stop AetherPD and wait for transmission and setup operations to finish."); }
    return m_detail;
}
void AetherPDServiceRestartModel::setContext(const QString& serial, const QHostAddress& address,
    std::function<bool()> currentContext, std::function<bool()> idle)
{
    if (serial == m_serial && address == m_address && current()) { return; }
    ++m_generation; m_poll.stop(); m_deadline.stop(); m_client.retirePendingReplies();
    m_status.reset(); m_previous.reset(); m_lease.reset(); m_phase = Phase::Idle; m_outcome = false;
    m_serial = serial; m_address = address; m_current = std::move(currentContext); m_idle = std::move(idle);
    m_client.setRadioAddress(address);
    m_detail = tr("Check the installed AetherPD service for restart support.");
}
void AetherPDServiceRestartModel::finish(const QString& detail)
{
    ++m_generation; m_poll.stop(); m_deadline.stop(); m_client.retirePendingReplies();
    m_lease.reset(); m_phase = Phase::Idle; m_previous.reset(); m_status.reset(); m_detail = detail; m_outcome = true;
    emit changed();
}
bool AetherPDServiceRestartModel::refresh()
{
    if (busy() || !current() || !aetherpd::lanAddress(m_address)) { return false; }
    m_phase = Phase::Checking; m_status.reset(); m_outcome = false; m_detail = tr("Checking AetherPD restart support…");
    m_client.fetchStatus(); emit changed(); return true;
}
void AetherPDServiceRestartModel::status(const AetherPDServiceStatus& status)
{
    if (!current()) { finish(tr("The radio connection changed; restart confirmation is unavailable.")); return; }
    if (m_phase == Phase::Confirming) {
        if (!m_previous || status.installationId != m_previous->installationId) {
            finish(tr("A different AetherPD installation answered; restart was not confirmed.")); return;
        }
        if (aetherpd::supportsServiceRestart(status) && status.controlInstance != m_previous->controlInstance) {
            m_poll.stop(); m_deadline.stop(); m_lease.reset(); m_previous.reset();
            m_phase = Phase::Idle; m_status = status; m_outcome = true;
            m_detail = tr("AetherPD service restarted. Correction remains stopped."); emit changed();
        } else { m_poll.start(); }
        return;
    }
    if (m_phase != Phase::Checking) { return; }
    m_phase = Phase::Idle; m_status = status;
    m_detail = aetherpd::supportsServiceRestart(status)
        ? tr("Restart the AetherPD service; correction remains stopped.")
        : tr("The installed AetherPD service does not support restart. Update its service package first.");
    emit changed();
}
QString AetherPDServiceRestartModel::confirmationTarget() const
{
    return m_status ? QString::number(m_generation) + u'/' + m_status->installationId + u'/' + m_status->controlInstance : QString{};
}
bool AetherPDServiceRestartModel::restart(const QString& confirmedTarget)
{
    if (!canRestart() || confirmedTarget != confirmationTarget()) { return false; }
    m_lease = AetherPDServiceClient::acquireProvisioningLease(m_serial);
    if (!m_lease) { return false; }
    const quint64 generation = ++m_generation;
    m_previous = m_status; m_phase = Phase::LoadingKey; m_outcome = false;
    m_detail = tr("Preparing AetherPD service restart…"); m_deadline.start(); emit changed();
    if (m_generation != generation || !current()) { return false; }
    const QPointer<AetherPDServiceRestartModel> alive(this);
    m_load(m_serial, this, [alive, generation](const QString& token) {
        if (!alive || alive->m_generation != generation) { return; }
        if (!alive->current() || !alive->m_idle || !alive->m_idle() || !aetherpd::validAdminToken(token)) {
            alive->finish(tr("AetherPD restart is unavailable for this connection or control key.")); return;
        }
        alive->m_phase = Phase::Sending;
        if (!alive->m_client.restartService(*alive->m_previous, token)) {
            alive->finish(tr("AetherPD restart request was refused."));
        }
    });
    return true;
}
void AetherPDServiceRestartModel::poll()
{
    if (m_phase != Phase::Confirming) { return; }
    if (!current()) { finish(tr("The radio connection changed; restart confirmation is unavailable.")); return; }
    m_client.fetchStatus();
}
}
