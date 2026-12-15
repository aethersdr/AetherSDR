#include "RadioSetupControlFixture.h"
#include "TestSettingsProfile.h"
#include "core/AetherGpsPackage.h"
#include "core/DvkWavTransfer.h"
#include "core/FirmwareUploader.h"
#include "core/ProfileTransfer.h"
#include "core/WaveformInstaller.h"
#include "models/DvkModel.h"

#include <QFileInfo>
#include <QPointer>
#include <QTcpSocket>
#include <QtTest>
#include <memory>

// Only inert socket objects are used; no test connects, binds, or listens.
namespace AetherSDR {
class WaveformInstallerTestAccess {
public:
    static void queue(WaveformInstaller& transfer, const QString& name, const QString& version)
    {
        transfer.m_session = transfer.m_model ? transfer.m_model->controlSession() : RadioControlSession{};
        transfer.m_waveformName = name;
        transfer.m_waveformVersion = version;
        transfer.m_fileData = QByteArray(4, 'x');
        transfer.m_activeGeneration = transfer.m_uploadState.begin(4);
        transfer.m_socket = new QTcpSocket(&transfer);
        transfer.m_uploadState.recordQueued(transfer.m_activeGeneration, 4, 4);
    }
    static void acknowledge(WaveformInstaller& transfer)
    {
        transfer.onBytesWritten(transfer.m_activeGeneration, transfer.m_socket, 4);
    }
    static QTimer& timeout(WaveformInstaller& transfer) { return transfer.m_idleTimeout; }
    static auto identity(const QString& path)
    {
        const auto package = WaveformInstaller::preparePackage(path, WaveformInstaller::PackageKind::Docker,
                                                                QFileInfo(path).size());
        return qMakePair(package.waveformName, package.waveformVersion);
    }
    static int budgetMs(qint64 bytes) { return WaveformInstaller::operationBudgetMs(bytes); }
};
class FirmwareUploaderTestAccess {
public:
    static void acknowledge(FirmwareUploader& transfer)
    {
        transfer.beginOperation(QByteArray(4, 'x'), QStringLiteral("test.ssdr"));
        const auto generation = transfer.m_generation;
        transfer.startSending(generation, [](const char*, qint64 size) { return size; });
        transfer.acknowledgeBytes(generation, 4);
    }
};
class ProfileTransferTestAccess {
public:
    static void progress(ProfileTransfer& transfer)
    {
        transfer.begin(ProfileTransfer::Operation::ImportDatabase, ProfileTransfer::Phase::UploadImport);
        transfer.connectUploadSocket(42607);
    }
};
class DvkWavTransferTestAccess {
public:
    static void enable(DvkWavTransfer& transfer, DvkModel& dvk)
    {
        transfer.m_dvk = &dvk;
        transfer.m_transferRequester = [](const FileTransferRequest&, FileTransferCompletion) {};
    }
    static void replace(DvkWavTransfer& transfer)
    {
        transfer.begin(DvkWavTransfer::Upload, 2);
        transfer.m_uploadData = QByteArray("replacement");
        transfer.m_client = new QTcpSocket(&transfer);
    }
    static QByteArray payload(const DvkWavTransfer& transfer) { return transfer.m_uploadData; }
    static QTcpSocket* socket(const DvkWavTransfer& transfer) { return transfer.m_client; }
};
} // namespace AetherSDR

