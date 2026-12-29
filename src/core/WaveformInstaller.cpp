#include "WaveformInstaller.h"
#include "core/backends/FileTransferOperation.h"

#include "LegacyWaveformPackage.h"
#include "LogManager.h"
#include "../models/RadioModel.h"

#include <QByteArrayView>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <array>
#include <cstring>
#include <utility>
#include <zlib.h>

namespace AetherSDR {

namespace {

QString installerText(const char* source)
{
    return QCoreApplication::translate("WaveformInstaller", source);
}

QList<const WaveformInstaller*>& liveInstallers()
{
    static QList<const WaveformInstaller*> list;
    return list;
}

// The radio has listed a legacy package's header Version with a leading "v"
// (docs/architecture/digital-voice-thumbdv-waveform.md, live findings).
QString withoutVersionPrefix(const QString& version)
{
    return version.startsWith(QLatin1Char('v'), Qt::CaseInsensitive) ? version.mid(1) : version;
}

struct ContainerIdentity {
    QString name;
    QString version;
    bool operator==(const ContainerIdentity&) const = default;
};

constexpr qsizetype kTarBlock = 512;
constexpr qint64 kMaxArchiveBytes = 2LL * 1024 * 1024 * 1024;
constexpr qsizetype kMaxMetadataEntry = 256 * 1024;
constexpr qsizetype kMaxMetadataBytes = 8 * 1024 * 1024;

// Only read archive metadata into memory. Inflating a layer must not allocate
// space proportional to its uncompressed size.
class ImageArchiveReader {
public:
    ImageArchiveReader(const QByteArray& data, bool gzip) : m_data(data), m_gzip(gzip)
    {
        if (m_gzip) {
            m_stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.constData()));
            m_stream.avail_in = static_cast<uInt>(data.size());
            m_initialized = inflateInit2(&m_stream, MAX_WBITS + 16) == Z_OK;
        }
    }

    ~ImageArchiveReader()
    {
        if (m_initialized) {
            inflateEnd(&m_stream);
        }
    }

    ImageArchiveReader(const ImageArchiveReader&) = delete;
    ImageArchiveReader& operator=(const ImageArchiveReader&) = delete;

    bool read(qint64 size, char* destination = nullptr)
    {
        if (size < 0 || size > kMaxArchiveBytes - m_position) {
            return false;
        }
        if (!m_gzip) {
            if (size > m_data.size() - m_position) {
                return false;
            }
            if (destination) {
                std::memcpy(destination, m_data.constData() + m_position, size);
            }
            m_position += size;
            return true;
        }
        if (!m_initialized) {
            return false;
        }
        std::array<Bytef, 32 * 1024> scratch;
        while (size > 0) {
            if (m_memberEnded) {
                // Concatenated gzip members are one stream (RFC 1952 section 2.2).
                if (m_stream.avail_in == 0 || inflateReset(&m_stream) != Z_OK) {
                    return false;
                }
                m_memberEnded = false;
            }
            const uInt count = static_cast<uInt>(qMin<qint64>(size, scratch.size()));
            m_stream.next_out = destination ? reinterpret_cast<Bytef*>(destination) : scratch.data();
            m_stream.avail_out = count;
            const int status = inflate(&m_stream, Z_NO_FLUSH);
            const uInt produced = count - m_stream.avail_out;
            if (status == Z_STREAM_END) {
                m_memberEnded = true;
            } else if (status != Z_OK || produced == 0) {
                return false;
            }
            size -= produced;
            m_position += produced;
            if (destination) {
                destination += produced;
            }
        }
        return true;
    }

    bool atEnd() const
    {
        return m_gzip ? m_initialized && m_memberEnded && m_stream.avail_in == 0
                      : m_position == m_data.size();
    }

private:
    const QByteArray& m_data;
    const bool m_gzip;
    bool m_initialized{false};
    bool m_memberEnded{false};
    qint64 m_position{0};
    z_stream m_stream{};
};

