#pragma once

#include "WaveformUploadState.h"
#include "core/backends/FileTransferRequest.h"
#include <optional>

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QTcpSocket;
QT_END_NAMESPACE

namespace AetherSDR {

class RadioModel;

// Tells every window that WaveformInstaller::anyInstalling() may have changed:
// an upload started or ended in some installer. The Waveforms window and
// AetherGPS each own an installer and gate on the other's. GUI thread only.
class WaveformInstallActivity : public QObject {
    Q_OBJECT

public:
    static WaveformInstallActivity* instance();

signals:
    void changed();

private:
    WaveformInstallActivity() = default;
};

// Installs radio waveform packages via the Flex file upload protocol.
//
// Legacy (FlexLib Radio.cs SendSSDRWaveformFile):
//   1. Client -> Radio: "file filename <filename>"
//   2. Client -> Radio: "file upload <size> new_waveform"
//   3. Radio  -> Client: R<seq>|0|<port>
//   4. Client connects TCP to radio:<port> and streams raw .ssdr_waveform bytes
//   5. Radio  -> Client: S0|waveform installed_list=<name>\x7f<version>,...
//
// Docker (pcap 4.2.18-waveform-install.pcapng, frame 4496); the filename is in
// the upload command, with no "file filename" step:
//   1. Client → Radio: "file upload <size> waveform_docker_image <filename>"
//   2. Radio  → Client: R<seq>|0|<port>   (radio opens TCP server on <port>)
//   3. Radio  → Client: S0|file server active
//   4. Client connects TCP to radio:<port> and streams raw .tar.gz bytes
//   5. Radio  → Client: S0|waveform container name=<name> version=<ver>
//      (decoded by flexWaveformStatus(), applied by FlexWaveformModel::applyStatus)
class WaveformInstaller : public QObject {
    Q_OBJECT

public:
    explicit WaveformInstaller(RadioModel* model, QObject* parent = nullptr);
    ~WaveformInstaller() override;

    // Backward-compatible Docker install entry point.
    void install(const QString& filePath, std::optional<RadioControlSession> session = {});

    // Begin installing a legacy .ssdr_waveform package at filePath.
    // Emits progressChanged() during transfer and finished() on completion.
    void installLegacyWaveform(const QString& filePath, std::optional<RadioControlSession> session = {});

    // Begin installing a Docker .tar/.tar.gz/.tgz waveform image at filePath.
    // Emits progressChanged() during transfer and finished() on completion.
    void installDockerWaveform(const QString& filePath, std::optional<RadioControlSession> session = {});

    // The enclosing installation owns this reservation through its final
    // cleanup. Upload completion/cancellation does not release it. A missing,
    // expired or foreign reservation is refused without acquiring another.
    void installReservedDockerWaveform(const QString& filePath, const RadioControlSession& session,
                                      const FileTransferHandle& reservation);

    void installReservedLegacyWaveform(const QString& filePath, const RadioControlSession& session,
                                      const FileTransferHandle& reservation);

    // Abort an in-progress install.
    void cancel();

    bool isInstalling() const { return m_finishing || m_uploadState.isCurrent(m_activeGeneration); }
    // Whether any installer in this process is uploading. The Waveforms
    // window and AetherGPS each own one; neither may start an upload while
    // the other's is in flight. GUI thread only.
    static bool anyInstalling();

signals:
    void progressChanged(int percent, const QString& status);
    void finished(bool success, const QString& message);

private:
    friend class WaveformInstallerTestAccess;
    bool m_finishing{false};
    bool m_uploadConnected{false};
    bool m_confirmingDeployment{false};
    bool m_deploymentObserved{false};
    QTimer m_idleTimeout;
    enum class PackageKind {
        Legacy,
        Docker
    };

    struct PackagePreparationResult {
        QByteArray data;
        QString error;
        QString waveformName;
        QString waveformVersion;
    };

    using Generation = WaveformUploadState::Generation;

    void beginInstall(const QString& filePath, PackageKind kind, std::optional<RadioControlSession> session,
                      std::optional<FileTransferHandle> reservation = {});
    static PackagePreparationResult preparePackage(const QString& filePath,
                                                    PackageKind kind,
                                                    qint64 expectedSize);
    void requestUploadPort(Generation generation);
    void onUploadPortReceived(Generation generation, const FileTransferReply& reply);
    void connectUploadSocket(Generation generation, quint16 port);
    void tryFallbackPort(Generation generation);
    void onConnected(Generation generation, QTcpSocket* socket);
    void queueNextChunk(Generation generation, QTcpSocket* socket);
    void onBytesWritten(Generation generation, QTcpSocket* socket, qint64 bytes);
    void onDisconnected(Generation generation, QTcpSocket* socket);
    void onError(Generation generation, QTcpSocket* socket);
    void snapshotWaveforms();
    void observeContainer(const QString& name, const QString& version, bool removed);
    void observeInstalledList();
    QString confirmedMessage() const;
    bool packageVersionMatches(const QString& listed) const;
    void awaitDeployment(Generation generation);
    void releaseTransfer(bool abortConnection);
    void finishOperation(Generation generation, bool success, const QString& message);
    void destroySocket(bool abortConnection = true);

    QPointer<RadioModel> m_model;
    RadioControlSession m_session{};
    FileTransferHandle m_transfer;
    bool m_ownsTransfer{true};
    QTcpSocket* m_socket{nullptr};
    QByteArray m_fileData;
    QString m_fileName;
    QString m_waveformName;
    QString m_waveformVersion;
    // Name -> version the radio reported before the last byte was queued.
    QHash<QString, QString> m_containersBefore;
    QHash<QString, QString> m_legacyBefore;
    QString m_observedName;
    QString m_observedVersion;
    PackageKind m_packageKind{PackageKind::Docker};
    WaveformUploadState m_uploadState;
    Generation m_activeGeneration{0};
    quint16 m_uploadPort{0};

    static constexpr qint64 kMaxFileBytes = 500LL * 1024LL * 1024LL;
    static constexpr qint64 kChunkSize = 64LL * 1024LL;
    static constexpr quint16 kFallbackPort = 42607;
    static constexpr int kConnectDelayMs = 200;
    static constexpr int kConnectTimeoutMs = 10000;
    static constexpr int kDeploymentTimeoutMs = 30'000;
    // The image's size at a pessimistic uplink rate, never under 30 minutes
    // and capped so a wedged transfer cannot run forever.
    static constexpr int kOperationBaseMs = 30 * 60 * 1000;
    static constexpr qint64 kMinExpectedBytesPerSec = 64LL * 1024LL;
    static constexpr int kOperationCeilingMs = 2 * 60 * 60 * 1000;
    static int operationBudgetMs(qint64 fileBytes);
    qint64 m_fileSize{0};
};

} // namespace AetherSDR
