#include "FlexWanSessionTestSupport.h"
// Production lifecycle with injected in-memory transport events. No OS socket is
// connected or bound, no discovery runs, and no radio/firmware peer is emulated.
#include "TestSettingsProfile.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexLanSession.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/flex/RadioConnection.h"
#include "core/backends/flex/WanConnection.h"
#include "core/backends/sim/SimBackend.h"
#include "models/RadioModel.h"
#include "core/control/RadioConnectionTarget.h"

#include <QCoreApplication>
#include <QEvent>
#include <QEventLoop>
#include <QSignalSpy>
#include <QThread>
#include <QTimer>
#include <QtTest>
#include <atomic>
#include <functional>
#include <memory>
#include <utility>

using namespace AetherSDR;

struct CleanupGate {
    std::atomic<bool> entered{false};
    std::atomic<bool> released{false};
    std::atomic<bool> finished{false};
};

class CleanupMemorySocket final : public QTcpSocket {
public:
    explicit CleanupMemorySocket(QObject* parent, std::shared_ptr<CleanupGate> gate = {})
        : QTcpSocket(parent), m_gate(std::move(gate))
    {
        open(ReadWrite);
        setSocketState(ConnectedState);
    }
    void disconnectFromHost() override
    {
        if (m_gate) {
            m_gate->entered = true;
            QEventLoop loop;
            QTimer release;
            QObject::connect(&release, &QTimer::timeout, &loop, [&] {
                if (m_gate->released) { loop.quit(); }
            });
            release.start(1);
            QTimer::singleShot(3000, &loop, &QEventLoop::quit);
            loop.exec();
            m_gate->finished = true;
        }
        setSocketState(UnconnectedState);
        emit disconnected();
    }
    bool waitForBytesWritten(int) override { return true; }
protected:
    qint64 writeData(const char*, qint64 size) override { return size; }
private:
    std::shared_ptr<CleanupGate> m_gate;
};

namespace AetherSDR {
class SessionControlTestAccess {
public:
    static void terminalDisconnect(RadioModel& model)
    {
        model.m_intentionalDisconnect = true;
        model.closeConnectionForTerminalDisconnect();
    }
};
class FlexLanSessionTestAccess {
public:
    static std::shared_ptr<std::atomic<quint64>> epoch(FlexLanSession& session)
    { return session.m_epoch; }
};
class RadioConnectionSessionTestAccess {
public:
    class NoDialSocket final : public QTcpSocket {
    public:
        NoDialSocket(QObject* parent, std::atomic<int>& attempts)
            : QTcpSocket(parent), m_attempts(attempts) {}
        void connectToHost(const QString&, quint16, OpenMode = ReadWrite,
                           NetworkLayerProtocol = AnyIPProtocol) override
        { ++m_attempts; }
    private:
        std::atomic<int>& m_attempts;
    };
    static void installHandshake(FlexBackend& backend)
    {
        RadioConnection* wire = backend.connection();
        QMetaObject::invokeMethod(wire, [wire] {
            wire->m_connectForTest = [wire](const RadioInfo& info) {
                wire->m_testTransport = info.bindSettings.mode != RadioBindMode::Explicit;
                // The explicit-source failure cases exercise production validation
                // with NoDialSocket installed. All other attempts stay in memory.
                if (info.bindSettings.mode == RadioBindMode::Explicit) { return false; }
                wire->resetSessionState();
                wire->m_socket->disconnect(wire);
                wire->m_socket->deleteLater();
                wire->m_socket = new CleanupMemorySocket(wire);
                QObject::connect(wire->m_socket, &QTcpSocket::disconnected,
                                 wire, &RadioConnection::onSocketDisconnected);
                wire->m_commandSinkForTest = [wire](quint32 seq, const QString&) {
                    const quint64 generation = wire->commandSessionGeneration();
                    QMetaObject::invokeMethod(wire, [wire, generation, seq] {
                        if (wire->commandSessionGeneration() == generation) {
                            emit wire->commandResponse(seq, 0, {});
                        }
                    }, Qt::QueuedConnection);
                };
                wire->setState(ConnectionState::Connecting);
                emit wire->versionReceived(QStringLiteral("1.4.0.0"));
                wire->m_handle = 0xDE300001u;
                wire->setState(ConnectionState::Connected);
                emit wire->connected();
                return true;
            };
        }, Qt::BlockingQueuedConnection);
    }
    static void installNoDialSocket(RadioConnection& wire, std::atomic<int>& attempts)
    {
        QMetaObject::invokeMethod(&wire, [&wire, &attempts] {
            wire.m_socket->disconnect(&wire);
            wire.m_socket->deleteLater();
            wire.m_socket = new NoDialSocket(&wire, attempts);
        }, Qt::BlockingQueuedConnection);
    }
    static void installCleanupSink(RadioConnection& wire, QStringList& commands, QList<quint32>& sequences,
                                  std::function<void(quint32)> reply = {},
                                  std::shared_ptr<CleanupGate> gate = {})
    {
        // The previous in-memory socket may still be connected. A late
        // disconnect from its destructor must not retire the new transport.
        wire.m_socket->disconnect(&wire);
        wire.m_socket->deleteLater();
        wire.m_socket = new CleanupMemorySocket(&wire, std::move(gate));
        QObject::connect(wire.m_socket, &QTcpSocket::disconnected,
                         &wire, &RadioConnection::onSocketDisconnected);
        wire.m_commandSinkForTest = [&wire, &commands, &sequences, reply](quint32 sequence, const QString& command) {
            sequences.append(sequence);
            commands.append(command);
            if (reply) {
                reply(sequence);
                return;
            }
            QTimer::singleShot(0, &wire, [&wire, sequence] { emit wire.commandResponse(sequence, 0, {}); });
        };
    }
    static void endpoints(RadioConnection& wire, const QHostAddress& local)
    {
        wire.m_radioAddr = QHostAddress(QStringLiteral("192.0.2.1"));
        wire.m_localAddr = local;
        wire.m_localPort = 32123;
    }
    static bool waitForCleanupReply(RadioConnection& wire, quint32 sequence)
    {
        return wire.sendCommandAndWait(sequence, QStringLiteral("keepalive disable"), 25);
    }
};
}


