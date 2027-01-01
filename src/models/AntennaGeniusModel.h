#pragma once

#include <QObject>
#include <QPointer>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QHostAddress>
#include <QHash>
#include <QByteArray>
#include <QList>
#include <QJsonObject>
#include <functional>
#include <optional>

class QUdpSocket;
class QTcpSocket;
class QTimer;

namespace AetherSDR {

// Information about a discovered Antenna Genius device on the network.
struct AgDeviceInfo {
    QString   name;
    QString   serial;
    QString   version;
    QHostAddress ip;
    QString   host;       // Manual DNS name; empty for discovered devices.
    quint16   port{9007};
    int       radioPorts{2};
    int       antennaPorts{8};
    int       webPort{0};  // web UI port (0 = unknown, use SS_ManualPort fallback)
    QString   mode;       // "master" / "slave"
};

// Information about a single antenna port on the device.
struct AgAntennaInfo {
    int     id{0};
    QString name;
    quint16 txBandMask{0};
    quint16 rxBandMask{0};
    quint16 inbandMask{0};
};

// Information about a band definition on the device.
struct AgBandInfo {
    int     id{0};
    QString name;
    double  freqStartMhz{0.0};
    double  freqStopMhz{0.0};
};

// Current status of a radio port (A or B) on the Antenna Genius.
struct AgPortStatus {
    int     portId{0};
    bool    autoMode{true};
    QString source;         // "AUTO" or "MANUAL"
    int     band{0};
    int     rxAntenna{0};
    int     txAntenna{0};
    bool    transmitting{false};
    bool    inhibited{false};
};

// 4O3A Antenna Genius over TCP. Discovery: UDP broadcast on 9007
// ("AG ip=... port=..."). Control: TCP to device:9007.
//   Command:  C<seq>|<command>\r\n
//   Response: R<seq>|<hex_code>|<body>   (R<seq>|| ends a multi-line response)
//   Status:   S0|<object> key=val ...     (async after `sub port all` / `sub relay`)
// Commands used: antenna list, band list, port get <id>,
// port set <id> rxant=<n> txant=<n>, sub port all, sub relay, sub antenna,
// ping (keep-alive).
class AntennaGeniusModel : public QObject {
    Q_OBJECT

public:
    explicit AntennaGeniusModel(QObject* parent = nullptr);
    ~AntennaGeniusModel() override;

    // Start/stop UDP discovery listener.
    void startDiscovery();
    void stopDiscovery();

    // Connect to a specific device (by IP:port from discovery).
    void connectToDevice(const AgDeviceInfo& info);
    // Connect directly by IP address (for remote/manual connections).
    void connectToAddress(const QHostAddress& ip, quint16 port);
    void connectToAddress(const QString& host, quint16 port);
    void disconnectFromDevice();

    void setAutoReconnect(bool on) { m_autoReconnect = on; }
    void setAuthCode(const QString& code);
    void setAuthCodeForAttempt(quint64 attempt, const QString& code,
                               bool credentialStoreUnavailable = false);
    void resetAuthBudgetFor(const AgDeviceInfo& info);

    // Getters
    bool isConnected()   const { return m_connected; }
    bool isConnecting() const;
    // The operator chose Disconnect, and nothing has asked to connect since.
    bool disconnectedByOperator() const { return m_operatorDisconnected; }
    bool isAuthBlocked() const { return authBlockedForTarget(m_attemptEndpoint); }
    bool isAuthBlockedFor(const QString& host, quint16 port) const;
    bool isAuthBlockedFor(const AgDeviceInfo& info) const;
    bool isPresent()     const { return !m_discoveredDevices.isEmpty(); }
    static bool isShackSwitch(const AgDeviceInfo& info);
    // Made up for a connection by address, until the device names its own.
    static bool isPlaceholderSerial(const QString& serial);
    // Whether a device just discovered may be connected without being asked for.
    bool mayAutoConnect(const AgDeviceInfo& info) const;
    // Whose applet belongs on screen, now that `found` was discovered or, with
    // none, a device was lost. The device in use comes first. Empty: no change.
    std::optional<AgDeviceInfo> appletDevice(const std::optional<AgDeviceInfo>& found = {}) const;
    QString peerAddress() const;
    quint16 peerPort() const;
    // The host asked for on the current attempt: a name or a literal address.
    // Saved codes key on it; see PeripheralAuthStore.
    QString attemptHost() const { return m_attemptHost; }
    const AgDeviceInfo& connectedDevice() const { return m_device; }

