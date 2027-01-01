#pragma once

#include "OmPowerProtocol.h"
#include <QObject>
#include <QAbstractSocket>
#include <QByteArray>
#include <QTimer>
#include <QSet>
#include <QElapsedTimer>
#include <optional>
#include <QLockFile>
#include <memory>

namespace AetherSDR {

// Injectable byte transport. Production uses a QTcpSocket adapter; unit tests
// feed the same receive path directly and record writes, without opening sockets.
class OmPowerTransport : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~OmPowerTransport() override = default;
    virtual QAbstractSocket::SocketState state() const = 0;
    virtual void connectToHost(const QString& host, quint16 port) = 0;
    virtual void abort() = 0;
    virtual qint64 bytesAvailable() const = 0;
    virtual qint64 bytesToWrite() const = 0;
    virtual QByteArray readAll() = 0;
    virtual qint64 write(const char* data, qint64 size) = 0;
    virtual QString errorString() const = 0;
signals:
    void connected();
    void disconnected();
    void readyRead();
    void bytesWritten(qint64 count);
    void errorOccurred(QAbstractSocket::SocketError error);
};

// Passive TCP telemetry; no radio keying or command replay across sessions.
class OmPowerConnection : public QObject {
    Q_OBJECT
public:
    enum class RadioState { Unknown, Receive, Transmit, Tune };
    enum class PowerState { Unknown, Off, On };
    enum class Command { PowerOn, PowerOff, Standby, Operate, ResetFault };
    explicit OmPowerConnection(QObject* parent = nullptr);
    explicit OmPowerConnection(std::unique_ptr<OmPowerTransport> transport, QObject* parent = nullptr);
    ~OmPowerConnection() override;
    bool isConnected() const;
    bool isConnecting() const { return m_transport->state() == QAbstractSocket::ConnectingState || m_transport->state() == QAbstractSocket::HostLookupState; }
    bool connectionRequested() const { return m_wanted; }
    quint64 sessionGeneration() const { return m_sessionGeneration; }
    QString description() const { return m_host + QLatin1Char(58) + QString::number(m_port); }
    void setJournalPathForConnect(const QString& path) { m_deferredJournalPath = path; }
    void connectNetwork(const QString& host, quint16 port = OmPower::kDefaultPort);
    void disconnectNetwork();
    void setAutoReconnect(bool enabled);
    // Caller must refresh authoritative radio state periodically, including RX.
    void setRadioState(RadioState state);
    RadioState currentRadioState() const { return fresh(m_radioAge, 2000) ? m_radio : RadioState::Unknown; }
    std::optional<int> rawPower() const;
    std::optional<OmPower::EventKind> lastMode() const { return m_mode; }
    bool modeFresh() const;
    bool faultLatched() const { return m_faultEndpoints.contains(description()); }
    std::optional<OmPower::EventKind> lastPowerAcknowledgement() const { return isConnected() ? m_lastPowerAcknowledgement : std::nullopt; }
    PowerState powerState() const { return isConnected() && modeFresh() ? m_powerState : PowerState::Unknown; }
    std::optional<Command> lastCompletedCommand() const { return isConnected() ? m_lastCompletedCommand : std::nullopt; }
    bool commandPending() const { return m_commandPending; }
    bool commandTimedOut() const { return m_commandTimedOut; }
    bool commandInterrupted() const { return m_commandInterrupted; }
    void setCommandStatePath(const QString& path);
    bool commandStorageError() const { return m_commandStorageError; }
    bool canAcknowledgeInterruptedCommand() const;
    bool acknowledgeInterruptedCommand();
    bool canAcknowledgePhysicallyOff() const;
    bool acknowledgePhysicallyOff();
    std::optional<Command> pendingCommand() const { return m_pendingCommand; }
    bool commandAvailable(Command command, bool powerOnConfirmed = false) const;
    bool sendCommand(Command command, bool powerOnConfirmed = false);
signals:
    void startupInvalidated();
    void connected();
    void disconnected();
    void connectionFailed(const QString& error);
    void statusUpdated();
    // Passive notification for each decoded power byte, including repeated values.
    void powerSampleReceived(int raw);
private:
    void startAttempt();
    void scheduleRetry();
    void resetSession();
    void acceptEvent(const OmPower::Event& event);
    void acceptWireByte(unsigned char byte, bool trace);
    void acceptProtocolByte(unsigned char byte, bool trace);
    QByteArray m_startupFrame;
    int m_startupWarmReports = 0;
    void completePendingCommand();
    void retryPendingMode();
    bool persistCommandState(bool pending);
    void restoreCommandState();
    static bool fresh(const QElapsedTimer& age, qint64 limit);
    std::unique_ptr<OmPowerTransport> m_transport;
    QTimer m_retry, m_deadline, m_watchdog;
    QString m_host;
    quint16 m_port = OmPower::kDefaultPort;
    bool m_wanted = false, m_autoReconnect = false;
    quint64 m_sessionGeneration = 0;
    RadioState m_radio = RadioState::Unknown;
    PowerState m_powerState = PowerState::Unknown;
    std::optional<OmPower::EventKind> m_lastPowerAcknowledgement;
    QElapsedTimer m_radioAge, m_powerAge, m_modeAge, m_faultAge;
    std::optional<int> m_power;
    std::optional<OmPower::EventKind> m_mode;
    std::optional<int> m_fault;
    bool m_resetAcknowledged = false;
    QSet<QString> m_faultEndpoints;
    bool m_resetModeSeen = false, m_resetZeroSeen = false;
    bool m_commandPending = false;
    std::optional<Command> m_pendingCommand, m_lastCompletedCommand;
    QElapsedTimer m_commandAge;
    bool m_commandTimedOut = false;
    int m_modeAttempts = 0;
    bool m_modeRetryCancelled = true;
    bool m_commandInterrupted = false;
    QString m_deferredJournalPath;
    QString m_commandStatePath;
    QString m_interruptedHost;
    quint16 m_interruptedPort = 0;
    std::unique_ptr<QLockFile> m_commandStateLock;
    bool m_commandStorageError = true;
};

} // namespace AetherSDR
