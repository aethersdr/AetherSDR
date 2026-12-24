#include "DxClusterClient.h"
#include "DxSpotLineParser.h"
#include "AppSettings.h"
#include "LogManager.h"

#include <QStandardPaths>
#include <QDateTime>
#include <QDir>
#include <QStringList>
#include <algorithm>

namespace AetherSDR {

// Cap the line-assembly buffer.  A buggy or hostile cluster server that
// dribbles bytes without ever sending '\n' would otherwise grow m_readBuffer
// unbounded until QByteArray refuses to allocate (process OOM).  DX cluster
// banners can be multi-paragraph, but 16 MiB without a newline is well past
// any legitimate burst.  Same pattern as RadioConnection / WanConnection
// (issue #2955) and GHSA-7w4w-wfqm-wh93 (M2, RigctlServer).
static constexpr int kMaxReadBuffer = 16 * 1024 * 1024;

DxClusterClient::DxClusterClient(QObject* parent)
    : QObject(parent)
{
    // Socket and timer are created in initialize() on the SpotClients thread (#1929).
}

void DxClusterClient::initialize()
{
    if (m_socket) return;  // already initialized

    m_socket = new QTcpSocket(this);
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setObjectName(QStringLiteral("reconnectTimer"));

    connect(m_socket, &QTcpSocket::connected,    this, &DxClusterClient::onConnected);
    connect(m_socket, &QTcpSocket::disconnected, this, &DxClusterClient::onDisconnected);
    connect(m_socket, &QTcpSocket::readyRead,    this, &DxClusterClient::onReadyRead);
    connect(m_socket, &QAbstractSocket::errorOccurred,
            this, &DxClusterClient::onSocketError);

    m_reconnectTimer->setSingleShot(true);
    connect(m_reconnectTimer, &QTimer::timeout, this, &DxClusterClient::onReconnectTimer);

    m_silenceTimer = new QTimer(this);
    m_silenceTimer->setObjectName(QStringLiteral("silenceTimer"));
    m_silenceTimer->setSingleShot(true);
    connect(m_silenceTimer, &QTimer::timeout, this, &DxClusterClient::onSilenceTimer);
}

DxClusterClient::~DxClusterClient()
{
    m_intentionalDisconnect = true;
    if (m_reconnectTimer) m_reconnectTimer->stop();
    if (m_silenceTimer) m_silenceTimer->stop();
    m_logFile.close();
    if (m_socket && m_socket->state() != QAbstractSocket::UnconnectedState)
        m_socket->abort();
}

QString DxClusterClient::logFilePath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
           + "/AetherSDR/spothub/" + m_logFileName;
}

void DxClusterClient::connectToCluster(const QString& host, quint16 port, const QString& callsign)
{
    if (m_connected || m_socket->state() == QAbstractSocket::ConnectingState) {
        qCWarning(lcDxCluster) << "DxClusterClient: connect attempt already in progress";
        return;
    }

    m_host = host;
    m_port = port;
    m_callsign = callsign;
    m_loggedIn = false;
    m_goCluster = false;
    m_intentionalDisconnect = false;
    m_readBuffer.clear();

    qCDebug(lcDxCluster) << "DxClusterClient: connecting to" << host << ":" << port;
    m_socket->connectToHost(host, port);

    // Connection timeout — capture epoch so a stale timeout from attempt N cannot
    // abort a later attempt that has already succeeded (#2380).
    const int epoch = ++m_connectEpoch;
    QTimer::singleShot(ConnectTimeoutMs, this, [this, epoch] {
        if (m_connectEpoch != epoch) return;  // superseded by a later attempt
        if (!m_connected && m_socket->state() != QAbstractSocket::ConnectedState) {
            qCWarning(lcDxCluster) << "DxClusterClient: connection timeout";
            m_socket->abort();
            emit connectionError("Connection timeout");
            scheduleReconnect();
        }
    });
}

void DxClusterClient::disconnect()
{
    m_intentionalDisconnect = true;
    m_reconnectTimer->stop();
    m_silenceTimer->stop();
    if (m_connected) {
        m_socket->write("bye\r\n");
        m_socket->flush();
    }
    m_socket->disconnectFromHost();
}

void DxClusterClient::sendCommand(const QString& cmd)
{
    if (!m_connected) return;
    qCDebug(lcDxCluster) << "DxClusterClient TX:" << cmd;
    appendLog("> " + cmd);
    m_socket->write((cmd + "\r\n").toLatin1());
}

// ── Socket slots ────────────────────────────────────────────────────────────