    QList<AgDeviceInfo>   discoveredDevices() const { return m_discoveredDevices; }
    QList<AgAntennaInfo>  antennas()          const { return m_antennas; }
    QList<AgBandInfo>     bands()             const { return m_bands; }
    AgPortStatus          portA()             const { return m_portA; }
    AgPortStatus          portB()             const { return m_portB; }
    int                   lastRadioBand()     const { return m_lastRadioBand; }

    // Select receive or transmit antenna independently.
    void selectRxAntenna(int portId, int antennaId);
    void selectTxAntenna(int portId, int antennaId);

    // Legacy shared selection used by ShackSwitch and callers that do not
    // distinguish TX/RX. The RX selection is retained while TX follows it
    // only when the antenna is transmit-capable on the current band.
    void selectAntenna(int portId, int antennaId);
    bool splitRxTxMode() const;
    void setSplitRxTxMode(bool split);

    // Raw configuration access for the setup window. `reply` runs exactly once
    // while `context` lives: code 0 is success, a positive code is the device's
    // error, kConfigNoReply a timeout or a lost link, kConfigBadReply a reply
    // whose status cannot be read. `list` commands answer over several lines
    // closed by an empty one; the others answer with one.
    static constexpr int kConfigNoReply = -1;
    static constexpr int kConfigBadReply = -2;
    using ConfigReply = std::function<void(int code, const QStringList& lines)>;
    void requestConfig(const QString& command, bool list, QObject* context, ConfigReply reply);
    // Re-read the antenna and band tables after a configuration change.
    void reloadConfiguration();
    bool isTransmitting() const { return m_portA.transmitting || m_portB.transmitting; }

    // Let the device detect a port's band source, or stop it doing so.
    void setAutoMode(int portId, bool on);
    // What steers a port's band: "AUTO", "FLEX", "BCD", "P2P" or "MANUAL",
    // which keeps the band shown. Refused while the port transmits, or before
    // its first status, because another band can mean another antenna.
    void setBandSource(int portId, const QString& source);
    // Steer a port by hand to a band, 0 for none; Port A then follows the
    // radio's band. Refused as above.
    void setManualBand(int portId, int bandId);
    // The device has reported this port since connecting.
    bool portStatusKnown(int portId) const;

    // Check if an antenna has TX or RX permission for a given band.
    bool canTxOnBand(int antennaId, int bandId) const;
    bool canRxOnBand(int antennaId, int bandId) const;

    // Effective band for a port: AG-reported band if nonzero,
    // otherwise client-side radio-frequency-derived band (port A only).
    int effectiveBand(int portId) const;

    // Notify the model of the radio's current frequency (MHz).
    // Matches against the AG band list and triggers recall if band changed.
    void setRadioFrequency(double freqMhz);

    // Get band name by ID.
    QString bandName(int bandId) const;

    // Get antenna name by ID.
    QString antennaName(int antennaId) const;

signals:
    void deviceDiscovered(const AgDeviceInfo& info);
    void deviceLost(const QString& serial);
    void deviceChanged(const QString& serial);  // a known one announced a new name or address
    void connected();
    void disconnected();
    void operatorDisconnected();  // Disconnect was clicked, connected or not
    void pingAnswered();
    void authCodeRequired(quint64 attempt);
    void authCodeAccepted(const QString& code);
    void enteredAuthCodeDiscarded();
    void connectionError(const QString& msg);
    void initializationWarning(const QString& msg);
    void antennaSelectionRefused(const QString& msg);
    // A socket attempt has begun, from any path; carries the host it asked for.
    void attemptStarted(const QString& host);

