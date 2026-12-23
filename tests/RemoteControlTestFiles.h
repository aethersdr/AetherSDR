#pragma once

#include "core/control/RemoteControlServer.h"

#include <QFile>
#include <QProcess>
#include <QSsl>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QtGlobal>

#include <optional>

class RemoteControlTestFiles
{
public:
    // Call after TestSettingsProfile and before QCoreApplication.
    [[nodiscard]] bool prepareRuntime() const
    {
        if (!m_root.isValid()) {
            return false;
        }
#ifdef Q_OS_MACOS
        // RuntimeLocation is under ~/Library/Application Support on macOS.
        // A full settings profile path can put the socket over 103 bytes.
        return qputenv("CFFIXED_USER_HOME", QFile::encodeName(m_root.path()));
#else
        return qputenv("XDG_RUNTIME_DIR", QFile::encodeName(m_root.path()));
#endif
    }

    [[nodiscard]] static QSsl::KeyAlgorithm serverAlgorithm()
    {
        return QSslSocket::activeBackend() == QLatin1String("securetransport") ? QSsl::Rsa : QSsl::Ec;
    }

    [[nodiscard]] QString keyPath() const { return m_root.filePath(QStringLiteral("key.pem")); }

    [[nodiscard]] std::optional<QSslConfiguration> makeIdentity(
        const QString& openssl, QString& error, QSsl::KeyAlgorithm algorithm = serverAlgorithm()) const
    {
        const QString cert = m_root.filePath(QStringLiteral("cert.pem"));
        QStringList args{"req", "-x509", "-newkey"};
        if (algorithm == QSsl::Rsa) {
            args << "rsa:2048";
        } else {
            args << "ec" << "-pkeyopt" << "ec_paramgen_curve:prime256v1";
        }
        args << "-nodes" << "-days" << "1" << "-subj" << "/CN=aetherd-test"
             << "-keyout" << keyPath() << "-out" << cert;
        if (QProcess::execute(openssl, args) != 0) {
            error = QStringLiteral("openssl could not generate the test identity");
            return std::nullopt;
        }
        return AetherSDR::control::RemoteControlServer::loadTlsIdentity(cert, keyPath(), &error);
    }

private:
#ifdef Q_OS_MACOS
    QTemporaryDir m_root{QStringLiteral("/tmp/rc-XXXXXX")};
#else
    QTemporaryDir m_root;
#endif
};
