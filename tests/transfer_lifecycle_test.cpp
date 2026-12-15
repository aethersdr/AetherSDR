#include "RadioSetupControlFixture.h"
#include "TestSettingsProfile.h"
#include "core/AetherGpsPackage.h"
#include "core/DvkWavTransfer.h"
#include "core/FirmwareUploader.h"
#include "core/ProfileTransfer.h"
#include "core/WaveformInstaller.h"
#include "models/DvkModel.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <cstring>
#include <memory>
#include <utility>

// Only inert socket objects are used; no test connects, binds, or listens.
namespace AetherSDR {
class WaveformInstallerTestAccess {
public:
    static void queue(WaveformInstaller& transfer, const QString& name, const QString& version,
                      qint64 queued = 4)
    {
        transfer.m_session = transfer.m_model ? transfer.m_model->controlSession() : RadioControlSession{};
        transfer.m_waveformName = name;
        transfer.m_waveformVersion = version;
        transfer.m_fileData = QByteArray(4, 'x');
        transfer.m_activeGeneration = transfer.m_uploadState.begin(4);
        transfer.m_socket = new QTcpSocket(&transfer);
        transfer.snapshotWaveforms();
        transfer.m_uploadState.recordQueued(transfer.m_activeGeneration, queued, queued);
    }
    static void legacy(WaveformInstaller& transfer)
    {
        transfer.m_packageKind = WaveformInstaller::PackageKind::Legacy;
    }
    static void queueRest(WaveformInstaller& transfer)
    {
        const qint64 rest = transfer.m_uploadState.totalBytes() - transfer.m_uploadState.queuedBytes();
        transfer.m_uploadState.recordQueued(transfer.m_activeGeneration, rest, rest);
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
    static auto legacyIdentity(const QString& path)
    {
        const auto package = WaveformInstaller::preparePackage(path, WaveformInstaller::PackageKind::Legacy,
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

namespace {

QByteArray tarEntry(const QString& name, const QByteArray& data)
{
    QByteArray header(512, '\0');
    const QByteArray path = name.toLatin1();
    std::memcpy(header.data(), path.constData(), qMin<qsizetype>(path.size(), 100));
    std::memcpy(header.data() + 100, "0000644", 7);
    std::memcpy(header.data() + 108, "0000000", 7);
    std::memcpy(header.data() + 116, "0000000", 7);
    std::memcpy(header.data() + 124, QByteArray::number(data.size(), 8).rightJustified(11, '0').constData(), 11);
    std::memcpy(header.data() + 136, "00000000000", 11);
    header[156] = '0';
    std::memcpy(header.data() + 257, "ustar", 5);
    std::memcpy(header.data() + 263, "00", 2);
    std::memset(header.data() + 148, ' ', 8);
    quint32 sum = 0;
    for (const char c : std::as_const(header)) {
        sum += quint8(c);
    }
    std::memcpy(header.data() + 148, QByteArray::number(sum, 8).rightJustified(6, '0').constData(), 6);
    header[154] = '\0';
    return header + data + QByteArray((512 - data.size() % 512) % 512, '\0');
}

QByteArray tarArchive(const QList<std::pair<QString, QByteArray>>& entries, bool endBlocks = true)
{
    QByteArray tar;
    for (const auto& [name, data] : entries) {
        tar += tarEntry(name, data);
    }
    return endBlocks ? tar + QByteArray(1024, '\0') : tar;
}

quint32 crc32Of(const QByteArray& data)
{
    quint32 crc = 0xffffffffU;
    for (const char c : data) {
        crc ^= quint8(c);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

// One gzip member made of stored deflate blocks (RFC 1951 section 3.2.4).
QByteArray gzipMember(const QByteArray& data)
{
    QByteArray out("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\xff", 10);
    const auto le = [&out](quint32 value, int bytes) {
        for (int i = 0; i < bytes; ++i) {
            out.append(char((value >> (8 * i)) & 0xffU));
        }
    };
    qsizetype offset = 0;
    do {
        const quint16 length = quint16(qMin<qsizetype>(data.size() - offset, 65535));
        out.append(char(offset + length == data.size() ? 1 : 0));
        le(length, 2);
        le(quint16(~length), 2);
        out.append(data.mid(offset, length));
        offset += length;
    } while (offset < data.size());
    le(crc32Of(data), 4);
    le(quint32(data.size()), 4);
    return out;
}

QByteArray compactJson(const QJsonObject& object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString sha256Hex(const QByteArray& blob)
{
    return QString::fromLatin1(QCryptographicHash::hash(blob, QCryptographicHash::Sha256).toHex());
}

QString blobPath(const QByteArray& blob)
{
    return QStringLiteral("blobs/sha256/") + sha256Hex(blob);
}

QJsonObject descriptorOf(const QByteArray& blob, const QString& mediaType)
{
    return {{QStringLiteral("mediaType"), mediaType},
            {QStringLiteral("digest"), QStringLiteral("sha256:") + sha256Hex(blob)},
            {QStringLiteral("size"), qint64(blob.size())}};
}

QJsonObject waveformLabels()
{
    return {{QStringLiteral("com.flexradio.waveform.name"), QStringLiteral("probe")},
            {QStringLiteral("com.flexradio.waveform.version"), QStringLiteral("1.2.3")}};
}

QByteArray imageConfig(const QJsonObject& labels)
{
    return compactJson({{QStringLiteral("architecture"), QStringLiteral("arm64")},
                        {QStringLiteral("os"), QStringLiteral("linux")},
                        {QStringLiteral("config"), QJsonObject{{QStringLiteral("Labels"), labels}}}});
}

// An OCI image layout. A buildx attestation is an image manifest whose
// config has no labels; a multi-platform or attested build nests an index.
QList<std::pair<QString, QByteArray>> ociImage(const QJsonObject& labels, bool attestation, bool nested,
                                               bool missingPlatform = false)
{
    const QString manifestType = QStringLiteral("application/vnd.oci.image.manifest.v1+json");
    const QString configType = QStringLiteral("application/vnd.oci.image.config.v1+json");
    const QString indexType = QStringLiteral("application/vnd.oci.image.index.v1+json");
    const auto manifestFor = [&](const QByteArray& config) {
        return compactJson({{QStringLiteral("schemaVersion"), 2},
                            {QStringLiteral("mediaType"), manifestType},
                            {QStringLiteral("config"), descriptorOf(config, configType)},
                            {QStringLiteral("layers"), QJsonArray{}}});
    };
    const QByteArray config = imageConfig(labels);
    const QByteArray manifest = manifestFor(config);
    const QByteArray attestationConfig = imageConfig({});
    const QByteArray attestationManifest = manifestFor(attestationConfig);
    QList<std::pair<QString, QByteArray>> entries{{blobPath(config), config},
                                                  {blobPath(manifest), manifest},
                                                  {blobPath(attestationConfig), attestationConfig},
                                                  {blobPath(attestationManifest), attestationManifest}};
    QJsonArray manifests{descriptorOf(manifest, manifestType)};
    if (attestation) {
        QJsonObject descriptor = descriptorOf(attestationManifest, manifestType);
        descriptor.insert(QStringLiteral("annotations"),
                          QJsonObject{{QStringLiteral("vnd.docker.reference.type"),
                                       QStringLiteral("attestation-manifest")}});
        manifests.append(descriptor);
    }
    if (missingPlatform) {
        // Listed in the index, but its manifest blob is not in the archive.
        QJsonObject descriptor = descriptorOf(QByteArrayLiteral("absent amd64 manifest"), manifestType);
        descriptor.insert(QStringLiteral("platform"), QJsonObject{{QStringLiteral("architecture"), QStringLiteral("amd64")},
                                                                  {QStringLiteral("os"), QStringLiteral("linux")}});
        manifests.prepend(descriptor);
    }
    if (nested) {
        const QByteArray index = compactJson({{QStringLiteral("schemaVersion"), 2},
                                              {QStringLiteral("mediaType"), indexType},
                                              {QStringLiteral("manifests"), manifests}});
        entries.append({blobPath(index), index});
        manifests = QJsonArray{descriptorOf(index, indexType)};
    }
    entries.append({QStringLiteral("index.json"),
                    compactJson({{QStringLiteral("schemaVersion"), 2}, {QStringLiteral("manifests"), manifests}})});
    entries.append({QStringLiteral("oci-layout"), QByteArray(R"({"imageLayoutVersion":"1.0.0"})")});
    return entries;
}

// A classic docker save: manifest.json names the config file.
QList<std::pair<QString, QByteArray>> dockerSaveImage(const QJsonObject& labels)
{
    const QByteArray config = imageConfig(labels);
    const QString configName = sha256Hex(config) + QStringLiteral(".json");
    const QJsonObject image{{QStringLiteral("Config"), configName},
                            {QStringLiteral("RepoTags"), QJsonArray{QStringLiteral("probe:1.2.3")}},
                            {QStringLiteral("Layers"), QJsonArray{}}};
    return {{configName, config},
            {QStringLiteral("manifest.json"), QJsonDocument(QJsonArray{image}).toJson(QJsonDocument::Compact)}};
}

// The radio's legacy list: "<name> <version>" items, each sent as name DEL version.
QString installedList(const QStringList& entries)
{
    QStringList items;
    for (const QString& entry : entries) {
        items.append(QString(entry).replace(QLatin1Char(' '), QChar(0x7f)));
    }
    return QStringLiteral("S0|waveform installed_list=") + items.join(QLatin1Char(','));
}

} // namespace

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

    void dockerIdentityFromArchiveLayouts_data()
    {
        QTest::addColumn<QByteArray>("archive");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("version");
        const QString name = QStringLiteral("probe");
        const QString version = QStringLiteral("1.2.3");
        const QByteArray oci = tarArchive(ociImage(waveformLabels(), false, false));
        QTest::newRow("oci") << oci << name << version;
        QTest::newRow("oci-gzip") << gzipMember(oci) << name << version;
        QTest::newRow("oci-attestation-beside-image")
            << tarArchive(ociImage(waveformLabels(), true, false)) << name << version;
        QTest::newRow("oci-nested-index")
            << gzipMember(tarArchive(ociImage(waveformLabels(), true, true))) << name << version;
        QTest::newRow("oci-nested-index-missing-platform")
            << tarArchive(ociImage(waveformLabels(), true, true, true)) << name << version;
        QTest::newRow("docker-save") << tarArchive(dockerSaveImage(waveformLabels())) << name << version;
        QTest::newRow("no-end-of-archive-blocks")
            << gzipMember(tarArchive(ociImage(waveformLabels(), false, false), false)) << name << version;
        const qsizetype split = oci.size() / 2 + 7;
        QTest::newRow("gzip-members") << gzipMember(oci.left(split)) + gzipMember(oci.mid(split))
                                      << name << version;
        QTest::newRow("unlabelled") << tarArchive(ociImage({}, false, false)) << QString() << QString();
        const QByteArray open = tarArchive(ociImage(waveformLabels(), false, false), false);
        QTest::newRow("truncated") << open.left(open.size() - 100) << QString() << QString();
        QTest::newRow("gzip-without-trailer") << gzipMember(open).chopped(8) << QString() << QString();
    }

    void dockerIdentityFromArchiveLayouts()
    {
        QFETCH(QByteArray, archive);
        QFETCH(QString, name);
        QFETCH(QString, version);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath(QStringLiteral("image.tar")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(archive), archive.size());
        file.close();
        const auto identity = WaveformInstallerTestAccess::identity(file.fileName());
        QCOMPARE(identity.first, name);
        QCOMPARE(identity.second, version);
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
        status(QStringLiteral("name=shim version=0.5.3 removed"));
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

    void dockerUploadKeepsWaveformAlreadyOnRadio_data()
    {
        QTest::addColumn<QString>("listed");
        QTest::addColumn<bool>("kept");
        QTest::newRow("same-version") << QStringLiteral("name=shim version=0.5.3") << true;
        QTest::newRow("other-version") << QStringLiteral("name=shim version=0.5.2") << false;
        QTest::newRow("other-waveform") << QStringLiteral("name=other version=0.5.3") << false;
    }

    // A re-upload of what the radio already runs deploys nothing and sends no
    // status; the radio's list at the timeout tells it from a failed start.
    void dockerUploadKeepsWaveformAlreadyOnRadio()
    {
        QFETCH(QString, listed);
        QFETCH(bool, kept);
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        RadioSetupControlTestAccess::line(model, QStringLiteral("S0|waveform container ") + listed);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("shim"), QStringLiteral("0.5.3"));
        WaveformInstallerTestAccess::acknowledge(transfer);
        QVERIFY(transfer.isInstalling());
        QCOMPARE(done.size(), 0);
        WaveformInstallerTestAccess::timeout(transfer).start(0);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), kept);
        QCOMPARE(done.first().at(1).toString(), kept
            ? QStringLiteral("shim 0.5.3 is already on the radio, which kept it instead of deploying the upload again.")
            : QStringLiteral("The waveform image was sent, but the radio did not confirm that it started shim. "
                             "An image of the same name and version may already be on the radio."));
        QVERIFY(!transfer.isInstalling());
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

    void dockerStatusDuringUploadIsNotConfirmation()
    {
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("shim"), QStringLiteral("0.5.3"), 2);
        RadioSetupControlTestAccess::line(model, QStringLiteral("S0|waveform container name=shim version=0.5.3"));
        WaveformInstallerTestAccess::queueRest(transfer);
        WaveformInstallerTestAccess::acknowledge(transfer);
        QCOMPARE(done.size(), 0);
        QVERIFY(transfer.isInstalling());
        transfer.cancel();
    }

    void dockerCancelWhileConfirmingSaysImageWasSent()
    {
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("shim"), QStringLiteral("0.5.3"));
        WaveformInstallerTestAccess::acknowledge(transfer);
        QVERIFY(transfer.isInstalling());
        transfer.cancel();
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), false);
        QVERIFY(done.first().at(1).toString().contains(QStringLiteral("already sent")));
        QVERIFY(!transfer.isInstalling());
    }

    void dockerUnreadableImageConfirmsOnNewContainer_data()
    {
        QTest::addColumn<QString>("fresh");
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("beforeAcknowledgment");
        QTest::newRow("new-container") << QStringLiteral("name=fresh version=2.0") << QStringLiteral("fresh") << false;
        QTest::newRow("version-changed") << QStringLiteral("name=other version=1.1") << QStringLiteral("other")
                                         << false;
        QTest::newRow("before-bytes-written") << QStringLiteral("name=fresh version=2.0") << QStringLiteral("fresh")
                                              << true;
    }

    // No waveform name could be read from the package: a container the radio
    // did not already report at that version confirms the upload.
    void dockerUnreadableImageConfirmsOnNewContainer()
    {
        QFETCH(QString, fresh);
        QFETCH(QString, name);
        QFETCH(bool, beforeAcknowledgment);
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        const auto status = [&model](const QString& suffix) {
            RadioSetupControlTestAccess::line(model, QStringLiteral("S0|waveform container ") + suffix);
        };
        status(QStringLiteral("name=other version=1.0"));
        WaveformInstallerTestAccess::queue(transfer, {}, {}, 2);
        status(QStringLiteral("name=late version=3.0"));
        WaveformInstallerTestAccess::queueRest(transfer);
        status(QStringLiteral("name=other version=1.0"));
        status(QStringLiteral("name=late version=3.0"));
        status(QStringLiteral("name=fresh version=2.0 removed"));
        if (beforeAcknowledgment) {
            status(fresh);
        }
        QCOMPARE(done.size(), 0);
        WaveformInstallerTestAccess::acknowledge(transfer);
        if (!beforeAcknowledgment) {
            QCOMPARE(done.size(), 0);
            QVERIFY(transfer.isInstalling());
            status(fresh);
        }
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), true);
        QCOMPARE(done.first().at(1).toString(),
                 QStringLiteral("The radio reported that %1 started. AetherSDR couldn't read the waveform's name "
                                "from the package, so it took %1 to be this upload.").arg(name));
        QVERIFY(!transfer.isInstalling());
    }

