// RadeV2Controller on a real RadioModel with a socket-free backend, the real
// codec on its real worker thread. The seam test covers the codec and the Flex
// transport; this covers what sits between them and the operator's PTT: when the
// unkey is held, and that it is always let go.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/DigitalVoiceModeRegistry.h"
#include "core/RADEV2Engine.h"
#include "core/RadeV2Controller.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/InterlockStatusDelta.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QThread>
#include <QtTest>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

namespace AetherSDR {
class TxTimeoutTestAccess {
public:
    static void expire(RadioModel& radio) { radio.expireTransmitTimeout(); }
    // What the backend's disconnected() reaches; a test backend is not wired to it.
    static void loseConnection(RadioModel& radio) { radio.onDisconnected(); }
    static void reportInterlock(RadioModel& radio, const char* state, const char* source)
    {
        InterlockStatusDelta d;
        d.txClientHandle = radio.clientHandle();
        d.state = QString::fromLatin1(state);
        d.source = QString::fromLatin1(source);
        d.txAllowed = QStringLiteral("1");
        radio.applyInterlockStatus(d);
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {

using Action = WaveformSessionRequest::Action;

// Hosts a waveform the way FlexBackend does, minus the radio: a tail is out when
// the codec says so, a cancel is answered at once.
class HostBackend final : public IRadioBackend {
public:
    bool connected{false};
    QList<Action> actions;
    bool refuseOpen{false};
    bool holdOpen{false};  // the radio has not answered the registration yet
    QString opened;  // the name it was asked to host
    void answerOpen() { report(opened, WaveformSessionEvent::Kind::Opened); }
    void yield() { report(opened, WaveformSessionEvent::Kind::Yielded); }
    void timeOutTail() { report(opened, WaveformSessionEvent::Kind::ReadyToUnkey); }
    void failTakeover()
    {
        emit waveformSessionEvent({opened, WaveformSessionEvent::Kind::Failed,
                                   WaveformTxState::Idle, QStringLiteral("refused")});
        report(opened, WaveformSessionEvent::Kind::Closed);
    }
    int transmitBlocks{0};
    void submitWaveformAudio(const QString&, WaveformAudioPath path,
                             const std::vector<float>&) override
    {
        if (path == WaveformAudioPath::Transmit) { ++transmitBlocks; }
    }

    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps;
        caps.family = QStringLiteral("flex");
        caps.canTransmit = true;
        caps.waveformHost = RadioCapabilities::WaveformHost{};
        return caps;
    }
    bool isConnected() const override { return connected; }
    void connectRadio(const RadioConnectRequest&) override { connected = true; }
    void disconnectRadio() override { connected = false; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    std::atomic<int> unkeys{0};
    void setKeying(bool on, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override { if (!on) { ++unkeys; } }
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}

    ReceiveDispatch requestWaveformSession(const WaveformSessionRequest& request,
                                           const RadioControlCompletion& completion,
                                           const RadioControlFence&) override
    {
        actions << request.action;
        if (request.action == Action::Open) { opened = request.name; }
        if (refuseOpen && request.action == Action::Open) {
            if (completion) {
                completion({RadioControlReply::Kind::Failed, -1, QStringLiteral("refused")});
            }
            return ReceiveDispatch::Dispatched;
        }
        if (holdOpen && request.action == Action::Open) { return ReceiveDispatch::Dispatched; }
        if (completion) { completion({RadioControlReply::Kind::Accepted, 0, {}}); }
        using Kind = WaveformSessionEvent::Kind;
        switch (request.action) {
        case Action::Open: report(request.name, Kind::Opened); break;
        case Action::TailComplete:
        case Action::CancelTx: report(request.name, Kind::ReadyToUnkey); break;
        default: break;
        }
        return ReceiveDispatch::Dispatched;
    }

private:
    void report(const QString& name, WaveformSessionEvent::Kind kind)
    {
        emit waveformSessionEvent({name, kind, WaveformTxState::Idle, {}});
    }
};

// Holds the codec's worker thread, as a stalled codec would.
class StalledCodec {
public:
    explicit StalledCodec(const RadeV2Controller& controller)
    {
        QThread* thread = controller.findChild<QThread*>(QStringLiteral("RADEV2Engine"));
        QVERIFY(thread);
        m_onThread = new QObject;
        m_onThread->moveToThread(thread);
        QMetaObject::invokeMethod(m_onThread, [gate = m_gate] { gate->acquire(); },
                                  Qt::QueuedConnection);
    }
    ~StalledCodec() { resume(); }
    void resume()
    {
        if (m_onThread) { m_gate->release(); m_onThread->deleteLater(); m_onThread = nullptr; }
    }

private:
    std::shared_ptr<QSemaphore> m_gate{std::make_shared<QSemaphore>()};
    QObject* m_onThread{nullptr};
};

struct Bench {
    RadioModel radio;
    HostBackend* backend{nullptr};
    AudioEngine audio;
    std::unique_ptr<RadeV2Controller> controller;

    // Slice 0 is in RAD2, slice 1 in USB; slice 0 has transmit. Unregistered: both
    // in USB, and the radio does not answer the registration.
    enum class Start { InRad2, Unregistered };
    explicit Bench(Start start = Start::InRad2)
    {
        auto owned = std::make_unique<HostBackend>();
        backend = owned.get();
        radio.setBackendForTest(std::move(owned), QStringLiteral("flex"));
        radio.automationApplySliceFixture(0, QStringLiteral("A"));
        radio.automationApplySliceFixture(1, QStringLiteral("B"));
        backend->connected = true;
        setTxSlice(0);
        controller = std::make_unique<RadeV2Controller>(radio);
        controller->setAudioEngine(&audio);
        if (start == Start::Unregistered) {
            for (int id : {0, 1}) { reportMode(id, "USB", 100, 2800); }
            backend->holdOpen = true;
            controller->ensureRegistered();
            return;
        }
        controller->ensureRegistered();
        SliceDelta mode;
        mode.mode = QStringLiteral("RAD2");
        radio.slice(0)->applyChanges(mode);
        controller->activate(0);
    }
    // What the radio reports, and what MainWindow does then.
    void reportMode(int id, const char* mode, int low, int high)
    {
        SliceDelta d;
        d.mode = QString::fromLatin1(mode);
        d.filterLow = low;
        d.filterHigh = high;
        SliceModel* slice = radio.slice(id);
        slice->applyChanges(d);
        if (slice->mode() == QLatin1String("RAD2")) { controller->activate(id); }
    }
    ~Bench()
    {
        controller->teardown();
        controller.reset();
    }

    // The radio reports the old slice's tx=0, then the new one's tx=1.
    void setTxSlice(int id)
    {
        SliceDelta off;
        off.txSlice = false;
        radio.slice(1 - id)->applyChanges(off);
        SliceDelta on;
        on.txSlice = true;
        radio.slice(id)->applyChanges(on);
    }
    void key() { radio.transmitModel().setMox(true); }
    void interlock(const char* state, const char* source = "")
    {
        TxTimeoutTestAccess::reportInterlock(radio, state, source);
    }
    void unkey() { radio.transmitModel().requestPttOff(TransmitModel::PttSource::Mox); }
    bool keyed() { return radio.transmitModel().isTransmitting(); }
    void sendRx()
    {
        emit backend->waveformRxBlock(
            {backend->opened,
             std::vector<std::complex<float>>(128, {0.0f, 0.0f})});
    }
    // The five-second window, ended by hand.
    QTimer* receiveWindow() const
    {
        return controller->findChild<QTimer*>(QStringLiteral("rad2ReceiveWindow"));
    }
    static void endWindow(QTimer* window) { QMetaObject::invokeMethod(window, "timeout"); }
    int count(Action action) const { return int(backend->actions.count(action)); }
};

} // namespace

class RadeV2ControllerTest : public QObject {
    Q_OBJECT

private slots:
    void theUnkeyWaitsForTheTail()
    {
        Bench b;
        QCOMPARE(b.controller->sliceId(), 0);
        QVERIFY(b.audio.isRadeMode());
        b.key();
        QCOMPARE(b.count(Action::BeginTx), 1);

        b.unkey();
        QVERIFY2(b.keyed(), "PTT dropped before the end-of-over could go out");
        QTRY_COMPARE(b.count(Action::EndTx), 1);
        // The tail leaves on the host's clock.
        const QString name = b.backend->opened;
        QElapsedTimer timer;  // a time, not a count: a busy machine needs more passes
        timer.start();
        while (timer.elapsed() < 5000 && b.keyed()) {
            emit b.backend->waveformTxClock(name, 128, true);
            QCoreApplication::processEvents();
            QTest::qWait(0);
        }
        QVERIFY(!b.keyed());
        QCOMPARE(b.count(Action::TailComplete), 1);
        QCOMPARE(b.count(Action::CancelTx), 0);
    }

    // The radio stays keyed for as long as it is answered. A tail that is timed out is
    // still queued in the codec, which must not go on sending it.
    void aTimedOutTailIsNotSentAfterTheUnkey()
    {
        Bench b;
        const auto tick = [&b] { emit b.backend->waveformTxClock(b.backend->opened, 128, false); };
        b.key();
        QTRY_VERIFY((tick(), b.backend->transmitBlocks > 0));
        b.unkey();
        QTRY_COMPARE(b.count(Action::EndTx), 1);
        QVERIFY(b.keyed());
        b.backend->timeOutTail();
        QVERIFY(!b.keyed());
        QTest::qWait(50);  // whatever was on its way from the codec
        const int sent = b.backend->transmitBlocks;
        for (int i = 0; i < 20; ++i) { tick(); }
        QTest::qWait(100);
        QCOMPARE(b.backend->transmitBlocks, sent);

        b.key();
        QTRY_VERIFY((tick(), b.backend->transmitBlocks > sent));
        QVERIFY(b.keyed());
    }

    // The host times the tail out only once the codec says it is queued, so a
    // codec that never says so needs its own deadline.
    void aStalledCodecStillUnkeys()
    {
        Bench b;
        const auto tick = [&b] { emit b.backend->waveformTxClock(b.backend->opened, 128, false); };
        b.key();
        QTRY_VERIFY((tick(), b.backend->transmitBlocks > 0));
        StalledCodec stall(*b.controller);
        b.unkey();
        QVERIFY(b.keyed());
        for (int i = 0; i < 20; ++i) { tick(); }  // the radio keeps asking
        QTRY_VERIFY_WITH_TIMEOUT(!b.keyed(), 1500);
        QCOMPARE(b.count(Action::EndTx), 0);
        QCOMPARE(b.count(Action::CancelTx), 1);

        // The operator keys again; then the codec wakes and reports the old tail.
        b.key();
        const int sent = b.backend->transmitBlocks;
        stall.resume();
        QTest::qWait(200);
        QVERIFY2(b.keyed(), "the previous over's tail ended the new one");
        QCOMPARE(b.count(Action::EndTx), 0);
        QVERIFY2(b.backend->transmitBlocks == sent, "the previous over's audio went out in the new one");
        QTRY_VERIFY((tick(), b.backend->transmitBlocks > sent));
    }

    void anotherTxSliceIsLeftAlone()
    {
        Bench b;
        b.setTxSlice(1);
        QVERIFY2(!b.audio.isRadeMode(), "RAD2 kept the mic from the slice that transmits");
        QCOMPARE(b.controller->sliceId(), 0);  // still receiving

        b.key();
        QCOMPARE(b.count(Action::BeginTx), 0);
        b.unkey();
        QVERIFY2(!b.keyed(), "RAD2 held the unkey of a slice it is not on");

        b.setTxSlice(0);
        QVERIFY(b.audio.isRadeMode());
        b.key();
        QCOMPARE(b.count(Action::BeginTx), 1);
    }

    // No mode takes transmit, however the slice got there.
    void enteringRad2DoesNotTakeTransmit()
    {
        Bench b;
        b.controller->deactivate();
        b.setTxSlice(1);
        QSignalSpy moved(b.radio.slice(0), &SliceModel::txSliceCommandIssued);

        b.controller->activate(0);
        QCOMPARE(b.controller->sliceId(), 0);  // receiving
        QCOMPARE(moved.count(), 0);
        QVERIFY(!b.radio.slice(0)->isTxSlice());
        QVERIFY(b.radio.slice(1)->isTxSlice());
        QVERIFY(!b.audio.isRadeMode());
    }

    // The radio gives a slice created in RAD2 0-3000 Hz, not the registered filter.
    void aSliceCreatedInRad2GetsTheRegisteredFilter_data()
    {
        QTest::addColumn<int>("low");
        QTest::addColumn<int>("high");
        QTest::addColumn<int>("wantLow");
        QTest::addColumn<int>("wantHigh");
        QTest::newRow("the radio's default") << 0 << 3000 << 800 << 2200;
        QTest::newRow("the operator's low cut") << 500 << 3000 << 500 << 3000;
        QTest::newRow("the operator's high cut") << 0 << 2500 << 0 << 2500;
    }
    void aSliceCreatedInRad2GetsTheRegisteredFilter()
    {
        QFETCH(int, low);
        QFETCH(int, high);
        QFETCH(int, wantLow);
        QFETCH(int, wantHigh);
        Bench b;
        b.controller->deactivate();
        SliceDelta filter;
        filter.filterLow = low;
        filter.filterHigh = high;
        b.radio.slice(0)->applyChanges(filter);
        QSignalSpy sent(b.radio.slice(0), &SliceModel::filterCommandIssued);

        b.controller->activate(0);
        QCOMPARE(b.controller->sliceId(), 0);
        QCOMPARE(b.radio.slice(0)->filterLow(), wantLow);
        QCOMPARE(b.radio.slice(0)->filterHigh(), wantHigh);
        QCOMPARE(sent.count(), low == wantLow && high == wantHigh ? 0 : 1);
    }

    // A path can register RAD2 and carry none of its data. Nothing reports that.
    void aSliceThatGetsNoDataSaysSo()
    {
        Bench b;
        QTimer* window = b.receiveWindow();
        QSignalSpy receiving(b.controller.get(), &RadeV2Controller::receivingData);

        // Data in the window, however weak the signal: silence is the band's.
        b.sendRx();
        b.endWindow(window);
        QCOMPARE(receiving.count(), 0);

        b.endWindow(window);
        QCOMPARE(receiving.count(), 1);
        QCOMPARE(receiving.takeFirst().at(0).toBool(), false);
        b.endWindow(window);  // still nothing: said again
        QCOMPARE(receiving.count(), 1);
        QCOMPARE(receiving.takeFirst().at(0).toBool(), false);

        b.sendRx();  // at once, not at the end of the window
        QCOMPARE(receiving.count(), 1);
        QCOMPARE(receiving.takeFirst().at(0).toBool(), true);
        b.sendRx();
        b.endWindow(window);
        QCOMPARE(receiving.count(), 0);

        // Another waveform's data is not ours.
        emit b.backend->waveformRxBlock({QStringLiteral("other"), {{0.0f, 0.0f}}});
        b.endWindow(window);
        QCOMPARE(receiving.count(), 1);
    }

    // The radio sends no receive data while it transmits.
    void aWindowWithTransmitInItIsNotJudged()
    {
        Bench b;
        QTimer* window = b.receiveWindow();
        QSignalSpy receiving(b.controller.get(), &RadeV2Controller::receivingData);

        b.interlock("TRANSMITTING", "SW");
        b.endWindow(window);  // the over began in it
        b.endWindow(window);  // and filled it
        b.interlock("READY");
        b.endWindow(window);  // and ended in it
        QCOMPARE(receiving.count(), 0);

        b.interlock("TRANSMITTING", "SW");
        b.interlock("READY");
        b.endWindow(window);  // began and ended in it
        QCOMPARE(receiving.count(), 0);

        b.endWindow(window);  // the first window that was all receive
        QCOMPARE(receiving.count(), 1);
    }

    void onlyARad2SliceIsWatched()
    {
        Bench b;
        QTimer* window = b.receiveWindow();
        QVERIFY(window->isActive());
        QVERIFY2(window->interval() > 1000 && window->interval() <= 5000,
                 "longer than the dropped start of a stream, and a few seconds at most");
        b.endWindow(window);  // no data: reported
        b.controller->deactivate();
        QVERIFY(!window->isActive());

        // A new start is not judged by the last one's report.
        b.controller->activate(0);
        QVERIFY(window->isActive());
        QSignalSpy receiving(b.controller.get(), &RadeV2Controller::receivingData);
        b.sendRx();
        QCOMPARE(receiving.count(), 0);
    }

    // The radio can report a slice in RAD2 before our registration is complete. Its
    // mode stands, and the codec starts when the answer comes.
    void rad2FromTheRadioStandsInEitherOrder_data()
    {
        QTest::addColumn<bool>("registeredFirst");
        QTest::newRow("registered first") << true;
        QTest::newRow("reported first") << false;
    }
    void rad2FromTheRadioStandsInEitherOrder()
    {
        QFETCH(bool, registeredFirst);
        Bench b(Bench::Start::Unregistered);
        SliceModel* slice = b.radio.slice(0);
        QSignalSpy commanded(slice, &SliceModel::modeChangeRequested);

        if (registeredFirst) { b.backend->answerOpen(); }
        b.reportMode(0, "RAD2", 900, 2100);
        QCOMPARE(slice->mode(), QStringLiteral("RAD2"));
        QVERIFY2(commanded.isEmpty(), "the radio was told to leave the mode it reported");
        if (!registeredFirst) {
            QCOMPARE(b.controller->sliceId(), -1);
            b.backend->answerOpen();
        }

        QCOMPARE(b.controller->sliceId(), 0);
        QCOMPARE(slice->mode(), QStringLiteral("RAD2"));
        QCOMPARE(slice->filterLow(), 900);  // the slice's own filter
        QCOMPARE(slice->filterHigh(), 2100);
        QVERIFY(commanded.isEmpty());
        const auto claim = DigitalVoiceModeRegistry::instance().activeClaim();
        QVERIFY(claim.has_value());
        QCOMPARE(claim->sliceId, 0);
        QCOMPARE(claim->previousMode, QStringLiteral("USB"));  // for RAD2 off
    }

    // AetherSDR's own memory bank recalls by commanding the mode. Before RAD2 runs
    // that is refused, and the slice must not show RAD2 when the radio never
    // changed. A Flex recalls from its own store; unregistered, it answers DIGU.
    void aStoredRad2MemoryNeedsTheModeRunning_data()
    {
        QTest::addColumn<bool>("registered");
        QTest::newRow("registered") << true;
        QTest::newRow("not registered") << false;
    }
    void aStoredRad2MemoryNeedsTheModeRunning()
    {
        QFETCH(bool, registered);
        Bench b(Bench::Start::Unregistered);
        SliceModel* slice = b.radio.slice(0);
        if (registered) { b.backend->answerOpen(); }
        // A recall lands on the active slice, as `memory apply` does on a Flex.
        for (SliceModel* s : b.radio.slices()) {
            SliceDelta active;
            active.active = s == slice;
            s->applyChanges(active);
        }
        QVERIFY(b.radio.usesLocalMemoryBank());
        b.radio.publishLocalMemories();  // loads the bank
        MemoryEntry entry;
        entry.name = QStringLiteral("net");
        entry.freq = 14.236;
        entry.mode = QStringLiteral("RAD2");
        entry.rxFilterLow = 800;
        entry.rxFilterHigh = 2200;
        int index = -1;
        b.radio.createMemory(entry, &b.radio,
                             [&index](const RadioControlReply& reply, int created) {
            if (reply.kind != RadioControlReply::Kind::Accepted) { qWarning() << reply.message; }
            index = created;
        });
        QTRY_VERIFY(index >= 0);

        QSignalSpy commanded(slice, &SliceModel::modeChangeRequested);
        QCOMPARE(b.radio.recallMemory(index, 0), ReceiveDispatch::LocalOnly);
        QCOMPARE(slice->frequency(), 14.236);
        QCOMPARE(slice->mode(), registered ? QStringLiteral("RAD2") : QStringLiteral("USB"));
        QCOMPARE(commanded.count(), registered ? 1 : 0);
        QCOMPARE(DigitalVoiceModeRegistry::instance().activeSliceId(), registered ? 0 : -1);

        if (!registered) {  // and it is not left waiting to become RAD2 later
            b.backend->answerOpen();
            QCOMPARE(slice->mode(), QStringLiteral("USB"));
            QCOMPARE(b.controller->sliceId(), -1);
        }
    }

    // Another client provides RAD2 here, so ours never registers. The mode is the
    // radio's to report (Principle II).
    void rad2FromAnotherClientIsLeftAlone()
    {
        Bench b(Bench::Start::Unregistered);
        SliceModel* slice = b.radio.slice(0);
        QSignalSpy commanded(slice, &SliceModel::modeChangeRequested);
        b.reportMode(0, "RAD2", 800, 2200);
        b.reportMode(0, "RAD2", 800, 2200);
        QCOMPARE(slice->mode(), QStringLiteral("RAD2"));
        QCOMPARE(b.controller->sliceId(), -1);
        b.reportMode(0, "LSB", -2800, -100);
        QCOMPARE(slice->mode(), QStringLiteral("LSB"));
        QVERIFY(commanded.isEmpty());

        b.backend->answerOpen();  // nothing left to start
        QCOMPARE(b.controller->sliceId(), -1);
    }

    // One digital-voice slice in total, whenever the second one turns up.
    void onlyOneOfTwoEarlyRad2SlicesKeepsIt()
    {
        Bench b(Bench::Start::Unregistered);
        QSignalSpy commanded(b.radio.slice(1), &SliceModel::modeChangeRequested);
        b.reportMode(0, "RAD2", 800, 2200);
        b.reportMode(1, "RAD2", 800, 2200);
        b.backend->answerOpen();
        QCOMPARE(b.controller->sliceId(), 0);
        QCOMPARE(b.radio.slice(0)->mode(), QStringLiteral("RAD2"));
        QCOMPARE(b.radio.slice(1)->mode(), QStringLiteral("USB"));
        QCOMPARE(commanded.count(), 1);
        QCOMPARE(commanded.at(0).at(0).toString(), QStringLiteral("USB"));
    }

    void theMicrophoneFollowsTheTxSlice()
    {
        Bench b;
        QSignalSpy taken(b.controller.get(), &RadeV2Controller::microphoneTaken);
        b.setTxSlice(1);
        b.setTxSlice(0);
        b.controller->deactivate();
        QCOMPARE(taken.count(), 3);
        QCOMPARE(taken.at(0).at(0).toBool(), false);
        QCOMPARE(taken.at(1).at(0).toBool(), true);
        QCOMPARE(taken.at(2).at(0).toBool(), false);

        // Receiving only: there is nothing to give back.
        b.setTxSlice(1);
        b.controller->activate(0);
        b.controller->deactivate();
        QCOMPARE(taken.count(), 3);
    }

    // The radio applies `waveform set` and `remove` to the first waveform with the name.
    void everyRegistrationHasItsOwnName()
    {
        Bench b;
        const QString first = b.backend->opened;
        b.controller->teardown();
        b.controller->ensureRegistered();
        QVERIFY(first.startsWith(QStringLiteral("AetherRADEv2-")));
        QVERIFY(first.size() <= 19);
        QVERIFY(b.backend->opened != first);
    }

    void rad2InAnotherProgramIsLeft()
    {
        Bench b;
        QSignalSpy elsewhere(b.controller.get(), &RadeV2Controller::providedElsewhere);
        b.key();
        QVERIFY(b.keyed());
        b.backend->yield();
        QVERIFY(!b.keyed());
        QCOMPARE(elsewhere.count(), 1);
        QCOMPARE(elsewhere.at(0).at(0).toBool(), true);
        QVERIFY(!b.controller->isRegistered());
        QCOMPARE(b.controller->sliceId(), -1);
        QVERIFY(b.radio.slice(0)->mode() != QLatin1String("RAD2"));
        b.radio.slice(1)->setMode(QStringLiteral("RAD2"));
        QVERIFY(b.radio.slice(1)->mode() != QLatin1String("RAD2"));
        QCOMPARE(elsewhere.count(), 2);  // the operator asked, so it says so again
        QCOMPARE(elsewhere.at(1).at(0).toBool(), true);

        // The radio puts a slice there all the same.
        b.reportMode(1, "RAD2", 0, 3000);
        QTRY_COMPARE(b.radio.slice(1)->mode(), QStringLiteral("DIGU"));

        b.backend->answerOpen();
        QCOMPARE(elsewhere.count(), 3);
        QCOMPARE(elsewhere.at(2).at(0).toBool(), false);
        QVERIFY(b.controller->isRegistered());
        b.reportMode(0, "RAD2", 800, 2200);
        QCOMPARE(b.controller->sliceId(), 0);
    }

    // The carrier is up and the radio asks somebody else, or nobody, for the audio.
    void anOverTheRadioDoesNotClockIsStopped()
    {
        Bench b;
        QSignalSpy stopped(b.controller.get(), &RadeV2Controller::overNotClocked);
        b.key();
        b.interlock("TRANSMITTING");
        QTRY_VERIFY_WITH_TIMEOUT(!b.keyed(), 3000);
        QCOMPARE(stopped.count(), 1);
        QCOMPARE(b.count(Action::EndTx), 0);
    }
    // Keyed again during the tail, when the check has already stopped itself. The
    // radio never left TRANSMITTING, so it does not report it again.
    void keyingAgainDuringTheTailIsWatchedToo()
    {
        Bench b;
        QSignalSpy stopped(b.controller.get(), &RadeV2Controller::overNotClocked);
        b.key();
        b.interlock("TRANSMITTING");
        StalledCodec stall(*b.controller);  // so the tail is still held at the next check
        b.unkey();
        QTest::qWait(400);
        QVERIFY(b.keyed());
        QCOMPARE(stopped.count(), 0);
        b.key();
        stall.resume();
        QTRY_COMPARE_WITH_TIMEOUT(stopped.count(), 1, 3000);
        QVERIFY(!b.keyed());
    }

    void anOverTheRadioClocksIsNotStopped()
    {
        Bench b;
        QSignalSpy stopped(b.controller.get(), &RadeV2Controller::overNotClocked);
        bool synthesized = false;
        QTimer clock;
        connect(&clock, &QTimer::timeout, &b.radio, [&] {
            emit b.backend->waveformTxClock(b.backend->opened, 128, synthesized);
        });
        clock.start(50);
        b.key();
        b.interlock("TRANSMITTING");
        QTest::qWait(1600);
        QVERIFY(b.keyed());
        QCOMPARE(stopped.count(), 0);
        synthesized = true;  // our own clock does not count
        QTRY_COMPARE_WITH_TIMEOUT(stopped.count(), 1, 3000);
        QVERIFY(!b.keyed());
    }

    // The request was answered when the wait began, so only the event can say so.
    void aRefusedTakeoverIsReported()
    {
        Bench b;
        QSignalSpy unavailable(b.controller.get(), &RadeV2Controller::unavailable);
        b.backend->yield();
        b.backend->failTakeover();
        QCOMPARE(unavailable.count(), 1);
        QCOMPARE(unavailable.at(0).at(0).toString(), QStringLiteral("refused"));
        QVERIFY(!b.controller->isRegistered());
    }

    void aRefusedRegistrationIsReported()
    {
        Bench b;
        b.controller->teardown();
        QSignalSpy unavailable(b.controller.get(), &RadeV2Controller::unavailable);
        b.backend->refuseOpen = true;
        b.controller->ensureRegistered();
        QCOMPARE(unavailable.count(), 1);
        QCOMPARE(unavailable.at(0).at(0).toString(), QStringLiteral("refused"));
        QVERIFY(!b.controller->isRegistered());
    }

    // The end-of-over hold applies only to the operator's own release. Every
    // forced unkey drops transmit before the call that forced it returns, sends no
    // tail, and leaves nothing behind that could end the next over.
    void aForcedUnkeyIsNeverDelayed_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<bool>("held");  // the operator had already released
        for (const char* path : {"interlock", "inhibit", "disconnect", "time-out", "stop",
                                 "emergency stop", "producer abort"}) {
            QTest::addRow("%s, mid-over", path) << QString::fromLatin1(path) << false;
            QTest::addRow("%s, unkey held", path) << QString::fromLatin1(path) << true;
        }
    }
    void aForcedUnkeyIsNeverDelayed()
    {
        QFETCH(QString, path);
        QFETCH(bool, held);
        Bench b;
        SliceDelta pan;
        pan.panId = QStringLiteral("0x40000000");
        b.radio.slice(0)->applyChanges(pan);
        const TxCoordinator::Producer producer = b.radio.registerTxProducer();
        const TxCoordinator::Request request = producer.request();
        QVERIFY(b.radio.requestProducerPttOn(request, TransmitModel::PttSource::Mox));
        QVERIFY(b.keyed());
        QCOMPARE(b.count(Action::BeginTx), 1);
        // Holds the codec, so only the forced unkey can end the over here.
        StalledCodec stall(*b.controller);
        const auto release = [&] {
            b.radio.requestProducerPttOff(request, TransmitModel::PttSource::Mox);
        };
        if (held) {
            release();
            QVERIFY2(b.keyed(), "the operator's release was not held for the tail");
        }

        if (path == QLatin1String("interlock")) {
            b.radio.transmitModel().setTransmitting(false);
        } else if (path == QLatin1String("inhibit")) {
            // An inhibit stops new transmissions and moves the TX slice. It does
            // not unkey by itself, so mid-over the release must not be held.
            b.radio.setPanTransmitInhibited(*pan.panId, true, QStringLiteral("receive only"));
            if (!held) { release(); }
        } else if (path == QLatin1String("disconnect")) {
            b.backend->connected = false;
            TxTimeoutTestAccess::loseConnection(b.radio);
        } else if (path == QLatin1String("time-out")) {
            TxTimeoutTestAccess::expire(b.radio);
        } else if (path == QLatin1String("stop")) {
            b.radio.cancelLocalTransmit();
        } else if (path == QLatin1String("emergency stop")) {
            b.radio.emergencyTransmitStop();
        } else {
            b.radio.abortProducerPtt(request, TransmitModel::PttSource::Mox);
        }
        QVERIFY2(!b.keyed(), "a forced unkey waited for the end-of-over");
        // A lost connection has no waveform session left to cancel.
        const int cancels = path == QLatin1String("disconnect") ? 0 : 1;
        QCOMPARE(b.count(Action::CancelTx), cancels);

        // Past the deadline, with the codec free to report whatever it still had.
        QSignalSpy commands(&b.radio.transmitModel(), &TransmitModel::moxCommandIssued);
        stall.resume();
        QTest::qWait(900);
        QCOMPARE(commands.count(), 0);
        QCOMPARE(b.count(Action::EndTx), 0);
        QCOMPARE(b.count(Action::TailComplete), 0);
        QCOMPARE(b.count(Action::CancelTx), cancels);
    }

    // The same, with the operator keying again straight away.
    void aForcedUnkeyDoesNotReachTheNextOver_data()
    {
        QTest::addColumn<bool>("held");
        QTest::newRow("mid-over") << false;
        QTest::newRow("unkey held") << true;
    }
    void aForcedUnkeyDoesNotReachTheNextOver()
    {
        QFETCH(bool, held);
        Bench b;
        b.key();
        StalledCodec stall(*b.controller);
        if (held) { b.unkey(); }
        b.radio.transmitModel().setTransmitting(false);  // interlock
        QVERIFY(!b.keyed());
        b.key();
        QCOMPARE(b.count(Action::BeginTx), 2);
        stall.resume();
        QTest::qWait(900);
        QVERIFY2(b.keyed(), "the stopped over's release ended the new one");
        QCOMPARE(b.count(Action::EndTx), 0);
        QCOMPARE(b.count(Action::CancelTx), 1);
    }

    // The order a FLEX-8400 reports it in. RAD2 used to send an over into the tune
    // carrier, which then kept the radio in UNKEY_REQUESTED for 8 s.
    void tuningSendsNoOver_data()
    {
        QTest::addColumn<bool>("tune");
        QTest::addColumn<bool>("atu");
        QTest::newRow("ATU") << true << true;  // the radio reports both
        QTest::newRow("ATU status only") << false << true;
        QTest::newRow("TUNE") << true << false;
    }
    void tuningSendsNoOver()
    {
        QFETCH(bool, tune);
        QFETCH(bool, atu);
        // Without tune=1 the model needs another reason to keep transmit on.
        const char* source = tune ? "SW" : "MIC";
        Bench b;
        const auto report = [&](bool on) {
            TransmitDelta d;
            if (tune) { d.tune = on; }
            if (atu) {
                d.atuStatusRaw = on ? QStringLiteral("TUNE_IN_PROGRESS")
                                    : QStringLiteral("TUNE_SUCCESSFUL");
            }
            b.radio.transmitModel().applyChanges(d);
        };
        report(true);
        b.interlock("PTT_REQUESTED", source);
        b.interlock("TRANSMITTING", source);
        QVERIFY(b.keyed());
        QCOMPARE(b.count(Action::BeginTx), 0);

        b.interlock("UNKEY_REQUESTED");
        b.interlock("READY");
        report(false);
        QVERIFY(!b.keyed());
        QCOMPARE(b.count(Action::CancelTx), 0);

        b.key();
        QCOMPARE(b.count(Action::BeginTx), 1);
    }

    // The radio's tune status can outlast the carrier. PTT must not be lost to it.
    void pttDuringALateTuneStatusStartsAnOver()
    {
        Bench b;
        TransmitDelta d;
        d.tune = true;
        b.radio.transmitModel().applyChanges(d);
        b.key();
        QCOMPARE(b.count(Action::BeginTx), 1);
    }

    // A FLEX-8400 can report TRANSMITTING before PTT_REQUESTED as an over starts.
    // Only READY ends transmit; the over goes on through both.
    void theRadiosKeyingReportsDoNotEndTheOver()
    {
        Bench b;
        b.key();
        b.interlock("TRANSMITTING", "SW");
        b.interlock("PTT_REQUESTED", "SW");
        b.interlock("TRANSMITTING", "SW");
        QVERIFY(b.keyed());
        QCOMPARE(b.count(Action::BeginTx), 1);
        QCOMPARE(b.count(Action::CancelTx), 0);
        b.unkey();
        QVERIFY2(b.keyed(), "the operator's release was not held for the tail");
        QTRY_COMPARE(b.count(Action::EndTx), 1);
    }

    // The radio keeps RF up in UNKEY_REQUESTED while its packets are answered, so
    // the over must end there and not at READY.
    void anUnkeyFromTheRadioEndsTheOver_data()
    {
        QTest::addColumn<QByteArray>("source");
        QTest::addColumn<bool>("local");
        QTest::newRow("another client's xmit 0") << QByteArray("SW") << true;
        QTest::newRow("PTT released at the radio") << QByteArray("MIC") << false;
    }
    void anUnkeyFromTheRadioEndsTheOver()
    {
        QFETCH(QByteArray, source);
        QFETCH(bool, local);
        Bench b;
        if (local) { b.key(); }
        b.interlock("PTT_REQUESTED", source.constData());
        b.interlock("TRANSMITTING", source.constData());
        QCOMPARE(b.count(Action::BeginTx), 1);
        b.interlock("UNKEY_REQUESTED", source.constData());
        QCOMPARE(b.count(Action::CancelTx), 1);
        b.interlock("UNKEY_REQUESTED", source.constData());
        b.interlock("READY");
        QCOMPARE(b.count(Action::CancelTx), 1);
        QCOMPARE(b.count(Action::EndTx), 0);
    }

    void anUnkeyFromTheRadioDuringTheTailReleasesTheHeldUnkey()
    {
        Bench b;
        b.key();
        b.interlock("TRANSMITTING", "SW");
        b.unkey();
        QVERIFY(b.keyed());
        b.key();  // keyed again in the tail: no new TRANSMITTING follows
        b.unkey();
        QVERIFY(b.keyed());
        b.interlock("UNKEY_REQUESTED", "SW");
        QCOMPARE(b.count(Action::CancelTx), 1);
        QVERIFY(!b.keyed());
    }

    // The report for the last over's unkey can arrive after the next one began.
    void aLateUnkeyReportDoesNotEndTheNextOver()
    {
        Bench b;
        b.key();
        b.interlock("TRANSMITTING", "SW");
        b.unkey();
        QTRY_VERIFY(!b.keyed());
        const int cancels = b.count(Action::CancelTx);
        b.key();
        QCOMPARE(b.count(Action::BeginTx), 2);
        b.interlock("UNKEY_REQUESTED", "SW");
        QCOMPARE(b.count(Action::CancelTx), cancels);
        QVERIFY(b.keyed());
    }

    void aCancelledOverLeavesNothingToWaitFor()
    {
        Bench b;
        b.key();
        b.interlock("TRANSMITTING", "SW");
        b.interlock("UNKEY_REQUESTED", "SW");
        QVERIFY(b.keyed());
        b.unkey();
        QVERIFY2(!b.keyed(), "the release waited for a tail that is not coming");
    }

    void transmitMovingAwayReleasesAHeldUnkey()
    {
        Bench b;
        b.key();
        b.unkey();
        QVERIFY(b.keyed());
        b.setTxSlice(1);
        QVERIFY(!b.keyed());
        QCOMPARE(b.count(Action::CancelTx), 1);
    }

    void transmitMovingAwayMidOverDoesNotUnkey()
    {
        Bench b;
        b.key();
        b.setTxSlice(1);
        QCOMPARE(b.count(Action::CancelTx), 1);
        QVERIFY(b.keyed());
        b.unkey();
        QVERIFY(!b.keyed());
    }

    void leavingRad2ReleasesAHeldUnkey()
    {
        Bench b;
        b.key();
        b.unkey();
        QVERIFY(b.keyed());
        b.controller->deactivate();
        QVERIFY(!b.keyed());
        QVERIFY(!b.audio.isRadeMode());
    }

    // The wait for the codec holds the main thread, and every unkey timer with it.
    void leavingRad2WithAStalledCodecUnkeys()
    {
        Bench b;
        b.key();
        StalledCodec stall(*b.controller);
        bool unkeyedWhileStalled = false;
        std::thread later([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            unkeyedWhileStalled = b.backend->unkeys > 0;
            stall.resume();
        });
        b.controller->deactivate();
        later.join();
        QVERIFY(unkeyedWhileStalled);
        QVERIFY(!b.keyed());
    }

    // Changing mode mid-over does not unkey when the codec is healthy, but the host
    // must stop answering, or it would feed the next over or TUNE.
    void leavingRad2MidOverKeepsTheTransmitter()
    {
        Bench b;
        b.key();
        b.controller->deactivate();
        QVERIFY(b.keyed());
        QCOMPARE(b.count(Action::CancelTx), 1);
    }

    // D-STAR's helper starting first used to leave RAD2 offered by the radio and
    // refused by every slice.
    void registersWhileDStarRuns()
    {
        DigitalVoiceModeRegistry& registry = DigitalVoiceModeRegistry::instance();
        registry.activateMode(DigitalVoiceModeId::DStar);
        {
            Bench b;
            QCOMPARE(b.radio.slice(0)->mode(), QStringLiteral("RAD2"));
            QCOMPARE(registry.activeSliceId(DigitalVoiceModeId::RadeV2), 0);
        }
        QVERIFY(registry.isModeActive(DigitalVoiceModeId::DStar));
        QVERIFY(!registry.isModeActive(DigitalVoiceModeId::RadeV2));
        registry.deactivateMode(DigitalVoiceModeId::DStar);
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("rade-v2-controller"));
    if (!profile.isValid()) { return 1; }
    QApplication app(argc, argv);
    AppSettings::instance().load();  // the memory bank is stored in it
    RadeV2ControllerTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "rade_v2_controller_test.moc"
