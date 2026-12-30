#pragma once

#include <QObject>
#include <QMutex>
#include <QWebSocket>
#include <QTimer>
#include <QFile>
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QDateTime>
#include <QMetaType>
#include <atomic>
#include "DxClusterClient.h"  // for DxSpot

namespace AetherSDR {

// FreeDV Reporter spot client — connects to qso.freedv.org via WebSocket
// with manual Engine.IO v4 / Socket.IO v4 framing. Tracks station state
// (callsign, frequency, grid, mode) and emits spotReceived() for each
// rx_report event (station heard another station).
//
// View-only by default. Call enableReporting() when RADE is active to
// register as a full participant: transmits freq_change, tx_report, and
// periodic rx_report (SNR) events to the server.
class FreeDvClient : public QObject {
    Q_OBJECT

public:
    // Per-station state tracked by Socket.IO session ID.
    // Public so FreeDvReporterModel and the dialog can use it directly.
    struct StationInfo {
        QString  callsign;
        QString  gridSquare;
        double   freqMhz{0.0};
        QString  mode;
        bool     rxOnly{false};
        QString  version;
        QString  message;
        QString  status;           // "RX", "TX", or ""
        QDateTime lastTxTime;
        QString  rxCallsign;
        float    snr{-99.0f};
        QDateTime lastUpdate;
    };

    explicit FreeDvClient(QObject* parent = nullptr);
    ~FreeDvClient() override;

    void startConnection();
    void stopConnection();
    bool isConnected() const { return m_connected.load(); }
    // Atomic like m_connected: written on the client's worker thread, read
    // from the GUI thread (the reporter dialog gates its message field on
    // it — #4231).
    bool isReportingEnabled() const { return m_reportingEnabled.load(); }

    // The `mode` string this station publishes in tx_report / rx_report.
    //
    // FreeDV Reporter has no enumeration — it takes whatever string the client
    // sends and groups the map by it, so this has to match what the rest of the
    // ecosystem sends. The string is in freedv-backend v2.0.0's
    // docs/reporting-protocol.md.
    //
    // `sideband` goes out with every freq_change: "USB", "LSB", or "" when not
    // known. Set both before enableReporting().
    static constexpr const char* ModeRadeV2 = "RADEV2";
    void setReportingMode(const QString& mode, const QString& sideband = QString());
    QString reportingMode() const;

    // Whether the whole of `text` is a callsign in amateur format. The rule is
    // freedv-gui 3.0.0's (Callsign::IsValid), which the server enforces too.
    // Never report a callsign-shaped part of a longer text: that once turned
    // "109HA2376" into "109HA".
    static bool isReportableCallsign(const QString& text);

    QString myGrid() const { return m_myGrid; }
    QHash<QString, StationInfo> stations() const { return m_stations; }

    QString logFilePath() const;

signals:
    void started();
    void stopped();
    void connectionError(const QString& error);
    void spotReceived(const DxSpot& spot);
    void rawLineReceived(const QString& line);
    void stationsCleared();
    void stationUpdated(const QString& sid, const AetherSDR::FreeDvClient::StationInfo& info);
    void stationRemoved(const QString& sid);
    // Full-participant reporting turned on/off. The reporter dialog uses this
    // to enable its message field, since updateMessage() only reaches the
    // server while reporting is active (#4231).
    void reportingStateChanged(bool enabled);

public slots:
    // Defer QWebSocket + timer construction to the worker thread (#1929) —
    // see DxClusterClient::initialize().
    void initialize();

    // Station reporting — called when a RAD2 slice starts and stops reporting.
    // All methods are safe to call from any thread via queued connection.
    void enableReporting(const QString& callsign, const QString& grid,
                         const QString& message, const QString& softwareVersion,
                         double freqMhz);
    void disableReporting();

    void reportFreqChange(double freqMhz);
    // Sent on change, and again on every (re)connect: it is also how the
    // server learns the mode of a station that has not transmitted yet.
    void reportTxState(bool transmitting);
    void updateMessage(const QString& message);

    // The radio transmits something other than our over, TUNE or another slice, and
    // receives nothing: the last report must not be repeated meanwhile.
    void setReceiveBlanked(bool blanked);

    // Feed live SNR from RadeV2Controller::snrChanged — throttled to 1 s by internal timer.
    void updateRxSnr(float snrDb);
    void updateRxSynced(bool synced);

    // Feed received text from RadeV2Controller::textDecoded. V2 text is free
    // text that repeats through the over, so only a whole callsign is reported:
    // at once when it is new, then by the 1 s timer.
    void updateRxText(const QString& text);

private slots:
    void onWsConnected();
    void onWsDisconnected();
    void onWsTextMessage(const QString& message);
    void onWsError(QAbstractSocket::SocketError err);
    void onReconnectTimer();
    void onSnrTimer();
    void onMessageUpdate(const QJsonObject& data);

private:
    void handleEngineIO(const QString& raw);
    void handleSocketIO(const QString& payload);
    void handleEvent(const QString& eventName, const QJsonObject& data);
    void onNewConnection(const QJsonObject& data);
    void onFreqChange(const QJsonObject& data);
    void onRxReport(const QJsonObject& data);
    void onTxReport(const QJsonObject& data);
    void onRemoveConnection(const QJsonObject& data);
    void onBulkUpdate(const QJsonArray& pairs);

    void sendEvent(const QString& name, const QJsonObject& data);
    void sendFreqChange(double freqMhz);
    void sendTxReport();
    // Does nothing unless reporting, connected and the SNR is known.
    void sendRxReport();

    QWebSocket*  m_ws{nullptr};
    QTimer*      m_pingTimer{nullptr};
    QTimer*      m_reconnectTimer{nullptr};
    QTimer*      m_silenceTimer{nullptr};
    QTimer*      m_snrTimer{nullptr};
    QFile        m_logFile;

    QHash<QString, StationInfo> m_stations;  // sid → station info

    // Station reporting state
    std::atomic<bool> m_reportingEnabled{false};
    // Guarded because reporting runs off a timer thread as well as the GUI.
    mutable QMutex m_reportingModeMutex;
    QString m_reportingMode{QString::fromLatin1(ModeRadeV2)};
    QString m_reportingSideband;
    bool    m_authNeedsRefresh{false};  // reconnect in progress for auth change
    QString m_myCallsign;
    QString m_myGrid;
    QString m_mySoftwareVersion;
    QString m_myMessage;
    double  m_myFreqMhz{0.0};
    float   m_lastSnr{-99.0f};
    bool    m_radeSynced{false};
    bool    m_transmitting{false};
    bool    m_receiveBlanked{false};
    QString m_rxCallsign;

    std::atomic<bool> m_connected{false};
    bool    m_intentionalDisconnect{false};
    bool    m_inBulkUpdate{false};
    int     m_reconnectAttempts{0};
    int     m_pingIntervalMs{DefaultPingIntervalMs};

    static constexpr const char* WsUrl =
        "wss://qso.freedv.org/socket.io/?EIO=4&transport=websocket";
    static constexpr int MaxReconnectDelayMs     = 60000;
    static constexpr int InitialReconnectDelayMs  = 5000;
    static constexpr int DefaultPingIntervalMs    = 25000;
    static constexpr int DefaultPingTimeoutMs     = 20000;
};

} // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::FreeDvClient::StationInfo)
