// In-memory command writer and helper state. No process, device or transport is opened.
#include "TestSettingsProfile.h"
#include "core/DigitalVoiceWaveformProcess.h"
#include "core/DigitalVoiceWaveformSettings.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexCommandSession.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QEvent>
#include <QSignalSpy>
#include <QTemporaryFile>
#include <QTest>
#include <memory>
#include <utility>

namespace AetherSDR {
namespace {
using Session = FlexCommandSession;
using Result = Session::WriteResult;

class Backend final : public FlexBackend {
public:
    bool online{true};
    bool supported{true};
    bool waveforms{true};
    quint32 handle{0x123};
    bool isConnected() const override { return online; }
    RadioCapabilities capabilities() const override
    {
        auto caps = FlexBackend::capabilities();
        caps.hasWaveforms = waveforms;
        if (!supported) { caps.digitalVoiceControl.reset(); }
        return caps;
    }
    std::optional<ConnectionSession> connectionSession() const override
    {
        ConnectionSession session;
        session.clientHandle = handle;
        session.epoch = 1;
        return session;
    }
};
} // namespace

class DigitalVoiceWaveformProcessTestAccess {
public:
    static void ready(DStarModel& owner, const SessionCommandGuard& session)
    {
        auto& process = DigitalVoiceWaveformProcess::instance();
        process.m_owner = &owner;
        process.m_ownerSession = session;
        ++process.m_runId;
        DigitalVoiceModeRegistry::instance().activateMode(DigitalVoiceModeId::DStar);
        process.m_registrationVerified = true;
        process.setState(DigitalVoiceWaveformProcess::State::Running);
    }
    static void lateReady()
    {
        DigitalVoiceWaveformProcess::instance().processLines(
            {"AETHER_DV_READY mode=DSTR waveform=AetherDStar"});
    }
};

class DigitalVoiceControlTest final : public QObject {
    Q_OBJECT
    struct Fixture {
        Session commands;
        QList<Session::Write> writes;
        bool accept{true};
        RadioModel radio;
        Backend* backend{nullptr};
        Fixture()
        {
            commands.begin(1);
            commands.setWriter([this](const Session::Write& write) {
                if (!accept) { return false; }
                writes.append(write);
                return true;
            });
            auto owned = std::make_unique<Backend>();
            backend = owned.get();
            backend->setCommandSessionForTest(&commands);
            radio.setBackendForTest(std::move(owned), QStringLiteral("test"));
            radio.m_sessionCommands = SessionCommandGuard::create();
            radio.m_sessionBackend = backend;
            radio.m_commandEpoch = 1;
            radio.m_lastInfo.address = QHostAddress::LocalHost;
        }
        ~Fixture()
        {
            radio.stopDigitalVoice();
            commands.retire(QStringLiteral("test complete"));
        }
        SliceModel* add(int id, const QString& mode, bool tx)
        {
            auto* model = new SliceModel(id, &radio);
            radio.m_ownedSliceIds.insert(id);
            radio.m_slices.append(model);
            SliceDelta delta;
            delta.mode = mode;
            delta.txSlice = tx;
            model->applyChanges(delta);
            return model;
        }
        void ready()
        {
            DigitalVoiceWaveformProcessTestAccess::ready(radio.dstarModel(), radio.m_sessionCommands);
        }
        void finish(const Session::Write& write, int code = 0)
        {
            const Result result = write.run([] { return Result::Written; });
            commands.writeFinished(write.epoch, write.sequence, result);
            if (result == Result::Written) { commands.answer(write.epoch, write.sequence, code, {}); }
        }
    };
private slots:
    void init()
    {
        DigitalVoiceWaveformSettings::setRouting("N0CALL", "", "CQCQCQ", "DIRECT", "DIRECT", "TEST");
    }