namespace {
RadioConnectRequest memoryRequest()
{
    RadioConnectRequest request;
    request.serial = QStringLiteral("TEST-LAN");
    request.host = QStringLiteral("127.0.0.1");
    request.port = 4992;
    return request;
}

void drain(RadioConnection* wire)
{
    QMetaObject::invokeMethod(wire, [] {}, Qt::BlockingQueuedConnection);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
}

RadioInfo demoInfo()
{
    RadioInfo info;
    info.serial = SimBackend::demoSerial();
    info.family = SimBackend::familyName();
    info.model = SimBackend::demoModelName();
    info.address = QHostAddress::LocalHost;
    info.port = 4992;
    return info;
}

RadioInfo memoryInfo(RadioModel& model)
{
    RadioConnectionSessionTestAccess::installHandshake(*static_cast<FlexBackend*>(model.backend()));
    RadioInfo info;
    info.family = QStringLiteral("flex");
    info.serial = memoryRequest().serial;
    info.model = QStringLiteral("FLEX-6700");
    info.address = QHostAddress::LocalHost;
    info.port = 4992;
    return info;
}
}

class FlexLanSessionTest final : public QObject {
    Q_OBJECT
private slots:
    void destructionCancelsOrdinaryWritesBeforeWorkerDrain()
    {
        QThread worker;
        auto* wire = new RadioConnection;
        wire->moveToThread(&worker);
        connect(&worker, &QThread::finished, wire, &QObject::deleteLater);
        worker.start();
        FlexStatusIngress ingress;
        auto session = std::make_unique<FlexLanSession>(wire, nullptr, &ingress);
        const auto epoch = FlexLanSessionTestAccess::epoch(*session);
        epoch->store(1);
        session->commands().begin(1);
        std::atomic<int> writes{0};
        std::atomic<bool> sawRetirement{false};
        session->commands().setWriter([&](const FlexCommandSession::Write& write) {
            return QMetaObject::invokeMethod(wire, [&, write] {
                // Release at the production destructor's retirement boundary,
                // not after a timing-dependent sleep.
                QDeadlineTimer deadline(1000);
                while (epoch->load() != 0 && !deadline.hasExpired()) {
                    QThread::yieldCurrentThread();
                }
                sawRetirement.store(epoch->load() == 0);
                write.run([&] {
                    ++writes;
                    return FlexCommandSession::WriteResult::Written;
                });
            }, Qt::QueuedConnection);
        });
        const quint32 sequence = session->commands().submit(QStringLiteral("queued setting"), {});
        session.reset();
        worker.quit();
        worker.wait();
        QVERIFY(sequence != 0);
        QVERIFY(sawRetirement.load());
        QCOMPARE(writes.load(), 0);
    }

    void forcedCleanupDoesNotWaitOnOwner_data()
    {
        QTest::addColumn<int>("path");
        QTest::newRow("forced") << 0;
        QTest::newRow("terminal") << 1;
        QTest::newRow("multi-flex-cancel") << 2;
    }