QHash<QString, QByteArray> imageMetadata(const QByteArray& data, bool gzip)
{
    ImageArchiveReader archive(data, gzip);
    QHash<QString, QByteArray> files;
    qsizetype metadataBytes = 0;
    std::array<char, kTarBlock> block;
    while (archive.read(kTarBlock, block.data())) {
        const QByteArrayView header(block.data(), block.size());
        if (header.count('\0') == kTarBlock) {
            return files;
        }
        quint32 checksum = 0;
        for (int i = 0; i < kTarBlock; ++i) {
            checksum += i >= 148 && i < 156 ? quint32(' ') : quint32(quint8(header[i]));
        }
        bool ok = false;
        const quint32 stored = header.mid(148, 8).toByteArray().replace('\0', "").trimmed().toUInt(&ok, 8);
        if (!ok || checksum != stored) {
            return {};
        }
        const qint64 size = header.mid(124, 12).toByteArray().replace('\0', "").trimmed().toLongLong(&ok, 8);
        if (!ok || size < 0 || size > kMaxArchiveBytes) {
            return {};
        }
        QString name = QString::fromLatin1(block.data(), qstrnlen(block.data(), 100));
        const QString prefix = QString::fromLatin1(block.data() + 345, qstrnlen(block.data() + 345, 155));
        if (!prefix.isEmpty() && header.mid(257, 6) == QByteArrayView("ustar\0", 6)) {
            name.prepend(prefix + QLatin1Char('/'));
        }
        if (name.startsWith(QLatin1String("./"))) {
            name.remove(0, 2);
        }
        const char type = header[156];
        const bool isMetadata = (type == '0' || type == '\0') && size <= kMaxMetadataEntry
            && (name.endsWith(QLatin1String(".json")) || name.startsWith(QLatin1String("blobs/sha256/")));
        if (isMetadata) {
            if (metadataBytes + size > kMaxMetadataBytes || files.contains(name) || files.size() >= 1024) {
                return {};
            }
            QByteArray bytes(size, Qt::Uninitialized);
            if (!archive.read(size, bytes.data())) {
                return {};
            }
            metadataBytes += size;
            files.insert(name, std::move(bytes));
        } else if (!archive.read(size)) {
            return {};
        }
        if (!archive.read((kTarBlock - size % kTarBlock) % kTarBlock)) {
            return {};
        }
    }
    // Some writers omit the end-of-archive blocks; running out of data at a
    // header boundary is still a complete archive.
    return archive.atEnd() ? files : QHash<QString, QByteArray>{};
}

QString ociBlobPath(const QJsonValue& descriptor)
{
    const QString digest = descriptor.toObject().value(QStringLiteral("digest")).toString();
    if (!digest.startsWith(QLatin1String("sha256:")) || digest.size() != 71) {
        return {};
    }
    const QByteArray hex = digest.mid(7).toLatin1();
    if (QByteArray::fromHex(hex).toHex() != hex) {
        return {};
    }
    return QStringLiteral("blobs/sha256/") + QString::fromLatin1(hex);
}

ContainerIdentity containerIdentity(const QByteArray& data, bool gzip)
{
    const QHash<QString, QByteArray> files = imageMetadata(data, gzip);
    QStringList configs;
    if (files.contains(QStringLiteral("manifest.json"))) {
        const QJsonArray manifest = QJsonDocument::fromJson(files.value(QStringLiteral("manifest.json"))).array();
        for (const QJsonValue& image : manifest) {
            configs.append(image.toObject().value(QStringLiteral("Config")).toString());
        }
    } else {
        const QJsonObject index = QJsonDocument::fromJson(files.value(QStringLiteral("index.json"))).object();
        QJsonArray descriptors = index.value(QStringLiteral("manifests")).toArray();
        // A multi-platform or attested build nests one image index; its
        // attestation manifests carry no waveform labels, and a save of one
        // platform can list others whose blobs it left out.
        for (int depth = 0; depth < 2 && !descriptors.isEmpty(); ++depth) {
            QJsonArray nested;
            for (const QJsonValue& descriptor : descriptors) {
                if (descriptor.toObject().value(QStringLiteral("annotations")).toObject()
                        .value(QStringLiteral("vnd.docker.reference.type")).toString()
                    == QLatin1String("attestation-manifest")) {
                    continue;
                }
                const QJsonObject blob = QJsonDocument::fromJson(files.value(ociBlobPath(descriptor))).object();
                if (blob.contains(QStringLiteral("manifests"))) {
                    for (const QJsonValue& inner : blob.value(QStringLiteral("manifests")).toArray()) {
                        nested.append(inner);
                    }
                } else if (blob.contains(QStringLiteral("config"))) {
                    configs.append(ociBlobPath(blob.value(QStringLiteral("config"))));
                }
            }
            descriptors = nested;
        }
    }

    ContainerIdentity identity;
    for (QString path : configs) {
        if (path.startsWith(QLatin1String("./"))) {
            path.remove(0, 2);
        }
        const QJsonObject config = QJsonDocument::fromJson(files.value(path)).object();
        const QJsonObject labels = config.value(QStringLiteral("config")).toObject()
            .value(QStringLiteral("Labels")).toObject();
        const ContainerIdentity candidate{
            labels.value(QStringLiteral("com.flexradio.waveform.name")).toString(),
            labels.value(QStringLiteral("com.flexradio.waveform.version")).toString()};
        if (candidate.name.isEmpty() || (!identity.name.isEmpty() && candidate != identity)) {
            return {};
        }
        identity = candidate;
    }
    return identity;
}

} // namespace

