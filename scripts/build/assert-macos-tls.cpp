// Run from Contents/MacOS so Qt uses the staged app's plugin and framework paths.
#include <QtCore/QCoreApplication>
#include <QtCore/QDebug>
#include <QtCore/QFileInfo>
#include <QtCore/QString>
#include <QtNetwork/QSsl>
#include <QtNetwork/QSslSocket>

#include <cstdint>
#include <mach-o/dyld.h>

namespace {

bool loadedFromBundle(const QString& relativePath)
{
    const QFileInfo expected(QCoreApplication::applicationDirPath() + "/../" + relativePath);
    bool found = false;
    for (std::uint32_t i = 0; i < _dyld_image_count(); ++i) {
        const QFileInfo image(QString::fromUtf8(_dyld_get_image_name(i)));
        if (image.fileName() != expected.fileName()) {
            continue;
        }
        if (image.canonicalFilePath() != expected.canonicalFilePath()) {
            qCritical() << "Unexpected TLS dependency" << image.filePath();
            return false;
        }
        found = true;
    }
    if (!found) {
        qCritical() << "Not loaded:" << relativePath;
    }
    return found;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const QString backend = QSslSocket::activeBackend();
    qInfo() << "TLS backend" << backend << QSslSocket::sslLibraryVersionString();
    if (backend != QStringLiteral("openssl")
        || QSslSocket::sslLibraryVersionNumber() < 0x30500000L
        || !QSslSocket::isProtocolSupported(QSsl::TlsV1_3)) {
        qCritical() << "Expected OpenSSL 3.5 or later with TLS 1.3 support";
        return 1;
    }
    if (!loadedFromBundle(QStringLiteral("PlugIns/tls/libqopensslbackend.dylib"))
        || !loadedFromBundle(QStringLiteral("Frameworks/libssl.3.dylib"))
        || !loadedFromBundle(QStringLiteral("Frameworks/libcrypto.3.dylib"))) {
        return 1;
    }
    return 0;
}
