#include "FreeDvClient.h"
#include "LogManager.h"
#include "AppSettings.h"
#include <QCoreApplication>

#include <QJsonDocument>
#include <QStandardPaths>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <chrono>
#include <cmath>

namespace AetherSDR {

FreeDvClient::FreeDvClient(QObject* parent)
    : QObject(parent)
{
    // WebSocket + timers are created in initialize() on the SpotClients thread (#1929).
}

void FreeDvClient::initialize()
{
    if (m_ws) return;

    qRegisterMetaType<AetherSDR::FreeDvClient::StationInfo>();

    m_ws = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    m_pingTimer = new QTimer(this);
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setObjectName(QStringLiteral("reconnectTimer"));
    m_snrTimer = new QTimer(this);

    m_pingTimer->setSingleShot(false);
    m_reconnectTimer->setSingleShot(true);
    m_silenceTimer = new QTimer(this);
    m_silenceTimer->setObjectName(QStringLiteral("silenceTimer"));
    m_silenceTimer->setSingleShot(true);
    m_snrTimer->setSingleShot(false);
    m_snrTimer->setInterval(1000);

    connect(m_ws, &QWebSocket::connected, this, &FreeDvClient::onWsConnected);
    connect(m_ws, &QWebSocket::disconnected, this, &FreeDvClient::onWsDisconnected);
    connect(m_ws, &QWebSocket::textMessageReceived, this, &FreeDvClient::onWsTextMessage);
    connect(m_ws, &QWebSocket::errorOccurred, this, &FreeDvClient::onWsError);
    connect(m_reconnectTimer, &QTimer::timeout, this, &FreeDvClient::onReconnectTimer);
    connect(m_snrTimer,       &QTimer::timeout, this, &FreeDvClient::onSnrTimer);

    connect(m_silenceTimer, &QTimer::timeout, this, [this] {
        qCWarning(lcDxCluster) << "FreeDvClient: no data from server - reconnecting";
        emit connectionError(QStringLiteral("No data from server, reconnecting"));
        m_ws->abort();
    });

    // Engine.IO ping keepalive — reply is handled in handleEngineIO
    connect(m_pingTimer, &QTimer::timeout, this, [this] {
        if (m_ws->state() == QAbstractSocket::ConnectedState)
            m_ws->sendTextMessage("2");  // client-side ping
    });
}

FreeDvClient::~FreeDvClient()
{
    stopConnection();
    m_logFile.close();
}

QString FreeDvClient::logFilePath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
           + "/AetherSDR/spothub/freedv.log";
}

