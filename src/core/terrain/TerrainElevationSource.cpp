#include "core/terrain/TerrainElevationSource.h"

#include "core/NetworkDiagnostics.h"
#include "core/terrain/TerrainSettings.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImageReader>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace AetherSDR {
namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kRadPerDeg = kPi / 180.0;
constexpr double kFeetPerMeter = 1.0 / 0.3048;
constexpr double kEarthRadiusM = 6371008.8;
constexpr double kReachM =
    TerrainElevationSource::kStepMeters * (TerrainElevationSource::kPoints - 1);

constexpr int kTilePixels = 256;
// Pixels of about 19 m at the equator and 9 m at 60 degrees.
constexpr int kFinestZoom = 13;
// The zoom used at kMaxLatitude.
constexpr int kCoarsestZoom = 10;
// Squares shrink towards the poles. Below this size use the next coarser zoom,
// which keeps both the download and the revealed square about the same.
constexpr double kSmallestTileM = 2400.0;

constexpr int kParallelDownloads = 4;
constexpr int kTimeoutMs = 20000;
// Real tiles are about 100 KB.
constexpr qint64 kMaxTileBytes = 1024 * 1024;
constexpr qint64 kServerPauseMs = 60000;
// Outside these the data is a gap, not ground.
constexpr double kLowestM = -11500.0;
constexpr double kHighestM = 9000.0;

// Width on the ground of a square at this latitude.
double tileMeters(double latitude, int zoom)
{
    return 2.0 * kPi * kEarthRadiusM * std::cos(latitude * kRadPerDeg) / std::exp2(zoom);
}

// Position in squares from the map's north-west corner.
double tileColumn(double longitude, int zoom)
{
    return (longitude + 180.0) / 360.0 * std::exp2(zoom);
}

double tileRow(double latitude, int zoom)
{
    return (1.0 - std::asinh(std::tan(latitude * kRadPerDeg)) / kPi) / 2.0 * std::exp2(zoom);
}

double rowLatitude(double row, int zoom)
{
    return std::atan(std::sinh(kPi * (1.0 - 2.0 * row / std::exp2(zoom)))) / kRadPerDeg;
}

// Decided for a whole row of the coarsest squares, so every position in a
// square gets the same answer and the requests do not show where in it one is.
int zoomFor(double latitude)
{
    const double row = std::floor(tileRow(latitude, kCoarsestZoom)) + 0.5;
    const double middle = rowLatitude(row, kCoarsestZoom);
    int zoom = kFinestZoom;
    while (zoom > kCoarsestZoom && tileMeters(middle, zoom) < kSmallestTileM) {
        --zoom;
    }
    return zoom;
}

QImage decodeTile(const QByteArray& bytes)
{
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    // Check the size before decoding: a small file can claim a huge image.
    QImageReader reader(&buffer, "PNG");
    if (reader.size() != QSize(kTilePixels, kTilePixels)) {
        return {};
    }
    return reader.read().convertToFormat(QImage::Format_RGB888);
}

// Shared by every instance, so a new one cannot get round a pause or keep
// downloading after the operator said no.
QList<TerrainElevationSource*>& sources()
{
    static QList<TerrainElevationSource*> list;
    return list;
}

QElapsedTimer& serverPause()
{
    static QElapsedTimer timer;
    return timer;
}

} // namespace

TerrainElevationSource::TerrainElevationSource(QNetworkAccessManager* network, QString cacheDir,
                                               QObject* parent)
    : QObject(parent)
    , m_network(network)
    , m_cacheDir(std::move(cacheDir))
{
    if (m_cacheDir.isEmpty()) {
        m_cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/terrain");
    }
    sources().append(this);
}

TerrainElevationSource::~TerrainElevationSource()
{
    sources().removeOne(this);
    cancel();
}

