#include "RadioSetupControlFixture.h"
#include "AetherPDPackageFixture.h"
#include "AetherPDInstallationTestAdmission.h"
#include "AetherPDTestTransport.h"
#include "gui/AetherPDDialog.h"
#include "models/AetherPDInstallationModel.h"
#include "core/backends/AetherPDCarrierUpload.h"
#include "core/AetherPDInstallationMonitor.h"
#include <QLabel>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLayout>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QtTest>
#include <QTimer>
#include <functional>
#include <memory>

using namespace AetherSDR;
void RadioSetupControlTestAccess::installationModel(RadioModel& radio, std::unique_ptr<AetherPDInstallationModel> model)
{ radio.m_aetherPDInstallationModel = std::move(model); }
namespace {
using Coordinator = AetherPDInstallationCoordinator;
class Carrier final : public AetherPDCarrierUpload {
public:
    void begin(const QString&, const RadioControlSession&, const FileTransferHandle&) override {}
    void cancel() override {}
};
class Channel final : public AetherPDInstallChannel {
public:
    void connectTo(const QHostAddress&) override {}
    qint64 write(const char*, qint64) override { return -1; }
    qint64 pendingBytes() const override { return 0; }
    qint64 availableBytes() const override { return 0; }
    QByteArray read(qint64) override { return {}; }
    bool finishWrites() override { return false; }
    void close() override {}
};
struct Fixture {
    AetherPDTest::Network network;
    AetherPDTest::Network downloads;
    AetherPDTest::Network inventory;
    Channel channel;
    Carrier carrier;
    RadioModel radio;
    RadioSetupTestBackend* backend{installRadioSetupBackend(radio)};
    AetherPDTest::PackageFixture files;
    int loads{0}, writes{0}, recoveryLoads{0};
    QByteArray journalPlan;
    std::optional<AetherPDInstallationJournal::State> journalFailure;
    std::function<void(const QString&)> recoveryLoaded;
    std::function<void(bool)> saved;
    std::function<void(const QString&)> credential;
    QPointer<Coordinator> job;
    std::unique_ptr<AetherPDDialog> dialog;
    explicit Fixture(AetherPDReleaseCatalogue catalogue = AetherPDReleaseCatalogue{})
    {
        RadioSetupControlTestAccess::aetherPDTransport(radio, network);
        RadioSetupControlTestAccess::peer(radio, QHostAddress(QStringLiteral("192.168.50.100")));
        RadioSetupControlTestAccess::identity(radio, "fixture-8600", "4.3.16.42034");
        backend->setModelProvider([] { return QStringLiteral("FLEX-8600"); });
        radio.handleLineForTest("S0|waveform wfp_status power=on ready=true");
        auto model = std::make_unique<AetherPDInstallationModel>(radio,
            [this](const QString&, QObject*, auto done) { ++loads; credential = std::move(done); },
            [this](RadioModel& model) {
                auto result = std::make_unique<Coordinator>(model, network, channel, carrier, [] { return qint64(0); });
                job = result.get(); return result;
            }, nullptr, [this] { return std::make_unique<AetherPDPackageDownload>(downloads); }, [this](const QString&, const QString&, const QString&, QObject*, auto done) {
                ++writes; saved = std::move(done);
            }, AetherPDInstallationModel::RecoveryServices{
                [](const QByteArray&, const QByteArray&, bool) { return true; },
                [this](const QByteArray& key) {
                    if (journalFailure) { return AetherPDInstallationJournal::Read{*journalFailure, {}}; }
                    if (journalPlan.isEmpty()) { return AetherPDInstallationJournal::Read{AetherPDInstallationJournal::State::Missing, {}}; }
                    if (key != files.trust.candidateKey) { return AetherPDInstallationJournal::Read{AetherPDInstallationJournal::State::Invalid, {}}; }
                    return AetherPDInstallationJournal::Read{journalPlan.isEmpty() ? AetherPDInstallationJournal::State::Missing
                        : AetherPDInstallationJournal::State::Pending, journalPlan};
                },
                [this](const QString&, const QString&, QObject*, auto done) { ++recoveryLoads; recoveryLoaded = std::move(done); },
                [this] { return std::make_unique<AetherPDInstallationMonitor>(network, [] { return qint64(0); }); },
                [this](const QByteArray& plan, const QByteArray& key) { return plan == journalPlan && key == files.trust.candidateKey; }
            }, std::move(catalogue), [this] { return std::make_unique<AetherPDInstallationRead>(inventory, [] { return qint64(0); }); });
        AetherPDInstallationTestAccess::inject(*model);
        RadioSetupControlTestAccess::installationModel(radio, std::move(model));
        open();
    }
    void open()
    {
        // Status attachment is separate from installer credential approval.
        dialog = std::make_unique<AetherPDDialog>(&radio, [](const QString&, QObject*, auto) {});
    }
    AetherPDInstallationModel& model() { return radio.aetherPDInstallationModel(); }
    bool offer()
    {
        const auto package = files.load();
        const auto prepared = package ? Coordinator::prepare(*package, "fixture-8600") : std::nullopt;
        return prepared && model().offer(*prepared, radio.controlSession());
    }
    QPushButton* button(const char* name) { return dialog->findChild<QPushButton*>(QString::fromLatin1(name)); }
    QString state() { return dialog->findChild<QLabel*>(QStringLiteral("pdInstallState"))->text(); }
    QString preview() { return dialog->findChild<QPlainTextEdit*>(QStringLiteral("pdInstallPlan"))->toPlainText(); }
};
}
class InstallationDialogTest : public QObject {
    Q_OBJECT
private slots:
    void installedInventoryRequiresAuthenticatedMatchingRadioAndExpiresWithSession()
    {
        for (int mode = 0; mode < 6; ++mode) {
            Fixture f;
            QVERIFY(f.model().refreshInstalled(f.radio.controlSession()));
            QVERIFY(!f.model().installed());
            QCOMPARE(f.loads, 1); QCOMPARE(f.writes, 0);
            f.credential(QString(64, u'a'));
            QCOMPARE(f.inventory.sent.size(), std::size_t(1));
            QCOMPARE(f.inventory.sent[0].method, QNetworkAccessManager::GetOperation);
            QCOMPARE(f.inventory.last->url().path(), QStringLiteral("/v1/aetherpd/installation"));
            QJsonObject record{{"state", mode == 3 ? "rolled_back" : "committed"},
                {"installation_committed", mode != 3}, {"profile", mode == 4 ? 3 : 1},
                {"firmware", mode == 2 ? "4.0.0" : "4.3.16.42034"},
                {"serial", mode == 1 ? "other-radio" : "fixture-8600"},
                {"upgrade_plan_blake2b_256", QString(64, u'1')},
                {"selected_release_blake2b_256", QString(64, u'2')}, {"selected_release_key", QString(64, u'3')}};
            f.inventory.last->complete(mode == 5 ? 401 : 200, QJsonDocument(record).toJson());
            QCOMPARE(f.model().installed().has_value(), mode == 0);
            QCOMPARE(f.writes, 0); QVERIFY(f.network.sent.empty()); QVERIFY(f.downloads.sent.empty());
            RadioSetupControlTestAccess::replaceConnectionGeneration(f.radio);
            QVERIFY(!f.model().installed());
            f.model().reconcile(); QVERIFY(!f.model().checkingInstalled());
        }
    }
    void lateInventoryCredentialAndTimeoutNeverPublishInstalled()
    {
        Fixture f;
        QVERIFY(f.model().refreshInstalled(f.radio.controlSession()));
        const auto oldCredential = f.credential;
        RadioSetupControlTestAccess::replaceConnectionGeneration(f.radio);
        f.model().reconcile(); oldCredential(QString(64, u'a'));
        QVERIFY(f.inventory.sent.empty()); QVERIFY(!f.model().installed());
        QVERIFY(f.model().refreshInstalled(f.radio.controlSession()));
        const auto delayed = f.credential;
        QVERIFY(QMetaObject::invokeMethod(f.model().findChild<QTimer*>(QStringLiteral("pdInventoryDeadline")),
                                         "timeout", Qt::DirectConnection));
        delayed(QString(64, u'a'));
        QVERIFY(f.inventory.sent.empty()); QVERIFY(!f.model().checkingInstalled()); QVERIFY(!f.model().installed());
    }
    void installationViewOnlyPreparesAndRequiresApprovalBeforeWriting()
    {
        AetherPDTest::PackageFixture files;
        const auto package = files.loadFirst(); QVERIFY(package);
        AetherPDFirstRelease release;
        release.version = "0.1.0-catalogue"; release.firmware = "4.3.16.42034";
        release.profile = 1; release.trust = files.firstTrust();
        const auto names = AetherPDFirstPackage::fileNames();
        for (std::size_t i = 0; i < names.size(); ++i) {
            release.urls[i] = QUrl(QStringLiteral("https://example.invalid/first/") + names[i]);
        }
        Fixture f(AetherPDReleaseCatalogue({{"FLEX-8600", release, package->candidateDigest(), true}}));
        int tokenLoads = 0;
        f.dialog = std::make_unique<AetherPDDialog>(&f.radio,
            [&tokenLoads](const QString&, QObject*, auto) { ++tokenLoads; }, nullptr, AetherPDDialog::Mode::Installation);
        f.dialog->show();
        QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::Downloading);
        QVERIFY(!f.button("pdStart")->isVisible()); QVERIFY(!f.button("pdArm")->isVisible());
        QVERIFY(!f.button("pdOwnerKeyReplace")->isVisible()); QVERIFY(!f.button("pdInstallPrepare")->isVisible());
        QVERIFY(!f.button("pdInstallFirst")->isVisible());
        QVERIFY(f.button("pdInstallApprove")->isVisible()); QVERIFY(!f.button("pdInstallApprove")->isEnabled());
        for (const auto& file : files.firstFiles()) { f.downloads.last->complete(200, file); }
        QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        QVERIFY(f.button("pdInstallApprove")->isEnabled());
        QVERIFY(!f.button("pdInstallFirst")->isVisible());
        QVERIFY(!f.button("pdDone"));
        QCOMPARE(tokenLoads, 0); QCOMPARE(f.loads, 0); QCOMPARE(f.writes, 0);
        QVERIFY(f.network.sent.empty()); QVERIFY(!f.job);
        QTest::mouseClick(f.button("pdInstallCancel"), Qt::LeftButton);
        QTRY_VERIFY(!f.dialog->isVisible());
        QCOMPARE(f.model().outcome(), Coordinator::Outcome::Canceled);
        QCOMPARE(f.writes, 0); QVERIFY(f.network.sent.empty()); QVERIFY(!f.job);
        f.dialog = std::make_unique<AetherPDDialog>(&f.radio,
            [&tokenLoads](const QString&, QObject*, auto) { ++tokenLoads; }, nullptr, AetherPDDialog::Mode::Installation);
        f.dialog->show();
        QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::Downloading);
        for (const auto& file : files.firstFiles()) { f.downloads.last->complete(200, file); }
        QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        QVERIFY(f.button("pdInstallApprove")->isEnabled());
        f.button("pdInstallApprove")->click();
        QCOMPARE(f.writes, 1); QVERIFY(!f.job); QVERIFY(f.network.sent.empty());
    }
    void installationViewExplainsBlockedPreviousRecord()
    {
        for (const auto failure : {AetherPDInstallationJournal::State::Invalid,
                                    AetherPDInstallationJournal::State::Unavailable}) {
            AetherPDTest::PackageFixture files;
            const auto package = files.loadFirst(); QVERIFY(package);
            AetherPDFirstRelease release;
            release.version = "0.1.0-catalogue"; release.firmware = "4.3.16.42034";
            release.profile = 1; release.trust = files.firstTrust();
            const auto names = AetherPDFirstPackage::fileNames();
            for (std::size_t i = 0; i < names.size(); ++i) {
                release.urls[i] = QUrl(QStringLiteral("https://example.invalid/first/") + names[i]);
            }
            Fixture f(AetherPDReleaseCatalogue({{"FLEX-8600", release, package->candidateDigest(), true}}));
            f.journalFailure = failure;
            f.dialog = std::make_unique<AetherPDDialog>(&f.radio,
                [](const QString&, QObject*, auto) {}, nullptr, AetherPDDialog::Mode::Installation);
            f.dialog->show();
            QTRY_VERIFY(f.dialog->isVisible());
            QCOMPARE(f.state(), QStringLiteral("Previous installation needs review"));
            QVERIFY(f.preview().contains("saved AetherPD installation record"));
            QVERIFY(f.preview().contains("preserve its credentials and recovery information"));
            QVERIFY(!f.button("pdInstallFirst")->isEnabled());
            QVERIFY(!f.button("pdInstallApprove")->isEnabled());
            QCOMPARE(f.button("pdInstallApprove")->text(), QStringLiteral("Approve"));
            QCOMPARE(f.button("pdInstallApprove")->accessibleName(), QStringLiteral("Approve AetherPD installation"));
            QVERIFY(f.button("pdInstallFirst")->toolTip().contains("checked or archived"));
            QVERIFY(!f.button("pdDone"));
            QVERIFY(f.button("pdInstallCancel")->isEnabled());
            QTest::mouseClick(f.button("pdInstallCancel"), Qt::LeftButton);
            QTRY_VERIFY(!f.dialog->isVisible());
            QCOMPARE(f.writes, 0); QCOMPARE(f.loads, 0); QCOMPARE(f.recoveryLoads, 0);
            QVERIFY(f.downloads.sent.empty()); QVERIFY(f.network.sent.empty()); QVERIFY(!f.job);
        }
    }
    void previewDisclosesExactPackageRecovery_data()
    {
        QTest::addColumn<bool>("bounded"); QTest::addColumn<int>("mode");
        for (const bool bounded : {false, true}) {
            for (int mode = 0; mode < 3; ++mode) {
                QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(bounded ? "bounded" : "manual").arg(mode))) << bounded << mode;
            }
        }
    }
    void previewDisclosesExactPackageRecovery()
    {
        QFETCH(bool, bounded); QFETCH(int, mode);
        Fixture f;
        if (bounded) { QVERIFY(f.files.enableControlRecovery()); }
        if (mode == 0) {
            QVERIFY(f.offer());
        } else {
            const auto package = f.files.loadFirst(); QVERIFY(package);
            if (mode == 1) {
                QVERIFY(f.model().prepareFirstPackage(*package, "fixture-radio", f.radio.controlSession()));
            } else {
                const auto prepared = Coordinator::prepareFirst(*package, "fixture-8600",
                    QCryptographicHash::hash(QByteArray(64, 'a'), QCryptographicHash::Sha256), "fixture-radio");
                QVERIFY(prepared); f.journalPlan = prepared->approvedPlan();
                QVERIFY(f.model().prepareSavedFirstPackage(*package, f.files.trust.candidateKey, f.radio.controlSession()));
                f.recoveryLoaded(QString(64, u'a'));
            }
            QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        }
        QVERIFY(f.model().preview());
        QCOMPARE(f.model().preview()->controlRecovery, bounded ? AetherPDControlRecovery::BoundedRestart : AetherPDControlRecovery::ExplicitStart);
        QVERIFY(f.preview().contains("Control service recovery:"));
        if (bounded) {
            QVERIFY(f.preview().contains("5-second delay")); QVERIFY(f.preview().contains("3 starts in 60 seconds, including the initial start"));
            QVERIFY(f.preview().contains("does not reboot the radio"));
        } else {
            QVERIFY(f.preview().contains("does not automatically restart")); QVERIFY(!f.preview().contains("5-second delay"));
        }
        QVERIFY(f.preview().contains("Start AetherPD"));
        QVERIFY(f.preview().contains("full administrative (root) control of your radio"));
        QVERIFY(f.preview().contains("local network entry to deliver IQ feedback to AetherPD"));
        QVERIFY(f.preview().contains("removes entries it owns during normal session cleanup"));
        QVERIFY(f.preview().contains("A future radio firmware (SmartSDR) update may stop AetherPD from working or require it to be reinstalled"));
        QCOMPARE(f.loads, 0); QCOMPARE(f.writes, 0); QVERIFY(!f.job); QVERIFY(f.network.sent.empty());
    }
    void setupBusyKeepsTheReviewedPlanAndAllowsExplicitRetry()
    {
        Fixture f; QVERIFY(f.offer());
        const QByteArray plan = f.model().approvedPlan();
        auto setup = AetherPDInstallationTestAccess::acquire(QStringLiteral("fixture-8600"));
        QVERIFY(setup);
        QTest::mouseClick(f.button("pdInstallApprove"), Qt::LeftButton);
        QCOMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        QCOMPARE(f.model().failure(), AetherPDInstallationModel::Failure::SetupBusy);
        QCOMPARE(f.model().approvedPlan(), plan);
        QVERIFY(f.state().contains("busy")); QVERIFY(f.button("pdInstallApprove")->isEnabled());
        QCOMPARE(f.loads, 0); QCOMPARE(f.writes, 0); QVERIFY(!f.job); QVERIFY(f.network.sent.empty());
        setup.reset();
        QCOMPARE(f.loads, 0); QCOMPARE(f.writes, 0);
        QTest::mouseClick(f.button("pdInstallApprove"), Qt::LeftButton);
        QCOMPARE(f.loads, 1); QCOMPARE(f.model().failure(), AetherPDInstallationModel::Failure::None);
        QTest::mouseClick(f.button("pdInstallCancel"), Qt::LeftButton);
    }

    void catalogueUpdateButtonChecksBeforeDownloadAndRefusesChangedPredecessor()
    {
        AetherPDTest::PackageFixture files;
        const auto package = files.load(); QVERIFY(package);
        const auto plan = aetherpd::parseInstallationPlan(package->plan("fixture-8600")); QVERIFY(plan);
        AetherPDRelease release;
        release.version = "0.2.0-catalogue"; release.firmware = plan->firmware; release.profile = 1; release.trust = files.trust;
        const auto names = AetherPDPackage::fileNames();
        for (std::size_t i = 0; i < names.size(); ++i) { release.urls[i] = QUrl(QStringLiteral("https://example.invalid/upgrade/") + names[i]); }
        const AetherPDReleaseCatalogue::Upgrade entry{"FLEX-8600", release, QByteArray::fromHex(plan->previousDigest.toLatin1()),
            QByteArray::fromHex(plan->candidateDigest.toLatin1())};
        Fixture f(AetherPDReleaseCatalogue({}, {entry}));
        QVERIFY(f.button("pdInstallPrepare")->isEnabled());
        QTest::mouseClick(f.button("pdInstallPrepare"), Qt::LeftButton);
        QCOMPARE(f.loads, 1); QVERIFY(f.inventory.sent.empty()); QVERIFY(f.downloads.sent.empty());
        f.credential(QString(64, u'a'));
        const QJsonObject installed{{"state", "committed"}, {"installation_committed", true}, {"profile", 1},
            {"firmware", plan->firmware}, {"serial", "fixture-8600"}, {"upgrade_plan_blake2b_256", QString(64, u'a')},
            {"selected_release_blake2b_256", plan->previousDigest}, {"selected_release_key", plan->previousKey}};
        f.inventory.last->complete(200, QJsonDocument(installed).toJson());
        for (std::size_t i = 0; i < 8; ++i) { f.downloads.last->complete(200, files.bytes(i)); }
        QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        QVERIFY(f.preview().contains("Update package 0.2.0-catalogue from this application's release catalogue"));
        QVERIFY(f.preview().contains(plan->previousDigest)); QVERIFY(f.preview().contains(plan->candidateDigest));
        QCOMPARE(f.loads, 1); QVERIFY(!f.job); QVERIFY(f.network.sent.empty());
        const QString screenshot = QString::fromLocal8Bit(qgetenv("AETHERPD_UPGRADE_CATALOGUE_SCREENSHOT"));
        if (!screenshot.isEmpty()) { f.dialog->show(); QCoreApplication::processEvents(); QVERIFY(f.dialog->grab().save(screenshot)); }
        QTest::mouseClick(f.button("pdInstallApprove"), Qt::LeftButton);
        QCOMPARE(f.loads, 2); f.credential(QString(64, u'a'));
        QVERIFY(!f.job); QCOMPARE(f.inventory.sent.size(), std::size_t(2));
        QVERIFY(f.state().contains("Checking the installed release"));
        auto changed = installed; changed["selected_release_blake2b_256"] = QString(64, u'b');
        f.inventory.last->complete(200, QJsonDocument(changed).toJson());
        QVERIFY(f.state().contains("No trusted update matches")); QVERIFY(!f.job); QVERIFY(f.network.sent.empty()); QCOMPARE(f.writes, 0);
    }
    void catalogueFirstButtonDownloadsThenShowsExactApproval()
    {
        AetherPDTest::PackageFixture files;
        const auto package = files.loadFirst(); QVERIFY(package);
        AetherPDFirstRelease release;
        release.version = "0.1.0-catalogue"; release.firmware = "4.3.16.42034"; release.profile = 1; release.trust = files.firstTrust();
        const auto names = AetherPDFirstPackage::fileNames();
        for (std::size_t i = 0; i < names.size(); ++i) { release.urls[i] = QUrl(QStringLiteral("https://example.invalid/first/") + names[i]); }
        Fixture f(AetherPDReleaseCatalogue({{"FLEX-8600", release, package->candidateDigest(), true}}));
        QVERIFY(f.button("pdInstallFirst")->isEnabled());
        QVERIFY(f.preview().contains("application's release catalogue"));
        QTest::mouseClick(f.button("pdInstallFirst"), Qt::LeftButton);
        QCOMPARE(f.model().state(), AetherPDInstallationModel::State::Downloading);
        QVERIFY(!f.button("pdInstallApprove")->isEnabled()); QCOMPARE(f.writes, 0); QVERIFY(f.network.sent.empty());
        for (const auto& file : files.firstFiles()) { f.downloads.last->complete(200, file); }
        QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        QVERIFY(f.preview().contains(QString::fromLatin1(package->candidateDigest().toHex())));
        QCOMPARE(f.button("pdInstallApprove")->text(), QStringLiteral("Approve"));
        QCOMPARE(f.writes, 0); QCOMPARE(f.loads, 0); QVERIFY(!f.job); QVERIFY(f.network.sent.empty());
        const QString screenshot = QString::fromLocal8Bit(qgetenv("AETHERPD_CATALOGUE_PANEL_SCREENSHOT"));
        if (!screenshot.isEmpty()) { f.dialog->show(); QCoreApplication::processEvents(); QVERIFY(f.dialog->grab().save(screenshot)); }
        QTest::mouseClick(f.button("pdInstallApprove"), Qt::LeftButton);
        QCOMPARE(f.writes, 1); QVERIFY(!f.job); QVERIFY(f.network.sent.empty());
        f.saved(false); QVERIFY(f.state().contains("no installation was started"));
    }
    void savedAttemptReviewPreservesIdentityAndRequiresApproval()
    {
        Fixture f; const auto package = f.files.loadFirst(); QVERIFY(package);
        const auto prepared = Coordinator::prepareFirst(*package, "fixture-8600",
            QCryptographicHash::hash(QByteArray(64, 'a'), QCryptographicHash::Sha256), "fixture-radio"); QVERIFY(prepared);
        f.journalPlan = prepared->approvedPlan();
        QVERIFY(f.model().prepareSavedFirstPackage(*package, f.files.trust.candidateKey, f.radio.controlSession()));
        QCOMPARE(f.recoveryLoads, 1); QVERIFY(!f.button("pdInstallApprove")->isEnabled());
        f.recoveryLoaded(QString(64, u'a'));
        QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        QVERIFY(f.preview().contains("Saved attempt")); QVERIFY(f.preview().contains("keychain credential, identity and package names are reused"));
        QVERIFY(!f.preview().contains("Save a new radio credential")); QVERIFY(!f.preview().contains("Create a new local identity"));
        QCOMPARE(f.button("pdInstallApprove")->text(), QStringLiteral("Approve saved attempt"));
        QVERIFY(f.button("pdInstallApprove")->isEnabled()); QVERIFY(!f.button("pdInstallSaved")->isEnabled());
        QCOMPARE(f.writes, 0); QCOMPARE(f.loads, 0); QVERIFY(!f.job); QVERIFY(f.network.sent.empty());
        const QString screenshot = QString::fromLocal8Bit(qgetenv("AETHERPD_SAVED_PANEL_SCREENSHOT"));
        if (!screenshot.isEmpty()) { f.dialog->show(); QCoreApplication::processEvents(); QVERIFY(f.dialog->grab().save(screenshot)); }
        QTest::mouseClick(f.button("pdInstallApprove"), Qt::LeftButton);
        QVERIFY(f.job); QCOMPARE(f.writes, 0); QCOMPARE(f.loads, 0);
        QTest::mouseClick(f.button("pdInstallCancel"), Qt::LeftButton);
    }

    void firstInstallationPreviewAndCredentialFailure()
    {
        Fixture f; const auto package = f.files.loadFirst(); QVERIFY(package);
        QVERIFY(f.model().prepareFirstPackage(*package, "fixture-radio", f.radio.controlSession()));
        QTRY_COMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        QVERIFY(f.preview().contains("First installation"));
        QVERIFY(f.preview().contains("full administrative (root) control of your radio"));
        QVERIFY(f.preview().contains("Fixed boot/session helpers remain installed"));
        QVERIFY(!f.preview().contains("retaining its Remote Access identity"));
        QCOMPARE(f.loads, 0); QCOMPARE(f.writes, 0); QVERIFY(f.network.sent.empty());
        QTest::mouseClick(f.button("pdInstallApprove"), Qt::LeftButton);
        QCOMPARE(f.writes, 1); QCOMPARE(f.loads, 0);
        QVERIFY(f.state().contains("system keychain before installation"));
        QVERIFY(!f.button("pdInstallApprove")->isEnabled());
        QVERIFY(f.button("pdInstallCancel")->isEnabled());
        f.saved(false);
        QVERIFY(f.state().contains("no installation was started"));
        QVERIFY(f.network.sent.empty()); QVERIFY(!f.job);
    }

    void firstPrepareRequiresCompiledPinsAndExplicitApproval()
    {
        Fixture f;
        QVERIFY(!f.button("pdInstallCheck")->isEnabled());
        if (qEnvironmentVariableIsSet("AETHERPD_EXPECT_FIRST_SELECTION")) { QVERIFY(!f.model().selectedFirstDevelopmentVersion().isEmpty()); }
        if (f.model().selectedFirstDevelopmentVersion().isEmpty()) {
            QVERIFY(!f.button("pdInstallFirst")->isEnabled());
            QVERIFY(!f.button("pdInstallFirst")->accessibleDescription().isEmpty());
            return;
        }
        QVERIFY(f.button("pdInstallFirst")->isEnabled());
        QTest::mouseClick(f.button("pdInstallFirst"), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval, 30000);
        QVERIFY(f.preview().contains("First installation"));
        QVERIFY(f.preview().contains("not qualified for production"));
        QCOMPARE(f.button("pdInstallApprove")->text(), QStringLiteral("Approve"));
        const QString screenshot = QString::fromLocal8Bit(qgetenv("AETHERPD_FIRST_PANEL_SCREENSHOT"));
        if (!screenshot.isEmpty()) {
            f.dialog->show(); QCoreApplication::processEvents();
            QVERIFY(f.dialog->grab().save(screenshot));
        }
        QVERIFY(!f.button("pdInstallFirst")->isEnabled());
        QCOMPARE(f.loads, 0); QCOMPARE(f.writes, 0); QVERIFY(f.network.sent.empty());
        QTest::mouseClick(f.button("pdInstallCancel"), Qt::LeftButton);
        QCOMPARE(f.model().outcome(), Coordinator::Outcome::Canceled);
        QCOMPARE(f.loads, 0); QCOMPARE(f.writes, 0); QVERIFY(f.network.sent.empty());
    }

    void savedInstallationButtonOnlyObservesThePinnedAttempt()
    {
        Fixture f; const auto package = f.files.loadFirst(); QVERIFY(package);
        const auto prepared = Coordinator::prepareFirst(*package, "fixture-8600",
            QCryptographicHash::hash(QByteArray(64, 'a'), QCryptographicHash::Sha256), "fixture-radio"); QVERIFY(prepared);
        f.journalPlan = prepared->approvedPlan(); f.dialog.reset(); f.open();
        if (qEnvironmentVariableIsSet("AETHERPD_EXPECT_FIRST_SELECTION")) { QVERIFY(f.model().savedFirstInstallationAvailable()); }
        if (!f.model().savedFirstInstallationAvailable()) {
            QVERIFY(!f.button("pdInstallCheck")->isEnabled());
            return;
        }
        QVERIFY(f.button("pdInstallCheck")->isEnabled()); QVERIFY(!f.button("pdInstallFirst")->isEnabled());
        QTest::mouseClick(f.button("pdInstallCheck"), Qt::LeftButton);
        QCOMPARE(f.recoveryLoads, 1); QCOMPARE(f.loads, 0); QCOMPARE(f.writes, 0);
        QVERIFY(f.preview().contains("only reads the radio's status"));
        QVERIFY(!f.button("pdInstallApprove")->isEnabled()); QVERIFY(f.button("pdInstallCancel")->isEnabled());
        QVERIFY(f.recoveryLoaded); f.recoveryLoaded(QString(64, u'a'));
        QCOMPARE(f.model().state(), AetherPDInstallationModel::State::CheckingInstallation);
        QCOMPARE(f.network.sent.size(), std::size_t(1)); QCOMPARE(f.network.sent.front().method, QNetworkAccessManager::GetOperation);
        QVERIFY(!f.job); QCOMPARE(f.writes, 0);
        QTest::mouseClick(f.button("pdInstallCancel"), Qt::LeftButton);
        QCOMPARE(f.model().outcome(), Coordinator::Outcome::Canceled); QCOMPARE(f.writes, 0);
        QVERIFY(f.state().contains("observation canceled")); QVERIFY(!f.model().cleanupConfirmed());
        QVERIFY(f.button("pdInstallCheck")->isEnabled());
    }

    void recoveredCleanupRequiresAnExplicitClickAndFreshCommit()
    {
        Fixture f; const auto package = f.files.loadFirst(); QVERIFY(package);
        const auto prepared = Coordinator::prepareFirst(*package, "fixture-8600",
            QCryptographicHash::hash(QByteArray(64, 'a'), QCryptographicHash::Sha256), "fixture-radio"); QVERIFY(prepared);
        f.journalPlan = prepared->approvedPlan();
        QVERIFY(!f.button("pdInstallCleanup")->isEnabled());
        QVERIFY(f.model().recoverFirstInstallation(f.files.trust.candidateKey, f.radio.controlSession()));
        f.recoveryLoaded(QString(64, u'a'));
        const auto preview = f.model().preview(); QVERIFY(preview);
        f.network.last->complete(200, QJsonDocument(QJsonObject{{"state", "committed"}, {"installation_committed", true},
            {"first_install_plan_blake2b_256", preview->planDigest}, {"selected_release_blake2b_256", preview->candidateDigest},
            {"selected_release_key", preview->candidateKey}, {"profile", 1}, {"firmware", preview->firmware}, {"serial", preview->serial}}).toJson());
        QVERIFY(f.saved); QVERIFY(!f.button("pdInstallCleanup")->isEnabled()); f.saved(true);
        QVERIFY(f.button("pdInstallCleanup")->isEnabled()); QVERIFY(!f.job);
        QCOMPARE(f.network.sent.size(), std::size_t(1));
        QTest::mouseClick(f.button("pdInstallCleanup"), Qt::LeftButton);
        QCOMPARE(f.recoveryLoads, 2); QVERIFY(!f.button("pdInstallCleanup")->isEnabled());
        QVERIFY(f.preview().contains(prepared->nativeName())); QVERIFY(f.preview().contains(prepared->carrierName()));
        f.recoveryLoaded(QString(64, u'a'));
        QVERIFY(f.job); QCOMPARE(f.job->state(), Coordinator::State::WaitingForCommit);
        QCOMPARE(f.network.sent.size(), std::size_t(2));
        QCOMPARE(f.network.sent.back().method, QNetworkAccessManager::GetOperation);
        QTest::mouseClick(f.button("pdInstallCancel"), Qt::LeftButton);
        QCOMPARE(f.model().outcome(), Coordinator::Outcome::Canceled);
        QVERIFY(f.state().contains("cleanup canceled")); QVERIFY(!f.model().cleanupConfirmed());
    }

    void prepareButtonDoesNotApprove()
    {
        Fixture f;
        if (qEnvironmentVariableIsSet("AETHERPD_EXPECT_BOTH_SELECTIONS")) {
            QVERIFY(!f.model().selectedDevelopmentVersion().isEmpty());
            QVERIFY(!f.model().selectedFirstDevelopmentVersion().isEmpty());
        }
        if (f.model().selectedDevelopmentVersion().isEmpty()) {
            QVERIFY(!f.button("pdInstallPrepare")->isEnabled());
            return;
        }
        QTest::mouseClick(f.button("pdInstallPrepare"), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval, 30000);
        QVERIFY(!f.preview().contains("First-install development package"));
        QVERIFY(f.preview().contains("Previous release (BLAKE2b-256)"));
        QVERIFY(!f.button("pdInstallPrepare")->isEnabled());
        QVERIFY(f.button("pdInstallApprove")->isEnabled());
        QCOMPARE(f.loads, 0); QVERIFY(f.network.sent.empty());
        QTest::mouseClick(f.button("pdInstallCancel"), Qt::LeftButton);
        QCOMPARE(f.model().state(), AetherPDInstallationModel::State::Finished);
        QVERIFY(f.button("pdInstallPrepare")->isEnabled());
    }
    void exactPreviewAndExplicitApproval()
    {
        Fixture f;
        QVERIFY(!f.button("pdInstallApprove")->isEnabled());
        QVERIFY(!f.button("pdInstallApprove")->accessibleDescription().isEmpty());
        const bool selected = !f.model().selectedDevelopmentVersion().isEmpty();
        QCOMPARE(f.button("pdInstallPrepare")->isEnabled(), selected);
        QVERIFY(f.preview().contains(selected ? "not qualified for production" : "No verified installation plan is prepared"));
        QVERIFY(f.offer());
        const auto preview = f.model().preview(); QVERIFY(preview);
        QVERIFY(f.preview().contains(preview->serial)); QVERIFY(f.preview().contains(preview->firmware));
        QVERIFY(f.preview().contains(preview->candidateDigest)); QVERIFY(f.preview().contains(preview->planDigest));
        QVERIFY(f.preview().contains("Fixed boot/session helpers remain installed"));
        QCOMPARE(f.loads, 0); QVERIFY(f.network.sent.empty());
        QVERIFY(f.button("pdInstallApprove")->isEnabled());
        QTest::keyClick(f.dialog.get(), Qt::Key_Return); QCOMPARE(f.loads, 0);
        const QByteArray oldPlan = f.model().approvedPlan(); QVERIFY(f.offer());
        QVERIFY(!f.model().approve(oldPlan)); QCOMPARE(f.loads, 0);
        f.dialog->show(); QCoreApplication::processEvents();
        const auto* planWidget = f.dialog->findChild<QPlainTextEdit*>(QStringLiteral("pdInstallPlan"));
        const QRect planBounds(planWidget->mapTo(f.dialog.get(), QPoint()), planWidget->size());
        for (QPushButton* control : f.dialog->findChildren<QPushButton*>()) {
            QVERIFY2(control->height() >= control->minimumSizeHint().height(), qPrintable(control->text()));
            const QRect controlBounds(control->mapTo(f.dialog.get(), QPoint()), control->size());
            QVERIFY2(!planBounds.intersects(controlBounds), qPrintable(control->text()));
        }
        const QString screenshot = QString::fromLocal8Bit(qgetenv("AETHERPD_PANEL_SCREENSHOT"));
        if (!screenshot.isEmpty()) { QVERIFY(f.dialog->grab().save(screenshot)); }
        f.button("pdInstallApprove")->click(); QCOMPARE(f.loads, 1);
        QCOMPARE(f.model().state(), AetherPDInstallationModel::State::LoadingCredential);
        QVERIFY(!f.button("pdInstallApprove")->isEnabled());
        QVERIFY(f.button("pdInstallCancel")->isEnabled());
        f.credential({});
        QVERIFY(f.state().contains("No saved AetherPD control credential")); QVERIFY(f.network.sent.empty());
    }
    void transmittingAndReconnectedWindowsCannotApprove()
    {
        Fixture f; QVERIFY(f.offer());
        RadioSetupControlTestAccess::transmitting(f.radio, true); emit f.radio.radioTransmittingChanged(true);
        QVERIFY(!f.button("pdInstallApprove")->isEnabled());
        QVERIFY(!f.model().approve(f.model().approvedPlan())); QCOMPARE(f.loads, 0);
        RadioSetupControlTestAccess::transmitting(f.radio, false); emit f.radio.radioTransmittingChanged(false);
        QVERIFY(f.button("pdInstallApprove")->isEnabled());
        RadioSetupControlTestAccess::replaceConnectionGeneration(f.radio);
        f.model().reconcile();
        QVERIFY(f.offer()); // New session's offer cannot be approved by the old window.
        QVERIFY(!f.button("pdInstallApprove")->isEnabled()); QCOMPARE(f.loads, 0);
        f.open(); QVERIFY(f.button("pdInstallApprove")->isEnabled());
    }
    void closeAndReopenPreservesPlanAndRunningOwnership()
    {
        Fixture f; QVERIFY(f.offer());
        const QByteArray plan = f.model().approvedPlan();
        f.dialog->reject(); f.dialog.reset();
        QCOMPARE(f.model().state(), AetherPDInstallationModel::State::AwaitingApproval);
        QCOMPARE(f.loads, 0); f.open(); QCOMPARE(f.model().approvedPlan(), plan);
        f.button("pdInstallApprove")->click(); QCOMPARE(f.loads, 1);
        f.dialog->reject(); f.dialog.reset();
        f.credential(QString(43, u'a')); QVERIFY(f.job);
        QCOMPARE(f.model().state(), AetherPDInstallationModel::State::Running);
        QCOMPARE(f.network.sent.size(), std::size_t(1));
        f.open(); QVERIFY(f.button("pdInstallCancel")->isEnabled());
        // Presentation test only: coordinator terminal correctness is tested separately.
        emit f.job->finished(Coordinator::Outcome::Committed, false);
        QVERIFY(f.state().contains("Radio confirmed the update"));
        QVERIFY(f.state().contains("cleanup is unconfirmed"));
        emit f.job->finished(Coordinator::Outcome::RolledBack, true);
        QVERIFY(f.state().contains("rollback")); QVERIFY(f.state().contains("cleanup confirmed"));
    }
    void cancelBeforeApprovalAndDeletionDuringRender()
    {
        Fixture f; QVERIFY(f.offer());
        f.button("pdInstallCancel")->click(); QCOMPARE(f.loads, 0); QVERIFY(f.network.sent.empty());
        QCOMPARE(f.model().state(), AetherPDInstallationModel::State::Finished);
        QVERIFY(!f.button("pdInstallApprove")->isEnabled());
        connect(&f.model(), &AetherPDInstallationModel::changed, &f.radio, [&] { f.dialog.reset(); });
        QVERIFY(f.offer()); QVERIFY(!f.dialog); QCOMPARE(f.loads, 0);
    }
};
QTEST_MAIN(InstallationDialogTest)
#include "aetherpd_installation_dialog_test.moc"