    void dockerUnreadableImageTimesOut()
    {
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        RadioSetupControlTestAccess::line(model, QStringLiteral("S0|waveform container name=other version=1.0"));
        WaveformInstallerTestAccess::queue(transfer, {}, {});
        WaveformInstallerTestAccess::acknowledge(transfer);
        QVERIFY(transfer.isInstalling());
        RadioSetupControlTestAccess::line(model, QStringLiteral("S0|waveform container name=other version=1.0"));
        QCOMPARE(done.size(), 0);
        WaveformInstallerTestAccess::timeout(transfer).start(0);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), false);
        QVERIFY(done.first().at(1).toString().contains(QStringLiteral("could not read the waveform's name")));
    }

    void legacyUploadConfirmsWhenListed_data()
    {
        QTest::addColumn<QStringList>("before");
        QTest::addColumn<QStringList>("after");
        QTest::addColumn<bool>("beforeAcknowledgment");
        QTest::newRow("new") << QStringList{QStringLiteral("Other 1.0")}
                             << QStringList{QStringLiteral("Other 1.0"), QStringLiteral("AetherGPS 0.1.1")} << false;
        QTest::newRow("upgrade") << QStringList{QStringLiteral("AetherGPS 0.1.0")}
                                 << QStringList{QStringLiteral("AetherGPS 0.1.1")} << false;
        QTest::newRow("same-version") << QStringList{QStringLiteral("AetherGPS 0.1.1")}
                                      << QStringList{QStringLiteral("AetherGPS 0.1.1")} << false;
        QTest::newRow("before-bytes-written") << QStringList{}
                                              << QStringList{QStringLiteral("AetherGPS 0.1.1")} << true;
        QTest::newRow("listed-in-another-form") << QStringList{QStringLiteral("AetherGPS 0.1.0")}
                                                << QStringList{QStringLiteral("AetherGPS 0.1.1.0")} << false;
        QTest::newRow("same-version-v-prefixed") << QStringList{QStringLiteral("AetherGPS v0.1.1")}
                                                 << QStringList{QStringLiteral("AetherGPS v0.1.1")} << false;
    }

    // A legacy install has no container status; the radio's installed list,
    // sent after the upload, confirms it.
    void legacyUploadConfirmsWhenListed()
    {
        QFETCH(QStringList, before);
        QFETCH(QStringList, after);
        QFETCH(bool, beforeAcknowledgment);
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        RadioSetupControlTestAccess::line(model, installedList(before));
        WaveformInstallerTestAccess::legacy(transfer);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("AetherGPS"), QStringLiteral("0.1.1"));
        if (beforeAcknowledgment) {
            RadioSetupControlTestAccess::line(model, installedList(after));
        }
        QCOMPARE(done.size(), 0);
        WaveformInstallerTestAccess::acknowledge(transfer);
        if (!beforeAcknowledgment) {
            QCOMPARE(done.size(), 0);
            QVERIFY(transfer.isInstalling());
            RadioSetupControlTestAccess::line(model, installedList(after));
        }
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), true);
        QCOMPARE(done.first().at(1).toString(), QStringLiteral("The radio listed AetherGPS as installed."));
        QVERIFY(!transfer.isInstalling());
    }

    void legacyUploadNotListedTimesOut_data()
    {
        QTest::addColumn<QString>("last");
        QTest::addColumn<QString>("message");
        QTest::newRow("not-listed") << QStringLiteral("Other 1.0") << QStringLiteral(
            "The waveform package was sent, but the radio did not list AetherGPS as installed.");
        QTest::newRow("older-version") << QStringLiteral("AetherGPS 0.1.0") << QStringLiteral(
            "The waveform package was sent, but the radio still lists AetherGPS 0.1.0.");
    }

    void legacyUploadNotListedTimesOut()
    {
        QFETCH(QString, last);
        QFETCH(QString, message);
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        RadioSetupControlTestAccess::line(model, installedList({QStringLiteral("Other 1.0")}));
        WaveformInstallerTestAccess::legacy(transfer);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("AetherGPS"), QStringLiteral("0.1.1"), 2);
        RadioSetupControlTestAccess::line(model, installedList({QStringLiteral("AetherGPS 0.1.0")}));
        WaveformInstallerTestAccess::queueRest(transfer);
        WaveformInstallerTestAccess::acknowledge(transfer);
        QVERIFY(transfer.isInstalling());
        RadioSetupControlTestAccess::line(model, installedList({QStringLiteral("AetherGPS 0.1.0")}));
        RadioSetupControlTestAccess::line(model, installedList({last}));
        QCOMPARE(done.size(), 0);
        QTimer& timeout = WaveformInstallerTestAccess::timeout(transfer);
        QCOMPARE(timeout.interval(), 30'000);
        timeout.start(0);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), false);
        QCOMPARE(done.first().at(1).toString(), message);
        QVERIFY(!transfer.isInstalling());
    }

    void legacyUploadKeepsWaveformAlreadyListed_data()
    {
        QTest::addColumn<QString>("version");
        QTest::newRow("plain") << QStringLiteral("0.1.1");
        QTest::newRow("v-prefixed") << QStringLiteral("v0.1.1");
    }

    void legacyUploadKeepsWaveformAlreadyListed()
    {
        QFETCH(QString, version);
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        RadioSetupControlTestAccess::line(model, installedList({QStringLiteral("AetherGPS ") + version}));
        WaveformInstallerTestAccess::legacy(transfer);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("AetherGPS"), QStringLiteral("0.1.1"));
        WaveformInstallerTestAccess::acknowledge(transfer);
        QVERIFY(transfer.isInstalling());
        WaveformInstallerTestAccess::timeout(transfer).start(0);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), true);
        QCOMPARE(done.first().at(1).toString(),
                 QStringLiteral("AetherGPS %1 was already on the radio's installed list, and still is.").arg(version));
    }

    void legacyCancelWhileWaitingSaysPackageWasSent()
    {
        RadioModel model;
        installRadioSetupBackend(model);
        WaveformInstaller transfer(&model);
        QSignalSpy done(&transfer, &WaveformInstaller::finished);
        WaveformInstallerTestAccess::legacy(transfer);
        WaveformInstallerTestAccess::queue(transfer, QStringLiteral("AetherGPS"), QStringLiteral("0.1.1"));
        WaveformInstallerTestAccess::acknowledge(transfer);
        QVERIFY(transfer.isInstalling());
        transfer.cancel();
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first().at(0).toBool(), false);
        QVERIFY(done.first().at(1).toString().contains(QStringLiteral("may still install AetherGPS")));
    }

    void legacyPackageIdentity()
    {
        const QString path = QFINDTESTDATA("../resources/waveforms/AetherGPS.ssdr_waveform");
        QVERIFY(!path.isEmpty());
        const auto package = WaveformInstallerTestAccess::legacyIdentity(path);
        QCOMPARE(package.first, QStringLiteral("AetherGPS"));
        QCOMPARE(package.second, QString::fromLatin1(AetherGpsPackage::kVersion));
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