QString TerrainElevationSource::attribution()
{
    return QStringLiteral(
        "Elevation: Terrain Tiles (Mapzen, AWS Open Data). "
        "ArcticDEM terrain data DEM(s) were created from DigitalGlobe, Inc., imagery and funded "
        "under National Science Foundation awards 1043681, 1559691, and 1542736; "
        "Australia terrain data © Commonwealth of Australia (Geoscience Australia) 2017; "
        "Austria terrain data © offene Daten Österreichs – Digitales Geländemodell (DGM) "
        "Österreich; "
        "Canada terrain data contains information licensed under the Open Government Licence – "
        "Canada; "
        "Europe terrain data produced using Copernicus data and information funded by the "
        "European Union - EU-DEM layers; "
        "Global ETOPO1 terrain data U.S. National Oceanic and Atmospheric Administration; "
        "Mexico terrain data source: INEGI, Continental relief, 2016; "
        "New Zealand terrain data Copyright 2011 Crown copyright (c) Land Information New Zealand "
        "and the New Zealand Government (All rights reserved); "
        "Norway terrain data © Kartverket; "
        "United Kingdom terrain data © Environment Agency copyright and/or database right 2015. "
        "All rights reserved; "
        "United States 3DEP (formerly NED) and global GMTED2010 and SRTM terrain data courtesy of "
        "the U.S. Geological Survey.");
}

// Every square that any profile starting anywhere in the middle square can
// touch, so the block depends on the middle square and on nothing else.
QList<TerrainElevationSource::Tile> TerrainElevationSource::blockAround(double latitude,
                                                                        double longitude)
{
    const int zoom = zoomFor(latitude);
    const int count = 1 << zoom;
    const int column = static_cast<int>(std::floor(tileColumn(longitude, zoom))) % count;
    const int row = static_cast<int>(std::floor(tileRow(latitude, zoom)));
    // Squares are smallest at the block's poleward end; allow for two more.
    const double narrowest = std::min(tileMeters(rowLatitude(row - 2, zoom), zoom),
                                      tileMeters(rowLatitude(row + 3, zoom), zoom));
    const double pixel = narrowest / kTilePixels;
    const int radius = static_cast<int>(std::ceil((kReachM + 2.0 * pixel) / narrowest));
    QList<Tile> tiles;
    for (int y = row - radius; y <= row + radius; ++y) {
        for (int x = column - radius; x <= column + radius; ++x) {
            if (y >= 0 && y < count) {
                tiles.append({zoom, (x + count) % count, y});
            }
        }
    }
    return tiles;
}

QString TerrainElevationSource::tilePath(const Tile& tile) const
{
    return QStringLiteral("%1/%2-%3-%4.png")
        .arg(m_cacheDir).arg(tile.zoom).arg(tile.x).arg(tile.y);
}

void TerrainElevationSource::requestProfile(double latitude, double longitude,
                                            double bearingDegrees)
{
    cancel();
    m_busy = true;
    const quint64 request = m_request;
    // Answer from the event loop, so a caller can finish setting up first.
    const auto failLater = [this, request](TerrainElevationError error) {
        QMetaObject::invokeMethod(this, [this, request, error] {
            if (request == m_request) {
                fail(error);
            }
        }, Qt::QueuedConnection);
    };
    if (!std::isfinite(latitude) || !std::isfinite(longitude) || !std::isfinite(bearingDegrees)
        || std::abs(latitude) > kMaxLatitude || std::abs(longitude) > 180.0) {
        failLater(TerrainElevationError::BadPosition);
        return;
    }
    m_latitude = latitude;
    m_longitude = longitude;
    m_bearing = bearingDegrees;
    m_zoom = zoomFor(latitude);

    // Every bearing from one middle square needs the same block, so a turn of
    // the beam finds it decoded.
    const QList<Tile> block = blockAround(latitude, longitude);
    m_tiles.removeIf([&block](const auto& held) { return !block.contains(held.key()); });
    for (const Tile& tile : block) {
        if (m_tiles.contains(tile)) {
            continue;
        }
        QFile file(tilePath(tile));
        QImage image;
        if (file.open(QIODevice::ReadOnly)) {
            image = decodeTile(file.read(kMaxTileBytes));
            file.close();
        }
        if (image.isNull()) {
            m_waiting.append(tile);
        } else {
            m_tiles.insert(tile, image);
            // The age decides which tiles are dropped first.
            if (file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
                file.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
            }
        }
    }
    if (m_waiting.isEmpty()) {
        QMetaObject::invokeMethod(this, [this, request] {
            if (request == m_request) {
                finish();
            }
        }, Qt::QueuedConnection);
        return;
    }
    if (!TerrainSettings::elevationDownloads()) {
        failLater(TerrainElevationError::DownloadsOff);
        return;
    }
    if (serverPause().isValid() && !serverPause().hasExpired(kServerPauseMs)) {
        failLater(TerrainElevationError::ServerBusy);
        return;
    }
    if (!m_network) {
        failLater(TerrainElevationError::Network);
        return;
    }
    startDownloads();
}

