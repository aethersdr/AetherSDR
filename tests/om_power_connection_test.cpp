#include "core/OmPowerConnection.h"
#include <QCoreApplication>
#include <utility>
#include <QThread>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <cstdio>

using AetherSDR::OmPowerConnection;
using AetherSDR::OmPowerTransport;
using Radio = OmPowerConnection::RadioState;
using Cmd = OmPowerConnection::Command;
using Kind = AetherSDR::OmPower::EventKind;

namespace {
// This is an injected input / output recorder, not amplifier firmware or a
// network peer. The actual OmPowerConnection parser and timers remain in use.
class InjectedTransport final : public OmPowerTransport {
public:
    QAbstractSocket::SocketState state() const override { return m_state; }
    void connectToHost(const QString&, quint16) override
    {
        m_received.clear();
        m_sent.clear();
        m_state = QAbstractSocket::ConnectedState;
        emit connected();
    }
    void abort() override
    {
        if (m_state == QAbstractSocket::UnconnectedState) { return; }
        m_state = QAbstractSocket::UnconnectedState;
        m_received.clear();
        emit disconnected();
    }
    qint64 bytesAvailable() const override { return m_received.size(); }
    qint64 bytesToWrite() const override { return 0; }
    QByteArray readAll() override { return std::exchange(m_received, QByteArray{}); }
    QString errorString() const override { return {}; }
    qint64 write(const char* data, qint64 size) override
    {
        if (m_state != QAbstractSocket::ConnectedState) { return -1; }
        m_sent.append(data, size);
        emit bytesWritten(size);
        return size;
    }
    void inject(const QByteArray& data)
    {
        Q_ASSERT(m_state == QAbstractSocket::ConnectedState);
        m_received.append(data);
        emit readyRead();
    }
    qsizetype sentSize() const { return m_sent.size(); }
    QByteArray takeSent() { return std::exchange(m_sent, QByteArray{}); }
private:
    QAbstractSocket::SocketState m_state = QAbstractSocket::UnconnectedState;
    QByteArray m_received;
    QByteArray m_sent;
};
constexpr quint16 kTestPort = 10001;
constexpr quint16 kOtherPort = 10002;

int failures = 0;
void check(bool ok, const char* name)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) ++failures;
}
template<class Predicate> bool until(Predicate predicate, int ms = 1000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < ms) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    return predicate();
}
void pump(int ms)
{
    until([] { return false; }, ms);
}
bool allBlocked(OmPowerConnection& connection)
{
    for (auto cmd : {Cmd::PowerOn, Cmd::PowerOff, Cmd::Standby, Cmd::Operate, Cmd::ResetFault}) {
        if (connection.commandAvailable(cmd) || connection.sendCommand(cmd)) return false;
    }
    return true;
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir storage;
    if (!storage.isValid()) return 1;
    auto connectionTransport = std::make_unique<InjectedTransport>();
    auto* connectionInput = connectionTransport.get();
    OmPowerConnection connection(std::move(connectionTransport));
    connection.setCommandStatePath(storage.filePath(QStringLiteral("connection.json")));
    check(!connection.commandStorageError(), "Command store initialized");
    connection.setAutoReconnect(true);
    connection.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
    if (!until([&] { return connection.isConnected(); })) return 1;
    auto* peer = connectionInput;
    peer->inject(QByteArray::fromHex("805330")); // zero power, standby-ready, zero fault
    check(until([&] { return connection.modeFresh() && connection.rawPower() == 0; }), "Decode telemetry");
    check(allBlocked(connection), "Unknown radio state blocks all commands");
    connection.setRadioState(Radio::Transmit);
    check(allBlocked(connection), "TX blocks all commands");
    connection.setRadioState(Radio::Tune);
    check(allBlocked(connection), "Tune blocks all commands");
    pump(50);
    check(peer->sentSize() == 0, "No blocked command reached transport");
    connection.setRadioState(Radio::Receive);
    check(connection.commandAvailable(Cmd::Operate), "Fresh RX and standby allow operate");
    check(!connection.commandAvailable(Cmd::PowerOn), "Power-on cannot be inferred from silence");
    peer->inject(QByteArray::fromHex("3130"));
    check(until([&] { return connection.faultLatched(); }), "Nonzero fault latched");
    check(!connection.commandAvailable(Cmd::Operate), "Zero sample does not clear latched fault");
    check(connection.sendCommand(Cmd::ResetFault), "Explicit reset permitted in RX");
    check(until([&] { return peer->sentSize() == 1; }) && peer->takeSent() == "R", "Exactly one reset byte");
    check(allBlocked(connection), "Pending command prevents further writes");
    connection.setRadioState(Radio::Transmit);
    peer->abort();
    check(until([&] { return !connection.isConnected(); }), "Disconnect detected");
    check(connection.commandInterrupted(), "Interrupted command detected");
    check(!connection.rawPower() && !connection.lastMode() && allBlocked(connection), "Disconnect invalidates state");
    check(until([&] { return connection.isConnected(); }, 5000), "Automatic reconnect");
    auto* second = connectionInput;
    connection.setRadioState(Radio::Receive);
    check(!connection.acknowledgeInterruptedCommand(), "Missing telemetry blocks acknowledgement");
    connection.setRadioState(Radio::Unknown);
    check(connection.commandInterrupted(), "Interrupted command survives reconnect");
    pump(100);
    check(second->sentSize() == 0 && allBlocked(connection), "Reconnect does not replay commands");
    second->inject(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.modeFresh() && connection.rawPower() == 0; }), "Fresh telemetry after reconnect");
    connection.setRadioState(Radio::Receive);
    check(allBlocked(connection) && !connection.commandAvailable(Cmd::PowerOn, true), "Interrupted command blocks new commands even with fresh telemetry");
    connection.setRadioState(Radio::Transmit);
    check(!connection.acknowledgeInterruptedCommand(), "Interrupted command cannot be acknowledged during TX");
    connection.setRadioState(Radio::Tune);
    check(!connection.acknowledgeInterruptedCommand(), "Interrupted command cannot be acknowledged during tune");
    connection.setRadioState(Radio::Receive);
    second->inject(QByteArray::fromHex("814f30"));
    check(until([&] { return connection.rawPower() == 1; }), "Nonzero output received");
    check(!connection.acknowledgeInterruptedCommand(), "Nonzero output blocks acknowledgement");
    second->inject(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0; }), "Zero output restored");
    connection.setRadioState(Radio::Receive);
    pump(1200);
    connection.setRadioState(Radio::Receive);
    check(!connection.acknowledgeInterruptedCommand(), "Stale telemetry blocks acknowledgement");
    pump(1000);
    second->inject(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0; }), "Fresh zero output restored");
    connection.setRadioState(Radio::Receive);
    check(connection.canAcknowledgeInterruptedCommand(), "Fresh RX and zero output permit acknowledgement");
    check(connection.acknowledgeInterruptedCommand(), "Manual acknowledgement accepted");
    check(!connection.commandInterrupted(), "Manual acknowledgement clears interruption");
    check(second->sentSize() == 0, "Acknowledgement sends no amplifier command");
    check(connection.faultLatched(), "Acknowledgement preserves latched amplifier fault");
    check(connection.commandAvailable(Cmd::Standby), "Explicit fresh RX permits standby");
    pump(2100);
    check(!connection.rawPower() && allBlocked(connection), "Expired telemetry and radio state block commands");
    second->inject(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0; }), "Fresh power restored");
    check(!connection.commandAvailable(Cmd::Standby) && !connection.sendCommand(Cmd::Standby) && second->sentSize() == 0, "Expired radio alone blocks standby with fresh amplifier telemetry");
    connection.setRadioState(Radio::Receive);
    check(connection.sendCommand(Cmd::Standby), "Standby command accepted");
    check(until([&] { return second->sentSize() == 1; }) && second->takeSent() == "S", "Exactly one standby byte");
    second->inject(QByteArray::fromHex("804f30"));
    pump(100);
    check(allBlocked(connection), "Wrong mode does not complete standby");
    second->inject(QByteArray::fromHex("805330"));
    pump(100);
    check(connection.commandAvailable(Cmd::ResetFault), "Standby completion releases pending command");
    check(!connection.commandAvailable(Cmd::Operate), "Latched fault still blocks operate");

    second->inject(QByteArray::fromHex("4730"));
    pump(100);
    check(connection.faultLatched(), "Unsolicited reset acknowledgement ignored");
    connection.setRadioState(Radio::Receive);
    check(connection.sendCommand(Cmd::ResetFault), "Reset command accepted");
    check(until([&] { return second->sentSize() == 1; }) && second->takeSent() == "R", "Exactly one reset byte after standby");
    second->inject(QByteArray::fromHex("805330"));
    pump(100);
    check(connection.faultLatched() && allBlocked(connection), "Zero fault without reset acknowledgement remains blocked");
    second->inject(QByteArray::fromHex("47"));
    pump(100);
    check(connection.faultLatched(), "Reset acknowledgement alone does not clear fault");
    second->inject(QByteArray::fromHex("805330"));
    pump(100);
    check(!connection.faultLatched(), "Reset completion clears fault");
    connection.setRadioState(Radio::Receive);
    check(connection.sendCommand(Cmd::Operate), "Operate command accepted");
    check(until([&] { return second->sentSize() == 1; }) && second->takeSent() == "O", "Exactly one operate byte");
    second->inject(QByteArray::fromHex("805330"));
    pump(100);
    check(allBlocked(connection), "Wrong mode does not complete operate");
    second->inject(QByteArray::fromHex("804f30"));
    pump(100);
    check(connection.commandAvailable(Cmd::Standby), "Operate completion releases pending command");

    connection.setRadioState(Radio::Receive);
    check(connection.sendCommand(Cmd::Standby), "Standby timeout test accepted");
    check(until([&] { return second->sentSize() == 1; }) && second->takeSent() == "S", "Exactly one byte before timeout");
    pump(5500);
    check(connection.commandPending() && !connection.commandTimedOut(), "Command still pending after former five-second deadline");
    check(second->sentSize() == 0, "No automatic retry before ten-second deadline");
    pump(5000);
    check(connection.commandTimedOut(), "Ten-second response deadline reached");
    check(second->sentSize() == 0, "No automatic retry after timeout");
    connection.setRadioState(Radio::Receive);
    second->inject(QByteArray::fromHex("804f30"));
    pump(100);
    check(allBlocked(connection), "Timeout keeps commands blocked");
    second->inject(QByteArray::fromHex("805330"));
    pump(100);
    check(allBlocked(connection), "Late confirmation remains blocked");
    check(second->sentSize() == 0, "No command replay after late confirmation");

    second->inject(QByteArray::fromHex("3c"));
    check(until([&] { return connection.lastPowerAcknowledgement() == Kind::PowerOffAcknowledged; }), "Power-off acknowledgement recorded");
    check(connection.powerState() == OmPowerConnection::PowerState::Unknown, "Acknowledgement alone is not confirmed power state");
    second->inject(QByteArray::fromHex("3e"));
    check(until([&] { return connection.lastPowerAcknowledgement() == Kind::PowerOnAcknowledged; }), "Power-on acknowledgement recorded");
    second->inject(QByteArray::fromHex("5780"));
    check(until([&] { return connection.powerState() == OmPowerConnection::PowerState::On; }), "Warm-up confirms active amplifier");
    check(allBlocked(connection), "Timed-out session remains blocked after power events");

    // Explicit mode-timeout recovery without disconnecting or sending anything.
    connection.setRadioState(Radio::Receive);
    check(!connection.canAcknowledgeInterruptedCommand(), "Warm-up blocks same-session timeout recovery");
    second->inject(QByteArray::fromHex("814f30"));
    check(until([&] { return connection.rawPower() == 1; }), "Timeout recovery nonzero power received");
    check(!connection.acknowledgeInterruptedCommand(), "Nonzero output blocks timeout recovery");
    second->inject(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0 && connection.lastMode() == Kind::Operate; }), "Timeout recovery fresh operate telemetry");
    connection.setRadioState(Radio::Transmit);
    check(!connection.acknowledgeInterruptedCommand(), "TX blocks same-session timeout recovery");
    connection.setRadioState(Radio::Tune);
    check(!connection.acknowledgeInterruptedCommand(), "Tune blocks same-session timeout recovery");
    connection.setRadioState(Radio::Receive);
    pump(1200);
    connection.setRadioState(Radio::Receive);
    check(!connection.acknowledgeInterruptedCommand(), "Stale telemetry blocks timeout recovery");
    second->inject(QByteArray::fromHex("814f30"));
    check(until([&] { return connection.rawPower() == 1; }), "Fresh nonzero sample before recovery");
    second->inject(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0; }), "Fresh zero sample before recovery");
    pump(50);
    connection.setRadioState(Radio::Receive);
    const auto recoveryGeneration = connection.sessionGeneration();
    check(connection.canAcknowledgeInterruptedCommand(), "Fresh RX and mode allow explicit timeout recovery");
    check(connection.acknowledgeInterruptedCommand(), "Same-session mode timeout acknowledged");
    check(!connection.commandPending() && !connection.commandTimedOut() && !connection.commandInterrupted(), "Timeout uncertainty cleared by operator");
    check(connection.sessionGeneration() == recoveryGeneration && connection.isConnected(), "Recovery preserves TCP session");
    pump(50);
    check(second->sentSize() == 0, "Recovery sends no amplifier command");
    check(connection.commandAvailable(Cmd::Standby), "Manual standby available after timeout recovery");
    check(connection.sendCommand(Cmd::Standby), "Manual standby retry accepted");
    check(until([&] { return second->sentSize() == 1; }) && second->takeSent() == "S", "Exactly one manual retry byte");
    second->inject(QByteArray::fromHex("805330"));
    check(until([&] { return !connection.commandPending(); }), "Manual retry completes with standby readback");

    connection.disconnectNetwork();
    // Inject fresh telemetry while testing bounded retries.
    for (int scenario = 0; scenario < 5; ++scenario) {
        auto retryConnectionTransport = std::make_unique<InjectedTransport>();
        auto* retryConnectionInput = retryConnectionTransport.get();
        OmPowerConnection retryConnection(std::move(retryConnectionTransport));
        retryConnection.setCommandStatePath(storage.filePath(QStringLiteral("retry-%1.json").arg(scenario)));
        retryConnection.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
        if (!until([&] { return retryConnection.isConnected(); })) return 1;
        auto* retryPeer = retryConnectionInput;
        const bool standby = scenario == 0 || scenario == 4;
        const auto initial = QByteArray::fromHex(standby ? "804f30" : "805330");
        const auto target = QByteArray::fromHex(standby ? "805330" : "804f30");
        const QByteArray expected = standby ? "S" : "O";
        retryPeer->inject(initial);
        pump(100);
        retryConnection.setRadioState(Radio::Receive);
        check(retryConnection.sendCommand(standby ? Cmd::Standby : Cmd::Operate), "Mode retry test request accepted");
        check(until([&] { return retryPeer->sentSize() == 1; }) && retryPeer->takeSent() == expected, "Mode retry initial byte");
        QElapsedTimer elapsed;
        elapsed.start();
        QByteArray retries;
        bool cancelled = false;
        bool confirmed = false;
        while (elapsed.elapsed() < (scenario == 0 ? 10500 : 7100)) {
            if (!cancelled && elapsed.elapsed() >= 1000 && (scenario == 2 || scenario == 3)) {
                retryConnection.setRadioState(scenario == 2 ? Radio::Transmit : Radio::Tune);
                cancelled = true;
            }
            if (scenario != 4) retryConnection.setRadioState(Radio::Receive);
            retryPeer->inject(confirmed ? target : initial);
            pump(80);
            retries += retryPeer->takeSent();
            if (scenario == 1 && !confirmed && !retries.isEmpty()) {
                confirmed = true;
                retryPeer->inject(target);
                pump(100);
            }
        }
        if (scenario == 0) {
            check(retries == expected + expected, "Standby sends exactly two bounded retries");
            check(retryConnection.commandPending() && retryConnection.commandTimedOut(), "Retries do not complete unanswered request");
        } else if (scenario == 1) {
            check(retries == expected && !retryConnection.commandPending(), "Operate confirmation stops further retries");
        } else {
            check(retries.isEmpty(), "TX or tune permanently cancels retries even after RX returns");
        }
        retryConnection.disconnectNetwork();
    }
    auto powerConnectionTransport = std::make_unique<InjectedTransport>();
    auto* powerConnectionInput = powerConnectionTransport.get();
    OmPowerConnection powerConnection(std::move(powerConnectionTransport));
    powerConnection.setCommandStatePath(storage.filePath(QStringLiteral("power.json")));
    powerConnection.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
    if (!until([&] { return powerConnection.isConnected(); })) return 1;
    auto* third = powerConnectionInput;
    third->inject(QByteArray::fromHex("804f30"));
    check(until([&] { return powerConnection.rawPower() == 0 && powerConnection.modeFresh(); }), "Power test telemetry received");
    powerConnection.setRadioState(Radio::Receive);
    check(powerConnection.commandAvailable(Cmd::PowerOff), "Power-off available in operate with fresh RX and zero output");
    third->inject(QByteArray::fromHex("815330"));
    pump(100);
    check(!powerConnection.commandAvailable(Cmd::PowerOff), "Power-off blocked with nonzero output");
    third->inject(QByteArray::fromHex("805330"));
    pump(100);
    powerConnection.setRadioState(Radio::Transmit);
    check(allBlocked(powerConnection), "Power-off blocked during TX");
    powerConnection.setRadioState(Radio::Tune);
    check(allBlocked(powerConnection), "Power-off blocked during tune");
    powerConnection.setRadioState(Radio::Receive);
    check(powerConnection.sendCommand(Cmd::PowerOff), "Power-off command accepted");
    check(until([&] { return third->sentSize() == 1; }) && third->takeSent() == "<", "Exactly one power-off byte");
    check(allBlocked(powerConnection), "Pending power-off blocks commands");
    third->inject(QByteArray::fromHex("3c"));
    check(until([&] { return powerConnection.lastPowerAcknowledgement() == Kind::PowerOffAcknowledged; }), "Power-off response received");
    check(powerConnection.lastCompletedCommand() == Cmd::PowerOff, "Correlated power-off completion shown without claiming physical OFF");
    check(powerConnection.powerState() == OmPowerConnection::PowerState::Unknown, "Power-off response is not proof of physical shutdown");
    check(allBlocked(powerConnection), "Missing telemetry blocks further commands");
    powerConnection.disconnectNetwork();

    // Direct shutdown from OPERATE: no intermediate standby command.
    {
        auto directOffTransport = std::make_unique<InjectedTransport>();
        auto* directOffInput = directOffTransport.get();
        OmPowerConnection directOff(std::move(directOffTransport));
        directOff.setCommandStatePath(storage.filePath(QStringLiteral("direct-off.json")));
        check(!directOff.commandStorageError(), "Direct off command store initialized");

        directOff.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
        if (!until([&] { return directOff.isConnected(); })) return 1;
        auto* directPeer = directOffInput;
        directPeer->inject(QByteArray::fromHex("804f30"));
        check(until([&] { return directOff.modeFresh() && directOff.rawPower() == 0; }), "Direct off operate telemetry received");
        directOff.setRadioState(Radio::Unknown);
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked in unknown radio state");
        directOff.setRadioState(Radio::Transmit);
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked in TX");
        directOff.setRadioState(Radio::Tune);
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked in tune");
        directOff.setRadioState(Radio::Receive);
        directPeer->inject(QByteArray::fromHex("814f30"));
        check(until([&] { return directOff.rawPower() == 1; }), "Operate shutdown nonzero output received");
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked with nonzero output");
        directPeer->inject(QByteArray::fromHex("804f30"));
        check(until([&] { return directOff.rawPower() == 0; }), "Operate shutdown zero output restored");
        pump(1200);
        directOff.setRadioState(Radio::Receive);
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked with stale output");
        pump(50);
        check(directPeer->sentSize() == 0, "No blocked operate shutdown command reached transport");
        directPeer->inject(QByteArray::fromHex("814f30"));
        check(until([&] { return directOff.rawPower() == 1; }), "New operate telemetry received");
        directPeer->inject(QByteArray::fromHex("804f30"));
        check(until([&] { return directOff.rawPower() == 0; }), "Fresh zero output for direct shutdown");
        directOff.setRadioState(Radio::Receive);
        check(directOff.sendCommand(Cmd::PowerOff), "Direct operate shutdown accepted");
        check(until([&] { return directPeer->sentSize() > 0; }) && directPeer->takeSent() == "<", "Direct shutdown sends only power-off byte, no standby byte");
        check(directOff.commandPending() && !directOff.sendCommand(Cmd::PowerOff), "Duplicate direct shutdown blocked while pending");
        directPeer->inject(QByteArray::fromHex("3c"));
        check(until([&] { return directOff.lastPowerAcknowledgement() == Kind::PowerOffAcknowledged && !directOff.commandPending(); }), "Direct shutdown acknowledgement received");
        check(directOff.powerState() == OmPowerConnection::PowerState::Unknown, "Direct shutdown acknowledgement is not proof of physical off");
        pump(50);
        check(directPeer->sentSize() == 0, "No extra direct shutdown bytes sent");
        directOff.disconnectNetwork();
    }
    auto startupConnectionTransport = std::make_unique<InjectedTransport>();
    auto* startupConnectionInput = startupConnectionTransport.get();
    OmPowerConnection startupConnection(std::move(startupConnectionTransport));
    startupConnection.setCommandStatePath(storage.filePath(QStringLiteral("startup.json")));
    startupConnection.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
    if (!until([&] { return startupConnection.isConnected(); })) return 1;
    auto* fourth = startupConnectionInput;
    check(!startupConnection.commandAvailable(Cmd::PowerOn, true), "Power-on blocked with unknown radio state");
    startupConnection.setRadioState(Radio::Transmit);
    check(!startupConnection.sendCommand(Cmd::PowerOn, true), "Confirmed power-on blocked during TX");
    startupConnection.setRadioState(Radio::Tune);
    check(!startupConnection.sendCommand(Cmd::PowerOn, true), "Confirmed power-on blocked during tune");
    startupConnection.setRadioState(Radio::Receive);
    check(!startupConnection.sendCommand(Cmd::PowerOn), "Power-on blocked without confirmation");
    pump(100);
    check(fourth->sentSize() == 0, "No blocked power-on reached transport");
    check(startupConnection.sendCommand(Cmd::PowerOn, true), "Confirmed power-on command accepted");
    check(until([&] { return fourth->sentSize() == 1; }) && fourth->takeSent() == ">", "Exactly one power-on byte");
    check(!startupConnection.sendCommand(Cmd::PowerOn, true), "Duplicate power-on blocked");
    fourth->inject(QByteArray::fromHex("3e"));
    check(until([&] { return startupConnection.lastPowerAcknowledgement() == Kind::PowerOnAcknowledged; }), "Power-on acknowledgement received");
    check(startupConnection.powerState() == OmPowerConnection::PowerState::Unknown, "Power-on acknowledgement alone is not proof of startup");
    check(!startupConnection.commandAvailable(Cmd::PowerOn, true), "Pending power-on remains blocked after acknowledgement");
    fourth->inject(QByteArray::fromHex("5780"));
    check(until([&] { return startupConnection.powerState() == OmPowerConnection::PowerState::On; }), "Warm-up confirms power-on");
    check(!startupConnection.commandAvailable(Cmd::PowerOn, true), "Power-on blocked when amplifier is active");
    fourth->inject(QByteArray::fromHex("805330"));
    pump(100);
    startupConnection.setRadioState(Radio::Receive);
    check(startupConnection.commandAvailable(Cmd::Operate), "Completed startup releases pending command");
    int cancellations = 0;
    QObject::connect(&startupConnection, &OmPowerConnection::startupInvalidated, &startupConnection,
                     [&] { ++cancellations; });
    fourth->inject(QByteArray::fromHex("3c3e578030805330"));
    check(cancellations >= 2 && !startupConnection.lastCompletedCommand(),
          "OFF and unsolicited startup invalidate the earlier operator startup");
    check(fourth->sentSize() == 0, "Replacement startup sent no transport byte");
    startupConnection.disconnectNetwork();

    {
        auto observedTransport = std::make_unique<InjectedTransport>();
        auto* observedInput = observedTransport.get();
        OmPowerConnection observed(std::move(observedTransport));
        observed.setCommandStatePath(storage.filePath(QStringLiteral("observed-startup.json")));
        observed.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
        if (!until([&] { return observed.isConnected(); })) return 1;
        auto* p = observedInput;
        int highest = 0;
        QObject::connect(&observed, &OmPowerConnection::powerSampleReceived, &observed,
                         [&](int sample) { if (sample > highest) highest = sample; });
        observed.setRadioState(Radio::Receive);
        check(observed.sendCommand(Cmd::PowerOn, true), "Observed startup request");
        check(until([&] { return p->sentSize() == 1; }) && p->takeSent() == ">", "One startup request");
        p->inject(QByteArray::fromHex("eefffa2c"));
        pump(50);
        check(!observed.rawPower(), "Partial control frame invalidates RF evidence");
        p->inject(QByteArray::fromHex("6a04fff0fd803057"));
        pump(100);
        check(highest == 0 && observed.rawPower() == 0, "Captured startup burst does not pollute statistics");
        check(observed.commandPending(), "Single W does not resolve startup");
        pump(10400);
        observed.setRadioState(Radio::Receive);
        p->inject(QByteArray::fromHex("803057"));
        check(observed.commandPending(), "Expired first W cannot confirm a later startup");
        p->inject(QByteArray::fromHex("803057"));
        check(until([&] { return !observed.commandPending(); }), "Repeated W and fresh zero RF/fault resolve observed startup");
        check(!observed.lastPowerAcknowledgement(), "No synthetic acknowledgement");
        check(observed.lastCompletedCommand() == Cmd::PowerOn, "Observed startup records completed power-on even without ACK");
        check(!observed.commandAvailable(Cmd::Operate), "Warm-up still blocks operate");
        p->inject(QByteArray::fromHex("805330"));
        check(until([&] { return observed.commandAvailable(Cmd::Operate); }), "Normal standby permits operate");
        p->inject(QByteArray::fromHex("ff"));
        check(until([&] { return observed.rawPower() == 127; }) && highest == 127, "Genuine FF outside startup preserved");
        observed.disconnectNetwork();
    }
    const auto restartPath = storage.filePath(QStringLiteral("restart.json"));
    {
        auto beforeTransport = std::make_unique<InjectedTransport>();
        auto* beforeInput = beforeTransport.get();
        OmPowerConnection before(std::move(beforeTransport));
        before.setCommandStatePath(restartPath);
        auto competingTransport = std::make_unique<InjectedTransport>();
        OmPowerConnection competing(std::move(competingTransport));
        competing.setCommandStatePath(restartPath);
        check(competing.commandStorageError(), "Second owner refused");
        before.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
        if (!until([&] { return before.isConnected(); })) return 1;
        auto* peer = beforeInput;
        before.setRadioState(Radio::Receive);
        check(before.sendCommand(Cmd::PowerOn, true), "Restart test command accepted");
        check(until([&] { return peer->sentSize() == 1; }) && peer->takeSent() == ">", "Restart test command recorded by injected transport");
        // Destroy while pending; the on-disk marker must survive.
    }
    {
        auto afterTransport = std::make_unique<InjectedTransport>();
        auto* afterInput = afterTransport.get();
        OmPowerConnection after(std::move(afterTransport));
        after.setCommandStatePath(restartPath);
        check(after.commandInterrupted() && !after.commandStorageError(), "Pending state restored in new object");
        // Same host but different TCP endpoint: never clear a pending record here.

        after.connectNetwork(QStringLiteral("127.0.0.1"), kOtherPort);
        if (!until([&] { return after.isConnected(); })) return 1;
        auto* wrongPeer = afterInput;
        wrongPeer->inject(QByteArray::fromHex("805330"));
        check(until([&] { return after.modeFresh() && after.rawPower() == 0; }), "Wrong endpoint telemetry received");
        after.setRadioState(Radio::Receive);
        check(!after.canAcknowledgeInterruptedCommand() && !after.acknowledgeInterruptedCommand(), "Different endpoint cannot clear pending state");
        check(after.commandInterrupted() && allBlocked(after) && !after.sendCommand(Cmd::PowerOn, true), "Wrong endpoint remains blocked");
        pump(50);
        check(wrongPeer->sentSize() == 0, "No bytes sent to wrong endpoint");
        after.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
        if (!until([&] { return after.isConnected(); })) return 1;
        auto* peer = afterInput;
        peer->inject(QByteArray::fromHex("805330"));
        check(until([&] { return after.modeFresh() && after.rawPower() == 0; }), "Restored session telemetry");
        after.setRadioState(Radio::Receive);
        check(allBlocked(after) && !after.commandAvailable(Cmd::PowerOn, true), "Restored pending state blocks commands");
        check(after.acknowledgeInterruptedCommand(), "Restored state manually acknowledged");
        pump(50);
        check(peer->sentSize() == 0, "Recovery sends no bytes");
    }
    {
        auto clearedTransport = std::make_unique<InjectedTransport>();
        OmPowerConnection cleared(std::move(clearedTransport));
        cleared.setCommandStatePath(restartPath);
        check(!cleared.commandInterrupted() && !cleared.commandStorageError(), "Cleared state survives restart");
    }
    {
        QFile broken(storage.filePath(QStringLiteral("broken.json")));
        if (!broken.open(QIODevice::WriteOnly)) return 1;
        broken.write("invalid JSON"); broken.close();
        auto invalidTransport = std::make_unique<InjectedTransport>();
        auto* invalidInput = invalidTransport.get();
        OmPowerConnection invalid(std::move(invalidTransport));
        invalid.setCommandStatePath(broken.fileName());
        check(invalid.commandStorageError(), "Corrupt store refused");
        invalid.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
        if (!until([&] { return invalid.isConnected(); })) return 1;
        auto* peer = invalidInput;
        invalid.setRadioState(Radio::Receive);
        check(!invalid.sendCommand(Cmd::PowerOn, true), "Storage error prevents send");
        pump(50);
        check(peer->sentSize() == 0, "No bytes on storage error");
    }
    {
        // Simulate a filesystem write failure, in a disposable temporary directory.
        const auto failurePath = storage.filePath(QStringLiteral("write-failure.json"));
        auto failedWriteTransport = std::make_unique<InjectedTransport>();
        auto* failedWriteInput = failedWriteTransport.get();
        OmPowerConnection failedWrite(std::move(failedWriteTransport));
        failedWrite.setCommandStatePath(failurePath);
        check(!failedWrite.commandStorageError(), "Write failure test store initialized");
        if (!QFile::remove(failurePath) || !QDir().mkdir(failurePath)) return 1;
        failedWrite.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
        if (!until([&] { return failedWrite.isConnected(); })) return 1;
        auto* peer = failedWriteInput;
        failedWrite.setRadioState(Radio::Receive);
        check(!failedWrite.sendCommand(Cmd::PowerOn, true), "Failed pre-send persistence blocks command");
        check(failedWrite.commandStorageError() && !failedWrite.commandPending(), "Write failure latched without pending send");
        pump(50);
        check(peer->sentSize() == 0, "No bytes sent after actual storage write failure");
    }
    {
        auto unconfiguredTransport = std::make_unique<InjectedTransport>();
        auto* unconfiguredInput = unconfiguredTransport.get();
        OmPowerConnection unconfigured(std::move(unconfiguredTransport));
        unconfigured.connectNetwork(QStringLiteral("127.0.0.1"), kTestPort);
        if (!until([&] { return unconfigured.isConnected(); })) return 1;
        auto* peer = unconfiguredInput;
        unconfigured.setRadioState(Radio::Receive);
        check(unconfigured.commandStorageError() && !unconfigured.sendCommand(Cmd::PowerOn, true), "Unconfigured storage blocks command");
        pump(50);
        check(peer->sentSize() == 0, "No bytes sent with unconfigured storage");
    }
    {

        auto resetTransport = std::make_unique<InjectedTransport>();
        auto* resetInput = resetTransport.get();
        OmPowerConnection reset(std::move(resetTransport));
        reset.setCommandStatePath(storage.filePath(QStringLiteral("reset-regression.json")));
        const auto host = QStringLiteral("127.0.0.1");
        reset.connectNetwork(host, kTestPort);
        if (!until([&] { return reset.isConnected(); })) return 1;
        auto* p = resetInput;
        p->inject(QByteArray::fromHex("5480")); // T once, then zero RF
        check(until([&] { return reset.faultLatched() && reset.rawPower() == 0; }), "Fatal fault and zero RF received");
        reset.connectNetwork(host, kTestPort + 1);
        if (!until([&] { return reset.isConnected(); })) return 1;
        p->inject(QByteArray::fromHex("805330"));
        reset.setRadioState(Radio::Receive);
        check(!reset.faultLatched() && reset.commandAvailable(Cmd::Operate), "Endpoint B starts healthy");
        p->inject(QByteArray::fromHex("5480"));
        check(reset.sendCommand(Cmd::ResetFault), "B accepts reset for its own fault");
        p->takeSent();
        p->inject(QByteArray::fromHex("47805a30"));
        check(!reset.faultLatched() && !reset.commandPending() && !reset.commandAvailable(Cmd::Operate),
              "G, zero RF, Z and zero fault clear B while OPERATE remains inhibited");
        reset.connectNetwork(host, kTestPort);
        if (!until([&] { return reset.isConnected(); })) return 1;
        check(reset.faultLatched(), "Reset on B preserves A's fault");
        pump(10100);
        p->inject(QByteArray::fromHex("80"));
        check(until([&] { return reset.rawPower() == 0; }), "Zero RF refreshed without repeated T");
        reset.setRadioState(Radio::Receive);
        check(!reset.modeFresh() && reset.commandAvailable(Cmd::ResetFault), "Stale fatal mode does not block explicit reset");
        reset.disconnectNetwork();
        reset.connectNetwork(host, kTestPort);
        if (!until([&] { return reset.isConnected(); })) return 1;
        p = resetInput;
        reset.setRadioState(Radio::Receive);
        check(!reset.commandAvailable(Cmd::ResetFault), "Reconnect without RF telemetry blocks reset");
        p->inject(QByteArray::fromHex("81"));
        check(until([&] { return reset.rawPower() == 1; }), "Nonzero RF received");
        check(!reset.sendCommand(Cmd::ResetFault), "Nonzero RF blocks reset");
        p->inject(QByteArray::fromHex("80"));
        check(until([&] { return reset.rawPower() == 0; }), "Zero RF received after reconnect");
        for (auto state : {Radio::Unknown, Radio::Transmit, Radio::Tune}) {
            reset.setRadioState(state);
            check(!reset.sendCommand(Cmd::ResetFault), "Non-RX state blocks reset");
        }
        reset.setRadioState(Radio::Receive);
        check(!reset.lastMode() && reset.commandAvailable(Cmd::ResetFault), "Known endpoint fault survives reconnect without mode");
        check(!reset.commandAvailable(Cmd::Operate), "Missing mode still blocks operate");
        pump(1100);
        reset.setRadioState(Radio::Receive);
        check(!reset.sendCommand(Cmd::ResetFault), "Stale RF sample blocks reset");
        p->inject(QByteArray::fromHex("80"));
        pump(100);
        check(reset.sendCommand(Cmd::ResetFault), "Fresh zero RF permits explicit reset");
        check(until([&] { return p->sentSize() == 1; }) && p->takeSent() == "R", "Exactly one R sent");
        p->inject(QByteArray::fromHex("473080")); // G, zero fault, zero RF; no mode yet
        pump(100);
        check(reset.faultLatched() && reset.commandPending(), "G and zero fault without normal mode do not clear fault");
        p->inject(QByteArray::fromHex("53"));
        check(until([&] { return !reset.faultLatched() && !reset.commandPending(); }), "Post-G zero fault before mode completes reset");
    }
    return failures == 0 ? 0 : 1;
}