    void wireFormat()
    {
        Fixture f;
        const auto send = [&](DigitalVoiceRequest request) {
            return f.backend->requestDigitalVoice(request,
                RadioControlFence([] { return true; }).withWriteGuard(f.radio.m_sessionCommands.request()), {});
        };
        DStarHeader header{"N0CALL", "", "CQCQCQ", "K1ABC  B", "K1ABC  G", "HELLO WORLD"};
        QCOMPARE(send({0, 0xabc, header}), ReceiveDispatch::Unsupported);
        f.backend->handle = 0xabc;
        QCOMPARE(send({0, 0xabc, header}), ReceiveDispatch::Dispatched);
        QCOMPARE(f.writes.last().command, QStringLiteral("slice waveform_cmd 0 set destination_rptr=K1ABC\x7f\x7fG "
            "departure_rptr=K1ABC\x7f\x7f" "B companion_call=CQCQCQ own_call1=N0CALL own_call2= "
            "message=HELLO\x7fWORLD owner=0x00000abc"));
        f.backend->handle = 0;
        header.message.clear();
        QCOMPARE(send({0, 0, header}), ReceiveDispatch::Dispatched);
        QVERIFY(f.writes.last().command.endsWith("own_call2= message="));
        QCOMPARE(send({0, 0, DigitalVoiceSelection{}}), ReceiveDispatch::Dispatched);
        QCOMPARE(f.writes.last().command, QStringLiteral("slice waveform_cmd 0 tx_select none 0"));
        QCOMPARE(send({0, 0, DigitalVoiceSelection{2, false}}), ReceiveDispatch::Dispatched);
        QCOMPARE(f.writes.last().command, QStringLiteral("slice waveform_cmd 0 tx_select 2 0"));
        QCOMPARE(send({0, 0, DigitalVoiceSelection{2, true}}), ReceiveDispatch::Unsupported);
        QCOMPARE(send({0, 0, DigitalVoiceSelection{0, false}}), ReceiveDispatch::Unsupported);
        QCOMPARE(send({-1, 0, DigitalVoiceSelection{}}), ReceiveDispatch::Unsupported);
        header.message = QString(21, QLatin1Char('X'));
        QCOMPARE(send({0, 0, header}), ReceiveDispatch::Unsupported);
        header.message = QStringLiteral("bad\nfield");
        QCOMPARE(send({0, 0, header}), ReceiveDispatch::Unsupported);
        QCOMPARE(f.writes.size(), 4);
    }

    void startEligibility()
    {
        Fixture f;
        DigitalVoiceWaveformSettings::setExecutablePath(QCoreApplication::applicationFilePath());
        QVERIFY(!f.radio.canStartDigitalVoice());
        f.radio.enableDigitalVoiceHelper();
        for (bool connected : {false, true}) {
            for (bool wan : {false, true}) {
                for (bool waveforms : {false, true}) {
                    f.backend->online = connected;
                    f.backend->waveforms = waveforms;
                    f.radio.m_wanSession = wan;
                    QCOMPARE(f.radio.canStartDigitalVoice(), connected && !wan && waveforms);
                }
            }
        }
        f.radio.m_wanSession = false;
        QVERIFY(f.radio.canStartDigitalVoice());
        f.backend->supported = false;
        QVERIFY(!f.radio.canStartDigitalVoice());
        f.backend->supported = true;
        f.radio.m_wanSession = true;
        QVERIFY(!f.radio.canStartDigitalVoice());
        f.radio.m_wanSession = false;
        f.backend->online = false;
        QVERIFY(!f.radio.canStartDigitalVoice());
        f.backend->online = true;
        f.radio.m_sessionCommands.retireSession();
        QVERIFY(!f.radio.canStartDigitalVoice());
    }