    void antennasChanged();        // antenna list refreshed
    void bandsChanged();           // band list refreshed
    void portStatusChanged(int portId);  // port A or B status updated
    void presenceChanged(bool present);  // any device discovered/lost
    void radioBandChanged(int bandId);   // client-side band derived from radio freq
    void deviceInfoChanged();            // m_device fields updated from info get or beacon

private slots:
    void onDiscoveryDatagram();
    void onTcpConnected();
    void onTcpDisconnected();
    void onTcpReadyRead();
    void onTcpError();
    void onKeepAlive();

private:
    friend struct AntennaGeniusModelTestAccess;
    friend struct PeripheralConnectionTestAccess;
    std::function<void(const QString&, quint16)> m_connectTransport;
    Q_INVOKABLE void processTcpBytes(const QByteArray& bytes); // injected transport test seam
    Q_INVOKABLE void beginAttempt(); // same reset used before a real TCP connect
    Q_INVOKABLE void beginAttemptAt(const QString& host, quint16 port);
    Q_INVOKABLE void onAuthTimeout();
    Q_INVOKABLE void onGreetingTimeout();
    void processAnnouncement(const QByteArray& datagram);
    void pruneDiscoveredDevices();
    // Send a command, returns sequence number.
    int sendCommand(const QString& cmd);

    // Apply parsed `info get` key=value fields to m_device.
    // Shared by the inline body-parse path and the terminator path.
    void applyDeviceInfo(const QString& line);

    // Process a received line from TCP.
    void processLine(const QString& line);
    void processResponse(int seq, int code, const QString& body);
    void processStatus(const QString& body);
    bool authBlockedForTarget(const QString& target) const;
    int recordAuthFailure();
    void completePrologue();
    void sendAuthentication();
    void failAuthentication(const QString& reason, bool blockReconnect = true);

    // Parse helpers
    static QMap<QString, QString> parseKeyValues(const QString& text);
    AgPortStatus parsePortStatus(const QString& text) const;

    void loadAntennaSettings();
    void saveAntennaSettings();
    QJsonObject bandSettings(int portId, int bandId) const;
    void setBandSettings(int portId, int bandId, std::optional<int> rx, std::optional<int> tx,
                         bool clearExisting = false);
    void clearBandSettings(int portId, int bandId);
    void saveBandRxAntenna(int portId, int bandId, int antennaId);
    void saveBandTxAntenna(int portId, int bandId, int antennaId);
    std::optional<int> recallBandRxAntenna(int portId, int bandId) const;
    std::optional<int> recallBandTxAntenna(int portId, int bandId) const;
    void onBandChanged(int portId, int oldBand, int oldRxAnt, int oldTxAnt, int newBand);
    void selectAntennaPair(int portId, int rxAntenna, int txAntenna,
                           bool saveRx, bool saveTx, bool clearBandMemory = false);
    void recallBandAntennas(int portId, int bandId);
    bool antennaInUseByOtherPort(int portId, int antennaId) const;
    bool refuseSelectionWhileTransmitting(int portId, const QString& message = {});
    bool refuseSteering(int portId, const QString& whileTransmitting);
    AgPortStatus selectionState(int portId) const;
    void finishInitialPortStatus();
    void retryInitialStatus();
    bool hasCompletePortStatus(const QString& line, int portId) const;

    // Initialization sequence after TCP connect.
    void runInitSequence();

    // UDP discovery
    QUdpSocket* m_udpSocket{nullptr};
    QList<AgDeviceInfo> m_discoveredDevices;
    QHash<QString, int> m_silentChecks;   // serial → checks since it announced itself
    QTimer* m_discoveryTimeout{nullptr};  // prune stale devices
    QTimer* m_retryTimer{nullptr};        // retry bind if port busy