void DxClusterClient::onConnected()
{
    qCDebug(lcDxCluster) << "DxClusterClient: TCP connected to" << m_host;
    m_connected = true;
    m_reconnectAttempts = 0;
    m_silenceProbeSent = false;
    m_silenceTimer->start(SilenceProbeMs);

    // Open log file (truncate on each new connection)
    m_logFile.close();
    m_logFile.setFileName(logFilePath());
    QDir().mkpath(QFileInfo(m_logFile).absolutePath());
    m_connectedAtUtc = QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd HH:mm:ss UTC");
    m_logNeedsHeader = false;
    if (m_logFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        writeLogSessionHeader();
    }

    emit connected();
}

void DxClusterClient::onDisconnected()
{
    qCDebug(lcDxCluster) << "DxClusterClient: disconnected";
    bool wasConnected = m_connected;
    m_connected = false;
    m_loggedIn = false;
    m_silenceTimer->stop();

    if (wasConnected)
        emit disconnected();

    scheduleReconnect();
}

void DxClusterClient::onSocketError(QAbstractSocket::SocketError /*err*/)
{
    QString msg = m_socket->errorString();
    qCWarning(lcDxCluster) << "DxClusterClient: socket error:" << msg;
    emit connectionError(msg);
    // When a connection attempt fails (ConnectingState → error), Qt does NOT emit
    // disconnected(), so onDisconnected() never fires. Arm the reconnect timer
    // here so the chain continues after a failed attempt (#2380).
    if (!m_connected) {
        scheduleReconnect();
    }
}

void DxClusterClient::scheduleReconnect()
{
    if (m_intentionalDisconnect) return;
    if (m_reconnectTimer->isActive()) return;  // already scheduled — don't compound backoff
    int delay = std::min(InitialReconnectDelayMs * (1 << std::min(m_reconnectAttempts, 4)),
                         MaxReconnectDelayMs);
    qCDebug(lcDxCluster) << "DxClusterClient: reconnecting in" << delay
                         << "ms (attempt" << m_reconnectAttempts + 1 << ")";
    m_reconnectTimer->start(delay);
    m_reconnectAttempts++;
}

void DxClusterClient::onReconnectTimer()
{
    if (m_intentionalDisconnect) return;
    qCDebug(lcDxCluster) << "DxClusterClient: attempting reconnect";
    connectToCluster(m_host, m_port, m_callsign);
}

void DxClusterClient::onSilenceTimer()
{
    if (!m_connected || !m_loggedIn) return;

    if (!m_silenceProbeSent) {
        m_silenceProbeSent = true;
        m_silenceTimer->start(SilenceReplyMs);
        sendCommand(QStringLiteral("sh/time"));
        return;
    }

    qCWarning(lcDxCluster) << "DxClusterClient: no data from" << m_host << "- reconnecting";
    emit connectionError(QStringLiteral("No data from server, reconnecting"));
    m_socket->abort();
}

// ── Line-buffered read ──────────────────────────────────────────────────────

void DxClusterClient::stripTelnetIAC()
{
    // Remove telnet IAC sequences (0xFF + command byte + option byte)
    int i = 0;
    while (i < m_readBuffer.size()) {
        if (static_cast<unsigned char>(m_readBuffer[i]) == 0xFF && i + 2 < m_readBuffer.size()) {
            m_readBuffer.remove(i, 3);
        } else {
            i++;
        }
    }
}

void DxClusterClient::onReadyRead()
{
    m_silenceProbeSent = false;
    m_silenceTimer->start(SilenceProbeMs);
    m_readBuffer.append(m_socket->readAll());
    // Cap check goes *after* stripTelnetIAC() so a flood of IAC noise that
    // compresses away doesn't spuriously trip the limit.
    stripTelnetIAC();
    if (m_readBuffer.size() > kMaxReadBuffer) {
        qCWarning(lcDxCluster) << "DxClusterClient: read buffer exceeded"
                               << kMaxReadBuffer << "bytes without newline — disconnecting";
        m_socket->disconnectFromHost();
        m_readBuffer.clear();
        return;
    }

    while (true) {
        int idx = m_readBuffer.indexOf('\n');
        if (idx < 0) {
            // No newline yet — check for login prompt (may not end with \n)
            if (!m_loggedIn) {
                QString partial = QString::fromLatin1(m_readBuffer).trimmed();
                if (isLoginPrompt(partial)) {
                    qCDebug(lcDxCluster) << "DxClusterClient: login prompt detected (no newline):" << partial;
                    m_readBuffer.clear();
                    m_socket->write((m_callsign + "\r\n").toLatin1());
                    m_loggedIn = true;
                    qCDebug(lcDxCluster) << "DxClusterClient: sent callsign" << m_callsign;
                    sendStartupCommands();
                }
            }
            break;
        }

        QString line = QString::fromLatin1(m_readBuffer.left(idx)).trimmed();
        m_readBuffer.remove(0, idx + 1);

        // Strip non-printable control characters that some DX cluster
        // software appends to spot lines (BEL 0x07 as a TTY alert is the
        // most common, but C1 controls in 0x80–0x9F have also been seen
        // in the wild).  trimmed() above only handles ASCII whitespace,
        // so these otherwise render as missing-glyph boxes in the
        // console and contaminate spot.comment captured by the regex in
        // handleLine().  Keep TAB (0x09); drop everything else in
        // {0x00–0x1F, 0x7F–0x9F}.
        auto isControl = [](QChar c) {
            const ushort u = c.unicode();
            if (u == '\t') return false;
            return u < 0x20 || (u >= 0x7F && u <= 0x9F);
        };
        if (std::any_of(line.cbegin(), line.cend(), isControl)) {
            QString cleaned;
            cleaned.reserve(line.size());
            for (QChar c : line) {
                if (!isControl(c))
                    cleaned.append(c);
            }
            // Trim again: "…1830Z <BEL>" leaves "…1830Z " once BEL is gone.
            line = cleaned.trimmed();
        }

        if (line.isEmpty()) continue;

        // Write to log file
        appendLog(line);

        emit rawLineReceived(line);
        handleLine(line);
    }
}