WaveformInstallActivity* WaveformInstallActivity::instance()
{
    // Never destroyed: an installer may announce its end during shutdown.
    static auto* activity = new WaveformInstallActivity;
    return activity;
}

bool WaveformInstaller::anyInstalling()
{
    for (const WaveformInstaller* installer : liveInstallers()) {
        if (installer->isInstalling()) {
            return true;
        }
    }
    return false;
}

WaveformInstaller::~WaveformInstaller()
{
    const bool wasInstalling = isInstalling();
    liveInstallers().removeAll(this);
    if (wasInstalling) {
        emit WaveformInstallActivity::instance()->changed();
    }
}

WaveformInstaller::WaveformInstaller(RadioModel* model, QObject* parent)
    : QObject(parent), m_model(model)
{
    liveInstallers().append(this);
    m_idleTimeout.setSingleShot(true);
    connect(&m_idleTimeout, &QTimer::timeout, this, [this] {
        if (!m_confirmingDeployment) {
            finishOperation(m_activeGeneration, false, tr("Waveform upload timed out while waiting for data."));
            return;
        }
        // The radio may skip a package whose name and version it already lists
        // without sending a status, so its list tells that from a failed install.
        const bool container = m_packageKind == PackageKind::Docker;
        std::optional<QString> listed;
        if (m_model && !m_waveformName.isEmpty()) {
            for (const FlexWaveformEntry& entry : m_model->flexWaveformModel().waveforms()) {
                if (entry.isContainer == container && entry.name == m_waveformName) {
                    listed = entry.version;
                    if (packageVersionMatches(entry.version)) {
                        break;
                    }
                }
            }
        }
        if (listed && packageVersionMatches(*listed)) {
            finishOperation(m_activeGeneration, true, container
                ? tr("%1 %2 is already on the radio, which kept it instead of deploying the upload again.")
                      .arg(m_waveformName, m_waveformVersion)
                : tr("%1 %2 was already on the radio's installed list, and still is.").arg(m_waveformName, *listed));
            return;
        }
        QString message;
        if (!container) {
            message = listed
                ? tr("The waveform package was sent, but the radio still lists %1 %2.").arg(m_waveformName, *listed)
                : tr("The waveform package was sent, but the radio did not list %1 as installed.")
                      .arg(m_waveformName);
        } else if (m_waveformName.isEmpty()) {
            message = tr("The waveform image was sent, but the radio did not report a new or updated waveform. "
                         "AetherSDR could not read the waveform's name from the package. An image of the same "
                         "name and version may already be on the radio.");
        } else {
            message = tr("The waveform image was sent, but the radio did not confirm that it started %1. "
                         "An image of the same name and version may already be on the radio.").arg(m_waveformName);
        }
        finishOperation(m_activeGeneration, false, message);
    });
    if (model) {
        connect(&model->flexWaveformModel(), &FlexWaveformModel::containerStatusReceived,
                this, &WaveformInstaller::observeContainer);
        connect(&model->flexWaveformModel(), &FlexWaveformModel::installedListReceived,
                this, &WaveformInstaller::observeInstalledList);
        connect(model, &RadioModel::connectionStateChanged, this, [this] {
            if (isInstalling() && !m_model->controlSessionCurrent(m_session)) {
                finishOperation(m_activeGeneration, false, tr("Original radio session ended during installation."));
            }
        });
    }
}