void TerrainElevationSource::startDownloads()
{
    if (!m_waiting.isEmpty() && !TerrainSettings::elevationDownloads()) {
        fail(TerrainElevationError::DownloadsOff);
        return;
    }
    while (m_network && !m_waiting.isEmpty() && m_replies.size() < kParallelDownloads) {
        const Tile tile = m_waiting.takeFirst();
        QNetworkRequest request(QUrl(
            QStringLiteral("https://s3.amazonaws.com/elevation-tiles-prod/terrarium/%1/%2/%3.png")
                .arg(tile.zoom).arg(tile.x).arg(tile.y)));
        request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("AetherSDR"));
        // Only this host learns anything: no redirects, and no cookies.
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
        request.setTransferTimeout(kTimeoutMs);
        QNetworkReply* reply = m_network->get(request);
        m_replies.append(reply);
        NetworkDiagnostics::watch(reply, "terrain elevation");
        connect(reply, &QNetworkReply::downloadProgress, this,
                [this](qint64 received, qint64 total) {
                    if (std::max(received, total) > kMaxTileBytes) {
                        fail(TerrainElevationError::BadData);
                    }
                });
        connect(reply, &QNetworkReply::finished, this,
                [this, reply, tile] { onFinished(reply, tile); });
    }
}

void TerrainElevationSource::onFinished(QNetworkReply* reply, const Tile& tile)
{
    m_replies.removeOne(reply);
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 403 || status == 429 || status >= 500) {
        serverPause().start();
        fail(TerrainElevationError::ServerBusy);
        return;
    }
    if (reply->error() != QNetworkReply::NoError || status != 200) {
        fail(TerrainElevationError::Network);
        return;
    }
    const QByteArray bytes = reply->read(kMaxTileBytes + 1);
    const QImage image = bytes.size() > kMaxTileBytes ? QImage{} : decodeTile(bytes);
    if (image.isNull()) {
        fail(TerrainElevationError::BadData);
        return;
    }
    store(tile, bytes);
    m_tiles.insert(tile, image);
    if (m_waiting.isEmpty() && m_replies.isEmpty()) {
        finish();
    } else {
        startDownloads();
    }
}

// A tile that cannot be kept still serves the request under way.
void TerrainElevationSource::store(const Tile& tile, const QByteArray& bytes)
{
    QSaveFile file(tilePath(tile));
    if (!QDir().mkpath(m_cacheDir) || !file.open(QIODevice::WriteOnly)) {
        return;
    }
    file.write(bytes);
    file.commit();
    const QDir dir(m_cacheDir);
    const QStringList kept =
        dir.entryList({QStringLiteral("*-*-*.png")}, QDir::Files, QDir::Time);
    for (qsizetype i = kMaxKeptTiles; i < kept.size(); ++i) {
        QFile::remove(dir.filePath(kept[i]));
    }
}

double TerrainElevationSource::pixelHeight(qint64 column, qint64 row) const
{
    const qint64 width = qint64{kTilePixels} << m_zoom;
    column = (column % width + width) % width;
    if (row < 0 || row >= width) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const auto tile = m_tiles.constFind({m_zoom, static_cast<int>(column / kTilePixels),
                                         static_cast<int>(row / kTilePixels)});
    if (tile == m_tiles.constEnd()) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const uchar* pixel = tile->constScanLine(static_cast<int>(row % kTilePixels))
        + 3 * (column % kTilePixels);
    const double height = pixel[0] * 256.0 + pixel[1] + pixel[2] / 256.0 - 32768.0;
    return height < kLowestM || height > kHighestM ? std::numeric_limits<double>::quiet_NaN()
                                                   : height;
}