    void forcedCleanupDoesNotWaitOnOwner()
    {
        QFETCH(int, path);
        QStringList commands;
        QList<quint32> sequences;
        const auto gate = std::make_shared<CleanupGate>();
        RadioModel model;
        RadioInfo selected = memoryInfo(model);
        model.connectToRadio(selected);
        QTRY_VERIFY(model.backend()->connectionSession().has_value());
        RadioConnection* wire = static_cast<FlexBackend*>(model.backend())->connection();
        QSignalSpy ended(model.backend(), &IRadioBackend::disconnected);
        QMetaObject::invokeMethod(wire, [&] {
            RadioConnectionSessionTestAccess::installCleanupSink(*wire, commands, sequences, {}, gate);
        }, Qt::BlockingQueuedConnection);
        if (path == 0) { model.forceDisconnect(); }
        else if (path == 1) { SessionControlTestAccess::terminalDisconnect(model); }
        else { model.cancelMultiFlexConflict(); }
        const bool returnedBeforeClose = !gate->finished;
        const bool retired = !model.isConnected() && !model.backend()->connectionSession();
        gate->released = true;
        QTRY_VERIFY(gate->finished);
        model.disconnectFromRadio();
        QVERIFY(returnedBeforeClose);
        QVERIFY(retired);
        QCOMPARE(ended.size(), 1);
    }

    void handshakeAndIdempotence()
    {
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        QSignalSpy starting(&backend, &IRadioBackend::connectionSessionStarting);
        QSignalSpy connected(&backend, &IRadioBackend::connected);
        QSignalSpy ended(&backend, &IRadioBackend::disconnected);
        QStringList order;
        connect(&backend, &IRadioBackend::connectionSessionStarting, this, [&] { order << "starting"; });
        connect(&backend, &IRadioBackend::connectionVersionReceived, this, [&] { order << "version"; });
        connect(&backend, &IRadioBackend::connected, this, [&] {
            order << "connected";
            QVERIFY(backend.isConnected());
            QVERIFY(backend.connectionSession());
            QVERIFY(backend.connectionSession()->clientHandle != 0);
        });
        backend.connectRadio(memoryRequest());
        backend.connectRadio(memoryRequest());
        QCOMPARE(starting.size(), 1);
        QTRY_COMPARE(connected.size(), 1);
        QCOMPARE(order, QStringList({"starting", "version", "connected"}));
        const ConnectionSession first = *backend.connectionSession();
        QCOMPARE(first.epoch, starting.first().first().toULongLong());
        backend.connectRadio(memoryRequest());
        QCOMPARE(starting.size(), 1);
        QVERIFY(backend.startReceiveTransport().ready); // synthetic UDP stays idle
        backend.disconnectRadio();
        QVERIFY(!backend.isConnected());
        QVERIFY(!backend.connectionSession());
        QVERIFY(!backend.startReceiveTransport().ready);
        QCOMPARE(ended.size(), 1);
        backend.disconnectRadio();
        drain(backend.connection());
        QCOMPARE(ended.size(), 1);
        backend.connectRadio(memoryRequest());
        QTRY_COMPARE(connected.size(), 2);
        QVERIFY(backend.connectionSession()->epoch != first.epoch);
        QCOMPARE(first.epoch, starting.first().first().toULongLong()); // immutable copy
    }

    void receiveBufferGrantRelay()
    {
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        backend.connectRadio(memoryRequest());
        QTRY_VERIFY(backend.isConnected());
        QSignalSpy grants(&backend, &IRadioBackend::receiveBufferChanged);
        PanadapterStream* stream = backend.panStream();
        const auto apply = [stream] {
            QMetaObject::invokeMethod(stream, [stream] {
                emit stream->receiveBufferApplied(8192, 4096);
            }, Qt::BlockingQueuedConnection);
        };
        apply();
        QCOMPARE(grants.size(), 0);
        QCoreApplication::processEvents();
        QCOMPARE(grants.size(), 1);
        apply();
        backend.disconnectRadio();
        QCoreApplication::processEvents();
        QCOMPARE(grants.size(), 1);
    }

    void speakerPlayoutFollowsSession()
    {
        RadioModel model;
        model.connectToRadio(memoryInfo(model));
        QTRY_VERIFY(model.backend()->connectionSession().has_value());
        const auto lan = model.backend()->capabilities().receiveAudioPlayout;
        QVERIFY(lan.has_value());
        QCOMPARE(lan->prefillMs, 90);
        QCOMPARE(lan->bufferCapMs, 0);
        FlexWanSessionTestAccess::connect(model);
        QVERIFY(!model.backend()->capabilities().receiveAudioPlayout);
        FlexWanSessionTestAccess::connected(model, true);
        const auto wan = model.backend()->capabilities().receiveAudioPlayout;
        QVERIFY(wan.has_value());
        QCOMPARE(wan->prefillMs, 90);
        QCOMPARE(wan->bufferCapMs, 0);
        FlexWanSessionTestAccess::connected(model, false);
        QVERIFY(!model.backend()->capabilities().receiveAudioPlayout);
        FlexWanSessionTestAccess::finish(model);
    }

    void reconnectWaitsForEntireCleanup_data()
    {
        QTest::addColumn<bool>("cancelPending");
        QTest::newRow("replacement") << false;
        QTest::newRow("cancel-then-replace") << true;
    }