using namespace AetherSDR;
class TransferLifecycleTest final : public QObject {
    Q_OBJECT
private slots:
    void waveformProgressCanDestroyOrCancel()
    {
        auto owned = std::make_unique<WaveformInstaller>(nullptr);
        QPointer<WaveformInstaller> transfer(owned.get());
        connect(transfer, &WaveformInstaller::progressChanged, this, [&] { owned.reset(); });
        WaveformInstallerTestAccess::queue(*transfer, {}, {});
        WaveformInstallerTestAccess::acknowledge(*transfer);
        QVERIFY(transfer.isNull());

        WaveformInstaller cancelled(nullptr);
        QSignalSpy done(&cancelled, &WaveformInstaller::finished);
        connect(&cancelled, &WaveformInstaller::progressChanged, &cancelled, &WaveformInstaller::cancel);
        WaveformInstallerTestAccess::queue(cancelled, {}, {});
        WaveformInstallerTestAccess::acknowledge(cancelled);
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.at(0).at(0).toBool(), false);
        QVERIFY(!cancelled.isInstalling());
    }

    void dockerIdentityFromBundledImage()
    {
        const QString path = QFINDTESTDATA("../resources/waveforms/AetherGPS.tar.gz");
        QVERIFY(!path.isEmpty());
        const auto identity = WaveformInstallerTestAccess::identity(path);
        QCOMPARE(identity.first, QStringLiteral("AetherGPS"));
        QCOMPARE(identity.second, QString::fromLatin1(AetherGpsPackage::kVersion));
    }

    void dockerUploadTimesOutWithoutMatchingStatus()
    {
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        const auto status = [&model](const QString& suffix) {
            RadioSetupControlTestAccess::line(model, QStringLiteral("S0|waveform container ") + suffix);
        };
        status(QStringLiteral("name=shim version=0.5.3"));
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("shim"), QStringLiteral("0.5.3"));
        WaveformInstallerTestAccess::acknowledge(transfer);
        QVERIFY(transfer.isInstalling());
        QVERIFY(WaveformInstaller::anyInstalling());
        QCOMPARE(done.size(), 0);
        status(QStringLiteral("name=other version=0.5.3"));
        status(QStringLiteral("name=shim version=0.5.2"));
        status(QStringLiteral("name=shim removed"));
        QCOMPARE(done.size(), 0);
        QTimer& timeout = WaveformInstallerTestAccess::timeout(transfer);
        QCOMPARE(timeout.interval(), 30'000);
        timeout.start(0);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), false);
        QVERIFY(done.first().at(1).toString().contains(QStringLiteral("did not confirm")));
        QVERIFY(!transfer.isInstalling());
        status(QStringLiteral("name=shim version=0.5.3"));
        QCOMPARE(done.size(), 1);
    }

    void dockerUploadAcceptsFreshMatchingStatus_data()
    {
        QTest::addColumn<bool>("statusBeforeAcknowledgment");
        QTest::newRow("after-bytes-written") << false;
        QTest::newRow("before-bytes-written") << true;
    }

    void dockerUploadAcceptsFreshMatchingStatus()
    {
        QFETCH(bool, statusBeforeAcknowledgment);
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        QSignalSpy listChanged(&model.flexWaveformModel(), &FlexWaveformModel::waveformsChanged);
        const auto status = [&model] {
            RadioSetupControlTestAccess::line(model, QStringLiteral("S0|waveform container name=shim version=0.5.3"));
        };
        status();
        QCOMPARE(listChanged.size(), 1);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("shim"), QStringLiteral("0.5.3"));
        if (statusBeforeAcknowledgment) {
            status();
        }
        QCOMPARE(done.size(), 0);
        WaveformInstallerTestAccess::acknowledge(transfer);
        if (!statusBeforeAcknowledgment) {
            QCOMPARE(done.size(), 0);
            status();
        }
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), true);
        QCOMPARE(listChanged.size(), 1);
        QVERIFY(!transfer.isInstalling());
    }

    void dockerConfirmationRetiresWithRadioSession()
    {
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("shim"), QStringLiteral("0.5.3"));
        WaveformInstallerTestAccess::acknowledge(transfer);
        QVERIFY(transfer.isInstalling());
        RadioSetupControlTestAccess::replaceConnectionGeneration(model);
        emit model.connectionStateChanged(false);
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), false);
        QVERIFY(done.first().at(1).toString().contains(QStringLiteral("Original radio session ended")));
        QVERIFY(!transfer.isInstalling());
        RadioSetupControlTestAccess::line(model, QStringLiteral("S0|waveform container name=shim version=0.5.3"));
        QCOMPARE(done.size(), 1);
    }
    // A large image on a slow uplink gets time in proportion to its size, up
    // to the transfer reservation's two-hour ceiling.
    void waveformBudgetScalesWithSize()
    {
        QCOMPARE(WaveformInstallerTestAccess::budgetMs(4), 30 * 60 * 1000);
        QCOMPARE(WaveformInstallerTestAccess::budgetMs(200LL * 1024 * 1024), 3200 * 1000);
        QCOMPARE(WaveformInstallerTestAccess::budgetMs(500LL * 1024 * 1024), 2 * 60 * 60 * 1000);
    }
    void firmwareProgressCanDestroy()
    {
        auto owned = std::make_unique<FirmwareUploader>(nullptr);
        QPointer<FirmwareUploader> transfer(owned.get());
        connect(transfer, &FirmwareUploader::progressChanged, this, [&] { owned.reset(); });
        FirmwareUploaderTestAccess::acknowledge(*transfer);
        QVERIFY(transfer.isNull());
    }
    void profileProgressCanDestroy()
    {
        auto owned = std::make_unique<ProfileTransfer>(nullptr);
        QPointer<ProfileTransfer> transfer(owned.get());
        connect(transfer, &ProfileTransfer::progress, this, [&] { owned.reset(); });
        ProfileTransferTestAccess::progress(*transfer);
        QVERIFY(transfer.isNull());
    }
    void dvkAdmissionCanDestroyAtStart()
    {
        DvkModel dvk(nullptr);
        auto owned = std::make_unique<DvkWavTransfer>(nullptr);
        QPointer<DvkWavTransfer> transfer(owned.get());
        DvkWavTransferTestAccess::enable(*transfer, dvk);
        connect(&dvk, &DvkModel::admissionChanged, this, [&] {
            if (transfer && !dvk.canStartOperation()) { owned.reset(); }
        });
        transfer->download(1, QStringLiteral("unused.wav"));
        QVERIFY(transfer.isNull());
    }
    void dvkAdmissionCanStartReplacementAfterCleanup()
    {
        DvkModel dvk(nullptr);
        DvkWavTransfer transfer(nullptr);
        DvkWavTransferTestAccess::enable(transfer, dvk);
        transfer.download(1, QStringLiteral("unused.wav"));
        bool replaced = false;
        const auto connection = connect(&dvk, &DvkModel::admissionChanged, this, [&] {
            if (dvk.canStartOperation() && !replaced) {
                replaced = true;
                DvkWavTransferTestAccess::replace(transfer);
            }
        });
        transfer.cancel();
        QVERIFY(replaced);
        QVERIFY(transfer.isTransferring());
        QCOMPARE(DvkWavTransferTestAccess::payload(transfer), QByteArray("replacement"));
        QVERIFY(DvkWavTransferTestAccess::socket(transfer));
        disconnect(connection);
        transfer.cancel();
    }
};
int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-transfer-lifecycle-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    TransferLifecycleTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "transfer_lifecycle_test.moc"
