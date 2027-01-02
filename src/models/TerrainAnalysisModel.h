#pragma once

#include "core/terrain/TerrainAnalysis.h"
#include "core/terrain/TerrainAntennaFile.h"
#include "core/terrain/TerrainElevationSource.h"
#include "core/terrain/TerrainProfileFile.h"

#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QThreadPool>
#include <QTimer>

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

namespace AetherSDR {

class RadioModel;

// Terrain Analysis without its looks: the terrain, the station on it, and the
// patterns worked out from them. It calculates on the thread pool, starts again
// whenever an input changes, and only reads from the radio. Positions are kept
// for the session and never saved.
class TerrainAnalysisModel : public QObject {
    Q_OBJECT

public:
    enum class Source { Level, File, Map };

    struct Station {
        double frequencyMhz{14.2};
        TerrainAntenna antenna{TerrainAntenna::Dipole};
        // The model for OwnModel is the one from useAntennaFile().
        TerrainAntennaOptions options;
        std::vector<TerrainAntennaElement> elements{{50.0, false}};
        TerrainGround ground;
        TerrainModel method{TerrainModel::FullWave};
    };

    struct Position {
        double latitude{0.0};
        double longitude{0.0};
    };

    // `radio` may be null.
    explicit TerrainAnalysisModel(RadioModel* radio, QObject* parent = nullptr);
    ~TerrainAnalysisModel() override;

    void setStation(const Station& station);

    // Reads and tries the antenna, then ends with antennaFileOpened(). It takes
    // the place of the one before only if it can be used.
    void openAntennaFile(const QByteArray& data, const QString& name);
    bool isOpeningAntennaFile() const { return m_openJob != nullptr; }
    // The file in use, without its model, and its name, or nothing.
    const std::optional<AntennaFileResult>& antennaFile() const { return m_antennaFile; }
    const QString& antennaFileName() const { return m_antennaFileName; }

    void useLevelGround();
    // The terrain changes only if the file was read without an error.
    // The result without its points, which are the terrain now.
    TerrainProfileResult useFile(const QByteArray& data, std::optional<TerrainUnits> units);
    // Ends with terrainChanged() or mapFailed(); until then the terrain stays.
    void useMap(const Position& position, double bearingDegrees);
    bool isFetchingMap() const { return m_fetching; }

    bool mapDownloads() const;
    void setMapDownloads(bool enabled);
    bool clearMapData();
    static QString mapAttribution();

    bool metric() const;
    void setMetric(bool metric);

    static QString windowGeometry();
    static void setWindowGeometry(const QString& geometry);

    // The radio's GPS position, if it has one.
    std::optional<Position> radioPosition() const;

    Source source() const { return m_source; }
    double bearing() const { return m_bearing; }  // of the map terrain
    const std::vector<TerrainPoint>& profile() const { return m_profile; }

    // While calculating, the patterns of the previous inputs, if any.
    bool isCalculating() const { return m_calculating; }
    const std::optional<TerrainPattern>& pattern() const { return m_pattern; }
    const std::optional<TerrainPattern>& levelPattern() const { return m_levelPattern; }

signals:
    void terrainChanged();
    void mapFailed(AetherSDR::TerrainElevationError error);
    void patternsChanged();  // or isCalculating()
    void antennaFileOpened(const AetherSDR::AntennaFileResult& result);
    void radioPositionChanged();

private:
    using Cancel = std::shared_ptr<std::atomic<bool>>;

    void setProfile(std::vector<TerrainPoint> profile, Source source);
    void schedule();
    void calculate();
    void cancelCalculation();

    QPointer<RadioModel> m_radio;
    QNetworkAccessManager m_network;
    TerrainElevationSource m_elevation;
    QTimer m_settle;

    Station m_station;
    std::optional<AntennaFileResult> m_antennaFile;
    std::shared_ptr<const NecModel> m_antennaModel;
    QString m_antennaFileName;
    Cancel m_openJob;
    Source m_source{Source::Level};
    std::vector<TerrainPoint> m_profile;
    double m_bearing{0.0};
    double m_requestedBearing{0.0};
    bool m_fetching{false};

    // One at a time and apart from the shared pool: a solve cannot be stopped
    // halfway, and those behind it must not hold up the rest of AetherSDR.
    QThreadPool m_pool;
    bool m_calculating{false};
    Cancel m_job;
    std::optional<TerrainPattern> m_pattern;
    std::optional<TerrainPattern> m_levelPattern;
};

} // namespace AetherSDR