void DxClusterClient::handleLine(const QString& line)
{
    if (!m_loggedIn && !m_goCluster && DxSpotLineParser::isGoClusterBanner(line)) {
        qCDebug(lcDxCluster) << "DxClusterClient: GoCluster node, parsing its spot tail";
        m_goCluster = true;
        appendLog(DxSpotLineParser::logGoClusterMarker());
    }

    // Login prompt detection (line-based)
    if (!m_loggedIn && isLoginPrompt(line)) {
        qCDebug(lcDxCluster) << "DxClusterClient: login prompt:" << line;
        m_socket->write((m_callsign + "\r\n").toLatin1());
        m_loggedIn = true;
        qCDebug(lcDxCluster) << "DxClusterClient: sent callsign" << m_callsign;
        sendStartupCommands();
        return;
    }

    // Try to parse as a DX spot
    DxSpot spot;
    if (DxSpotLineParser::parseSpotLine(line, spot, m_goCluster)) {
        if (spot.confidence == QLatin1Char('?')
                && GoClusterSettings::hideUnverified(m_goClusterFeed)) {
            qCDebug(lcDxCluster) << "DxClusterClient: hiding unverified spot" << spot.dxCall;
            return;
        }
        qCDebug(lcDxCluster) << "DxClusterClient: spot" << spot.dxCall
                 << spot.freqMhz << "MHz de" << spot.spotterCall;
        emit spotReceived(spot);
    }
}

// ── Spot log ────────────────────────────────────────────────────────────────

void DxClusterClient::writeLogSessionHeader()
{
    m_logFile.write(QString("--- Connected to %1:%2 at %3 ---\n")
                        .arg(m_host).arg(m_port).arg(m_connectedAtUtc)
                        .toUtf8());
    if (m_goCluster) {
        m_logFile.write((DxSpotLineParser::logGoClusterMarker() + "\n").toUtf8());
    }
    m_logFile.flush();
}

void DxClusterClient::appendLog(const QString& line)
{
    if (!m_logFile.isOpen()) {
        return;
    }
    if (m_logNeedsHeader) {
        m_logNeedsHeader = false;
        writeLogSessionHeader();
    }
    m_logFile.write((line + "\n").toUtf8());
    m_logFile.flush();
}

void DxClusterClient::clearLog()
{
    if (!m_logFile.isOpen()) {
        QFile f(logFilePath());
        if (f.exists()) {
            f.resize(0);
        }
        return;
    }
    m_logFile.resize(0);
    m_logFile.seek(0);
    m_logNeedsHeader = true;
}

// ── Startup commands replay ─────────────────────────────────────────────────

void DxClusterClient::sendStartupCommands()
{
    const QString raw = AppSettings::instance().value(m_startupCommandsKey).toString();
    if (raw.isEmpty()) return;
    const QStringList lines = raw.split(QChar('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines) {
        const QString cmd = line.trimmed();
        if (cmd.isEmpty()) continue;
        sendCommand(cmd);
    }
}

// ── Login prompt detection ──────────────────────────────────────────────────

bool DxClusterClient::isLoginPrompt(const QString& line) const
{
    // DX cluster servers vary: "login:", "call:", "callsign:", "Please enter your call",
    // "your call>", "Enter your callsign"
    QString lower = line.toLower();
    if (lower.endsWith("login:") || lower.endsWith("call:") || lower.endsWith("callsign:"))
        return true;
    if (lower.contains("enter your call") || lower.contains("your call"))
        return true;
    return false;
}

} // namespace AetherSDR