void FreeDvClient::startConnection()
{
    if (m_connected.load()) return;

    qCDebug(lcDxCluster) << "FreeDvClient: connecting to qso.freedv.org";

    // Open log file (truncate on each start)
    m_logFile.close();
    m_logFile.setFileName(logFilePath());
    QDir().mkpath(QFileInfo(m_logFile).absolutePath());
    if (m_logFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        m_logFile.write(QString("--- FreeDV Reporter connected at %1 ---\n")
            .arg(QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd HH:mm:ss UTC")).toUtf8());
        m_logFile.flush();
    }

    m_stations.clear();
    m_intentionalDisconnect = false;
    m_reconnectAttempts = 0;
    m_ws->open(QUrl(WsUrl));
    emit started();
}

void FreeDvClient::stopConnection()
{
    m_intentionalDisconnect = true;
    // disableReporting() just before this leaves the flag set, and the next
    // session's first dropped connection would then skip the backoff.
    m_authNeedsRefresh = false;
    if (m_pingTimer) m_pingTimer->stop();
    if (m_reconnectTimer) m_reconnectTimer->stop();
    if (m_silenceTimer) m_silenceTimer->stop();

    if (m_ws && m_ws->state() != QAbstractSocket::UnconnectedState)
        m_ws->close();

    m_connected.store(false);
    emit stationsCleared();
    m_stations.clear();
    emit stopped();
}

// ── WebSocket slots ─────────────────────────────────────────────────────

void FreeDvClient::onWsConnected()
{
    qCDebug(lcDxCluster) << "FreeDvClient: WebSocket connected";
    // Engine.IO open packet will arrive as the first text message
    m_silenceTimer->start(DefaultPingIntervalMs + DefaultPingTimeoutMs);
}

void FreeDvClient::onWsDisconnected()
{
    m_connected.store(false);
    m_pingTimer->stop();
    m_silenceTimer->stop();
    emit stationsCleared();
    m_stations.clear();

    if (m_intentionalDisconnect) {
        qCDebug(lcDxCluster) << "FreeDvClient: disconnected (intentional)";
        return;
    }

    if (m_authNeedsRefresh) {
        // Reconnect immediately with updated auth (view↔full switch due to RADE activation)
        m_authNeedsRefresh = false;
        m_reconnectAttempts = 0;
        qCDebug(lcDxCluster) << "FreeDvClient: reconnecting with updated auth";
        m_ws->open(QUrl(WsUrl));
        return;
    }

    // Auto-reconnect with exponential backoff
    int delay = std::min(InitialReconnectDelayMs * (1 << std::min(m_reconnectAttempts, 4)),
                         MaxReconnectDelayMs);
    qCDebug(lcDxCluster) << "FreeDvClient: disconnected, reconnecting in" << delay << "ms";
    emit rawLineReceived(QString("--- Disconnected, reconnecting in %1s ---").arg(delay / 1000));
    m_reconnectTimer->start(delay);
}

void FreeDvClient::onWsError(QAbstractSocket::SocketError err)
{
    Q_UNUSED(err);
    QString msg = m_ws->errorString();
    qCWarning(lcDxCluster) << "FreeDvClient: WebSocket error:" << msg;
    emit connectionError(msg);
}

void FreeDvClient::onReconnectTimer()
{
    if (m_intentionalDisconnect) return;
    m_reconnectAttempts++;
    qCDebug(lcDxCluster) << "FreeDvClient: reconnect attempt" << m_reconnectAttempts;
    m_ws->open(QUrl(WsUrl));
}

// ── Engine.IO / Socket.IO framing ───────────────────────────────────────

void FreeDvClient::onWsTextMessage(const QString& message)
{
    if (message.isEmpty()) return;
    if (m_silenceTimer->isActive()) m_silenceTimer->start();
    handleEngineIO(message);
}

void FreeDvClient::handleEngineIO(const QString& raw)
{
    QChar type = raw.at(0);

    if (type == '0') {
        // Engine.IO Open — server sends JSON with sid, pingInterval, pingTimeout
        QJsonDocument doc = QJsonDocument::fromJson(raw.mid(1).toUtf8());
        QJsonObject obj = doc.object();
        m_pingIntervalMs = obj.value("pingInterval").toInt(DefaultPingIntervalMs);
        m_pingTimer->start(m_pingIntervalMs);
        m_silenceTimer->setInterval(std::chrono::milliseconds(
            qint64(m_pingIntervalMs) + obj.value("pingTimeout").toInt(DefaultPingTimeoutMs)));
        m_silenceTimer->start();

        // Send Socket.IO Connect packet ("40" = Engine.IO Message + Socket.IO Connect).
        // role="report" is required for full-participant auth — without it the server
        // immediately disconnects. rx_only and os are also required by the server.
        // version carries "AetherSDR <ver> RADE v<N>" so both app and engine version
        // are visible on the FreeDV Reporter website.
        QJsonObject auth;
        if (m_reportingEnabled && !m_myCallsign.isEmpty()) {
            auth["role"]             = QString("report");
            auth["callsign"]         = m_myCallsign;
            auth["grid_square"]      = m_myGrid;
            auth["version"]          = m_mySoftwareVersion;
            auth["rx_only"]          = false;
#if defined(Q_OS_WIN)
            auth["os"]               = QString("windows");
#elif defined(Q_OS_MACOS)
            auth["os"]               = QString("macos");
#else
            auth["os"]               = QString("linux");
#endif
            auth["protocol_version"] = 2;
        } else {
            auth["role"]             = QString("view");
            auth["protocol_version"] = 2;
        }
        m_ws->sendTextMessage("40" + QString::fromUtf8(
            QJsonDocument(auth).toJson(QJsonDocument::Compact)));
        return;
    }

    if (type == '2') {
        // Engine.IO Ping → reply with Pong
        m_ws->sendTextMessage("3");
        return;
    }

    if (type == '3') {
        // Engine.IO Pong — response to our keepalive ping
        return;
    }

    if (type == '4') {
        // Engine.IO Message — contains Socket.IO payload
        handleSocketIO(raw.mid(1));
        return;
    }
    // type '6' = noop, others = ignore
}

void FreeDvClient::handleSocketIO(const QString& payload)
{
    if (payload.isEmpty()) return;

    QChar sioType = payload.at(0);

    if (sioType == '0') {
        // Socket.IO Connect ACK — "0{"sid":"..."}"
        m_connected.store(true);
        m_reconnectAttempts = 0;
        qCDebug(lcDxCluster) << "FreeDvClient: Socket.IO connected";
        emit rawLineReceived("Connected to qso.freedv.org");
        if (m_reportingEnabled && !m_myCallsign.isEmpty()) {
            // Server knows our callsign/grid from auth; freq_change only needs
            // the frequency.
            if (m_myFreqMhz > 0.0)
                sendFreqChange(m_myFreqMhz);
            sendTxReport();
            if (!m_myMessage.isEmpty())
                sendEvent("message_update", QJsonObject{{"message", m_myMessage}});
        }
        return;
    }

    if (sioType == '2') {
        // Socket.IO Event — "2["event_name",{...}]"
        QString json = payload.mid(1);
        QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
        if (!doc.isArray()) return;
        QJsonArray arr = doc.array();
        if (arr.size() < 2) return;

        QString eventName = arr[0].toString();
        if (eventName == "bulk_update") {
            onBulkUpdate(arr[1].toArray());
        } else {
            handleEvent(eventName, arr[1].toObject());
        }
        return;
    }

    if (sioType == '1') {
        // Socket.IO Disconnect
        qCDebug(lcDxCluster) << "FreeDvClient: server disconnected us";
        m_connected.store(false);
        return;
    }
}

// ── Event dispatch ──────────────────────────────────────────────────────

void FreeDvClient::handleEvent(const QString& eventName, const QJsonObject& data)
{
    if      (eventName == "new_connection")    onNewConnection(data);
    else if (eventName == "freq_change")       onFreqChange(data);
    else if (eventName == "rx_report")         onRxReport(data);
    else if (eventName == "tx_report")         onTxReport(data);
    else if (eventName == "remove_connection") onRemoveConnection(data);
    else if (eventName == "message_update")    onMessageUpdate(data);
    // Silently ignore: connection_successful, chat_*, etc.
}

void FreeDvClient::onNewConnection(const QJsonObject& data)
{
    QString sid = data["sid"].toString();
    StationInfo info;
    info.callsign   = data["callsign"].toString();
    info.gridSquare  = data["grid_square"].toString();
    info.rxOnly      = data["rx_only"].toBool();
    info.version     = data["version"].toString();
    info.status      = info.rxOnly ? QStringLiteral("RX Only") : QStringLiteral("RX");
    info.lastUpdate  = QDateTime::currentDateTimeUtc();
    m_stations[sid]  = info;
    emit stationUpdated(sid, m_stations[sid]);
}

void FreeDvClient::onFreqChange(const QJsonObject& data)
{
    QString sid = data["sid"].toString();
    double freqMhz = data["freq"].toDouble() / 1.0e6;

    // Update station map (create entry if new_connection hasn't arrived yet)
    if (!m_stations.contains(sid)) {
        StationInfo info;
        info.callsign = data["callsign"].toString();
        info.gridSquare = data["grid_square"].toString();
        m_stations[sid] = info;
    }
    auto& info = m_stations[sid];
    info.freqMhz = freqMhz;

    // Also pick up callsign/grid if present (bulk_update freq_change includes them)
    if (info.callsign.isEmpty())
        info.callsign = data["callsign"].toString();
    if (info.gridSquare.isEmpty())
        info.gridSquare = data["grid_square"].toString();

    // Only reset status to RX if the station is not actively transmitting.
    // freq_change during TX (e.g. VFO retune) must not clear the TX state;
    // only tx_report{transmitting=false} owns that transition.
    if (!info.rxOnly && info.status != QStringLiteral("TX"))
        info.status = QStringLiteral("RX");
    info.lastUpdate = QDateTime::currentDateTimeUtc();
    emit stationUpdated(sid, info);
    // No spot emitted here — freq_change fires on connect and on every
    // VFO retune, including from stations that are only scanning.  Spots
    // are created in onTxReport() when a station explicitly signals that
    // it has begun transmitting.
    if (freqMhz <= 0.0) return;

    QString logLine = QString("%1  %2  %3 MHz  freq_change")
        .arg(QDateTime::currentDateTimeUtc().time().toString("HH:mm"),
             info.callsign, QString::number(freqMhz, 'f', 4));
    if (m_logFile.isOpen()) {
        m_logFile.write((logLine + "\n").toUtf8());
        m_logFile.flush();
    }
    emit rawLineReceived(logLine);
}

void FreeDvClient::onTxReport(const QJsonObject& data)
{
    QString sid = data["sid"].toString();
    if (!m_stations.contains(sid)) return;
    auto& info = m_stations[sid];

    // Mode is the primary payload of tx_report — update unconditionally.
    const QString mode = data["mode"].toString();
    if (!mode.isEmpty())
        info.mode = mode;

    // tx_report carries transmitting=true (on-air now) or transmitting=false
    // (mode metadata for a currently-RX station, or TX ended).
    const bool transmitting = data["transmitting"].toBool();

    // ── Reporter path — no spot-emission gates ────────────────────────────
    // Emit stationUpdated unconditionally so the reporter window sees mode
    // changes, TX start, and TX end regardless of whether a spot can be
    // formed. Guard status mutation for RX-only stations, but still emit.
    if (info.status != QStringLiteral("RX Only")) {
        if (transmitting) {
            info.status     = QStringLiteral("TX");
            info.lastTxTime = QDateTime::currentDateTimeUtc();
            info.lastUpdate = QDateTime::currentDateTimeUtc();
        } else if (info.status == QStringLiteral("TX")) {
            // Stop-TX: revert to RX. Applies to both live events and bulk_update
            // snapshot entries — the server includes the full chronological
            // tx_report sequence in bulk_update, so transmitting=false here means
            // the station has genuinely stopped TX.
            info.status     = QStringLiteral("RX");
            info.lastUpdate = QDateTime::currentDateTimeUtc();
        }
    }
    emit stationUpdated(sid, info);

    // ── Spot path — live TX start with known freq and callsign only ───────
    if (!transmitting || m_inBulkUpdate) return;
    if (info.freqMhz <= 0.0 || info.callsign.isEmpty()) return;

    DxSpot spot;
    spot.dxCall      = info.callsign;
    spot.spotterCall = info.callsign;  // self-reported
    spot.freqMhz     = info.freqMhz;
    spot.source      = "FreeDV";
    spot.comment     = info.mode.isEmpty() ? "FreeDV" : info.mode;
    if (!info.gridSquare.isEmpty())
        spot.comment += " " + info.gridSquare;
    spot.utcTime     = QDateTime::currentDateTimeUtc().time();
    spot.lifetimeSec = 0;

    QString freedvColor = AppSettings::instance().value("FreeDvSpotColor", "#FF8C00").toString();
    if (freedvColor.length() == 7)
        freedvColor = "#FF" + freedvColor.mid(1);
    spot.color = freedvColor;

    QString logLine = QString("%1  %2  %3 MHz  TX %4")
        .arg(spot.utcTime.toString("HH:mm"), info.callsign,
             QString::number(info.freqMhz, 'f', 4), info.mode);
    if (m_logFile.isOpen()) {
        m_logFile.write((logLine + "\n").toUtf8());
        m_logFile.flush();
    }
    emit rawLineReceived(logLine);
    emit spotReceived(spot);
}

void FreeDvClient::onRemoveConnection(const QJsonObject& data)
{
    QString sid = data["sid"].toString();
    emit stationRemoved(sid);
    m_stations.remove(sid);
}

void FreeDvClient::onMessageUpdate(const QJsonObject& data)
{
    QString sid = data["sid"].toString();
    if (!m_stations.contains(sid)) return;
    auto& info    = m_stations[sid];
    info.message  = data["message"].toString();
    info.lastUpdate = QDateTime::currentDateTimeUtc();
    emit stationUpdated(sid, info);
}

void FreeDvClient::onBulkUpdate(const QJsonArray& pairs)
{
    // The station list comes as one bulk_update, and live events then come in small
    // ones too. What a bundle says of a station that joins in that same bundle is
    // its state so far; the rest is happening now.
    QSet<QString> joining;
    for (const auto& item : pairs) {
        const QJsonArray pair = item.toArray();
        if (pair.size() >= 2 && pair[0].toString() == QLatin1String("new_connection")) {
            joining.insert(pair[1].toObject()["sid"].toString());
        }
    }
    for (const auto& item : pairs) {
        const QJsonArray pair = item.toArray();
        if (pair.size() < 2) continue;
        const QJsonObject data = pair[1].toObject();
        m_inBulkUpdate = joining.contains(data["sid"].toString());
        handleEvent(pair[0].toString(), data);
    }
    m_inBulkUpdate = false;
}

void FreeDvClient::onRxReport(const QJsonObject& data)
{
    QString sid          = data["sid"].toString();
    QString receiverCall = data["receiver_callsign"].toString();
    QString txCall       = data["callsign"].toString();
    QString mode         = data["mode"].toString();
    double  snr          = data["snr"].toDouble();
    QString grid         = data["receiver_grid_square"].toString();

    // ── Reporter path — no spot-emission gates ────────────────────────────
    // Assign rxCallsign unconditionally: "" pre-EOO (clears stale callsign),
    // populated string at EOO. The model uses the "" → non-empty transition
    // to detect EOO and clear the RX highlight immediately.
    if (m_stations.contains(sid)) {
        auto& rxInfo      = m_stations[sid];
        rxInfo.snr        = static_cast<float>(snr);
        rxInfo.rxCallsign = txCall;
        rxInfo.lastUpdate = QDateTime::currentDateTimeUtc();
        emit stationUpdated(sid, rxInfo);
    }

    // ── Spot path — requires TX callsign and known receiver frequency ─────
    if (txCall.isEmpty()) return;

    double freqMhz = 0.0;
    if (m_stations.contains(sid))
        freqMhz = m_stations[sid].freqMhz;
    if (freqMhz <= 0.0) return;

    DxSpot spot;
    spot.dxCall      = txCall;
    spot.spotterCall = receiverCall;
    spot.freqMhz     = freqMhz;
    spot.snr         = static_cast<int>(std::round(snr));
    spot.hasSnr      = true;
    spot.source      = "FreeDV";
    spot.comment     = mode;
    if (!grid.isEmpty())
        spot.comment += " " + grid;
    spot.utcTime     = QDateTime::currentDateTimeUtc().time();
    spot.lifetimeSec = 0;  // use source default from AppSettings

    // Apply FreeDV spot color
    QString freedvColor = AppSettings::instance().value("FreeDvSpotColor", "#FF8C00").toString();
    if (freedvColor.length() == 7)
        freedvColor = "#FF" + freedvColor.mid(1);
    spot.color = freedvColor;

    // Log
    QString logLine = QString("%1  %2 heard %3  %4 MHz  SNR %5 dB  %6")
        .arg(spot.utcTime.toString("HH:mm"), receiverCall, txCall,
             QString::number(freqMhz, 'f', 4),
             QString::number(snr, 'f', 1), mode);
    if (m_logFile.isOpen()) {
        m_logFile.write((logLine + "\n").toUtf8());
        m_logFile.flush();
    }
    emit rawLineReceived(logLine);
    emit spotReceived(spot);
}

// ── Station reporting ───────────────────────────────────────────────────

void FreeDvClient::sendEvent(const QString& name, const QJsonObject& data)
{
    if (m_ws->state() != QAbstractSocket::ConnectedState) return;
    QJsonArray arr;
    arr.append(name);
    arr.append(data);
    m_ws->sendTextMessage("42" + QString::fromUtf8(
        QJsonDocument(arr).toJson(QJsonDocument::Compact)));
}

void FreeDvClient::sendFreqChange(double freqMhz)
{
    QString sideband;
    {
        QMutexLocker lock(&m_reportingModeMutex);
        sideband = m_reportingSideband;
    }
    sendEvent("freq_change", QJsonObject{
        {"freq",     qRound64(freqMhz * 1.0e6)},
        {"sideband", sideband}
    });
}

void FreeDvClient::sendTxReport()
{
    sendEvent("tx_report", QJsonObject{
        {"mode",         reportingMode()},
        {"transmitting", m_transmitting}
    });
}

void FreeDvClient::sendRxReport()
{
    if (!m_reportingEnabled || !m_connected.load()) return;
    if (m_lastSnr <= -99.0f) return;
    qCDebug(lcDxCluster) << "FreeDvClient: rx_report — callsign='"
                         << m_rxCallsign << "' snr=" << m_lastSnr;
    sendEvent("rx_report", QJsonObject{
        {"callsign", m_rxCallsign},
        {"mode",     reportingMode()},
        {"snr",      qRound(m_lastSnr)}
    });
}

void FreeDvClient::enableReporting(const QString& callsign, const QString& grid,
                                    const QString& message,
                                    const QString& softwareVersion, double freqMhz)
{
    m_myCallsign         = callsign;
    m_myGrid             = grid;
    m_mySoftwareVersion  = softwareVersion;
    m_myFreqMhz          = freqMhz;
    m_myMessage          = message;
    m_transmitting       = false;
    m_receiveBlanked     = false;
    m_rxCallsign.clear();
    m_reportingEnabled   = true;
    m_snrTimer->start();

    qCDebug(lcDxCluster) << "FreeDvClient: reporting enabled for" << callsign
                          << "grid" << grid << "freq" << freqMhz << "MHz";
    emit reportingStateChanged(true);

    if (m_connected.load() &&
        m_ws->state() != QAbstractSocket::ClosingState) {
        // Already connected as view — reconnect immediately with full-participant auth
        m_authNeedsRefresh = true;
        m_pingTimer->stop();
        m_ws->close();
    }
    // If not yet connected, the next connect will use full auth automatically
}

void FreeDvClient::disableReporting()
{
    if (!m_reportingEnabled) return;
    m_reportingEnabled = false;
    m_snrTimer->stop();
    m_radeSynced = false;
    m_lastSnr    = -99.0f;
    m_transmitting = false;
    m_rxCallsign.clear();

    qCDebug(lcDxCluster) << "FreeDvClient: reporting disabled";
    emit reportingStateChanged(false);

    if (m_connected.load() &&
        m_ws->state() != QAbstractSocket::ClosingState) {
        sendEvent("message_update", QJsonObject{{"message", QString()}});
        // freq=0 signals departure — server removes us from the map
        sendFreqChange(0.0);
        // Reconnect as view-only
        m_authNeedsRefresh = true;
        m_pingTimer->stop();
        m_ws->close();
    }
    m_myMessage.clear();
}

void FreeDvClient::updateMessage(const QString& message)
{
    m_myMessage = message;
    if (!m_reportingEnabled || !m_connected.load() || m_myCallsign.isEmpty()) return;
    sendEvent("message_update", QJsonObject{{"message", message}});
}

void FreeDvClient::reportFreqChange(double freqMhz)
{
    m_myFreqMhz = freqMhz;
    // The server files an rx_report under our last freq_change, so what was
    // received on the old frequency would be spotted on the new one. Wait for a
    // new SNR estimate; RAD2 decodes the callsign again within one text cycle.
    m_rxCallsign.clear();
    m_lastSnr = -99.0f;
    if (!m_reportingEnabled || !m_connected.load()) return;
    sendFreqChange(freqMhz);
}

void FreeDvClient::setReportingMode(const QString& mode, const QString& sideband)
{
    if (mode.isEmpty()) return;   // an empty mode would publish an unlabelled spot
    QMutexLocker lock(&m_reportingModeMutex);
    m_reportingMode = mode;
    m_reportingSideband = sideband;
}

bool FreeDvClient::isReportableCallsign(const QString& text)
{
    // anchoredPattern() ends with \z, so unlike "$" it does not accept a
    // trailing newline.
    static const QRegularExpression pattern(QRegularExpression::anchoredPattern(
        QStringLiteral("([A-Za-z0-9]+/)?[A-Za-z0-9]{1,3}[0-9][A-Za-z0-9]*[A-Za-z](/[A-Za-z0-9]+)?")));
    return pattern.match(text).hasMatch();
}

QString FreeDvClient::reportingMode() const
{
    QMutexLocker lock(&m_reportingModeMutex);
    return m_reportingMode;
}

void FreeDvClient::reportTxState(bool transmitting)
{
    if (!m_reportingEnabled || transmitting == m_transmitting) return;
    m_transmitting = transmitting;
    // Whoever answers may be a different station. onSnrTimer() is silent for the
    // rest of the over.
    if (transmitting) {
        m_rxCallsign.clear();
        m_lastSnr = -99.0f;
    }
    if (!m_connected.load()) return;
    sendTxReport();
}

void FreeDvClient::setReceiveBlanked(bool blanked)
{
    m_receiveBlanked = blanked;
}

void FreeDvClient::updateRxSnr(float snrDb)
{
    // Measured before the radio transmitted, delivered after.
    if (m_transmitting || m_receiveBlanked) return;
    m_lastSnr = snrDb;
}

void FreeDvClient::updateRxSynced(bool synced)
{
    m_radeSynced = synced;
    if (!synced) {
        m_lastSnr = -99.0f;
        if (!m_rxCallsign.isEmpty()) {
            qCDebug(lcDxCluster) << "FreeDvClient: sync lost — clearing rx callsign" << m_rxCallsign;
        }
        m_rxCallsign.clear();
    }
}

void FreeDvClient::updateRxText(const QString& text)
{
    if (!m_reportingEnabled || m_transmitting || m_receiveBlanked) return;
    if (!isReportableCallsign(text)) {
        qCDebug(lcDxCluster) << "FreeDvClient: received text is not a callsign, not reported:"
                             << text;
        return;
    }
    // The engine reports the text before the sync change of the same block, and
    // reporting can be switched on in the middle of an over.
    m_radeSynced = true;

    const QString callsign = text.toUpper();
    if (callsign == m_rxCallsign) return;   // the 1 s timer carries repeats
    m_rxCallsign = callsign;
    // If the SNR is not known yet this sends nothing, and the timer reports it.
    sendRxReport();
}

void FreeDvClient::onSnrTimer()
{
    if (!m_radeSynced) return;
    // The receiver gets no audio while we transmit, so its sync can stay up
    // through the over.
    if (m_transmitting || m_receiveBlanked) return;
    // Sync is enough, with an empty callsign until one decodes, as freedv-gui
    // reports it. A mistuned signal can hold V2 sync and be reported too, but
    // waiting for a callsign hid weak stations that were being received.
    sendRxReport();
}

} // namespace AetherSDR
