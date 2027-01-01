#pragma once

#include "core/terrain/TerrainAnalysis.h"

#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include <vector>

class QNetworkAccessManager;
class QNetworkReply;

namespace AetherSDR {

enum class TerrainElevationError {
    // Tiles are missing and the operator has not allowed downloads.
    DownloadsOff,
    // Not a position, or beyond kMaxLatitude.
    BadPosition,
    // The server could not be reached or answered with an error.
    Network,
    // The server asked for a pause; nothing is sent until it is over.
    ServerBusy,
    // A tile is damaged or has no data here.
    BadData,
};

// Terrain profiles from public elevation data (AWS Terrain Tiles), for the
// terrain analysis engine. Opt-in: see TerrainSettings::elevationDownloads.
//
// What the map server learns: that someone at this internet address is within
// one map square, 2.4 to 4.9 km across. Every request asks for the same whole
// block of squares around it, so neither the exact position nor the direction
// can be told from the requests. Tiles are kept on disk and never asked for
// again. Positions are not logged or stored; the kept tiles name the squares.
class TerrainElevationSource : public QObject {
    Q_OBJECT
public:
    static constexpr double kMaxLatitude = 84.0;
    static constexpr double kStepMeters = 30.0;
    static constexpr int kPoints = 147;

    // `cacheDir` empty means the application's cache folder.
    explicit TerrainElevationSource(QNetworkAccessManager* network, QString cacheDir = {},
                                    QObject* parent = nullptr);
    ~TerrainElevationSource() override;

    // Ends with profileReady or failed, from the event loop, unless cancelled
    // or replaced by another request. The bearing is from true north.
    void requestProfile(double latitude, double longitude, double bearingDegrees);
    void cancel();

    // Saves the operator's choice. Turning it off stops downloads at once;
    // tiles already on disk still work.
    void setDownloadsEnabled(bool enabled);

    // Deletes every kept tile. False if some could not be deleted.
    bool clearCache();

    // Credit the data's owners require wherever a profile is shown.
    static QString attribution();

signals:
    void profileReady(const std::vector<AetherSDR::TerrainPoint>& profile);
    void failed(AetherSDR::TerrainElevationError error);

private:
    struct Tile {
        int zoom{0};
        int x{0};
        int y{0};
        friend bool operator==(const Tile&, const Tile&) = default;
        friend size_t qHash(const Tile& tile, size_t seed)
        {
            return qHashMulti(seed, tile.zoom, tile.x, tile.y);
        }
    };

    void startDownloads();
    void onFinished(QNetworkReply* reply, const Tile& tile);
    void finish();
    void fail(TerrainElevationError error);
    void stopReplies();
    // Metres, or NaN where the data is missing.
    double heightAt(double latitude, double longitude) const;
    double pixelHeight(qint64 column, qint64 row) const;
    QString tilePath(const Tile& tile) const;
    static QList<Tile> blockAround(double latitude, double longitude);

    QPointer<QNetworkAccessManager> m_network;
    QString m_cacheDir;
    double m_latitude{0.0};
    double m_longitude{0.0};
    double m_bearing{0.0};
    int m_zoom{0};
    bool m_busy{false};
    quint64 m_request{0};
    QHash<Tile, QImage> m_tiles;
    QList<Tile> m_waiting;
    QList<QPointer<QNetworkReply>> m_replies;
    QElapsedTimer m_serverPause;
};

} // namespace AetherSDR
