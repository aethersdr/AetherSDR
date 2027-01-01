#include "OmPowerConnection.h"
#include "LogManager.h"
#include <QTcpSocket>
#include <utility>
#include <QFile>
#include <QDateTime>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFileInfo>
#include <QDir>
#include <QLockFile>

namespace AetherSDR {
Q_LOGGING_CATEGORY(lcOmPower, "aether.ompower", QtWarningMsg)

using Kind = OmPower::EventKind;
namespace {
// The only socket-owning implementation. Keep the existing socket options,
// bounded read buffer and signal ordering at this production boundary.
class OmPowerTcpTransport final : public OmPowerTransport {
public:
    OmPowerTcpTransport()
    {
        m_socket.setReadBufferSize(65536);
        connect(&m_socket, &QTcpSocket::connected, this, [this] {
            m_socket.setSocketOption(QAbstractSocket::KeepAliveOption, 1);
            m_socket.setSocketOption(QAbstractSocket::KeepAliveIdleOption, 5);
            m_socket.setSocketOption(QAbstractSocket::KeepAliveIntervalOption, 2);
            m_socket.setSocketOption(QAbstractSocket::KeepAliveCountOption, 3);
            emit connected();
        });
        connect(&m_socket, &QTcpSocket::disconnected, this, &OmPowerTransport::disconnected);
        connect(&m_socket, &QTcpSocket::readyRead, this, &OmPowerTransport::readyRead);
        connect(&m_socket, &QTcpSocket::bytesWritten, this, &OmPowerTransport::bytesWritten);
        connect(&m_socket, &QTcpSocket::errorOccurred, this, &OmPowerTransport::errorOccurred);
    }
    QAbstractSocket::SocketState state() const override { return m_socket.state(); }
    void connectToHost(const QString& host, quint16 port) override { m_socket.connectToHost(host, port); }
    void abort() override { m_socket.abort(); }
    qint64 bytesAvailable() const override { return m_socket.bytesAvailable(); }
    qint64 bytesToWrite() const override { return m_socket.bytesToWrite(); }
    QByteArray readAll() override { return m_socket.readAll(); }
    qint64 write(const char* data, qint64 size) override { return m_socket.write(data, size); }
    QString errorString() const override { return m_socket.errorString(); }
private:
    QTcpSocket m_socket;
};

constexpr qint64 kCommandResponseTimeoutMs = 10000;
constexpr qint64 kPowerCommandResponseTimeoutMs = 45000;
constexpr qint64 commandResponseTimeoutMs(std::optional<AetherSDR::OmPowerConnection::Command> command)
{
    using Command = AetherSDR::OmPowerConnection::Command;
    return (command == Command::PowerOn || command == Command::PowerOff)
        ? kPowerCommandResponseTimeoutMs : kCommandResponseTimeoutMs;
}
}

OmPowerConnection::OmPowerConnection(QObject* parent)
    : OmPowerConnection(std::make_unique<OmPowerTcpTransport>(), parent)
{
}

OmPowerConnection::OmPowerConnection(std::unique_ptr<OmPowerTransport> transport, QObject* parent)
    : QObject(parent), m_transport(std::move(transport))
{
    Q_ASSERT(m_transport);
    m_retry.setSingleShot(true);
    m_deadline.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &OmPowerConnection::startAttempt);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        if (isConnected() || !m_wanted) return;
        m_transport->abort();
        if (!m_autoReconnect) m_wanted = false;
        emit connectionFailed(QStringLiteral("Connection timeout"));
        scheduleRetry();
    });
    connect(m_transport.get(), &OmPowerTransport::connected, this, [this] {
        m_deadline.stop();
        m_retry.stop();
        resetSession();
        emit connected();
    });
    connect(m_transport.get(), &OmPowerTransport::disconnected, this, [this] {
        m_deadline.stop();
        resetSession();
        if (!m_autoReconnect) m_wanted = false;
        emit disconnected();
        scheduleRetry();
    });
    connect(m_transport.get(), &OmPowerTransport::bytesWritten, this, [this](qint64 count) {
        qCDebug(lcOmPower) << "OM TCP bytesWritten" << count << "queued=" << m_transport->bytesToWrite();
    });
    connect(m_transport.get(), &OmPowerTransport::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        qCWarning(lcOmPower) << "OM TCP error" << int(error) << m_transport->errorString()
                << "pending=" << m_commandPending
                << "elapsed_ms=" << (m_commandAge.isValid() ? m_commandAge.elapsed() : -1);
        m_deadline.stop();
        if (!m_wanted) return;
        resetSession();
        if (!m_autoReconnect) m_wanted = false;
        emit connectionFailed(m_transport->errorString());
        scheduleRetry();
    });
    connect(m_transport.get(), &OmPowerTransport::readyRead, this, [this] {
        const auto bytes = m_transport->readAll();
        const bool trace = m_commandPending && !m_commandTimedOut;
        if (trace) {
            qCDebug(lcOmPower) << "OM TCP RX" << bytes.size() << "hex=" << bytes.left(256).toHex(' ')
                    << "elapsed_ms=" << (m_commandAge.isValid() ? m_commandAge.elapsed() : -1);
        }
        for (const unsigned char byte : bytes) acceptWireByte(byte, trace);
        if (trace && !m_commandPending) qCDebug(lcOmPower) << "OM TCP pending cleared after RX";
        emit statusUpdated();
    });
    connect(&m_watchdog, &QTimer::timeout, this, [this] {
        if (m_commandPending && m_commandAge.isValid() && m_commandAge.elapsed() >= commandResponseTimeoutMs(m_pendingCommand)) {
            if (!m_commandTimedOut) qCDebug(lcOmPower) << "OM TCP timeout elapsed_ms=" << m_commandAge.elapsed();
            m_commandTimedOut = true;
        }
        retryPendingMode();
        if (isConnected()) emit statusUpdated();
    });
    m_watchdog.start(200);
}