    void reconnectWaitsForEntireCleanup()
    {
        QFETCH(bool, cancelPending);
        QStringList commands;
        QList<quint32> sequences;
        const auto gate = std::make_shared<CleanupGate>();
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        QSignalSpy connected(&backend, &IRadioBackend::connected);
        QSignalSpy ended(&backend, &IRadioBackend::disconnected);
        backend.connectRadio(memoryRequest());
        QTRY_COMPARE(connected.size(), 1);
        const quint64 firstEpoch = backend.connectionSession()->epoch;
        RadioConnection* wire = backend.connection();
        QMetaObject::invokeMethod(wire, [&] {
            RadioConnectionSessionTestAccess::installCleanupSink(*wire, commands, sequences, {}, gate);
        }, Qt::BlockingQueuedConnection);
        const RadioDisconnectRequest deferred{0, RadioDisconnectRequest::Completion::Deferred};
        backend.disconnectRadio(deferred);
        QTRY_VERIFY(gate->entered);
        backend.connectRadio(memoryRequest());
        if (cancelPending) {
            backend.disconnectRadio(deferred);
            backend.connectRadio(memoryRequest());
        }
        // This executes INSIDE the old close's nested event loop. A plain
        // worker-queue ordering fence would already have admitted the new dial.
        quint64 transportEpoch = 0;
        QMetaObject::invokeMethod(wire, [&] { transportEpoch = wire->lineEpoch(); },
                                  Qt::BlockingQueuedConnection);
        const bool retired = !backend.isConnected() && !backend.connectionSession();
        gate->released = true;
        QTRY_COMPARE(connected.size(), 2);
        QVERIFY(gate->finished);
        QVERIFY(retired);
        QCOMPARE(transportEpoch, firstEpoch);
        QVERIFY(backend.isConnected());
        QVERIFY(backend.connectionSession()->epoch != firstEpoch);
        QCOMPARE(ended.size(), cancelPending ? 2 : 1);
        backend.disconnectRadio();
    }

    void blockingDrainAfterDeferredCleanup_data()
    {
        QTest::addColumn<int>("path");
        QTest::newRow("idle-disconnect") << 0;
        QTest::newRow("pending-disconnect") << 1;
        QTest::newRow("destruction") << 2;
    }

    void blockingDrainAfterDeferredCleanup()
    {
        QFETCH(int, path);
        QStringList commands;
        QList<quint32> sequences;
        const auto gate = std::make_shared<CleanupGate>();
        auto backend = std::make_unique<FlexBackend>();
        RadioConnectionSessionTestAccess::installHandshake(*backend);
        QSignalSpy connected(backend.get(), &IRadioBackend::connected);
        backend->connectRadio(memoryRequest());
        QTRY_COMPARE(connected.size(), 1);
        RadioConnection* wire = backend->connection();
        QMetaObject::invokeMethod(wire, [&] {
            RadioConnectionSessionTestAccess::installCleanupSink(*wire, commands, sequences, {}, gate);
        }, Qt::BlockingQueuedConnection);
        backend->disconnectRadio({0, RadioDisconnectRequest::Completion::Deferred});
        QTRY_VERIFY(gate->entered);
        if (path == 1) { backend->connectRadio(memoryRequest()); }
        QMetaObject::invokeMethod(wire, [wire, gate] {
            QTimer::singleShot(25, wire, [gate] { gate->released = true; });
        }, Qt::BlockingQueuedConnection);
        if (path == 2) { backend.reset(); }
        else { backend->disconnectRadio(); }
        QVERIFY(gate->finished);
        QCOMPARE(connected.size(), 1);
        if (backend) {
            drain(wire);
            QVERIFY(!backend->isConnected());
            QVERIFY(!backend->connectionSession());
            backend->connectRadio(memoryRequest());
            QTRY_COMPARE(connected.size(), 2);
        }
    }

    void gracefulCleanupUsesSharedSequenceAndOriginalStream()
    {
        QStringList commands;
        QList<quint32> sequences;
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        quint32 nextSequence = 700;
        backend.setIndependentTxSequenceProviderForTest([&] { return nextSequence++; });
        backend.connectRadio(memoryRequest());
        QTRY_VERIFY(backend.connectionSession().has_value());
        RadioConnection* wire = backend.connection();
        QMetaObject::invokeMethod(wire, [&] {
            RadioConnectionSessionTestAccess::installCleanupSink(*wire, commands, sequences);
        }, Qt::BlockingQueuedConnection);
        backend.disconnectRadio({0x40000001});
        QCOMPARE(commands, QStringList({"keepalive disable", "stream remove 0x40000001"}));
        QCOMPARE(sequences, QList<quint32>({700, 701}));
        QCOMPARE(nextSequence, 702u);
        QVERIFY(!backend.isConnected());
    }

    void keepaliveShutdownAcknowledgedBeforeClose_data()
    {
        QTest::addColumn<bool>("destroy");
        QTest::newRow("disconnect") << false;
        QTest::newRow("destruction") << true;
    }