void WaveformInstaller::cancel()
{
    QString message = tr("Waveform installation cancelled.");
    if (m_confirmingDeployment && m_packageKind == PackageKind::Legacy) {
        message = tr("Stopped waiting. The waveform package was already sent, so the radio may still install "
                     "%1. Check the installed-waveform list.").arg(m_waveformName);
    } else if (m_confirmingDeployment) {
        message = m_waveformName.isEmpty()
            ? tr("Stopped waiting. The waveform image was already sent, so the radio may still start the "
                 "waveform. Check the installed-waveform list.")
            : tr("Stopped waiting. The waveform image was already sent, so the radio may still start %1. "
                 "Check the installed-waveform list.").arg(m_waveformName);
    }
    finishOperation(m_activeGeneration, false, message);
}

void WaveformInstaller::install(const QString& filePath, std::optional<RadioControlSession> session)
{
    installDockerWaveform(filePath, session);
}

void WaveformInstaller::installLegacyWaveform(const QString& filePath, std::optional<RadioControlSession> session)
{
    beginInstall(filePath, PackageKind::Legacy, session);
}

void WaveformInstaller::installDockerWaveform(const QString& filePath, std::optional<RadioControlSession> session)
{
    beginInstall(filePath, PackageKind::Docker, session);
}

void WaveformInstaller::installReservedLegacyWaveform(const QString& filePath, const RadioControlSession& session,
                                                      const FileTransferHandle& reservation)
{
    beginInstall(filePath, PackageKind::Legacy, session, reservation);
}

void WaveformInstaller::installReservedDockerWaveform(const QString& filePath, const RadioControlSession& session,
                                                      const FileTransferHandle& reservation)
{
    beginInstall(filePath, PackageKind::Docker, session, reservation);
}

WaveformInstaller::PackagePreparationResult WaveformInstaller::preparePackage(
    const QString& filePath,
    PackageKind kind,
    qint64 expectedSize)
{
    PackagePreparationResult result;
    const QFileInfo fileInfo(filePath);
    if (!fileInfo.exists() || !fileInfo.isFile()) {
        result.error = installerText("Waveform package no longer exists.");
        return result;
    }
    if (fileInfo.size() != expectedSize
        || expectedSize <= 0
        || expectedSize > kMaxFileBytes) {
        result.error = installerText("Waveform package changed while it was being prepared.");
        return result;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = installerText("Cannot open file: %1").arg(file.errorString());
        return result;
    }

    bool isGzip = false;
    if (kind == PackageKind::Docker) {
        const QByteArray header = file.read(262);
        isGzip = header.size() >= 2
            && static_cast<quint8>(header[0]) == 0x1fU
            && static_cast<quint8>(header[1]) == 0x8bU;
        const bool isTar = header.size() >= 262
            && header.mid(257, 5) == QByteArray("ustar", 5);
        if (!isGzip && !isTar) {
            result.error = installerText(
                "Not a valid Docker waveform image (expected a .tar.gz or tar archive)");
            return result;
        }
        if (!file.seek(0)) {
            result.error = installerText("Could not rewind the waveform package.");
            return result;
        }
    }

    QByteArray data = file.read(kMaxFileBytes + 1);
    if (data.size() != expectedSize) {
        result.error = installerText("Could not read the complete waveform package");
        return result;
    }

    if (kind == PackageKind::Legacy) {
        const LegacyWaveformPackageInfo package = inspectLegacyWaveformPackage(data);
        if (!package.valid) {
            result.error = installerText("Not a valid legacy SmartSDR waveform package: %1")
                .arg(package.error);
            return result;
        }
        result.waveformName = package.waveformName;
        result.waveformVersion = package.version;
    } else {
        const ContainerIdentity identity = containerIdentity(data, isGzip);
        result.waveformName = identity.name;
        result.waveformVersion = identity.version;
    }

    result.data = std::move(data);
    return result;
}