OmPowerConnection::~OmPowerConnection()
{
    // Do not emit status signals into a partially destroyed MainWindow.
    blockSignals(true);
    m_retry.stop(); m_deadline.stop(); m_watchdog.stop();
    QObject::disconnect(m_transport.get(), nullptr, this, nullptr);
    m_transport->abort();
    m_commandStateLock.reset();
}

void OmPowerConnection::setCommandStatePath(const QString& path)
{
    if (!m_commandStatePath.isEmpty() || m_wanted || m_commandPending || m_commandInterrupted) return;
    m_commandStorageError = true;
    if (path.trimmed().isEmpty()) return;
    m_commandStatePath = QFileInfo(path).absoluteFilePath();
    if (!QDir().mkpath(QFileInfo(m_commandStatePath).absolutePath())) return;
    m_commandStateLock = std::make_unique<QLockFile>(m_commandStatePath + QStringLiteral(".lock"));
    m_commandStateLock->setStaleLockTime(0);
    if (!m_commandStateLock->tryLock(0)) return;
    restoreCommandState();
}

bool OmPowerConnection::persistCommandState(bool pending)
{
    if (!m_commandStateLock || !m_commandStateLock->isLocked()) return false;
    QJsonObject doc;
    doc.insert(QStringLiteral("version"), 1);
    doc.insert(QStringLiteral("state"), pending ? QStringLiteral("pending") : QStringLiteral("clear"));
    if (pending) {
        if (!m_pendingCommand || m_host.isEmpty() || !m_port) return false;
        doc.insert(QStringLiteral("host"), m_host);
        doc.insert(QStringLiteral("port"), int(m_port));
        doc.insert(QStringLiteral("command"), int(*m_pendingCommand));
        doc.insert(QStringLiteral("utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    }
    QSaveFile file(m_commandStatePath);
    file.setDirectWriteFallback(false);
    const auto data = QJsonDocument(doc).toJson(QJsonDocument::Compact);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        m_commandStorageError = true;
        return false;
    }
    return true;
}

void OmPowerConnection::restoreCommandState()
{
    if (!m_commandStateLock || !m_commandStateLock->isLocked()) return;
    QFile file(m_commandStatePath);
    if (!QFileInfo::exists(m_commandStatePath)) {
        m_commandStorageError = !persistCommandState(false);
        return;
    }
    if (!file.open(QIODevice::ReadOnly) || file.size() > 4096) return;
    QJsonParseError error{};
    const auto data = file.readAll();
    if (file.error() != QFileDevice::NoError) return;
    const auto doc = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) return;
    const auto obj = doc.object();
    if (obj.value(QStringLiteral("version")).toInt(-1) != 1) return;
    const auto state = obj.value(QStringLiteral("state")).toString();
    if (state == QStringLiteral("clear")) { m_commandStorageError = false; return; }
    if (state != QStringLiteral("pending")) return;
    const auto host = obj.value(QStringLiteral("host")).toString();
    const int port = obj.value(QStringLiteral("port")).toInt(-1);
    const int command = obj.value(QStringLiteral("command")).toInt(-1);
    if (host.isEmpty() || port < 1 || port > 65535 || command < 0 || command > 4
        || !QDateTime::fromString(obj.value(QStringLiteral("utc")).toString(), Qt::ISODateWithMs).isValid()) return;
    m_interruptedHost = host;
    m_interruptedPort = quint16(port);
    m_commandInterrupted = true;
    m_commandStorageError = false;
}

bool OmPowerConnection::fresh(const QElapsedTimer& age, qint64 limit)
{
    return age.isValid() && age.elapsed() <= limit;
}

bool OmPowerConnection::isConnected() const
{
    return m_transport->state() == QAbstractSocket::ConnectedState;
}

void OmPowerConnection::connectNetwork(const QString& host, quint16 port)
{
    disconnectNetwork();
    m_host = host.trimmed();
    m_port = port;
    if (m_host.isEmpty() || !port) {
        emit connectionFailed(QStringLiteral("Invalid endpoint"));
        return;
    }
    if (!m_deferredJournalPath.isEmpty() && m_commandStatePath.isEmpty())
        setCommandStatePath(m_deferredJournalPath);
    m_wanted = true;
    startAttempt();
}

void OmPowerConnection::startAttempt()
{
    if (!m_wanted || m_transport->state() != QAbstractSocket::UnconnectedState) return;
    m_deadline.start(5000);
    m_transport->connectToHost(m_host, m_port);
}

void OmPowerConnection::disconnectNetwork()
{
    m_wanted = false;
    m_retry.stop();
    m_deadline.stop();
    m_transport->abort();
    resetSession();
}

void OmPowerConnection::setAutoReconnect(bool enabled)
{
    m_autoReconnect = enabled;
    if (!enabled) m_retry.stop();
    else scheduleRetry();
}

void OmPowerConnection::scheduleRetry()
{
    if (m_wanted && m_autoReconnect && !m_retry.isActive()) m_retry.start(3000);
}

void OmPowerConnection::resetSession()
{
    ++m_sessionGeneration;
    m_startupFrame.clear();
    m_startupWarmReports = 0;
    m_modeAttempts = 0;
    m_modeRetryCancelled = true;
    if (m_commandPending) {
        m_commandInterrupted = true;
        m_interruptedHost = m_host;
        m_interruptedPort = m_port;
    }
    m_radio = RadioState::Unknown;
    m_lastPowerAcknowledgement.reset();
    m_lastCompletedCommand.reset();
    m_powerState = PowerState::Unknown;
    m_radioAge.invalidate();
    m_power.reset(); m_powerAge.invalidate();
    m_mode.reset(); m_modeAge.invalidate();
    m_fault.reset(); m_faultAge.invalidate();
    // Preserve a known fault across reconnection; silence is not clearance.
    m_resetAcknowledged = false;
    m_resetModeSeen = m_resetZeroSeen = false;
    m_commandPending = false;
    m_pendingCommand.reset();
    m_commandAge.invalidate();
    m_commandTimedOut = false;
    emit statusUpdated();
}

void OmPowerConnection::setRadioState(RadioState state)
{
    if (state != RadioState::Receive) {
        m_modeRetryCancelled = true;
    }
    m_radio = state;
    m_radioAge.start();
    emit statusUpdated();
}

std::optional<int> OmPowerConnection::rawPower() const
{
    return isConnected() && fresh(m_powerAge, 2000) ? m_power : std::nullopt;
}

bool OmPowerConnection::modeFresh() const
{
    return isConnected() && m_mode.has_value() && fresh(m_modeAge, 10000);
}

// This endpoint uses raw OM power bytes. Do not apply generic Telnet unescaping:
// FF is also a valid raw power sample. Recognize only the captured RFC2217-like
// startup notification, before the first mode report of a pending PowerOn.
void OmPowerConnection::acceptWireByte(unsigned char byte, bool trace)
{
    const bool startup = m_commandPending && m_pendingCommand == Command::PowerOn
        && !m_mode.has_value();
    const auto frame = QByteArray::fromHex("fffa2c6a04fff0");
    if (startup && (!m_startupFrame.isEmpty() || byte == 0xff)) {
        m_startupFrame.append(static_cast<char>(byte));
        if (frame.startsWith(m_startupFrame)) {
            // Partial transport message is not fresh zero-power evidence.
            m_power.reset(); m_powerAge.invalidate();
            if (m_startupFrame == frame) {
                m_startupFrame.clear();
                qCDebug(lcOmPower) << "OM TCP captured startup control frame ignored";
            }
            return;
        }
        const auto unmatched = m_startupFrame;
        m_startupFrame.clear();
        for (unsigned char b : unmatched) acceptProtocolByte(b, trace);
        return;
    }
    acceptProtocolByte(byte, trace);
}

void OmPowerConnection::acceptProtocolByte(unsigned char byte, bool trace)
{
    if (const auto event = OmPower::decodeByte(byte)) {
        if (trace && byte >= 128) qCDebug(lcOmPower) << "OM TCP decoded byte=" << int(byte);
        acceptEvent(*event);
    } else if (trace) {
        qCDebug(lcOmPower) << "OM TCP undecoded byte=" << int(byte);
    }
}

void OmPowerConnection::acceptEvent(const OmPower::Event& event)
{
    switch (event.kind) {
    case Kind::PowerSample:
        if (event.value != 0) {
            m_modeRetryCancelled = true;
        }
        m_power = event.value;
        m_powerAge.start();
        // The captured startup burst also contains unexplained EE/FD bytes.
        // Preserve them for RF safety, but do not pollute meter statistics
        // before any mode has been observed for this explicit power-on request.
        if (!(m_commandPending && m_pendingCommand == Command::PowerOn
              && !m_mode.has_value() && event.value != 0))
            emit powerSampleReceived(event.value);
        break;
    case Kind::WarmingUp: case Kind::StandbyUnavailable: case Kind::StandbyReady:
    case Kind::Operate: case Kind::FatalFault:
        if (event.kind != Kind::StandbyReady && event.kind != Kind::Operate) {
            m_modeRetryCancelled = true;
        }
        if (m_pendingCommand == Command::PowerOn && event.kind == Kind::WarmingUp) {
            if (m_mode != Kind::WarmingUp || !modeFresh()) m_startupWarmReports = 0;
            if (m_startupWarmReports < 2) ++m_startupWarmReports;
        }
        m_mode = event.kind;
        m_powerState = PowerState::On;
        m_modeAge.start();
        if (m_pendingCommand == Command::PowerOn && m_lastPowerAcknowledgement == Kind::PowerOnAcknowledged && !faultLatched() && (event.kind == Kind::WarmingUp || event.kind == Kind::StandbyUnavailable || event.kind == Kind::StandbyReady || event.kind == Kind::Operate)) {
            completePendingCommand();
        }
        if (m_pendingCommand == Command::Standby && event.kind == Kind::StandbyReady) {
            completePendingCommand();
        }
        if (m_pendingCommand == Command::Operate && event.kind == Kind::Operate && !faultLatched()) {
            completePendingCommand();
        }
        if (event.kind == Kind::FatalFault) {
            m_faultEndpoints.insert(description());
            m_resetAcknowledged = false;
        }
        if (m_resetAcknowledged) {
            m_resetModeSeen = event.kind == Kind::StandbyUnavailable || event.kind == Kind::StandbyReady || event.kind == Kind::Operate;
        }
        break;
    case Kind::FaultCode:
        m_fault = event.value;
        m_faultAge.start();
        if (event.value != 0) {
            m_modeRetryCancelled = true;
            m_faultEndpoints.insert(description());
            m_resetAcknowledged = false;
        } else if (m_resetAcknowledged) {
            m_resetZeroSeen = true;
        }
        break;
    case Kind::ResetAcknowledged:
        m_resetAcknowledged = m_commandPending && m_pendingCommand == Command::ResetFault && m_commandAge.isValid() && !m_commandTimedOut && m_commandAge.elapsed() < commandResponseTimeoutMs(m_pendingCommand);
        m_resetModeSeen = m_resetZeroSeen = false;
        break;
    case Kind::PowerOnAcknowledged: case Kind::PowerOffAcknowledged:
        m_modeRetryCancelled = true;
        if (event.kind == Kind::PowerOffAcknowledged || m_pendingCommand != Command::PowerOn
            || m_lastPowerAcknowledgement == Kind::PowerOnAcknowledged) {
            emit startupInvalidated();
            m_lastCompletedCommand.reset();
        }
        m_startupWarmReports = 0;
        m_lastPowerAcknowledgement = event.kind;
        if (m_pendingCommand == Command::PowerOff && event.kind == Kind::PowerOffAcknowledged) {
            completePendingCommand();
        }
        m_powerState = PowerState::Unknown;
        // Acknowledgments are not proof of a stable amplifier mode.
        m_mode.reset(); m_modeAge.invalidate();
        m_power.reset(); m_powerAge.invalidate();
        m_fault.reset(); m_faultAge.invalidate();
        break;
    }
    // Distinguish observed startup from a protocol acknowledgement. Two W
    // reports in this same request/session plus fresh zero RF and no fault
    // establish the actual ON state, without synthesizing a '>' response.
    if (m_commandPending && m_pendingCommand == Command::PowerOn
        && m_startupWarmReports >= 2 && m_mode == Kind::WarmingUp
        && modeFresh() && currentRadioState() == RadioState::Receive
        && !faultLatched() && fresh(m_faultAge, 1000) && m_fault == 0
        && fresh(m_powerAge, 1000) && m_power == 0
        && !m_commandInterrupted && !m_commandStorageError) {
        completePendingCommand();
        if (!m_commandPending) qCDebug(lcOmPower) << "OM POWER ON observed warm-up; no synthetic acknowledgement";
    }
    // Require explicit post-acknowledgement mode and zero fault readback,
    // in either order. Never clear a latched fault on G alone or on silence.
    if (m_resetAcknowledged && m_resetModeSeen && m_resetZeroSeen
        && m_commandPending && m_pendingCommand == Command::ResetFault
        && m_commandAge.isValid() && !m_commandTimedOut
        && m_commandAge.elapsed() < commandResponseTimeoutMs(m_pendingCommand)
        && modeFresh() && (m_mode == Kind::StandbyUnavailable || m_mode == Kind::StandbyReady || m_mode == Kind::Operate)
        && fresh(m_faultAge, 1000) && m_fault == 0
        && fresh(m_powerAge, 1000) && m_power == 0) {
        completePendingCommand();
        if (!m_commandPending) {
            m_faultEndpoints.remove(description());
            m_resetAcknowledged = false;
            m_resetModeSeen = m_resetZeroSeen = false;
        }
    }
}

void OmPowerConnection::retryPendingMode()
{
    if (!m_commandPending || m_commandTimedOut || m_modeRetryCancelled
        || !m_commandAge.isValid() || m_modeAttempts >= 3
        || (m_pendingCommand != Command::Standby && m_pendingCommand != Command::Operate)) {
        return;
    }
    if (!isConnected() || currentRadioState() != RadioState::Receive
        || m_commandStorageError || m_commandInterrupted || faultLatched()
        || !m_commandStateLock || !m_commandStateLock->isLocked()) {
        m_modeRetryCancelled = true;
        return;
    }
    const auto age = m_commandAge.elapsed();
    if (age >= commandResponseTimeoutMs(m_pendingCommand) || age < 3000 * m_modeAttempts) {
        return;
    }
    // Never queue a retry behind unread telemetry or outstanding socket bytes.
    const bool standby = m_pendingCommand == Command::Standby;
    if (!fresh(m_modeAge, 1000) || !fresh(m_powerAge, 1000) || m_power != 0
        || !fresh(m_faultAge, 1000) || m_fault != 0
        || m_mode != (standby ? Kind::Operate : Kind::StandbyReady)
        || m_transport->bytesAvailable() != 0 || m_transport->bytesToWrite() != 0) {
        m_modeRetryCancelled = true;
        return;
    }
    // Same persisted operator request, same socket; never restart the deadline.
    // A write failure leaves the existing uncertainty marker intact.
    ++m_modeAttempts;
    const char byte = standby ? 'S' : 'O';
    if (m_transport->write(&byte, 1) != 1) {
        m_modeRetryCancelled = true;
    }
    m_power.reset();
    m_powerAge.invalidate();
}

void OmPowerConnection::completePendingCommand()
{
    if (!m_commandPending || !m_commandAge.isValid() || m_commandTimedOut || m_commandAge.elapsed() >= commandResponseTimeoutMs(m_pendingCommand)) return;
    if (!persistCommandState(false)) return;
    m_lastCompletedCommand = m_pendingCommand;
    m_commandPending = false;
    m_pendingCommand.reset();
    m_commandAge.invalidate();
}

bool OmPowerConnection::canAcknowledgeInterruptedCommand() const
{
    if (m_commandStorageError || !isConnected() || !m_commandStateLock
        || !m_commandStateLock->isLocked() || currentRadioState() != RadioState::Receive
        || !modeFresh() || !fresh(m_powerAge, 1000) || m_power != 0
        || m_transport->bytesToWrite() != 0) {
        return false;
    }
    if (m_commandInterrupted) {
        return m_host == m_interruptedHost && m_port == m_interruptedPort
            && !m_commandPending;
    }
    // Mode requests have no transaction identifier. A timeout is not success.
    // Permit explicit acknowledgement in the same session only after new,
    // stable-mode and zero-output telemetry following the deadline. No replay.
    if (!m_commandPending || !m_commandTimedOut || !m_commandAge.isValid()
        || !m_pendingCommand
        || (m_mode != Kind::StandbyReady && m_mode != Kind::Operate)
        || !fresh(m_modeAge, 1000)) {
        return false;
    }
    // For power/reset timeouts require fresh zero fault as well; recovery
    // never clears a latched fault or claims that the command succeeded.
    const bool modeRequest = m_pendingCommand == Command::Standby || m_pendingCommand == Command::Operate;
    if (!modeRequest && (!fresh(m_faultAge, 1000) || m_fault != 0)) return false;
    const auto sinceDeadline = m_commandAge.elapsed() - commandResponseTimeoutMs(m_pendingCommand);
    return sinceDeadline >= 0 && m_modeAge.elapsed() <= sinceDeadline
        && m_powerAge.elapsed() <= sinceDeadline
        && (modeRequest || m_faultAge.elapsed() <= sinceDeadline);
}

bool OmPowerConnection::canAcknowledgePhysicallyOff() const
{
    // Silence is not proof of OFF. This only permits explicit operator recovery.
    return m_commandInterrupted && !m_commandPending && !m_commandStorageError
        && isConnected() && m_commandStateLock && m_commandStateLock->isLocked()
        && currentRadioState() == RadioState::Receive
        && m_host == m_interruptedHost && m_port == m_interruptedPort
        && m_transport->bytesToWrite() == 0 && !faultLatched()
        && !lastMode().has_value() && !rawPower().has_value();
}

bool OmPowerConnection::acknowledgePhysicallyOff()
{
    if (!canAcknowledgePhysicallyOff()) return false;
    if (!persistCommandState(false)) { emit statusUpdated(); return false; }
    m_commandPending = false;
    m_pendingCommand.reset();
    m_commandAge.invalidate();
    m_commandTimedOut = false;
    m_commandInterrupted = false;
    m_interruptedHost.clear();
    m_interruptedPort = 0;
    emit statusUpdated();
    return true;
}

bool OmPowerConnection::acknowledgeInterruptedCommand()
{
    if (!canAcknowledgeInterruptedCommand()) return false;
    if (!persistCommandState(false)) { emit statusUpdated(); return false; }
    // Acknowledgement clears uncertainty, not a hardware fault or a proof
    // of command success. It never writes an amplifier command.
    m_commandPending = false;
    m_pendingCommand.reset();
    m_commandAge.invalidate();
    m_commandTimedOut = false;
    m_commandInterrupted = false;
    m_interruptedHost.clear();
    m_interruptedPort = 0;
    emit statusUpdated();
    return true;
}

bool OmPowerConnection::commandAvailable(Command command, bool powerOnConfirmed) const
{
    if (!isConnected() || m_radio != RadioState::Receive || !fresh(m_radioAge, 2000)
        || m_commandStorageError || !m_commandStateLock || !m_commandStateLock->isLocked() || m_commandInterrupted || m_commandPending || m_transport->bytesToWrite() != 0) return false;
    // Silence is not proof of power-off; power-on needs explicit confirmation.
    if (command == Command::PowerOn) return powerOnConfirmed && !faultLatched() && !m_mode.has_value() && !rawPower().has_value() && powerState() == PowerState::Unknown;
    // FatalFault may be a one-shot event. Permit only an explicit reset of a
    // fault observed at this endpoint, with fresh RX and fresh zero RF.
    // Missing/stale mode is not evidence of a safe normal operating mode.
    if (command == Command::ResetFault) {
        return faultLatched()
            && fresh(m_powerAge, 1000) && m_power == 0;
    }
    if (!modeFresh() || !fresh(m_powerAge, 1000) || m_power != 0) return false;
    switch (command) {
    case Command::PowerOff:
        return (m_mode == Kind::StandbyReady || m_mode == Kind::Operate) && powerState() == PowerState::On;
    case Command::Standby:
        return m_mode == Kind::Operate;
    case Command::Operate:
        return m_mode == Kind::StandbyReady && !faultLatched()
            && fresh(m_faultAge, 1000) && m_fault == 0;
    default:
        return false;
    }
}

bool OmPowerConnection::sendCommand(Command command, bool powerOnConfirmed)
{
    if (!commandAvailable(command, powerOnConfirmed)) return false;
    m_lastCompletedCommand.reset();
    char byte = 0;
    switch (command) {
    case Command::PowerOn: byte = '>'; break;
    case Command::PowerOff: byte = '<'; break;
    case Command::Standby: byte = 'S'; break;
    case Command::Operate: byte = 'O'; break;
    case Command::ResetFault: byte = 'R'; break;
    default: return false;
    }
    // One outstanding command; bounded same-session mode retries only.
    // Persist before touching the wire. A failed write must never authorize a retry.
    m_pendingCommand = command;
    if (!persistCommandState(true)) {
        m_commandStorageError = true;
        m_pendingCommand.reset();
        emit statusUpdated();
        return false;
    }
    if (!commandAvailable(command, powerOnConfirmed)) {
        m_commandInterrupted = true;
        m_interruptedHost = m_host;
        m_interruptedPort = m_port;
        m_pendingCommand.reset();
        emit statusUpdated();
        return false;
    }
    m_commandPending = true;
    m_pendingCommand = command;
    if (command == Command::ResetFault) {
        m_resetAcknowledged = false;
        m_resetModeSeen = m_resetZeroSeen = false;
    }
    if (command == Command::PowerOn || command == Command::PowerOff) m_lastPowerAcknowledgement.reset();
    if (command == Command::PowerOn) { m_startupWarmReports = 0; m_startupFrame.clear(); }
    m_commandAge.start();
    m_commandTimedOut = false;
    m_modeAttempts = 1;
    m_modeRetryCancelled = faultLatched() || (command != Command::Standby && command != Command::Operate);
    qCDebug(lcOmPower) << "OM TCP TX command=" << int(command)
            << "hex=" << QByteArray(&byte, 1).toHex() << "queued_before=" << m_transport->bytesToWrite();
    const bool accepted = m_transport->write(&byte, 1) == 1;
    qCDebug(lcOmPower) << "OM TCP write accepted=" << accepted << "queued_after=" << m_transport->bytesToWrite();
    if (!accepted) {
        m_commandInterrupted = true;
        m_interruptedHost = m_host;
        m_interruptedPort = m_port;
        m_commandPending = false;
        m_pendingCommand.reset();
        m_commandAge.invalidate();
    }
    m_power.reset();
    m_powerAge.invalidate();
    emit statusUpdated();
    return accepted;
}

} // namespace AetherSDR
