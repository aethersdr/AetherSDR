// Terrain elevation downloads: nothing is sent until the operator opts in, and
// what is sent does not give away the exact position or the direction. Replies
// are injected; this test contacts no server.

#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "core/terrain/TerrainElevationSource.h"
#include "core/terrain/TerrainSettings.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <optional>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    g_failures += ok ? 0 : 1;
}

// Ground that rises 1 m per pixel to the east, over groups of 16 tiles, so a
// seam between tiles shows up as a jump.
QByteArray tileBytes(const QUrl& url)
{
    const int tileX = url.path().section(QLatin1Char('/'), -2, -2).toInt();
    QImage image(256, 256, QImage::Format_RGB888);
    for (int y = 0; y < 256; ++y) {
        uchar* line = image.scanLine(y);
        for (int x = 0; x < 256; ++x) {
            const int value = 32768 + 100 + (tileX % 16) * 256 + x;
            line[3 * x] = static_cast<uchar>(value / 256);
            line[3 * x + 1] = static_cast<uchar>(value % 256);
            line[3 * x + 2] = 0;
        }
    }
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

// What the server sends. `status` is the HTTP status.
struct Answer {
    int status{200};
    std::function<QByteArray(const QUrl&)> body{tileBytes};
};

class TileReply final : public QNetworkReply {
public:
    TileReply(const QNetworkRequest& request, const std::optional<Answer>& answer, QObject* parent)
        : QNetworkReply(parent)
    {
        setRequest(request);
        setUrl(request.url());
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        if (answer) {
            QTimer::singleShot(0, this, [this, answer = *answer] {
                if (!isFinished()) {
                    m_bytes = answer.body(url());
                    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, answer.status);
                    emit downloadProgress(m_bytes.size(), -1);
                    if (isFinished()) {
                        return;
                    }
                    setFinished(true);
                    emit finished();
                }
            });
        }
    }
    void abort() override
    {
        if (!isFinished()) {
            aborted = true;
            setError(OperationCanceledError, QStringLiteral("Canceled"));
            setFinished(true);
            emit finished();
        }
    }
    qint64 bytesAvailable() const override { return m_bytes.size() + QIODevice::bytesAvailable(); }
    bool aborted{false};

protected:
    qint64 readData(char* data, qint64 size) override
    {
        const qint64 count = std::min<qint64>(size, m_bytes.size());
        std::memcpy(data, m_bytes.constData(), static_cast<size_t>(count));
        m_bytes.remove(0, count);
        return count;
    }

private:
    QByteArray m_bytes;
};

class TileNetwork final : public QNetworkAccessManager {
public:
    std::optional<Answer> answer{Answer{}};
    QSet<QString> urls;
    QList<QPointer<TileReply>> replies;

protected:
    QNetworkReply* createRequest(Operation, const QNetworkRequest& request, QIODevice*) override
    {
        urls.insert(request.url().toString());
        auto* reply = new TileReply(request, answer, this);
        replies.append(reply);
        return reply;
    }
};

struct Outcome {
    std::optional<TerrainElevationError> error;
    std::vector<TerrainPoint> profile;
};