void WaveformInstaller::beginInstall(const QString& filePath, PackageKind kind, std::optional<RadioControlSession> session,
                                     std::optional<FileTransferHandle> reservation)
{
    const QPointer<WaveformInstaller> alive(this);
    if (isInstalling()) {
        emit finished(false, tr("Install already in progress"));
        return;
    }
    if (!m_model || !m_model->controlSessionCurrent(session.value_or(m_model->controlSession()))) {
        emit finished(false, tr("No original radio session is available for waveform installation"));
        return;
    }

    m_session = session.value_or(m_model->controlSession());
    if (reservation && (!*reservation || !m_model->fileTransferCurrent(*reservation)
        || !(*reservation)->reservedFor(kind == PackageKind::Legacy ? FileTransferPurpose::LegacyWaveform
                                                                : FileTransferPurpose::DockerWaveform, m_session))) {
        emit finished(false, tr("Original installation reservation is unavailable."));
        return;
    }
    const QFileInfo fileInfo(filePath);
    const QString fileName = fileInfo.fileName();
    if (!transferTokenValid(fileName, 255)) {
        emit finished(false, tr("Waveform package filename contains characters "
                                "that cannot be sent safely to the radio. "
                                "Use letters, numbers, dots, dashes, and underscores."));
        return;
    }
    if (kind == PackageKind::Legacy
        && fileInfo.suffix().compare(QStringLiteral("ssdr_waveform"),
                                     Qt::CaseInsensitive) != 0) {
        emit finished(false, tr("Not a legacy SmartSDR waveform package "
                                "(expected .ssdr_waveform)"));
        return;
    }

    const qint64 fileSize = fileInfo.size();
    if (fileSize <= 0) {
        emit finished(false, tr("File is empty or unavailable"));
        return;
    }
    if (fileSize > kMaxFileBytes) {
        emit finished(false, tr("File too large (> 500 MB)"));
        return;
    }

    m_fileName = fileName;
    m_transfer = reservation.value_or(FileTransferHandle{});
    m_ownsTransfer = !reservation.has_value();
    m_packageKind = kind;
    snapshotWaveforms();
    m_uploadPort = 0;
    m_uploadConnected = false;
    m_activeGeneration = m_uploadState.begin(fileSize);
    const Generation generation = m_activeGeneration;
    emit WaveformInstallActivity::instance()->changed();

    m_fileSize = fileSize;
    QTimer::singleShot(operationBudgetMs(fileSize), this, [this, generation] {
        finishOperation(generation, false, tr("Waveform installation exceeded its operation limit."));
    });
    emit progressChanged(0, tr("Reading and validating waveform package..."));
    if (!alive || !m_uploadState.isCurrent(generation)) { return; }

    auto* watcher = new QFutureWatcher<PackagePreparationResult>(this);
    connect(watcher, &QFutureWatcher<PackagePreparationResult>::finished,
            this, [this, watcher, generation] {
                const PackagePreparationResult result = watcher->result();
                watcher->deleteLater();
                if (!m_uploadState.isCurrent(generation)) {
                    return;
                }
                if (!result.error.isEmpty()) {
                    finishOperation(generation, false, result.error);
                    return;
                }
                m_fileData = result.data;
                m_waveformName = result.waveformName;
                m_waveformVersion = result.waveformVersion;
                requestUploadPort(generation);
            });
    watcher->setFuture(QtConcurrent::run(
        [path = fileInfo.absoluteFilePath(), kind, fileSize] {
            return preparePackage(path, kind, fileSize);
        }));
}

int WaveformInstaller::operationBudgetMs(qint64 fileBytes)
{
    const qint64 sizeAllowanceMs = (qMax<qint64>(0, fileBytes) * 1000LL) / kMinExpectedBytesPerSec;
    return static_cast<int>(qBound(qint64{kOperationBaseMs}, sizeAllowanceMs, qint64{kOperationCeilingMs}));
}

void WaveformInstaller::requestUploadPort(Generation generation)
{
    const QPointer<WaveformInstaller> alive(this);
    if (!m_uploadState.isCurrent(generation)) { return; }
    const FileTransferPurpose purpose = m_packageKind == PackageKind::Legacy
        ? FileTransferPurpose::LegacyWaveform : FileTransferPurpose::DockerWaveform;
    if (m_model && m_ownsTransfer) { m_transfer = m_model->beginFileTransfer(purpose, this, m_session, operationBudgetMs(m_fileSize)); }
    if (!m_model || !m_model->fileTransferCurrent(m_transfer)) {
        finishOperation(generation, false, tr("Transfer unavailable, busy, or original radio session ended."));
        return;
    }
    emit progressChanged(0, tr("Requesting upload port..."));
    if (!alive || !m_uploadState.isCurrent(generation)) { return; }
    m_model->requestFileTransfer(m_transfer, {purpose, m_fileData.size(), m_fileName, 0},
        [alive, generation](const FileTransferReply& reply) {
            if (alive) { alive->onUploadPortReceived(generation, reply); }
        });
}

