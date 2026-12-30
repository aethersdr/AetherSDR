#pragma once

#include "PathReportStore.h"

#include <QObject>
#include <QTimer>

#include <optional>

namespace AetherSDR {

class PskReporterClient;
struct PskReporterSpot;

// Keeps a local history of who reported the operator's own signal, for the path
// forecast. Off until the operator turns it on. While on, it listens to the
// PSK Reporter live feed for the operator's callsign only, whether or not the
// map is open. It never queries over HTTP and never sends anything.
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

    bool isCollecting() const;
    // Reads the saved history if that has not happened yet, also while
    // collection is off. Only collected reports ever change the file.
    const PathReportStore& history();

    // The report to store for a spot, or nothing if it is not ownCall's signal.
    static std::optional<PathReport> ownReport(const PskReporterSpot& spot,
                                               const QString& ownCall);

signals:
    void enabledChanged(bool enabled);
    // The hour of the new report, since the Unix epoch; 0 for a new callsign.
    void historyChanged(qint64 hour);

private:
    void onSpot(const PskReporterSpot& spot);
    void restart();
    void load();
    void save();

    PathReportStore m_store;
    PskReporterClient* m_client;
    QTimer m_saveTimer;
    QString m_callsign;
    bool m_enabled{false};
    bool m_loaded{false};
    bool m_unsaved{false};
};

} // namespace AetherSDR