Outcome run(TerrainElevationSource& source, double latitude, double longitude, double bearing)
{
    Outcome outcome;
    QEventLoop loop;
    QTimer::singleShot(10000, &loop, &QEventLoop::quit);
    QObject::connect(&source, &TerrainElevationSource::profileReady, &loop,
                     [&](const std::vector<TerrainPoint>& profile) {
                         outcome.profile = profile;
                         loop.quit();
                     });
    QObject::connect(&source, &TerrainElevationSource::failed, &loop,
                     [&](TerrainElevationError error) {
                         outcome.error = error;
                         loop.quit();
                     });
    source.requestProfile(latitude, longitude, bearing);
    loop.exec();
    return outcome;
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("terrain-elevation-test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    QTemporaryDir dir;

    // Two places in one map square, near its opposite corners.
    constexpr double kLatitudeA = 40.0005;
    constexpr double kLongitudeA = -105.24;
    constexpr double kLatitudeB = 40.010;
    constexpr double kLongitudeB = -105.21;

    {
        TileNetwork network;
        TerrainElevationSource source(&network, dir.filePath(QStringLiteral("a")));
        const Outcome outcome = run(source, kLatitudeA, kLongitudeA, 90.0);
        check(outcome.error == TerrainElevationError::DownloadsOff && network.urls.isEmpty(),
              "nothing is sent until the operator turns downloads on");

        source.setDownloadsEnabled(true);
        const Outcome east = run(source, kLatitudeA, kLongitudeA, 90.0);
        bool smooth = east.profile.size() == TerrainElevationSource::kPoints;
        const double step = 30.0 / (40075016.7 * std::cos(40.0 * 3.14159265 / 180.0) / 8192 / 256)
            / 0.3048;
        for (std::size_t i = 1; smooth && i < east.profile.size(); ++i) {
            smooth = std::abs(east.profile[i].heightFt - east.profile[i - 1].heightFt - step)
                < 0.02 * step;
        }
        check(smooth, "the profile follows the ground across map squares");

        TileNetwork other;
        TerrainElevationSource second(&other, dir.filePath(QStringLiteral("b")));
        const Outcome west = run(second, kLatitudeB, kLongitudeB, 250.0);
        check(!west.profile.empty() && !network.urls.isEmpty() && other.urls == network.urls,
              "requests do not depend on the exact position or the direction");

        source.setDownloadsEnabled(false);
        network.urls.clear();
        // A new source, since the first one still holds these tiles in memory.
        TerrainElevationSource fresh(&network, dir.filePath(QStringLiteral("a")));
        const Outcome kept = run(fresh, kLatitudeB, kLongitudeB, 10.0);
        check(!kept.profile.empty() && network.urls.isEmpty(),
              "tiles on disk still work with downloads off");
    }
    {
        TileNetwork network;
        network.answer.reset();
        TerrainElevationSource source(&network, dir.filePath(QStringLiteral("c")));
        TerrainElevationSource::setDownloadsEnabled(true);
        // From elsewhere in the app, not through the source that is downloading.
        QTimer::singleShot(0, &app, [] { TerrainElevationSource::setDownloadsEnabled(false); });
        const Outcome outcome = run(source, kLatitudeA, kLongitudeA, 90.0);
        bool stopped = !network.replies.isEmpty();
        for (const QPointer<TileReply>& reply : std::as_const(network.replies)) {
            stopped = stopped && (!reply || reply->aborted);
        }
        check(outcome.error == TerrainElevationError::DownloadsOff && stopped,
              "turning downloads off stops the ones under way");
    }
    {
        // Each of these must end the request with the error given.
        const auto painted = [](QSize size, const QColor& color) {
            return [size, color](const QUrl&) {
                QImage image(size, QImage::Format_RGB888);
                image.fill(color);
                QByteArray bytes;
                QBuffer buffer(&bytes);
                buffer.open(QIODevice::WriteOnly);
                image.save(&buffer, "PNG");
                return bytes;
            };
        };
        struct Case {
            const char* name;
            Answer answer;
            TerrainElevationError error;
        };
        const std::vector<Case> cases{
            {"a redirect is not followed", {302, tileBytes}, TerrainElevationError::Network},
            {"a tile of the wrong size is refused", {200, painted({512, 512}, Qt::white)},
             TerrainElevationError::BadData},
            {"a gap in the data is not ground", {200, painted({256, 256}, Qt::black)},
             TerrainElevationError::BadData},
            {"an oversized reply is refused",
             {200, [](const QUrl&) { return QByteArray(2 * 1024 * 1024, 'x'); }},
             TerrainElevationError::BadData},
            {"a server error is reported as busy", {503, tileBytes},
             TerrainElevationError::ServerBusy},
        };
        TerrainElevationSource::setDownloadsEnabled(true);
        for (const Case& item : cases) {
            TileNetwork network;
            network.answer = item.answer;
            QTemporaryDir cache;
            TerrainElevationSource source(&network, cache.path());
            check(run(source, kLatitudeA, kLongitudeA, 90.0).error == item.error
                      && network.urls.size() > 0,
                  item.name);
        }
        TileNetwork network;
        TerrainElevationSource another(&network, dir.filePath(QStringLiteral("d")));
        check(run(another, kLatitudeA, kLongitudeA, 90.0).error
                      == TerrainElevationError::ServerBusy
                  && network.urls.isEmpty(),
              "the pause after a server error holds for a new source");
        check(run(another, 84.5, 0.0, 0.0).error == TerrainElevationError::BadPosition,
              "a position too near a pole is refused");
    }
    return g_failures == 0 ? 0 : 1;
}