void WaveformInstaller::onUploadPortReceived(Generation generation, const FileTransferReply& reply)
{
    const QPointer<WaveformInstaller> alive(this);
    if (!m_uploadState.isCurrent(generation)) {
        return;
    }
    if (reply.result.kind != RadioControlReply::Kind::Accepted) {
        finishOperation(generation,
                        false,
                        reply.result.code == -1 ? reply.result.message :
                        tr("Radio rejected upload (error 0x%1)").arg(reply.result.code, 0, 16));
        return;
    }

    m_uploadPort = reply.port;
    emit progressChanged(0, tr("Connecting to port %1...").arg(m_uploadPort));
    if (!alive || !m_uploadState.isCurrent(generation)) { return; }

    QTimer::singleShot(kConnectDelayMs, this, [this, generation] {
        if (m_uploadState.isCurrent(generation)) {
            connectUploadSocket(generation, m_uploadPort);
        }
    });
}

void WaveformInstaller::connectUploadSocket(Generation generation, quint16 port)
{
    if (!m_uploadState.isCurrent(generation)) {
        return;
    }
    if (!m_model || !m_model->fileTransferCurrent(m_transfer)) {
        finishOperation(generation,
                        false,
                        tr("Radio disconnected during installation"));
        return;
    }

    destroySocket();
    m_uploadPort = port;
    auto* socket = new QTcpSocket(this);
    m_socket = socket;

    connect(socket, &QTcpSocket::connected, this,
            [this, generation, socket] { onConnected(generation, socket); });
    connect(socket, &QTcpSocket::bytesWritten, this,
            [this, generation, socket](qint64 bytes) {
                onBytesWritten(generation, socket, bytes);
            });
    connect(socket, &QTcpSocket::disconnected, this,
            [this, generation, socket] { onDisconnected(generation, socket); });
    connect(socket, &QTcpSocket::errorOccurred, this,
            [this, generation, socket](QAbstractSocket::SocketError) {
                onError(generation, socket);
            });

    qCDebug(lcWaveform) << "WaveformInstaller: connecting to upload port" << port;
    socket->connectToHost(m_transfer->peer(), port);

    const QPointer<QTcpSocket> guardedSocket(socket);
    QTimer::singleShot(kConnectTimeoutMs, this,
                       [this, generation, guardedSocket, port] {
        if (!m_uploadState.isCurrent(generation)
            || !guardedSocket
            || guardedSocket != m_socket
            || m_uploadConnected || guardedSocket->state() == QAbstractSocket::ConnectedState) {
            return;
        }
        if (port != kFallbackPort) {
            tryFallbackPort(generation);
        } else {
            finishOperation(generation, false, tr("Cannot connect to upload port"));
        }
    });
}

void WaveformInstaller::tryFallbackPort(Generation generation)
{
    const QPointer<WaveformInstaller> alive(this);
    if (!m_uploadState.isCurrent(generation)) {
        return;
    }
    if (m_uploadPort == kFallbackPort) {
        finishOperation(generation, false, tr("Cannot connect to upload port"));
        return;
    }

    emit progressChanged(0, tr("Trying fallback port %1...").arg(kFallbackPort));
    if (!alive || !m_uploadState.isCurrent(generation)) { return; }
    connectUploadSocket(generation, kFallbackPort);
}

void WaveformInstaller::onConnected(Generation generation, QTcpSocket* socket)
{
    const QPointer<WaveformInstaller> alive(this);
    if (!m_uploadState.isCurrent(generation) || socket != m_socket) {
        return;
    }

    m_uploadConnected = true;
    m_idleTimeout.start(30000);
    qCDebug(lcWaveform) << "WaveformInstaller: connected, sending"
                        << m_fileData.size() << "bytes";
    emit progressChanged(0, m_packageKind == PackageKind::Legacy
                             ? tr("Uploading legacy waveform...")
                             : tr("Uploading Docker waveform image..."));
    if (!alive || !m_uploadState.isCurrent(generation)) { return; }
    queueNextChunk(generation, socket);
}

void WaveformInstaller::queueNextChunk(Generation generation, QTcpSocket* socket)
{
    if (!m_uploadState.isCurrent(generation) || socket != m_socket) {
        return;
    }

    if (!m_model || !m_model->fileTransferCurrent(m_transfer)) {
        finishOperation(generation, false, tr("Original transfer ended."));
        return;
    }
    const qint64 requested = m_uploadState.nextChunkSize(generation, kChunkSize);
    if (requested <= 0) {
        return;
    }
    const qint64 offset = m_uploadState.queuedBytes();
    const QPointer<WaveformInstaller> alive(this);
    const qint64 accepted = socket->write(m_fileData.constData() + offset, requested);
    if (!alive || !m_uploadState.isCurrent(generation) || socket != m_socket) { return; }
    if (!m_uploadState.recordQueued(generation, requested, accepted)) {
        const QString detail = accepted < 0
            ? socket->errorString()
            : tr("socket accepted no data");
        finishOperation(generation,
                        false,
                        tr("Upload failed: %1").arg(detail));
    }
}