    void keepaliveShutdownAcknowledgedBeforeClose()
    {
        QFETCH(bool, destroy);
        QStringList commands;
        QList<quint32> sequences;
        std::atomic<bool> acknowledged{false};
        std::atomic<bool> closedBeforeReply{false};
        auto backend = std::make_unique<FlexBackend>();
        RadioConnectionSessionTestAccess::installHandshake(*backend);
        backend->connectRadio(memoryRequest());
        QTRY_VERIFY(backend->connectionSession().has_value());
        RadioConnection* wire = backend->connection();
        QMetaObject::invokeMethod(wire, [&] {
            RadioConnectionSessionTestAccess::installCleanupSink(*wire, commands, sequences,
                [wire, &acknowledged](quint32 sequence) {
                    // An unrelated reply must not release the shutdown barrier.
                    emit wire->commandResponse(sequence + 1, 0, {});
                    QTimer::singleShot(0, wire, [wire, sequence, &acknowledged] {
                        acknowledged.store(true);
                        emit wire->commandResponse(sequence, 0, {});
                    });
                });
            connect(wire, &RadioConnection::disconnected, wire, [&] {
                closedBeforeReply.store(!acknowledged.load());
            }, Qt::DirectConnection);
        }, Qt::BlockingQueuedConnection);
        if (destroy) {
            backend.reset();
        } else {
            backend->disconnectRadio();
        }
        QCOMPARE(commands, QStringList({"keepalive disable"}));
        QCOMPARE(sequences.size(), 1);
        QVERIFY(sequences.front() != 0);
        QVERIFY(acknowledged.load());
        QVERIFY(!closedBeforeReply.load());
    }

    void cleanupRequiresSuccessfulMatchingReply_data()
    {
        QTest::addColumn<int>("response");
        QTest::addColumn<bool>("expected");
        QTest::newRow("success") << 0 << true;
        QTest::newRow("radio-refusal") << 1 << false;
        QTest::newRow("unrelated-reply") << -1 << false;
        QTest::newRow("peer-close") << -2 << false;
    }

    void cleanupRequiresSuccessfulMatchingReply()
    {
        QFETCH(int, response);
        QFETCH(bool, expected);
        QStringList commands;
        QList<quint32> sequences;
        RadioConnection wire;
        wire.init();
        RadioConnectionSessionTestAccess::installCleanupSink(wire, commands, sequences,
            [&wire, response](quint32 sequence) {
                if (response == -2) {
                    wire.disconnectFromRadio();
                } else {
                    emit wire.commandResponse(response == -1 ? sequence + 1 : sequence,
                                              response < 0 ? 0 : response, {});
                }
            });
        QCOMPARE(RadioConnectionSessionTestAccess::waitForCleanupReply(wire, 91), expected);
        QCOMPARE(commands, QStringList({"keepalive disable"}));
        QCOMPARE(sequences, QList<quint32>({91}));
        wire.disconnectFromRadio();
    }

    void endpointSnapshotDoesNotBorrowMutableWorkerState()
    {
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        RadioConnection* wire = backend.connection();
        QMetaObject::invokeMethod(wire, [&] {
            RadioConnectionSessionTestAccess::endpoints(*wire, QHostAddress(QStringLiteral("192.0.2.2")));
        }, Qt::BlockingQueuedConnection);
        backend.connectRadio(memoryRequest());
        QTRY_VERIFY(backend.connectionSession().has_value());
        const ConnectionSession state = *backend.connectionSession();
        QCOMPARE(state.localAddress, QHostAddress(QStringLiteral("192.0.2.2")));
        QCOMPARE(state.remoteAddress, QHostAddress(QStringLiteral("192.0.2.1")));
        QCOMPARE(state.localPort, 32123);
        QMetaObject::invokeMethod(wire, [&] {
            RadioConnectionSessionTestAccess::endpoints(*wire, QHostAddress(QStringLiteral("192.0.2.3")));
        }, Qt::BlockingQueuedConnection);
        QCOMPARE(backend.connectionSession()->localAddress, state.localAddress);
        backend.disconnectRadio();
        QVERIFY(!backend.connectionSession());
    }

