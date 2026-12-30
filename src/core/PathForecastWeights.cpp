#include "PathForecastWeights.h"

#include <QCryptographicHash>
#include <QFile>
#include <QLoggingCategory>

namespace AetherSDR {

Q_LOGGING_CATEGORY(lcPathForecastWeights, "aether.pathforecast.weights")

namespace {
constexpr char kSha256[] = "bce26e1263201a913469317e527b93197738394a6160a52805cac67bcf18fd88";
constexpr qint64 kMaxBytes = 16 * 1024 * 1024;
} // namespace

PathForecastWeights PathForecastWeights::load(const QString& path)
{
    QFile file(path);
    if (!file.exists()) {
        return {};
    }
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxBytes) {
        qCWarning(lcPathForecastWeights) << "unreadable or oversized forecast file";
        return {Status::Rejected, nullptr};
    }
    const QByteArray bytes = file.read(kMaxBytes);
    if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() != kSha256) {
        qCWarning(lcPathForecastWeights) << "the forecast file is not the expected one";
        return {Status::Rejected, nullptr};
    }
    QString error;
    PathForecastWeights loaded{Status::Loaded, PathForecastModel::fromBytes(bytes, &error)};
    if (!loaded.model) {
        qCWarning(lcPathForecastWeights) << "the forecast file did not load:" << error;
        loaded.status = Status::Rejected;
    }
    return loaded;
}

} // namespace AetherSDR