void WaveformInstaller::onBytesWritten(Generation generation,
                                       QTcpSocket* socket,
                                       qint64 bytes)
{
    const QPointer<WaveformInstaller> alive(this);
    if (!m_uploadState.isCurrent(generation) || socket != m_socket) {
        return;
    }
    if (!m_uploadState.acknowledge(generation, bytes)) {
        finishOperation(generation,
                        false,
                        tr("Upload failed: invalid socket byte accounting"));
        return;
    }

    m_idleTimeout.start(30000);
    const qint64 acknowledged = m_uploadState.acknowledgedBytes();
    const qint64 total = m_uploadState.totalBytes();
    const int percent = static_cast<int>((acknowledged * 100LL) / total);
    emit progressChanged(percent,
                         tr("Uploading... %1 / %2 KB")
                             .arg(acknowledged / 1024)
                             .arg(total / 1024));
    if (!alive || !m_uploadState.isCurrent(generation)) { return; }

    if (m_uploadState.complete(generation)) {
        qCDebug(lcWaveform) << "WaveformInstaller: upload complete";
        awaitDeployment(generation);
        return;
    }

    if (socket->bytesToWrite() < kChunkSize) {
        queueNextChunk(generation, socket);
    }
}

void WaveformInstaller::onDisconnected(Generation generation, QTcpSocket* socket)
{
    if (!m_uploadState.isCurrent(generation) || socket != m_socket) {
        return;
    }
    if (!m_uploadState.complete(generation)) {
        finishOperation(generation,
                        false,
                        tr("Radio closed the upload connection before the transfer completed"));
    }
}

void WaveformInstaller::onError(Generation generation, QTcpSocket* socket)
{
    if (!m_uploadState.isCurrent(generation) || socket != m_socket) {
        return;
    }

    if (!m_uploadConnected && m_uploadState.queuedBytes() == 0 && m_uploadPort != kFallbackPort) {
        tryFallbackPort(generation);
        return;
    }
    finishOperation(generation,
                    false,
                    tr("Upload failed: %1").arg(socket->errorString()));
}

void WaveformInstaller::snapshotWaveforms()
{
    m_containersBefore.clear();
    m_legacyBefore.clear();
    if (!m_model) {
        return;
    }
    for (const FlexWaveformEntry& entry : m_model->flexWaveformModel().waveforms()) {
        (entry.isContainer ? m_containersBefore : m_legacyBefore).insert(entry.name, entry.version);
    }
}

void WaveformInstaller::observeContainer(const QString& name, const QString& version, bool removed)
{
    const Generation generation = m_activeGeneration;
    if (m_packageKind != PackageKind::Docker || !m_uploadState.isCurrent(generation)
        || !m_model || !m_model->controlSessionCurrent(m_session)) {
        return;
    }
    // The control status can reach the GUI before the final bytesWritten
    // signal, but nothing reported before the last byte was queued is about
    // this image.
    if (m_uploadState.queuedBytes() != m_uploadState.totalBytes()) {
        if (removed) {
            m_containersBefore.remove(name);
        } else {
            m_containersBefore.insert(name, version);
        }
        return;
    }
    if (!m_waveformName.isEmpty()) {
        if (name != m_waveformName) {
            return;
        }
        m_deploymentObserved = !removed && (m_waveformVersion.isEmpty() || m_waveformVersion == version);
        m_observedName = name;
    } else if (removed) {
        if (name == m_observedName && version == m_observedVersion) {
            m_deploymentObserved = false;
        }
    } else {
        // The package's labels could not be read, so a container the radio
        // did not already report at this version is taken as the upload's.
        const auto before = m_containersBefore.constFind(name);
        if (before != m_containersBefore.cend() && *before == version) {
            return;
        }
        m_deploymentObserved = true;
        m_observedName = name;
        m_observedVersion = version;
    }
    if (m_confirmingDeployment && m_deploymentObserved) {
        finishOperation(generation, true, confirmedMessage());
    }
}

