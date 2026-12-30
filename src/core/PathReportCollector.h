#pragma once

#include "PathReportHistory.h"

#include <QObject>
#include <QTimer>

#include <optional>

namespace AetherSDR {

class PskReporterClient;
struct PskReporterSpot;

// Keeps a local history of who reported the operator's own signal, for the path
// forecast. Off until the operator turns it on. While on, it listens to the
// PSK Reporter live feed for the operator's callsign only, whether or not the
// map is open. It also notes in which minutes the feed was connected and the radio
// transmitted. It never queries over HTTP, never sends anything and never keys
// the radio.
class PathReportCollector : public QObject {
    Q_OBJECT

public:
    explicit PathReportCollector(QString filePath = PathReportStore::defaultFilePath(),
                                 QObject* parent = nullptr);
    ~PathReportCollector() override;

    // Whether this build can receive the live feed at all.
    static bool isSupported();

    // The saved choice. Changing it starts or stops collection at once; turning
    // it off keeps the history already collected.
    bool isEnabled() const { return m_enabled; }
    void setEnabled(bool enabled);

    // An empty callsign (radio disconnected) keeps the last one.
    void setCallsign(const QString& callsign);
    QString callsign() const { return m_callsign; }

    // The radio began or stopped transmitting. frequencyHz is 0 if unknown.
    void setTransmitting(bool transmitting, qint64 frequencyHz = 0, const QString& mode = {});

    bool isCollecting() const;
    // What is wrong with the saved history, known also while collection is off.
    const PathReportFile& file() const { return m_file; }
    // Deletes the saved history; collection goes on if it is on.
    QFuture<bool> deleteHistory();
    // Notices what other running copies of the app did to the saved history: emits
    // historyChanged(0) if one deleted it, and fileChanged().
    void lookAtFile();
    // What the forecast may learn from the saved history, also while collection
    // is off. Only collected reports ever change the file.
    QFuture<PathReportHistory::Known> forecastHistory(double ownLat, double ownLon,
                                                      qint64 issueHour);

    // The report to store for a spot, or nothing if it is not ownCall's signal.
    static std::optional<PathReport> ownReport(const PskReporterSpot& spot,
                                               const QString& ownCall);

signals:
    void enabledChanged(bool enabled);
    // The hour of the new report, since the Unix epoch; 0 for a new callsign
    // or a deletion.
    void historyChanged(qint64 hour);
    void fileChanged();  // saving began to fail or to work, or a file was kept aside

private:
    friend class PathReportCollectorTestAccess;

    void onSpot(const PskReporterSpot& spot);
    void restart();
    void save();
    void checkFile();
    void setFile(const PathReportFile& file);
    void noteMinute();

    PathReportHistory m_history;
    PathReportFile m_file;  // when it was last checked or saved
    PskReporterClient* m_client;
    QTimer m_saveTimer;
    QTimer m_minuteTimer;
    QTimer m_pruneTimer;  // also while collection is off
    std::optional<qint64> m_deletion;  // the last one seen
    QString m_callsign;
    bool m_enabled{false};
    bool m_transmitting{false};
    int m_transmitBand{0};
    QString m_transmitMode;
};

} // namespace AetherSDR