    // TCP connection
    QTcpSocket* m_tcpSocket{nullptr};
    std::function<void(const QByteArray&)> m_authCommandWriter;
    std::function<void(const QByteArray&)> m_commandWriter;
    AgDeviceInfo m_device;
    bool m_connected{false};
    bool m_gotPrologue{false};
    bool m_authPending{false};
    bool m_waitingForAuthCode{false};
    QHash<QString, int> m_authFailuresByTarget;
    quint64 m_authAttempt{0};
    QString m_authCode;
    bool m_userAuthCode{false};
    QString m_attemptEndpoint;
    QString m_attemptHost;
    QString m_userAuthEndpoint;
    bool m_authCloseReported{false};
    QTimer* m_authTimer{nullptr};
    // Bounds the wait between TCP connect and the "V<version> AG" greeting.
    QTimer* m_greetingTimer{nullptr};
    bool m_sawNonGreetingLine{false};
    QByteArray m_lineBuffer;

    // Command sequencing
    int m_nextSeq{1};

    // Pending multi-line responses: seq → (command, accumulated lines)
    struct PendingResponse {
        QString command;
        QStringList lines;
    };
    QMap<int, PendingResponse> m_pending;

    struct ConfigRequest {
        quint64 id{0};
        bool list{false};
        QStringList lines;
        QPointer<QObject> context;
        ConfigReply reply;
    };
    void finishConfigRequest(int seq, int code);
    void failConfigRequests();
    QHash<int, ConfigRequest> m_configRequests;
    quint64 m_nextConfigRequestId{0};

    // State
    QList<AgAntennaInfo> m_antennas;
    QList<AgBandInfo>    m_bands;
    AgPortStatus         m_portA;
    AgPortStatus         m_portB;
    struct PendingSelection {
        int sequence;
        quint64 generation;
        int rxAntenna;
        int txAntenna;
        int band;
        bool saveRx;
        bool saveTx;
        bool clearBandMemory;
        bool acknowledged{false}; // The device answered the command without an error.
    };
    std::optional<PendingSelection> m_pendingSelectionA;
    std::optional<PendingSelection> m_pendingSelectionB;
    quint64 m_selectionGeneration{0};
    QJsonObject m_antennaSettings;
    bool m_antennaSettingsWritable{true};
    bool m_initializingPorts{false};
    bool m_initialStatusRequired{false};
    bool m_initialPortAReady{false};
    bool m_initialPortBReady{false};
    bool m_initialAntennasReady{false};
    // A band recall refused while the port reported tx=1, re-run once tx=0 arrives.
    bool m_recallDeferredA{false};
    bool m_recallDeferredB{false};
    bool m_initializationWarningActive{false};
    int m_initialStatusRetryCount{0};
    int m_initialStatusRetryLimit{3};
    QTimer* m_portInitWatchdog{nullptr};
    QTimer* m_bandListRetry{nullptr};
    int m_bandListRetries{0};

    // Previous band per port (for detecting band changes)
    int m_prevBandA{-1};
    int m_prevBandB{-1};

    // Last band detected from radio frequency (for client-side band tracking)
    int m_lastRadioBand{0};

    // Cache of last radio frequency (MHz) — reprocessed when bands load.
    double m_lastRadioFreqMhz{0.0};

    // Keep-alive
    QTimer* m_keepAlive{nullptr};
    int m_unansweredPings{0};    // pings sent since the last byte arrived
    bool m_pingAnswered{false};  // on this connection

    // Auto-reconnect
    bool    m_autoReconnect{false};
    // Global "Reconnect automatically" and the connected device's "Connect
    // automatically" (ShackSwitch and Antenna Genius keep separate toggles).
    bool reconnectAllowed() const;
    bool    m_deliberateDisconnect{false};
    bool    m_operatorDisconnected{false};  // until something asks for a connection again
    QTimer* m_reconnectTimer{nullptr};
    std::optional<AgDeviceInfo> m_deferredShackSwitch;

    // Track init commands
    int m_seqAntennaList{0};
    int m_seqBandList{0};
    int m_seqPortA{0};
    int m_seqPortB{0};
    int m_seqSubPort{0};
    int m_seqSubRelay{0};
    int m_seqInfo{-1};
    QTimer* m_initWatchdog{nullptr};  // falls back to runInitSequence() if info get does not answer
};

} // namespace AetherSDR