void WaveformInstaller::observeInstalledList()
{
    const Generation generation = m_activeGeneration;
    if (m_packageKind != PackageKind::Legacy || !m_uploadState.isCurrent(generation)
        || !m_model || !m_model->controlSessionCurrent(m_session)) {
        return;
    }
    QHash<QString, QString> listed;
    for (const FlexWaveformEntry& entry : m_model->flexWaveformModel().waveforms()) {
        if (!entry.isContainer) {
            listed.insert(entry.name, entry.version);
        }
    }
    // A list sent before the last byte was queued says nothing about this package.
    if (m_uploadState.queuedBytes() != m_uploadState.totalBytes()) {
        m_legacyBefore = listed;
        return;
    }
    const auto entry = listed.constFind(m_waveformName);
    const auto before = m_legacyBefore.constFind(m_waveformName);
    m_deploymentObserved = entry != listed.cend()
        && (packageVersionMatches(*entry) || before == m_legacyBefore.cend() || *before != *entry);
    m_observedName = m_waveformName;
    if (m_confirmingDeployment && m_deploymentObserved) {
        finishOperation(generation, true, confirmedMessage());
    }
}

bool WaveformInstaller::packageVersionMatches(const QString& listed) const
{
    if (m_waveformVersion.isEmpty()) {
        return false;
    }
    return m_packageKind == PackageKind::Legacy
        ? withoutVersionPrefix(listed) == withoutVersionPrefix(m_waveformVersion)
        : listed == m_waveformVersion;
}

QString WaveformInstaller::confirmedMessage() const
{
    if (m_packageKind == PackageKind::Legacy) {
        return tr("The radio listed %1 as installed.").arg(m_observedName);
    }
    return m_waveformName.isEmpty()
        ? tr("The radio reported that %1 started. AetherSDR couldn't read the waveform's name from the "
             "package, so it took %1 to be this upload.").arg(m_observedName)
        : tr("The radio reported that %1 started.").arg(m_observedName);
}

void WaveformInstaller::awaitDeployment(Generation generation)
{
    if (!m_model || !m_model->controlSessionCurrent(m_session)) {
        finishOperation(generation, false, tr("Original radio session ended during installation."));
        return;
    }
    if (m_deploymentObserved) {
        finishOperation(generation, true, confirmedMessage());
        return;
    }

    m_confirmingDeployment = true;
    releaseTransfer(false);
    m_idleTimeout.start(kDeploymentTimeoutMs);
    emit progressChanged(100, m_packageKind == PackageKind::Legacy
        ? tr("Waiting for the radio to list %1...").arg(m_waveformName)
        : m_waveformName.isEmpty()
        ? tr("Waiting for the radio to start the waveform...")
        : tr("Waiting for the radio to start %1...").arg(m_waveformName));
}

void WaveformInstaller::releaseTransfer(bool abortConnection)
{
    if (m_ownsTransfer && m_transfer) {
        if (m_model) {
            m_model->finishFileTransfer(m_transfer, m_uploadConnected ? 3000 : 0);
        } else {
            m_transfer->cancel();
        }
    }
    m_transfer.reset();
    m_ownsTransfer = true;
    destroySocket(abortConnection);
    m_fileData.clear();
    m_uploadPort = 0;
}

void WaveformInstaller::finishOperation(Generation generation,
                                        bool success,
                                        const QString& message)
{
    if (!m_uploadState.isCurrent(generation)) {
        return;
    }

    m_finishing = true;
    m_idleTimeout.stop();
    m_uploadState.invalidate();
    releaseTransfer(!success);
    m_confirmingDeployment = false;
    m_deploymentObserved = false;
    m_waveformName.clear();
    m_waveformVersion.clear();
    m_containersBefore.clear();
    m_legacyBefore.clear();
    m_observedName.clear();
    m_observedVersion.clear();
    m_finishing = false;
    // Before finished(): a handler there may open a modal result box, and the
    // other windows shouldn't wait for it to close.
    emit WaveformInstallActivity::instance()->changed();
    emit finished(success, message);
}

void WaveformInstaller::destroySocket(bool abortConnection)
{
    if (!m_socket) {
        return;
    }
    QTcpSocket* socket = m_socket;
    m_socket = nullptr;
    QObject::disconnect(socket, nullptr, this, nullptr);
    if (abortConnection) {
        socket->abort();
    } else {
        socket->disconnectFromHost();
    }
    socket->deleteLater();
}

} // namespace AetherSDR