    void abandonedEventsCannotEndReplacement()
    {
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        QSignalSpy pings(&backend, &IRadioBackend::connectionPingMeasured);
        QSignalSpy starting(&backend, &IRadioBackend::connectionSessionStarting);
        QSignalSpy connected(&backend, &IRadioBackend::connected);
        QSignalSpy errors(&backend, &IRadioBackend::connectionError);
        QSignalSpy ended(&backend, &IRadioBackend::disconnected);
        backend.connectRadio(memoryRequest());
        QTRY_COMPARE(connected.size(), 1);
        RadioConnection* wire = backend.connection();
        // Producer-side emissions are definitely queued before cancellation;
        // do not drain the owner until the replacement attempt is admitted.
        QMetaObject::invokeMethod(wire, [wire] {
            emit wire->connected();
            emit wire->pingRttMeasured(35);
            emit wire->errorOccurred(QStringLiteral("retired failure"));
            emit wire->disconnected();
            emit wire->versionReceived(QStringLiteral("retired version"));
        }, Qt::BlockingQueuedConnection);
        backend.disconnectRadio();
        backend.connectRadio(memoryRequest());
        QTRY_COMPARE(connected.size(), 2);
        drain(wire);
        QVERIFY(backend.isConnected());
        QVERIFY(backend.connectionSession());
        QCOMPARE(backend.connectionSession()->epoch, starting.last().first().toULongLong());
        QCOMPARE(errors.size(), 0);
        QCOMPARE(ended.size(), 1);
        // The retired ping above was dropped by the closed session, not by its
        // epoch: FIFO delivery runs it before the replacement connects.
        QVERIFY(pings.isEmpty());
        // Pin the epoch fence itself: a sample stamped with the retired line's
        // epoch, delivered while the replacement is connected.
        const quint64 retired = starting.first().first().toULongLong();
        QVERIFY(retired != 0 && retired != backend.connectionSession()->epoch);
        QMetaObject::invokeMethod(wire, [wire, retired] {
            const quint64 live = wire->lineEpoch();
            wire->setLineEpoch(retired);
            emit wire->pingRttMeasured(77);
            wire->setLineEpoch(live);
        }, Qt::BlockingQueuedConnection);
        drain(wire);
        QVERIFY(pings.isEmpty());
        QMetaObject::invokeMethod(wire, [wire] { emit wire->pingRttMeasured(19); }, Qt::BlockingQueuedConnection);
        QTRY_COMPARE(pings.size(), 1);
        QCOMPARE(pings.first().first().toInt(), 19);
    }

    // #8144: per-session cleanup is the backend's. Session end forgets the DAX
    // channel ownership table before disconnected() reaches any consumer.
    void sessionEndForgetsDaxChannels()
    {
        const auto check = [](IRadioBackend& backend, PanadapterStream* stream, RadioConnectRequest request) {
            QSignalSpy connected(&backend, &IRadioBackend::connected);
            bool emptyAtDisconnect = false;
            QObject::connect(&backend, &IRadioBackend::disconnected, &backend,
                             [stream, &emptyAtDisconnect] {
                emptyAtDisconnect = stream->daxChannelSnapshot().isEmpty();
            });
            backend.connectRadio(request);
            QTRY_COMPARE(connected.size(), 1);
            stream->acquireDaxChannel(1, PanadapterStream::DaxConsumer::Tci);
            QCOMPARE(stream->daxChannelSnapshot().size(), 1);
            QSignalSpy ended(&backend, &IRadioBackend::disconnected);
            backend.disconnectRadio();
            QTRY_COMPARE(ended.size(), 1);
            QVERIFY(emptyAtDisconnect);
        };
        {
            FlexBackend backend;
            RadioConnectionSessionTestAccess::installHandshake(backend);
            check(backend, backend.panStream(), memoryRequest());
        }
        {
            SimBackend backend;
            RadioConnectRequest request;
            request.serial = SimBackend::demoSerial();
            check(backend, backend.panStream(), request);
        }
    }

    void cancelBeforeHandshake()
    {
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        QSignalSpy connected(&backend, &IRadioBackend::connected);
        QSignalSpy ended(&backend, &IRadioBackend::disconnected);
        for (int i = 0; i < 8; ++i) {
            backend.connectRadio(memoryRequest());
            backend.disconnectRadio();
            drain(backend.connection());
            QVERIFY(!backend.isConnected());
        }
        QCOMPARE(connected.size(), 0);
        QCOMPARE(ended.size(), 8);
        backend.connectRadio(memoryRequest());
        QTRY_COMPARE(connected.size(), 1);
    }

    void preHandshakeFailureEndsExactlyOnce()
    {
        std::atomic<int> dialAttempts{0};
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        RadioConnectionSessionTestAccess::installNoDialSocket(*backend.connection(), dialAttempts);
        QSignalSpy errors(&backend, &IRadioBackend::connectionError);
        QSignalSpy ended(&backend, &IRadioBackend::disconnected);
        RadioConnectRequest request;
        request.host = QStringLiteral("192.0.2.1");
        request.port = 4992;
        request.requireExplicitLocalBind = true;
        request.explicitLocalBindAddress = QHostAddress(QStringLiteral("2001:db8::2"));
        backend.connectRadio(request); // address-family validation rejects before any bind/dial
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(errors.size(), 1);
        QCOMPARE(dialAttempts.load(), 0);
        QVERIFY(!backend.connectionSession());
        backend.disconnectRadio();
        QCOMPARE(ended.size(), 1);
        backend.connectRadio(memoryRequest());
        QTRY_VERIFY(backend.connectionSession().has_value());
    }

    void reconnectBeforeDisconnectNotification_data()
    {
        QTest::addColumn<bool>("replaceEndpoint");
        QTest::newRow("same-endpoint") << false;
        QTest::newRow("replacement-endpoint") << true;
    }