    void ownerAndRestore()
    {
        Fixture f;
        Fixture other;
        auto* original = f.add(0, "USB", true);
        auto* unrelated = other.add(0, "LSB", true);
        f.ready();
        original->setMode("DSTR");
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QVERIFY(other.radio.syncDigitalVoiceTxSelection());
        QVERIFY(other.writes.isEmpty());
        other.radio.stopDigitalVoice();
        QVERIFY(f.radio.dstarModel().serviceActive());
        f.backend->supported = false;
        f.radio.stopDigitalVoice();
        QCOMPARE(original->mode(), QStringLiteral("USB"));
        QCOMPARE(unrelated->mode(), QStringLiteral("LSB"));
        DigitalVoiceWaveformProcessTestAccess::lateReady();
        QVERIFY(!f.radio.dstarModel().serviceActive());
        for (const auto& write : std::as_const(f.writes)) {
            QCOMPARE(write.run([] { return Result::Written; }), Result::NotWritten);
        }
    }

    void selectionAndDeferredHeader()
    {
        Fixture f;
        f.ready();
        f.add(0, "DSTR", true);
        f.accept = false;
        QVERIFY(!f.radio.syncDigitalVoiceTxSelection());
        f.accept = true;
        f.radio.m_radioTransmitting = true;
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 1);
        QCOMPARE(f.writes[0].command, QStringLiteral("slice waveform_cmd 0 tx_select 0 1 owner=0x00000123"));
        f.finish(f.writes[0]);
        f.radio.scheduleDStarRuntimeConfiguration();
        DigitalVoiceWaveformSettings::setRouting("N0CALL", "", "CQCQCQ", "DIRECT", "DIRECT", "LATEST");
        f.radio.scheduleDStarRuntimeConfiguration();
        f.radio.m_radioTransmitting = false;
        f.accept = false;
        f.radio.applyPendingDStarRuntimeConfiguration();
        QVERIFY(f.radio.m_dstarRuntimeConfigurationPending);
        f.accept = true;
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 2);
        QVERIFY(f.writes[1].command.endsWith("message=LATEST owner=0x00000123"));
        f.finish(f.writes[1]);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 2);
        f.backend->handle = 0x456;
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 4);
        QVERIFY(f.writes[2].command.endsWith("owner=0x00000456"));
        f.radio.m_foreignSliceOwners.insert(0, 0xabc);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes[2].run([] { return Result::Written; }), Result::NotWritten);
        QCOMPARE(f.writes[3].run([] { return Result::Written; }), Result::NotWritten);
    }

    void sameSlotReplacement()
    {
        Fixture f;
        f.ready();
        auto* old = f.add(0, "USB", true);
        old->setMode("DSTR");
        const quint64 retired = old->digitalVoiceInstance();
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        f.radio.retireObservedSlice(0, false);
        auto* fresh = f.add(0, "FM", true);
        fresh->setMode("DSTR");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        f.radio.restoreDigitalVoiceSlice(0, retired, "USB");
        QCOMPARE(fresh->mode(), QStringLiteral("DSTR"));
        QCOMPARE(f.radio.controlledDStarSlice(), fresh);
        QCOMPARE(f.writes.first().run([] { return Result::Written; }), Result::NotWritten);
        f.radio.stopDigitalVoice();
        QCOMPARE(fresh->mode(), QStringLiteral("FM"));
    }

    void newRunAndStaleCompletion()
    {
        Fixture f;
        f.ready();
        auto* slice = f.add(0, "LSB", false);
        slice->setMode("DSTR");
        f.add(1, "USB", true);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 2);
        QVERIFY(f.writes[0].command.contains("tx_select 1 0"));
        f.radio.resetSessionControls();
        QCOMPARE(slice->mode(), QStringLiteral("DSTR"));
        f.radio.m_sessionCommands = SessionCommandGuard::create();
        f.ready();
        slice->setMode("DSTR");
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 4);
        f.finish(f.writes[0]);
        f.finish(f.writes[1]);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 4);
        f.finish(f.writes[2], 1);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 5);
    }

    void unknownWriteDoesNotReplay()
    {
        Fixture f;
        f.ready();
        f.add(0, "DSTR", true);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 2);
        for (const auto& write : std::as_const(f.writes)) {
            const Result result = write.run([] { return Result::Unknown; });
            QCOMPARE(result, Result::Unknown);
            f.commands.writeFinished(write.epoch, write.sequence, result);
        }
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 2);
    }

    void headerHeldWhileEitherTransmitterIsBusy()
    {
        for (bool localFirst : {true, false}) {
            Fixture f;
            f.ready();
            f.add(0, "DSTR", true);
            QVERIFY(f.radio.syncDigitalVoiceTxSelection());
            QCOMPARE(f.writes.size(), 2);
            f.radio.m_transmitModel.setTransmitting(true);
            f.radio.m_radioTransmitting = true;
            emit f.radio.radioTransmittingChanged(true);
            f.finish(f.writes[1]);
            QVERIFY(f.radio.m_dstarRuntimeConfigurationPending);
            const auto releaseRadio = [&] {
                f.radio.m_radioTransmitting = false;
                emit f.radio.radioTransmittingChanged(false);
            };
            if (localFirst) { f.radio.m_transmitModel.setTransmitting(false); }
            else { releaseRadio(); }
            QCOMPARE(f.writes.size(), 2);
            if (localFirst) { releaseRadio(); }
            else { f.radio.m_transmitModel.setTransmitting(false); }
            QCOMPARE(f.writes.size(), 3);
            QVERIFY(f.writes.last().command.contains(" set "));
        }
    }

    void ownershipChangeBeforeKey()
    {
        Fixture f;
        f.ready();
        f.add(0, "DSTR", true);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        f.commands.setWriter([&](const Session::Write& write) {
            f.writes.append(write);
            f.radio.reserveSlice(0, "test");
            return true;
        });
        f.radio.setTransmit(true);
        QVERIFY(!f.radio.m_txRequested);
        QVERIFY(!DigitalVoiceModeRegistry::instance().activeClaim());
        QCOMPARE(f.writes.size(), 3);
        QCOMPARE(f.writes.last().run([] { return Result::Written; }), Result::NotWritten);
    }

    void forcedSelectionPrecedesKeying()
    {
        Fixture f;
        f.ready();
        f.add(0, "DSTR", true);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(f.writes.size(), 2);
        f.finish(f.writes[0]);
        f.finish(f.writes[1]);
        f.writes.clear();
        f.accept = false;
        f.radio.setTransmit(true);
        QVERIFY(!f.radio.m_txRequested);
        f.accept = true;
        f.radio.setTransmit(true);
        QCOMPARE(f.writes.size(), 2);
        QVERIFY(f.writes[0].command.contains("tx_select 0 1"));
        QCOMPARE(f.writes[1].command, QStringLiteral("xmit 1"));
        // Execute both writes before the owner thread handles any completion.
        QCOMPARE(f.writes[0].run([] { return Result::NotWritten; }), Result::NotWritten);
        QCOMPARE(f.writes[1].run([] { return Result::Written; }), Result::NotWritten);
        f.radio.setTransmit(false);
        QVERIFY(f.writes.last().command == QStringLiteral("xmit 0"));
        QCOMPARE(f.writes.last().run([] { return Result::Written; }), Result::Written);
    }

    // Both commands are queued, then the selection ahead of the key fails.
    void lateSelectionFailureEndsTheOver_data()
    {
        QTest::addColumn<int>("result");
        QTest::addColumn<int>("code");
        QTest::addColumn<bool>("ends");
        QTest::newRow("accepted") << int(Result::Written) << 0 << false;
        QTest::newRow("refused") << int(Result::Written) << 1 << true;
        QTest::newRow("unwritten") << int(Result::NotWritten) << 0 << true;
        QTest::newRow("unknown") << int(Result::Unknown) << 0 << false;
    }
    void lateSelectionFailureEndsTheOver()
    {
        QFETCH(int, result);
        QFETCH(int, code);
        QFETCH(bool, ends);
        Fixture f;
        f.ready();
        f.add(0, "DSTR", true);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        f.finish(f.writes[0]);
        f.finish(f.writes[1]);
        f.writes.clear();
        QSignalSpy notices(&f.radio, &RadioModel::interlockNotificationRequested);
        f.radio.setTransmit(true);
        QCOMPARE(f.writes.size(), 2);
        const Session::Write selection = f.writes[0];
        const Session::Write key = f.writes[1];
        const Result wrote = selection.run([&] { return Result(result); });
        QCOMPARE(wrote, Result(result));
        // The writer reaches the key before any completion is handled.
        QCOMPARE(key.run([] { return Result::Written; }), wrote == Result::Written ? wrote : Result::NotWritten);
        f.commands.writeFinished(selection.epoch, selection.sequence, wrote);
        if (wrote == Result::Written) { f.commands.answer(selection.epoch, selection.sequence, code, {}); }
        QCOMPARE(f.radio.transmitModel().isTransmitting(), !ends);
        QCOMPARE(f.radio.m_txRequested, !ends);
        QCOMPARE(notices.size(), ends ? 1 : 0);
        QCOMPARE(f.writes.last().command == QStringLiteral("xmit 0"), ends);
        // A completion from an over the operator already ended stays silent.
        f.radio.setTransmit(false);
        QVERIFY(!f.radio.transmitModel().isTransmitting());
        QCOMPARE(notices.size(), ends ? 1 : 0);
    }

    // A key can wait for the radio to finish unkeying. Its selection is already out.
    void refusalEndsADeferredKey()
    {
        Fixture f;
        f.ready();
        auto* slice = f.add(0, "DSTR", true);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        f.finish(f.writes[0]);
        f.finish(f.writes[1]);
        f.writes.clear();
        f.radio.setTransmit(true);
        f.radio.m_deferredKeyOn = RadioModel::DeferredKeyOn{slice, f.radio.txMonotonicMs() + 1000,
            f.radio.m_txOperation, f.radio.m_txCommandEpoch, TransmitModel::PttSource::Mox};
        QSignalSpy notices(&f.radio, &RadioModel::interlockNotificationRequested);
        f.finish(f.writes[0], 1);
        QVERIFY(!f.radio.m_deferredKeyOn);
        QVERIFY(!f.radio.transmitModel().isTransmitting());
        QVERIFY(!f.radio.m_txRequested);
        QCOMPARE(notices.size(), 1);
    }

    void releasedOverIgnoresLateRefusal()
    {
        Fixture f;
        f.ready();
        f.add(0, "DSTR", true);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        f.finish(f.writes[0]);
        f.finish(f.writes[1]);
        f.writes.clear();
        f.radio.setTransmit(true);
        const Session::Write selection = f.writes[0];
        f.radio.setTransmit(false);
        f.radio.setTransmit(true);
        QSignalSpy notices(&f.radio, &RadioModel::interlockNotificationRequested);
        f.finish(selection, 1);
        QVERIFY(f.radio.transmitModel().isTransmitting());
        QCOMPARE(notices.size(), 0);
        f.radio.setTransmit(false);
    }

    void newerChoiceKeepsThePendingKey()
    {
        for (bool answered : {false, true}) {
            Fixture f;
            f.ready();
            auto* slice = f.add(0, "DSTR", true);
            f.add(1, "USB", false);
            QVERIFY(f.radio.syncDigitalVoiceTxSelection());
            f.finish(f.writes[0]);
            f.finish(f.writes[1]);
            f.writes.clear();
            f.radio.setTransmit(true);
            QCOMPARE(f.writes.size(), 2);
            const Session::Write selection = f.writes[0];
            const Session::Write key = f.writes[1];
            if (answered) { f.finish(selection); }
            f.radio.m_voiceSelection = DigitalVoiceSelection{1, false};
            QVERIFY(f.radio.syncDigitalVoiceTxSelection());
            QVERIFY(f.writes.last().command.contains("tx_select 0 1"));
            if (!answered) { f.finish(selection); }
            QCOMPARE(key.run([] { return Result::Written; }), Result::Written);
            QVERIFY(f.radio.transmitModel().isTransmitting());
            QCOMPARE(slice->mode(), QStringLiteral("DSTR"));
            f.radio.setTransmit(false);
        }
    }

    void lostSliceEndsTheQueuedKey()
    {
        Fixture f;
        f.ready();
        f.add(0, "DSTR", true);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        f.finish(f.writes[0]);
        f.finish(f.writes[1]);
        f.writes.clear();
        f.radio.setTransmit(true);
        const Session::Write selection = f.writes[0];
        const Session::Write key = f.writes[1];
        f.radio.m_foreignSliceOwners.insert(0, 0xabc);
        QVERIFY(f.radio.syncDigitalVoiceTxSelection());
        QCOMPARE(key.run([] { return Result::Written; }), Result::NotWritten);
        f.finish(selection);
        QVERIFY(!f.radio.transmitModel().isTransmitting());
        QVERIFY(!f.radio.m_txRequested);
    }

    void startAlwaysNamesAReason()
    {
        Fixture f;
        QString reason;
        QVERIFY(!f.radio.startDigitalVoice(&reason));
        QVERIFY(!reason.isEmpty());
    }

    void listenerThatEndsTheSessionLeavesStarting()
    {
        Fixture f;
        DigitalVoiceWaveformSettings::setExecutablePath(QCoreApplication::applicationFilePath());
        // Any readable file passes the device check. Nothing opens it.
        QTemporaryFile device;
        QVERIFY(device.open());
        DigitalVoiceWaveformSettings::setSerialPort(device.fileName());
        auto& process = DigitalVoiceWaveformProcess::instance();
        const auto hook = connect(&process, &DigitalVoiceWaveformProcess::stateChanged, this,
            [&](DigitalVoiceWaveformProcess::State state) {
                if (state == DigitalVoiceWaveformProcess::State::Starting) { f.radio.m_sessionCommands.retireSession(); }
            });
        QVERIFY(!process.startForRadio(&f.radio.dstarModel(), f.radio.m_sessionCommands,
                                       QHostAddress::LocalHost, "N0CALL"));
        disconnect(hook);
        QCOMPARE(process.state(), DigitalVoiceWaveformProcess::State::Stopped);
    }

    // A slice kept across a reconnect can come back in the digital voice mode.
    void keptSliceReturnsToTheOperatorsMode()
    {
        Fixture f;
        auto* slice = f.add(0, "USB", true);
        f.ready();
        slice->setMode("DSTR");
        f.radio.resetSessionControls();
        slice->invalidateFrequencyObservation();
        QSignalSpy corrections(slice, &SliceModel::modeChangeRequested);
        SliceDelta report;
        report.mode = QStringLiteral("DSTR");
        slice->applyChanges(report);
        QCOMPARE(corrections.size(), 1);
        QCOMPARE(corrections.first().first().toString(), QStringLiteral("USB"));
        QCOMPARE(slice->mode(), QStringLiteral("USB"));
#ifdef AETHER_ENABLE_RADE_V2
        auto& registry = DigitalVoiceModeRegistry::instance();
        registry.activateMode(DigitalVoiceModeId::RadeV2);
        slice->setMode("LSB");
        slice->setMode("RAD2");
        registry.deactivateMode(DigitalVoiceModeId::RadeV2);
        slice->invalidateFrequencyObservation();
        report.mode = QStringLiteral("RAD2");
        slice->applyChanges(report);
        registry.activateMode(DigitalVoiceModeId::RadeV2);
        slice->applyChanges(report);
        QVERIFY(registry.activeClaim());
        QCOMPARE(registry.activeClaim()->previousMode, QStringLiteral("LSB"));
        registry.deactivateMode(DigitalVoiceModeId::RadeV2);
#endif
    }
};
} // namespace AetherSDR

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("digital-voice-control"));
    QCoreApplication app(argc, argv);
    AetherSDR::DigitalVoiceControlTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "digital_voice_control_test.moc"
