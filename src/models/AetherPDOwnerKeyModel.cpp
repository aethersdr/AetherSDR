#include "AetherPDOwnerKeyModel.h"
#include "core/AetherPDTransportPolicy.h"

#include <QCoreApplication>
#include <QRandomGenerator>
#include <QThread>
#include <array>
#include <memory>
#include <utility>

namespace AetherSDR {
namespace {
QString newCandidate()
{
    std::array<quint32, 8> bytes{};
    QRandomGenerator::system()->fillRange(bytes.data(), bytes.size());
    return QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(bytes.data()), 32).toHex());
}
}
AetherPDOwnerKeyModel::AetherPDOwnerKeyModel(QObject* parent)
    : QObject(parent), m_statusClient(this), m_credentials(AetherPDOwnerKeyTransaction::systemCredentials()),
      m_acquire(AetherPDServiceClient::acquireProvisioningLease), m_generate(newCandidate)
{ initialize(); }
AetherPDOwnerKeyModel::AetherPDOwnerKeyModel(QNetworkAccessManager& network, QObject* parent)
    : AetherPDOwnerKeyModel(network, AetherPDOwnerKeyTransaction::systemCredentials(),
        AetherPDServiceClient::acquireProvisioningLease, newCandidate, parent) {}
AetherPDOwnerKeyModel::AetherPDOwnerKeyModel(QNetworkAccessManager& network,
        AetherPDOwnerKeyTransaction::Credentials credentials, AetherPDOwnerKeyTransaction::Acquire acquire,
        AetherPDOwnerKeyTransaction::Generate generate, QObject* parent)
    : QObject(parent), m_statusClient(network, this), m_network(&network), m_credentials(std::move(credentials)),
      m_acquire(std::move(acquire)), m_generate(std::move(generate))
{ m_injectedNetwork = true; initialize(); }
AetherPDOwnerKeyModel::~AetherPDOwnerKeyModel() { reset(); }
void AetherPDOwnerKeyModel::initialize()
{
    m_checkDeadline.setParent(this);
    m_checkDeadline.setObjectName(QStringLiteral("ownerKeyCheckDeadline"));
    m_checkDeadline.setInterval(30000);
    m_checkDeadline.setSingleShot(true);
    connect(&m_checkDeadline, &QTimer::timeout, this, [this] {
        ++m_generation;
        m_checking = false; m_keysKnown = false; m_status.reset();
        m_statusClient.retirePendingReplies();
        m_summary = tr("Control-key checks timed out. Refresh to check again; saved keys were kept.");
        emit changed();
    });
    m_summary = tr("Checking local control-key support…");
    connect(&m_statusClient, &AetherPDServiceClient::statusReceived, this, [this](const AetherPDServiceStatus& status) {
        if (!current() || busy() || !m_checking) { return; }
        m_status = status;
        if (!aetherpd::supportsOwnerKeyReplacement(status) || !m_credentials.available()) {
            m_checking = false;
            m_checkDeadline.stop();
            m_summary = tr("Local control-key changes are unavailable in this installed service or credential store.");
            emit changed(); return;
        }
        inspectKeys();
    });
    connect(&m_statusClient, &AetherPDServiceClient::requestFailed, this,
        [this](const QString&, const QString&, bool, const QByteArray&) {
        if (!current() || busy() || !m_checking) { return; }
        m_checkDeadline.stop();
        m_checking = false; m_status.reset(); m_keysKnown = false;
        m_summary = tr("Control-key support could not be read. Refresh to check again; no key change was requested.");
        emit changed();
    });
}
bool AetherPDOwnerKeyModel::current() const { return m_current && m_current(); }
bool AetherPDOwnerKeyModel::busy() const
{
    return !m_transaction.isNull();
}
void AetherPDOwnerKeyModel::reset()
{
    ++m_generation;
    m_checkDeadline.stop();
    const QPointer<AetherPDOwnerKeyTransaction> transaction = m_transaction;
    m_transaction.clear();
    if (transaction) { transaction->cancel(); if (transaction) { transaction->deleteLater(); } }
    m_statusClient.retirePendingReplies();
    m_status.reset(); m_current = {}; m_idle = {};
    m_receipt.clear();
    m_checking = false; m_keysKnown = false; m_haveOwner = false; m_haveCandidate = false; m_badCandidate = false;
}
void AetherPDOwnerKeyModel::setContext(const QString& serial, const QHostAddress& address,
                                      std::function<bool()> live, std::function<bool()> idle)
{
    if (current() && serial == m_serial && address == m_address) { return; }
    reset(); m_serial = serial; m_address = address; m_current = std::move(live); m_idle = std::move(idle);
    m_statusClient.setRadioAddress(address);
    m_summary = tr("Checking local control-key support…");
    emit changed();
}
void AetherPDOwnerKeyModel::reconcile()
{
    if (m_current && !current()) {
        reset(); m_summary = tr("Connection ended — reopen AetherPD for the current radio."); emit changed();
    }
}
bool AetherPDOwnerKeyModel::refresh()
{
    if (!current() || busy() || m_checking || (m_injectedNetwork && !m_network)) { return false; }
    m_checking = true; m_keysKnown = false;
    m_status.reset();
    m_checkDeadline.start();
    m_statusClient.fetchStatus(); emit changed(); return true;
}
void AetherPDOwnerKeyModel::inspectKeys()
{
    const quint64 generation = m_generation;
    m_candidateId = m_serial + u'/' + m_status->installationId;
    m_credentials.load(m_candidateId, this, [self = QPointer(this), generation](const QString& candidate) {
        if (!self || !self->current() || self->m_generation != generation || self->busy()) { return; }
        self->m_haveCandidate = !candidate.isEmpty();
        self->m_badCandidate = !candidate.isEmpty() && !aetherpd::ownerKeyBody(self->m_status->installationId, candidate);
        self->m_credentials.load(self->m_serial, self, [self, generation](const QString& owner) {
            if (!self || !self->current() || self->m_generation != generation || self->busy()) { return; }
            self->m_haveOwner = aetherpd::validAdminToken(owner);
            self->m_keysKnown = true; self->m_checking = false;
            self->m_checkDeadline.stop();
            self->m_summary = self->m_badCandidate ? tr("The saved key change could not be verified. Check the system keychain; it was kept.")
                : self->m_haveCandidate ? tr("A saved control-key change is pending. Resume it using the saved candidate.")
                : self->m_haveOwner ? tr("A local control key is available on this computer.")
                : tr("No saved owner key or pending key change was found on this computer.");
            emit self->changed();
        }, AetherPDTokenStore::Entry::Owner);
    }, AetherPDTokenStore::Entry::Candidate);
}
QString AetherPDOwnerKeyModel::unavailableReason(bool resume) const
{
    if (!current()) { return tr("A current radio connection is required."); }
    if (m_injectedNetwork && !m_network) { return tr("The network transport is no longer available."); }
    if (busy()) { return tr("Wait for the current key change to finish."); }
    if (m_checking) { return tr("Checking installed control-key support and saved keys."); }
    if (!m_status || !aetherpd::supportsOwnerKeyReplacement(*m_status)) {
        return tr("The installed service has not confirmed support for local control-key changes. Refresh or update it first.");
    }
    if (!m_credentials.available()) { return tr("Persistent system-keychain support is required."); }
    if (!m_keysKnown || m_badCandidate) { return tr("Saved keys could not be checked. Refresh or check the system keychain."); }
    if (!m_idle || !m_idle()) { return tr("Stop transmission and AetherPD, and finish pending measurement or installation work first."); }
    if (resume && !m_haveCandidate) { return tr("There is no saved control-key change to resume."); }
    if (!resume && m_haveCandidate) { return tr("Resume the saved change before starting another key replacement."); }
    if (!resume && !m_haveOwner) { return tr("The existing owner key is required to start a new replacement."); }
    return {};
}
bool AetherPDOwnerKeyModel::canReplace() const { return unavailableReason(false).isEmpty(); }
bool AetherPDOwnerKeyModel::canResume() const { return unavailableReason(true).isEmpty(); }
bool AetherPDOwnerKeyModel::begin(bool resume)
{
    if (QThread::currentThread() != thread() || (m_injectedNetwork && !m_network)
        || !unavailableReason(resume).isEmpty()) { return false; }
    m_receipt.clear();
    m_statusClient.retirePendingReplies();
    const quint64 generation = m_generation;
    const QPointer<AetherPDOwnerKeyModel> self(this);
    auto* transaction = m_network
        ? new AetherPDOwnerKeyTransaction(*m_network, m_credentials, m_acquire, m_generate, QCoreApplication::instance())
        : new AetherPDOwnerKeyTransaction(QCoreApplication::instance());
    m_transaction = transaction;
    connect(transaction, &AetherPDOwnerKeyTransaction::stateChanged, this, [this, generation](auto state) {
        if (m_generation != generation || !current()) { return; }
        using State = AetherPDOwnerKeyTransaction::State;
        switch (state) {
        case State::Loading: m_summary = tr("Checking saved control keys for this change…"); break;
        case State::SavingCandidate: m_summary = tr("Saving and checking the replacement key before contacting the radio…"); break;
        case State::Confirming: m_summary = tr("Checking whether the radio already selected the saved key…"); break;
        case State::Replacing: m_summary = tr("Requesting the reviewed control-key change…"); break;
        case State::Promoting: m_summary = tr("Radio confirmed the key; saving and checking the active credential…"); break;
        case State::Cleaning: m_summary = tr("Checking retirement of the saved key-change candidate…"); break;
        default: break;
        }
        emit changed();
    });
    connect(transaction, &AetherPDOwnerKeyTransaction::finished, QCoreApplication::instance(),
        [self, generation, transaction](auto outcome, auto reason) {
        transaction->deleteLater();
        if (!self || self->m_generation != generation || !self->current()) { return; }
        self->m_transaction.clear(); self->m_checking = false; self->m_keysKnown = false;
        using Outcome = AetherPDOwnerKeyTransaction::Outcome;
        self->m_receipt = outcome == Outcome::Completed ? tr("Local control key verified and saved. The saved candidate was removed.")
            : outcome == Outcome::CleanupUnconfirmed ? tr("The active key is saved. Candidate cleanup is unconfirmed; refresh before another change.")
            : tr("The control-key change was not confirmed. Saved credentials were kept. Refresh and resume the saved change.");
        if (reason == AetherPDOwnerKeyTransaction::Reason::PendingCandidate) {
            self->m_receipt = tr("A saved key change already exists. Refresh and resume it; it was not overwritten.");
        } else if (reason == AetherPDOwnerKeyTransaction::Reason::MissingCandidate) {
            self->m_receipt = tr("No saved key change was found. Refresh to check the current keys.");
        } else if (reason == AetherPDOwnerKeyTransaction::Reason::NoOwner) {
            self->m_receipt = tr("The existing owner key is unavailable. No replacement was requested.");
        } else if (reason == AetherPDOwnerKeyTransaction::Reason::Storage && !transaction->remoteRequestSent()) {
            self->m_receipt = tr("The replacement could not be saved and verified. Check the system keychain; no radio change was requested.");
        }
        self->m_summary = tr("Refresh to check the current control key and saved changes.");
        const bool requested = transaction->remoteRequestSent();
        if (requested) { emit self->credentialMayHaveChanged(); }
        if (self) { emit self->changed(); }
    });
    AetherPDOwnerKeyTransaction::Target target{m_serial, m_address, *m_status,
        [self, generation] { return self && self->m_generation == generation && self->current() && self->m_idle && self->m_idle(); }};
    const bool admitted = transaction->begin(target, resume ? AetherPDOwnerKeyTransaction::Action::Resume : AetherPDOwnerKeyTransaction::Action::Replace);
    if (!admitted && self) {
        m_transaction.clear(); transaction->deleteLater();
        m_summary = tr("The key change could not start. Another setup or a credential-store operation may still be finishing.");
        emit changed();
    }
    return admitted;
}
} // namespace AetherSDR
