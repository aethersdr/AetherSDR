#include "AetherPDRemovalModel.h"
#include "AetherPDInstallationModel.h"
#include "RadioModel.h"
#include "AetherPDRemovalDevelopmentSelection.h"
#include "core/AetherPDInstallationJournal.h"
#include "core/AetherPDInstallationRead.h"
#include "core/AetherPDServiceClient.h"
#include "core/AetherPDTokenStore.h"
#include "core/AetherPDTransportPolicy.h"
#include <QCryptographicHash>
#include <QFutureWatcher>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QtConcurrent/QtConcurrentRun>

namespace AetherSDR {
namespace {
const QString kFeature = QStringLiteral("AetherPDRemoval");
QByteArray digest(const QByteArray& bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Blake2b_256); }
struct Journal { bool valid{false}; bool absent{false}; bool removed{false}; QByteArray plan; QJsonObject document; };
Journal journal(const RadioSettingsScope& scope)
{
    int schema = 0; AppSettings::FeatureReadStatus status;
    const QJsonObject doc = scope.featureExact(kFeature, &schema, &status);
    if (status == AppSettings::FeatureReadStatus::Missing) { return {true, true, false, {}, {}}; }
    if (status != AppSettings::FeatureReadStatus::Present || schema != 1 || doc.size() != 2
        || !doc.value(QStringLiteral("removed")).isBool()) { return {}; }
    const QString encoded = doc.value(QStringLiteral("plan")).toString();
    const QByteArray bytes = QByteArray::fromHex(encoded.toLatin1());
    const auto parsed = aetherpd::parseRemovalPlan(bytes);
    if (!parsed || parsed->target.serial != scope.radioId() || QString::fromLatin1(bytes.toHex()) != encoded) { return {}; }
    return {true, false, doc.value(QStringLiteral("removed")).toBool(), bytes, doc};
}
QJsonObject document(const QByteArray& plan, bool removed)
{
    return {{QStringLiteral("plan"), QString::fromLatin1(plan.toHex())}, {QStringLiteral("removed"), removed}};
}
QString credentialId(const QString& serial, const QByteArray& plan) { return serial + u'/' + QString::fromLatin1(digest(plan).toHex()); }
}
AetherPDRemovalModel::AetherPDRemovalModel(RadioModel& radio, AetherPDInstallationModel& installation)
    : QObject(&installation), m_radio(&radio), m_installation(installation)
{
    m_deadline.setSingleShot(true);
    m_deadline.setInterval(15000);
    connect(&m_deadline, &QTimer::timeout, this, [this] { fail(tr("AetherPD removal preparation timed out. Try Remove again.")); });
    connect(&radio, &RadioModel::connectionStateChanged, this, [this] {
        if (active() && !current()) {
            if (m_job) { m_job->poll(); }
            else { fail(tr("The radio connection changed. No removal was started.")); }
        }
    });
}
AetherPDRemovalModel::~AetherPDRemovalModel() = default;
bool AetherPDRemovalModel::active() const
{
    return m_state == State::Preparing || m_state == State::AwaitingApproval || m_state == State::Saving || m_state == State::Running;
}
bool AetherPDRemovalModel::current() const
{
    return m_radio && m_radio->controlSessionCurrent(m_session) && m_radio->serial() == m_serial
        && m_radio->version() == m_firmware && m_radio->radioAddress() == m_address;
}
bool AetherPDRemovalModel::pending() const
{
    if (!m_radio) { return false; }
    const Journal saved = journal(m_radio->settingsScope());
    return saved.valid && !saved.absent && !saved.removed;
}
bool AetherPDRemovalModel::available() const
{
    return m_radio && !aetherpd::removalDevelopment::version().isEmpty()
        && aetherpd::removalDevelopment::firmware() == m_radio->version();
}
void AetherPDRemovalModel::fail(const QString& message)
{
    ++m_generation; m_deadline.stop();
    if (m_read) { m_read->cancel(); }
    if (m_status) { m_status->retirePendingReplies(); }
    m_prepared.reset(); m_token.clear(); m_lease.reset(); m_state = State::Failed; m_detail = message;
    emit changed();
}
bool AetherPDRemovalModel::prepare(const RadioControlSession& session)
{
    if (active() || !m_radio || !available() || !m_radio->controlSessionCurrent(session)
        || m_radio->isRadioTransmitting() || m_radio->aetherPDModel().ownerKeyBusy() || m_installation.active()
        || m_installation.state() == AetherPDInstallationModel::State::AwaitingApproval) { return false; }
    m_lease = AetherPDServiceClient::acquireProvisioningLease(m_radio->serial());
    if (!m_lease) { return false; }
    ++m_generation; const quint64 generation = m_generation;
    m_scope = m_radio->settingsScope(); m_session = session; m_serial = m_radio->serial();
    m_firmware = m_radio->version(); m_address = m_radio->radioAddress();
    m_prepared.reset(); m_plan.clear(); m_token.clear(); m_state = State::Preparing;
    m_detail = tr("Preparing AetherPD removal…"); m_deadline.start(); emit changed();
    const Journal saved = journal(m_scope);
    if (!saved.valid) { fail(tr("The saved AetherPD removal record cannot be read. No radio changes were made.")); return false; }
    const bool retry = !saved.absent && !saved.removed;
    const QString slot = retry ? credentialId(m_serial, saved.plan) : m_serial;
    const QPointer<AetherPDRemovalModel> self(this);
    AetherPDTokenStore::load(slot, this, [self, generation, saved, retry](const QString& token) {
        if (!self || self->m_generation != generation) { return; }
        if (!self->current() || !aetherpd::validAdminToken(token)) { self->fail(tr("The radio's AetherPD control key is unavailable. No removal was started.")); return; }
        self->m_token = token;
        if (retry) {
            const auto plan = aetherpd::parseRemovalPlan(saved.plan);
            self->m_plan = saved.plan;
            self->preparePackage(plan->installationId, QByteArray::fromHex(plan->nonce.toLatin1()));
            return;
        }
        self->m_read = std::make_unique<AetherPDInstallationRead>();
        connect(self->m_read.get(), &AetherPDInstallationRead::finished, self, [self, generation] {
            if (!self || self->m_generation != generation) { return; }
            const auto installed = self->m_read->observation();
            if (!self->current() || !installed || !installed->committed || installed->serial != self->m_serial || installed->firmware != self->m_firmware) {
                self->fail(tr("Could not confirm the installed AetherPD service with its control key. No removal was started.")); return;
            }
            self->m_status = std::make_unique<AetherPDServiceClient>();
            self->m_status->setRadioAddress(self->m_address);
            connect(self->m_status.get(), &AetherPDServiceClient::requestFailed, self, [self, generation] {
                if (self && self->m_generation == generation) { self->fail(tr("Could not read the AetherPD installation identity. No removal was started.")); }
            });
            connect(self->m_status.get(), &AetherPDServiceClient::statusReceived, self, [self, generation, installed](const AetherPDServiceStatus& status) {
                if (!self || self->m_generation != generation || !self->current()) { return; }
                const auto package = aetherpd::removalDevelopment::load();
                if (!package || installed->selectedDigest != QString::fromLatin1(package->releaseDigest().toHex())
                    || installed->selectedKey != QString::fromLatin1(package->publisherKey().toHex())) {
                    self->fail(tr("This build has no verified removal package matching the installed AetherPD release.")); return;
                }
                QByteArray nonce(32, '\0');
                for (int i = 0; i < nonce.size(); ++i) { nonce[i] = char(QRandomGenerator::system()->generate() & 255); }
                self->preparePackage(status.installationId, nonce);
            });
            self->m_status->fetchStatus();
        });
        if (!self->m_read->begin(self->m_address, token)) { self->fail(tr("Could not read the installed AetherPD service.")); }
    }, retry ? AetherPDTokenStore::Entry::Removal : AetherPDTokenStore::Entry::Owner);
    return true;
}
void AetherPDRemovalModel::preparePackage(const QString& id, const QByteArray& nonce)
{
    const QString serial = m_serial, token = m_token;
    const quint64 generation = m_generation;
    auto* watcher = new QFutureWatcher<std::optional<AetherPDInstallationCoordinator::Prepared>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        const auto prepared = watcher->result(); watcher->deleteLater();
        if (generation != m_generation) { return; }
        if (!current() || !prepared || (!m_plan.isEmpty() && m_plan != prepared->approvedPlan())) {
            fail(tr("The verified removal package does not match this radio or saved attempt.")); return;
        }
        m_deadline.stop(); m_prepared = prepared; m_plan = prepared->approvedPlan(); m_state = State::AwaitingApproval;
        m_detail = tr("Ready to remove AetherPD."); emit changed(); emit confirmationReady();
    });
    watcher->setFuture(QtConcurrent::run([serial, token, id, nonce] {
        const auto package = aetherpd::removalDevelopment::load();
        return package ? AetherPDInstallationCoordinator::prepareRemoval(*package, serial, id, token, nonce) : std::nullopt;
    }));
}
void AetherPDRemovalModel::cancelPreparation()
{
    if (m_state != State::Preparing && m_state != State::AwaitingApproval) { return; }
    ++m_generation; m_deadline.stop(); m_prepared.reset(); m_plan.clear(); m_token.clear();
    if (m_read) { m_read->cancel(); }
    if (m_status) { m_status->retirePendingReplies(); }
    m_lease.reset(); m_state = State::Idle; m_detail.clear(); emit changed();
}
bool AetherPDRemovalModel::approve(const QByteArray& displayedPlan)
{
    if (m_state != State::AwaitingApproval || !m_prepared || displayedPlan != m_plan || !current()
        || m_radio->isRadioTransmitting() || !m_lease) { return false; }
    const Journal saved = journal(m_scope);
    if (!saved.valid || (!saved.absent && !saved.removed && saved.plan != m_plan)) { fail(tr("The saved removal attempt changed. No removal was started.")); return false; }
    m_state = State::Saving; m_detail = tr("Saving removal recovery information…"); m_deadline.start(); emit changed();
    const quint64 generation = m_generation; const QPointer<AetherPDRemovalModel> self(this);
    AetherPDTokenStore::save(credentialId(m_serial, m_plan), m_token, this, [self, generation, saved](bool persisted, const QString&) {
        if (!self || self->m_generation != generation) { return; }
        if (!persisted || !self->current() || self->m_radio->isRadioTransmitting()) {
            self->fail(tr("Could not save removal recovery information, or the radio changed. No removal was started.")); return;
        }
        const std::optional<QJsonObject> expected = saved.absent ? std::nullopt : std::optional<QJsonObject>(saved.document);
        if (!self->m_scope.compareAndSetFeature(kFeature, 1, expected, 1, document(self->m_plan, false))) {
            self->fail(tr("Could not save the AetherPD removal record. No removal was started.")); return;
        }
        self->start();
    }, AetherPDTokenStore::Entry::Removal);
    return true;
}
void AetherPDRemovalModel::start()
{
    m_deadline.stop(); m_job = std::make_unique<AetherPDInstallationCoordinator>(*m_radio);
    const quint64 generation = m_generation;
    connect(m_job.get(), &AetherPDInstallationCoordinator::finished, this, [this, generation](AetherPDInstallationCoordinator::Outcome outcome, bool cleaned) {
        if (generation == m_generation && m_state == State::Running) { finished(outcome, cleaned); }
    });
    m_state = State::Running; m_detail = tr("Removing AetherPD…"); emit changed();
    if (!m_job->begin(*m_prepared, m_session, m_token) && m_state == State::Running
        && (m_job->state() == AetherPDInstallationCoordinator::State::Idle || m_job->state() == AetherPDInstallationCoordinator::State::Finished)) {
        fail(tr("Removal could not start. Remove any temporary AetherPDRemove waveform or aetherpd-remove container from this attempt, then try Remove again."));
    }
}
void AetherPDRemovalModel::finished(AetherPDInstallationCoordinator::Outcome result, bool cleaned)
{
    if (result != AetherPDInstallationCoordinator::Outcome::Committed) {
        fail(tr("Removal was not confirmed. Keep the saved attempt and try Remove again; an unavailable service does not prove removal.")); return;
    }
    const auto parsed = aetherpd::parseRemovalPlan(m_plan);
    const bool retired = parsed && AetherPDInstallationJournal::markRemoved(m_scope, parsed->installationId);
    const bool record = retired && m_scope.compareAndSetFeature(kFeature, 1, document(m_plan, false), 1, document(m_plan, true));
    m_installation.forgetRemovedInstallation(m_plan);
    if (record) { AetherPDTokenStore::save(credentialId(m_serial, m_plan), {}, this, {}, AetherPDTokenStore::Entry::Removal); }
    m_token.clear(); m_prepared.reset(); m_lease.reset(); m_state = record ? State::Removed : State::Failed;
    m_detail = !record || !retired ? tr("AetherPD was removed. Its local installation record could not be updated; check storage before reinstalling.")
        : !cleaned ? tr("AetherPD was removed. Remove the temporary AetherPDRemove waveform and aetherpd-remove container from Installed Waveforms.")
        : tr("AetherPD removed.");
    emit changed();
}
}