double TerrainElevationSource::heightAt(double latitude, double longitude) const
{
    const double x = tileColumn(longitude, m_zoom) * kTilePixels - 0.5;
    const double y = tileRow(latitude, m_zoom) * kTilePixels - 0.5;
    const auto column = static_cast<qint64>(std::floor(x));
    const auto row = static_cast<qint64>(std::floor(y));
    const double top = std::lerp(pixelHeight(column, row), pixelHeight(column + 1, row),
                                 x - std::floor(x));
    const double bottom = std::lerp(pixelHeight(column, row + 1),
                                    pixelHeight(column + 1, row + 1), x - std::floor(x));
    return std::lerp(top, bottom, y - std::floor(y));
}

void TerrainElevationSource::finish()
{
    const double startLatitude = m_latitude * kRadPerDeg;
    const double bearing = m_bearing * kRadPerDeg;
    std::vector<double> heights;
    heights.reserve(kPoints);
    for (int i = 0; i < kPoints; ++i) {
        const double arc = i * kStepMeters / kEarthRadiusM;
        const double sine = std::sin(startLatitude) * std::cos(arc)
            + std::cos(startLatitude) * std::sin(arc) * std::cos(bearing);
        const double turn = std::atan2(std::sin(bearing) * std::sin(arc) * std::cos(startLatitude),
                                       std::cos(arc) - std::sin(startLatitude) * sine);
        const double height = heightAt(std::asin(sine) / kRadPerDeg,
                                       m_longitude + turn / kRadPerDeg);
        if (!std::isfinite(height)) {
            fail(TerrainElevationError::BadData);
            return;
        }
        heights.push_back(height);
    }
    // The data follows the sea bed; signals reflect from the surface. A station
    // on land below sea level keeps the heights as they are.
    const bool seaIsLevel = heights.front() >= 0.0;
    std::vector<TerrainPoint> profile;
    profile.reserve(kPoints);
    for (int i = 0; i < kPoints; ++i) {
        const double height = heights[static_cast<std::size_t>(i)];
        profile.push_back({i * kStepMeters * kFeetPerMeter,
                           (seaIsLevel ? std::max(height, 0.0) : height) * kFeetPerMeter});
    }
    cancel();
    emit profileReady(profile);
}

void TerrainElevationSource::fail(TerrainElevationError error)
{
    if (!m_busy) {
        return;
    }
    cancel();
    emit failed(error);
}

void TerrainElevationSource::cancel()
{
    ++m_request;
    m_busy = false;
    m_waiting.clear();
    stopReplies();
}

void TerrainElevationSource::stopReplies()
{
    for (const QPointer<QNetworkReply>& reply : std::exchange(m_replies, {})) {
        if (reply) {
            disconnect(reply, nullptr, this, nullptr);
            reply->abort();
            reply->deleteLater();
        }
    }
}

void TerrainElevationSource::setDownloadsEnabled(bool enabled)
{
    TerrainSettings::setElevationDownloads(enabled);
    if (enabled) {
        return;
    }
    // A slot on failed() may create or delete sources.
    QList<QPointer<TerrainElevationSource>> running;
    for (TerrainElevationSource* source : sources()) {
        if (!source->m_replies.isEmpty() || !source->m_waiting.isEmpty()) {
            running.append(source);
        }
    }
    for (const QPointer<TerrainElevationSource>& source : running) {
        if (source) {
            source->fail(TerrainElevationError::DownloadsOff);
        }
    }
}

bool TerrainElevationSource::clearCache()
{
    cancel();
    for (TerrainElevationSource* source : std::as_const(sources())) {
        source->m_tiles.clear();
    }
    bool ok = true;
    const QDir dir(m_cacheDir);
    for (const QString& name : dir.entryList({QStringLiteral("*-*-*.png")}, QDir::Files)) {
        ok = QFile::remove(dir.filePath(name)) && ok;
    }
    return ok;
}

} // namespace AetherSDR