    void reconnectBeforeDisconnectNotification()
    {
        QFETCH(bool, replaceEndpoint);
        RadioModel model;
        RadioInfo selected = memoryInfo(model);
        QSignalSpy starting(model.backend(), &IRadioBackend::connectionSessionStarting);
        QSignalSpy ended(model.backend(), &IRadioBackend::disconnected);
        model.connectToRadio(selected);
        QTRY_VERIFY(model.backend()->connectionSession().has_value());
        QVERIFY(!model.isConnectAttemptInFlight());
        const quint64 firstEpoch = model.backend()->connectionSession()->epoch;
        RadioConnection* wire = static_cast<FlexBackend*>(model.backend())->connection();
        // End the worker transport without delivering its queued owner notification.
        QMetaObject::invokeMethod(wire, [wire] { wire->disconnectFromRadio(); }, Qt::BlockingQueuedConnection);
        QVERIFY(!model.isConnected());
        QVERIFY(model.backend()->connectionSession());
        QVERIFY(model.backend()->acceptsClosedRegistration(firstEpoch));
        QVERIFY(!model.backend()->acceptsClosedRegistration(firstEpoch + 1));
        if (replaceEndpoint) { selected.address = QHostAddress(QStringLiteral("127.0.0.2")); }

        model.connectToRadio(selected);
        QCOMPARE(starting.size(), 2);
        QCOMPARE(ended.size(), 1);
        QTRY_VERIFY(model.isConnected() && !model.isConnectAttemptInFlight());
        QVERIFY(model.backend()->connectionSession());
        QVERIFY(model.backend()->connectionSession()->epoch != firstEpoch);
        QVERIFY(!model.backend()->acceptsClosedRegistration(firstEpoch));
        drain(wire);
        QVERIFY(model.isConnected());
        QCOMPARE(ended.size(), 1);
        model.disconnectFromRadio();
    }

    void wanSelectionClosesLanAndRejectsItsQueuedEvents_data()
    {
        QTest::addColumn<bool>("transportEnded");
        QTest::newRow("connected-transport") << false;
        QTest::newRow("ended-transport") << true;
    }

    void wanSelectionClosesLanAndRejectsItsQueuedEvents()
    {
        QFETCH(bool, transportEnded);
        RadioModel model;
        RadioInfo selected = memoryInfo(model); // exercise the LAN owner with its synthetic wire
        model.connectToRadio(selected);
        QTRY_VERIFY(model.backend()->connectionSession().has_value());
        RadioConnection* wire = static_cast<FlexBackend*>(model.backend())->connection();
        QMetaObject::invokeMethod(wire, [wire, transportEnded] {
            if (transportEnded) { wire->disconnectFromRadio(); }
            else { emit wire->disconnected(); }
        }, Qt::BlockingQueuedConnection);
        QCOMPARE(wire->isConnected(), !transportEnded);
        QVERIFY(model.backend()->connectionSession());
        FlexWanSessionTestAccess::connect(model);
        QVERIFY(model.isWan());
        QVERIFY(!wire->isConnected());
        QVERIFY(!model.backend()->connectionSession());
        drain(wire);
        QVERIFY(model.isWan());
        model.disconnectFromRadio();
    }

    void reservedDemoIdentityFailsWithoutDialing()
    {
        std::atomic<int> attempts{0};
        RadioModel model;
        auto* backend = dynamic_cast<FlexBackend*>(model.backend());
        QVERIFY(backend);
        RadioConnectionSessionTestAccess::installNoDialSocket(*backend->connection(), attempts);
        QSignalSpy errors(&model, &RadioModel::connectionError);
        RadioInfo selected = demoInfo();
        selected.family = QStringLiteral("flex");
        model.connectToRadio(selected);
        QTRY_COMPARE(errors.size(), 1);
        QCOMPARE(attempts.load(), 0);
        QVERIFY(!model.isConnected());
        QVERIFY(!model.backend()->connectionSession());
        model.connectToRadio(demoInfo());
        QTRY_VERIFY(model.isConnected());
        model.disconnectFromRadio();
    }

    void errorObserverCanReplaceThePendingAttempt()
    {
        std::atomic<int> dialAttempts{0};
        RadioModel model;
        auto* backend = dynamic_cast<FlexBackend*>(model.backend());
        QVERIFY(backend);
        RadioConnectionSessionTestAccess::installNoDialSocket(*backend->connection(), dialAttempts);
        bool replaced = false;
        connect(&model, &RadioModel::connectionError, this, [&](const QString&) {
            if (replaced) { return; }
            replaced = true;
            RadioInfo selected = memoryInfo(model);
            model.connectToRadio(selected);
        });
        RadioInfo invalid;
        invalid.family = QStringLiteral("flex");
        invalid.serial = QStringLiteral("invalid-source");
        invalid.address = QHostAddress(QStringLiteral("192.0.2.1"));
        invalid.port = 4992;
        invalid.bindSettings.mode = RadioBindMode::Explicit;
        invalid.bindSettings.bindAddress = QHostAddress(QStringLiteral("2001:db8::2"));
        model.connectToRadio(invalid);
        QTRY_VERIFY_WITH_TIMEOUT(model.backend()->connectionSession().has_value(), 1000);
        QVERIFY(replaced);
        QCOMPARE(dialAttempts.load(), 0);
        QVERIFY(model.isConnected());
        model.disconnectFromRadio();
    }

    void disconnectObserverCanSelectWan()
    {
        RadioModel model;
        RadioInfo selected = memoryInfo(model);
        model.connectToRadio(selected);
        QTRY_VERIFY(model.backend()->connectionSession().has_value());
        bool selectedWan = false;
        connect(&model, &RadioModel::connectionStateChanged, this, [&](bool connected) {
            if (!connected && !selectedWan) {
                selectedWan = true;
                FlexWanSessionTestAccess::connect(model);
            }
        });
        model.disconnectFromRadio();
        QVERIFY(selectedWan);
        QVERIFY(model.isWan());
        model.disconnectFromRadio();
    }

    void cancellationFromStartingSignal()
    {
        FlexBackend backend;
        RadioConnectionSessionTestAccess::installHandshake(backend);
        QSignalSpy connected(&backend, &IRadioBackend::connected);
        QSignalSpy ended(&backend, &IRadioBackend::disconnected);
        connect(&backend, &IRadioBackend::connectionSessionStarting, this,
                [&] { backend.disconnectRadio(); });
        backend.connectRadio(memoryRequest());
        drain(backend.connection());
        QCOMPARE(ended.size(), 1);
        QCOMPARE(connected.size(), 0);
        QVERIFY(!backend.connectionSession());
    }

    void desktopRetriesButHeadlessRequiresIntent()
    {
        RadioModel desktop;
        RadioModel daemon;
        auto target = control::makeModelRadioConnectionTarget(&daemon);
        QVERIFY(target);
        DiscoveredRadio selected;
        selected.family = SimBackend::familyName();
        selected.serial = SimBackend::demoSerial();
        selected.transport = QStringLiteral("sim");
        selected.address = QStringLiteral("127.0.0.1");
        selected.port = 4992;
        desktop.connectToRadio(demoInfo());
        target->connectRadio(selected);
        QTRY_VERIFY(desktop.isConnected());
        QTRY_COMPARE(target->state(), control::RadioConnectionTarget::State::Connected);
        desktop.forceDisconnect();
        daemon.forceDisconnect();
        QTRY_COMPARE(target->state(), control::RadioConnectionTarget::State::Idle);
        QCOMPARE(target->errorCode(), QStringLiteral("engine.failed"));
        QTRY_VERIFY_WITH_TIMEOUT(desktop.isConnected(), 7000);
        QVERIFY(!daemon.isConnected());
        QCOMPARE(target->state(), control::RadioConnectionTarget::State::Idle);
        target->connectRadio(selected);
        QTRY_COMPARE(target->state(), control::RadioConnectionTarget::State::Connected);
        QVERIFY(target->errorCode().isEmpty());
        target->disconnectRadio();
        QTRY_COMPARE(target->state(), control::RadioConnectionTarget::State::Idle);
        desktop.disconnectFromRadio();
    }

    void modelDemoUsesOneLifecycle()
    {
        RadioModel model;
        QSignalSpy changes(&model, &RadioModel::connectionStateChanged);
        const RadioInfo info = demoInfo();
        model.connectToRadio(info);
        QTRY_VERIFY(model.isConnected());
        QTRY_VERIFY(model.slice(0) != nullptr);
        QCOMPARE(changes.size(), 1);
        model.connectToRadio(info);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCOMPARE(changes.size(), 1);
        model.disconnectFromRadio();
        QVERIFY(!model.isConnected());
        QCOMPARE(changes.size(), 2);
        QVERIFY(!changes.last().first().toBool());
        model.connectToRadio(info);
        QTRY_VERIFY(model.isConnected());
        QCOMPARE(changes.size(), 3);
        model.disconnectFromRadio();
    }

    void replacementAtSameAddressRefreshesDeclaredCapacity()
    {
        RadioModel model;
        RadioInfo selected = memoryInfo(model);
        selected.maxSlices = 8;
        selected.maxPanadapters = 8;
        model.connectToRadio(selected);
        const int originalPanadapters = model.maxPanadapters();

        // Keep the synthetic transport while varying only the discovery data.
        // A replacement at the same address need not have the old capacity.
        selected.model = QStringLiteral("FLEX-6400");
        selected.maxSlices = 0;
        selected.maxPanadapters = 0;
        model.connectToRadio(selected);
        QCOMPARE(originalPanadapters, 8);
        QCOMPARE(model.maxPanadapters(), 2);
        model.disconnectFromRadio();
    }
};

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    TestSettingsProfile profile(QStringLiteral("flex-lan-session"));
    if (!profile.isValid()) { return 2; }
    FlexLanSessionTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "flex_lan_session_test.moc"
