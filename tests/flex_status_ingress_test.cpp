#include "FlexStatusTestSupport.h"
#include "FlexWanSessionTestSupport.h"
#include "FlexCommandTestSupport.h"
// Socket-free: the Flex status ingress fence and its wire order, with real
// transports that are never opened, plus RadioModel's production binding.
#include "TestSettingsProfile.h"
#include "core/backends/flex/CommandParser.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexStatusIngress.h"
#include "core/backends/flex/RadioConnection.h"
#include "core/backends/flex/WanConnection.h"
#include "models/DaxIqModel.h"
#include "models/RadioModel.h"
#include "models/TransmitModel.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <atomic>
#include <functional>

namespace AetherSDR {
class RadioConnectionSessionTestAccess {
public:
    class NoDialSocket final : public QTcpSocket {
    public:
        explicit NoDialSocket(QObject* parent) : QTcpSocket(parent) {}
        void connectToHost(const QString&, quint16, OpenMode = ReadWrite,
                           NetworkLayerProtocol = AnyIPProtocol) override {}
    };
    static void installNoDialSocket(RadioConnection& connection)
    {
        QMetaObject::invokeMethod(&connection, [&connection] {
            connection.m_socket->disconnect(&connection);
            connection.m_socket->deleteLater();
            connection.m_socket = new NoDialSocket(&connection);
        }, Qt::BlockingQueuedConnection);
    }
};
class WanConnectionTestAccess {
public:
    static void expect(WanConnection& wan, quint32 sequence, std::function<void()> onReply)
    { FlexCommandTestAccess::insertReply(wan, sequence, [onReply](int code, const QString&) { if (code == 0) { onReply(); } }); }
    static void feed(WanConnection& wan, const QString& raw) { wan.processLine(raw); }
};
class SessionControlTestAccess {
public:
    static quint64 beginConnect(RadioModel& model) { return FlexStatusTestPeer::beginSession(model); }
    static void connectedAt(RadioModel& model, quint64 epoch) { model.m_connectedStatusEpoch = epoch; }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {
ParsedMessage line(const char* text) { return CommandParser::parseLine(QString::fromLatin1(text)); }
QStringList objects(const QSignalSpy& spy)
{
    QStringList out;
    for (const QList<QVariant>& args : spy) { out << args.at(0).value<ParsedMessage>().object; }
    return out;
}
} // namespace

// Each DAX IQ stream builds a FIFO and loads module-pipe-source through pactl
// on DaxIqModel's worker thread. Both stay off the host for the whole process:
// pactl is answered here, never cleared, and the FIFOs go to a private runtime
// dir (#6726).
static std::atomic<int> s_pactlCalls{0};

class FlexStatusIngressTest final : public QObject {
    Q_OBJECT
    QTemporaryDir m_runtime;
private slots:
    void initTestCase()
    {
        QVERIFY(m_runtime.isValid());
        qputenv("XDG_RUNTIME_DIR", m_runtime.path().toUtf8());
        DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32(++s_pactlCalls); });
    }

    // A line is accepted only with the current epoch: beginSession() refuses
    // everything queued before it, and retire() closes the current epoch but
    // never a newer one.
    void epochFence()
    {
        RadioConnection connection;
        FlexStatusIngress ingress;
        ingress.bind(&connection);
        QSignalSpy accepted(&ingress, &FlexStatusIngress::lineAccepted);
        QSignalSpy decoded(&ingress, &FlexStatusIngress::transmitChanged);
        emit connection.lineReceived(line("S0|transmit rfpower=1"), ingress.epoch());
        const quint64 first = ingress.beginSession();
        emit connection.lineReceived(line("S0|transmit rfpower=2"), first);
        QCoreApplication::sendPostedEvents();
        QCOMPARE(accepted.size(), 1);   // the pre-session line was refused
        QCOMPARE(decoded.size(), 1);    // and never reached a decoder
        QCOMPARE(accepted.at(0).at(0).value<ParsedMessage>().kvs.value("rfpower"), QStringLiteral("2"));

        emit connection.lineReceived(line("S0|interlock state=READY"), first);
        const quint64 second = ingress.beginSession();   // a reconnect before delivery
        ingress.retire(first);                           // the late end of the first
        emit connection.lineReceived(line("S0|atu status=NONE"), second);
        QCoreApplication::sendPostedEvents();
        QCOMPARE(objects(accepted), QStringList({QStringLiteral("transmit"), QStringLiteral("atu")}));
        ingress.retire(second);
        emit connection.lineReceived(line("S0|apd enable=1"), second);
        QCoreApplication::sendPostedEvents();
        QCOMPARE(accepted.size(), 2);
    }

    // Rebinding replaces the route: lines posted through the old one are
    // refused even when their epoch matches. A live bind stamps its own epoch.
    void routesAreExclusive()
    {
        RadioConnection lan;
        WanConnection wan;
        FlexStatusIngress ingress;
        ingress.bind(&lan);
        QSignalSpy accepted(&ingress, &FlexStatusIngress::lineAccepted);
        emit lan.lineReceived(line("S0|transmit rfpower=3"), ingress.epoch());
        const quint64 live = ingress.bindLive(&wan);
        QCOMPARE(wan.lineEpoch(), live);
        emit lan.lineReceived(line("S0|transmit rfpower=4"), live);
        emit wan.lineReceived(line("S0|atu status=NONE"), wan.lineEpoch());
        QCoreApplication::sendPostedEvents();
        QCOMPARE(objects(accepted), QStringList({QStringLiteral("atu")}));
        emit wan.lineReceived(line("S0|apd enable=1"), wan.lineEpoch());
        ingress.bind(&lan);
        QCoreApplication::sendPostedEvents();
        QCOMPARE(accepted.size(), 1);
    }

    void replacingSessionStopsRemainingDeltas()
    {
        FlexBackend backend;
        FlexStatusIngress* ingress = backend.statusIngress();
        QSignalSpy suppression(ingress, &FlexStatusIngress::tuneOutputSuppressionObserved);
        QSignalSpy accepted(ingress, &FlexStatusIngress::lineAccepted);
        const quint64 epoch = ingress->beginSession();
        connect(ingress, &FlexStatusIngress::txBandChanged, ingress, [ingress] {
            ingress->beginSession();
        });
        ingress->deliverForTest(line("S0|interlock band 9 tx1_enabled=1 tune_tx_suppress=1"));
        QVERIFY(ingress->epoch() != epoch);
        QCOMPARE(suppression.size(), 0);
        QVERIFY(!ingress->tuneOutputBandKnown(9));
        QCOMPARE(accepted.size(), 0);
    }

    void replacingRouteStopsStreamOwnership()
    {
        RadioConnection lan;
        FlexBackend backend;
        FlexStatusIngress* ingress = backend.statusIngress();
        QSignalSpy audio(ingress, &FlexStatusIngress::audioStreamChanged);
        QSignalSpy dax(ingress, &FlexStatusIngress::daxTxStreamChanged);
        QSignalSpy stream(ingress, &FlexStatusIngress::streamStatusObserved);
        connect(ingress, &FlexStatusIngress::audioStreamChanged, ingress, [ingress, &lan] {
            ingress->bind(&lan);
        });
        ingress->deliverForTest(line("S0|stream 0x84000001 type=dax_tx client_handle=0x00000071 tx=1"));
        QCOMPARE(audio.size(), 1);
        QCOMPARE(dax.size(), 0);
        QCOMPARE(stream.size(), 0);
        QVERIFY(!ingress->daxTxStream(0x84000001));
    }

    void startupSuppressesOnlyRoutineInfo()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-startup"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        QSignalSpy messages(&model, &RadioModel::radioMessageReceived);
        FlexStatusTestPeer::line(model, QStringLiteral("H00000071"));
        FlexStatusTestPeer::line(model, QStringLiteral("M10000001|Client connected from IP 192.0.2.1"));
        QCOMPARE(messages.size(), 0);
        FlexStatusTestPeer::line(model, QStringLiteral("M10000002|Ready"));
        FlexStatusTestPeer::line(model, QStringLiteral("M11000003|Client disconnected from IP 192.0.2.2"));
        FlexStatusTestPeer::line(model, QStringLiteral("M12000004|Radio error"));
        FlexStatusTestPeer::line(model, QStringLiteral("M13000005|Radio fault"));
        QCOMPARE(messages.size(), 4);
        QCOMPARE(messages.at(0).at(0).toString(), QStringLiteral("Ready"));
        QCOMPARE(messages.at(1).at(0).toString(), QStringLiteral("Client disconnected from IP 192.0.2.2"));
        QCOMPARE(messages.at(0).at(1).value<MessageSeverity>(), MessageSeverity::Info);
        QCOMPARE(messages.at(1).at(1).value<MessageSeverity>(), MessageSeverity::Warning);
        QCOMPARE(messages.at(2).at(1).value<MessageSeverity>(), MessageSeverity::Error);
        QCOMPARE(messages.at(3).at(1).value<MessageSeverity>(), MessageSeverity::Fatal);
    }

    void sliceWaveformReportsAreExclusive()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-waveform"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        QSignalSpy reports(&model.flexWaveformModel(), &FlexWaveformModel::genericStatusReceived);
        QSignalSpy slices(model.backend(), &IRadioBackend::sliceObserved);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|slice 0 waveform_status snr=6.5 slice=99"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|slice 2 waveform_status=active snr=7.0"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|slice -1 waveform_status snr=2"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|slice 99999999999 waveform_status=bad"));
        QCOMPARE(reports.size(), 2);
        QCOMPARE(slices.size(), 0);
        using Fields = QMap<QString, QString>;
        const Fields first = reports.at(0).at(0).value<Fields>();
        const Fields second = reports.at(1).at(0).value<Fields>();
        QCOMPARE(first.value(QStringLiteral("slice")), QStringLiteral("0"));
        QCOMPARE(first.value(QStringLiteral("snr")), QStringLiteral("6.5"));
        QCOMPARE(second.value(QStringLiteral("slice")), QStringLiteral("2"));
        QCOMPARE(second.value(QStringLiteral("waveform_status")), QStringLiteral("active"));
        QCOMPARE(second.value(QStringLiteral("snr")), QStringLiteral("7.0"));
    }

    // A typed profile line is decoded once, flags included; an untyped one
    // carries only flags.
    void oneProfileDeltaPerLine()
    {
        FlexBackend backend;
        QSignalSpy profiles(&backend, &IRadioBackend::profileChanged);
        for (const char* text : {"S0|profile cw unsaved_changes_cw=1", "S0|profile global importing=1",
                                 "S0|profile tx list=Default^Rag chew^", "S0|profile importing=0 exporting=0"}) {
            profiles.clear();
            backend.statusIngress()->deliverForTest(line(text));
            QCOMPARE(profiles.size(), 1);
        }
    }

    // A DAX TX stream line is decoded once: one ownership delta, and one
    // incarnation step when its TX state is malformed.
    void oneDaxTxDeltaPerLine()
    {
        FlexBackend backend;
        FlexStatusIngress* ingress = backend.statusIngress();
        QSignalSpy dax(&backend, &IRadioBackend::daxTxStreamChanged);
        QSignalSpy audio(&backend, &IRadioBackend::audioStreamChanged);
        ingress->deliverForTest(line("S0|stream 0x84000001 type=dax_tx client_handle=0x00000071 tx=1"));
        QCOMPARE(dax.size(), 1);
        QCOMPARE(audio.size(), 1);
        const quint64 before = ingress->daxTxStream(0x84000001)->incarnation;
        ingress->deliverForTest(line("S0|stream 0x84000001 tx=2"));
        QCOMPARE(dax.size(), 2);
        QCOMPARE(ingress->daxTxStream(0x84000001)->incarnation, before + 1);
        ingress->deliverForTest(line("S0|stream 0x84000001 removed"));
        QCOMPARE(dax.size(), 3);
        QVERIFY(!ingress->daxTxStream(0x84000001));
    }

    // Whole wire lines reach the moved decoders: key/value objects, raw-line
    // objects, and the bare words folded into apd and memory objects.
    void linesReachTheirDecoders()
    {
        FlexBackend backend;
        FlexStatusIngress* ingress = backend.statusIngress();
        QSignalSpy transmit(&backend, &IRadioBackend::transmitChanged);
        QSignalSpy gps(&backend, &IRadioBackend::gpsChanged);
        QSignalSpy meters(&backend, &IRadioBackend::meterDefined);
        QSignalSpy memories(&backend, &IRadioBackend::memoryChanged);
        QSignalSpy ntp(&backend, &IRadioBackend::ntpSourceChanged);
        ingress->deliverForTest(line("S0|transmit rfpower=42"));
        ingress->deliverForTest(line("S0|atu status=TUNE_SUCCESSFUL atu_enabled=1"));
        ingress->deliverForTest(line("S0|apd equalizer_reset"));
        ingress->deliverForTest(line("S0|apd sampler tx_ant=ANT1 selected_sampler=INTERNAL"));
        QCOMPARE(transmit.size(), 4);
        QCOMPARE(transmit.at(0).at(0).value<TransmitDelta>().rfPower, std::optional<int>(42));
        ingress->deliverForTest(line("S0|gps status=Fine Lock#fix=3D#tracked=8"));
        QCOMPARE(gps.size(), 1);
        QCOMPARE(gps.at(0).at(0).value<GpsDelta>().tracked, std::optional<int>(8));
        ingress->deliverForTest(line("S0|meter 7.src=SLC#7.num=0#7.nam=LEVEL#7.low=-150.0#7.hi=20.0#7.unit=dBm#7.fps=10#"));
        QCOMPARE(meters.size(), 1);
        ingress->deliverForTest(line("S0|memory 3 removed"));
        QCOMPARE(memories.size(), 1);
        QVERIFY(memories.at(0).at(0).value<MemoryDelta>().removed);
        ingress->deliverForTest(line("S0|ntp_sources id=pool address=pool.ntp.org description=\"Two words\" enabled=1"));
        QCOMPARE(ntp.size(), 1);
    }

    // With value decoding off for replay a line reaches only lineAccepted:
    // no deltas, no DAX TX state.
    void valueDecodingCanBeOff()
    {
        FlexStatusIngress ingress;
        ingress.setDecodeValuesForTest(false);
        QSignalSpy transmit(&ingress, &FlexStatusIngress::transmitChanged);
        QSignalSpy dax(&ingress, &FlexStatusIngress::daxTxStreamChanged);
        QSignalSpy accepted(&ingress, &FlexStatusIngress::lineAccepted);
        ingress.deliverForTest(line("S0|transmit rfpower=42"));
        ingress.deliverForTest(line("S0|stream 0x84000001 type=dax_tx client_handle=0x00000071 tx=1"));
        QCOMPARE(transmit.size(), 0);
        QCOMPARE(dax.size(), 0);
        QVERIFY(!ingress.daxTxStream(0x84000001));
        QCOMPARE(accepted.size(), 2);
    }

    // Without a Flex backend, a locally banked radio still folds memory status.
    void memoryWithoutFlexUsesTheLocalBank()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-memory"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("sim")));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|memory 3 name=Repeater freq=146.940000"));
        QVERIFY(model.memories().contains(3));
        QCOMPARE(model.memories().value(3).name, QStringLiteral("Repeater"));
    }

    // The DAX IQ registry is the model's: an IQ stream with no owner of its
    // own is ours, another client's or a dead orphan's is not, and a removal
    // leaves it, whatever its type.
    void iqStreamRegistry()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-iq"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        FlexStatusTestPeer::line(model, QStringLiteral(
            "S0|stream 0x20000001 type=dax_iq daxiq_channel=1 daxiq_rate=96000 pan=0x40000000 client_handle=0x00000000 ip=10.0.0.5"));
        QVERIFY(model.daxIqModel().stream(1).exists);
        QCOMPARE(model.daxIqModel().stream(1).streamId, quint32(0x20000001));
        QCOMPARE(model.daxIqModel().stream(1).sampleRate, 96000);
        QCOMPARE(model.daxIqModel().stream(1).panId, QStringLiteral("0x40000000"));
        FlexStatusTestPeer::line(model, QStringLiteral(
            "S0|stream 0x20000002 type=dax_iq daxiq_channel=2 client_handle=0x0000AB12"));
        QVERIFY(!model.daxIqModel().stream(2).exists);
        FlexStatusTestPeer::line(model, QStringLiteral(
            "S0|stream 0x20000003 type=dax_iq daxiq_channel=3 client_handle=0x00000000 ip=0.0.0.0"));
        QVERIFY(!model.daxIqModel().stream(3).exists);
        // Malformed ownership cannot be treated as a legacy omission.
        FlexStatusTestPeer::line(model, QStringLiteral(
            "S0|stream 0x20000004 type=dax_iq daxiq_channel=4 client_handle=0xZZ ip=10.0.0.5"));
        QVERIFY(!model.daxIqModel().stream(4).exists);
        FlexStatusTestPeer::line(model, QStringLiteral(
            "S0|stream 0x20000004 type=dax_iq daxiq_channel=4 client_handle=0x0"));
        QVERIFY(model.daxIqModel().stream(4).exists);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|stream 0x20000001 removed"));
        QVERIFY(!model.daxIqModel().stream(1).exists);
        // FlexLib reads in_use=0 as removal (Radio.cs:3643).
        FlexStatusTestPeer::line(model, QStringLiteral("S0|stream 0x20000004 in_use=0"));
        QVERIFY(!model.daxIqModel().stream(4).exists);
    }

    void refusedIqDoesNotAdoptTheNextStream()
    {
        DaxIqModel iq;
        iq.setSampleRateProvider([] { return QList<int>{48000, 96000}; });
        iq.setSampleRate(1, 96000);
        QVERIFY(!iq.createStream(1));
        QVERIFY(!iq.createPending(1));
        QSignalSpy commands(&iq, &DaxIqModel::controlRequested);
        AudioStreamDelta status;
        status.kind = AudioStreamKind::Iq;
        status.streamId = 0x20000001;
        status.channel = 1;
        status.iqRate = 48000;
        iq.applyStreamDelta(status);
        QVERIFY(iq.stream(1).exists);
        QVERIFY(!iq.stream(1).rateSettling);
        QVERIFY(commands.isEmpty());
    }

    void passiveIqDoesNotRequestRateOrOutputs()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-iq-off"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        QSignalSpy commands(&model.daxIqModel(), &DaxIqModel::controlRequested);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|stream 0x20000001 type=dax_iq daxiq_channel=1 daxiq_rate=96000"));
        QVERIFY(model.daxIqModel().stream(1).exists);
        QCOMPARE(model.daxIqModel().stream(1).sampleRate, 96000);
        QVERIFY(!model.daxIqModel().stream(1).rateSettling);
        QVERIFY(!model.daxIqModel().outputsEnabled());
        QVERIFY(commands.isEmpty());
        FlexStatusTestPeer::line(model, QStringLiteral("S0|stream 0x20000001 client_handle=0x1234"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|stream 0x20000001 type=dax_iq daxiq_channel=1"));
        QVERIFY(!model.daxIqModel().stream(1).exists);
        QVERIFY(commands.isEmpty());
    }

    // A radio status line's pll_done reaches the setup dialog typed, read as
    // FlexLib does (a byte; any nonzero value is done): running, finished
    // with that line's error, and nothing for a value that is not a byte.
    void frequencyCalibrationIsTyped()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-pll"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        QSignalSpy calibration(&model, &RadioModel::frequencyCalibrationReported);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|radio pll_done=0"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|radio pll_done=x"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|radio pll_done=256"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|radio pll_done=1 freq_error_ppb=-23"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|radio pll_done=2"));
        QCOMPARE(calibration.size(), 3);
        QCOMPARE(calibration.at(0), QList<QVariant>({false, QString()}));
        QCOMPARE(calibration.at(1), QList<QVariant>({true, QStringLiteral("-23")}));
        QCOMPARE(calibration.at(2), QList<QVariant>({true, QString()}));
    }

    // A "file update" line reaches FirmwareUploader typed: progress, the
    // radio's verdict with its reason, and out-of-range values dropped.
    void firmwareUpdateIsTyped()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-fw"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        QSignalSpy updates(&model, &RadioModel::firmwareUpdateReported);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|file update transfer=0.42"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|file update failed=2 transfer=1.5"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|file update failed=1 reason=bad_image"));
        QCOMPARE(updates.size(), 3);
        const auto at = [&updates](int i) { return updates.at(i).at(0).value<FirmwareUpdateStatus>(); };
        QVERIFY(!at(0).failed && at(0).transfer && qFuzzyCompare(*at(0).transfer, 0.42));
        QVERIFY(!at(1).failed && !at(1).transfer);
        QVERIFY(at(2).failed && *at(2).failed);
        QCOMPARE(at(2).reason, QStringLiteral("bad_image"));
    }

    // The TX band table announces its own changes: a band line does, any
    // other status does not.
    void txBandChangesAreSignalled()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-band"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        QSignalSpy bands(&model, &RadioModel::txBandSettingsChanged);
        QSignalSpy tune(&model, &RadioModel::tuneOutputControlChanged);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|transmit band 9 band_name=20 rfpower=80"));
        QCOMPARE(bands.size(), 1);
        QCOMPARE(model.txBandSettings().value(9).rfPower, 80);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|interlock band 9 tx1_enabled=1"));
        QCOMPARE(bands.size(), 2);
        QCOMPARE(tune.size(), 1);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|interlock band 9 tune_tx_suppress=1"));
        QCOMPARE(tune.size(), 2);
        QVERIFY(!model.tuneOutputControl(9).haveValue);
        FlexStatusTestPeer::line(model, QStringLiteral("S0|transmit rfpower=50"));
        FlexStatusTestPeer::line(model, QStringLiteral("S0|transmit band x rfpower=1"));
        QCOMPARE(bands.size(), 3);
    }

    // Stream status reaches the model's stream rules typed through the
    // Flex relay: our remote audio is adopted and its removal clears it.
    void streamRulesRunFromTheIngress()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-stream"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        const auto remoteAudio = [&model] {
            return model.troubleshootingSnapshot()[QStringLiteral("radio")].toObject()
                [QStringLiteral("remote_audio_rx")].toObject();
        };
        FlexStatusTestPeer::line(model, QStringLiteral(
            "S0|stream 0x04000010 type=remote_audio_rx client_handle=0x00000000 compression=none"));
        QVERIFY(remoteAudio()[QStringLiteral("stream_id_known")].toBool());
        FlexStatusTestPeer::line(model, QStringLiteral("S0|stream 0x04000010 removed"));
        QVERIFY(!remoteAudio()[QStringLiteral("stream_id_known")].toBool());
    }

    // Interlock status runs the model's TX-ownership rules typed: another
    // client keying is reported as such, and the timing reaches TransmitModel.
    void interlockOwnershipFromTheIngress()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-interlock"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        QSignalSpy owner(&model, &RadioModel::txOwnerChanged);
        QSignalSpy transmitting(&model, &RadioModel::radioTransmittingChanged);
        FlexStatusTestPeer::line(model, QStringLiteral(
            "S0|interlock tx_client_handle=0x0000AB12 state=TRANSMITTING source=MIC tx1_delay=25"));
        QCOMPARE(owner.size(), 1);
        QCOMPARE(owner.at(0).at(0).toBool(), true);
        QCOMPARE(transmitting.size(), 1);
        QCOMPARE(transmitting.at(0).at(0).toBool(), true);
        QCOMPARE(model.transmitModel().tx1Delay(), 25);
    }

    // The H line reaches the model before connected(): both take one queued
    // hop from the connection's thread, in the order the wire produced them.
    void handleLineArrivesBeforeConnected()
    {
        FlexBackend backend;
        RadioConnection* connection = backend.connection();
        RadioConnectionSessionTestAccess::installNoDialSocket(*connection);
        QStringList order;
        connect(&backend, &FlexBackend::clientHandleReceived, this, [&order] { order << QStringLiteral("H"); });
        connect(&backend, &FlexBackend::radioMessageReceived, this,
                [&order](const QString& text, MessageSeverity) { order << text; });
        connect(&backend, &IRadioBackend::radioStatusObserved, this, [&order] { order << QStringLiteral("radio"); });
        connect(&backend, &IRadioBackend::connected, this, [&order] { order << QStringLiteral("connected"); });
        RadioConnectRequest request;
        request.host = QStringLiteral("192.0.2.1");
        request.port = 4992;
        backend.connectRadio(request); // admits the session; NoDialSocket never opens a transport
        QMetaObject::invokeMethod(connection, [connection] {
            emit connection->lineReceived(line("H00000071"), connection->lineEpoch());
            emit connection->lineReceived(line("M10000001|Notice"), connection->lineEpoch());
            emit connection->connected();
            emit connection->lineReceived(line("S0|radio callsign=KK7GWY"), connection->lineEpoch());
        }, Qt::BlockingQueuedConnection);
        QTRY_COMPARE(order.size(), 4);
        QCOMPARE(order, QStringList({QStringLiteral("H"), QStringLiteral("Notice"),
                                     QStringLiteral("connected"), QStringLiteral("radio")}));
    }

    void smartLinkTypedReportsRefuseRetiredNotices()
    {
        WanConnection wan;
        FlexBackend backend;
        FlexStatusIngress* ingress = backend.statusIngress();
        QStringList order;
        connect(&backend, &FlexBackend::clientHandleReceived, this, [&order] { order << QStringLiteral("H"); });
        connect(&backend, &FlexBackend::radioMessageReceived, this,
                [&order](const QString& text, MessageSeverity) { order << text; });
        connect(&backend, &FlexBackend::waveformStatusObserved, this, [&order](const WaveformStatusDelta& report) {
            order << report.report.value(QStringLiteral("slice"));
        });
        connect(&backend, &FlexBackend::tuneOutputAvailabilityChanged, this,
                [&order] { order << QStringLiteral("partial"); });
        connect(&backend, &IRadioBackend::tuneOutputSuppressionObserved, this, [&order](int id, bool suppressed) {
            if (suppressed) { order << QString::number(id); }
        });
        const quint64 first = ingress->bindLive(&wan);
        emit wan.lineReceived(line("H00000011"), first);
        emit wan.lineReceived(line("M10000001|Retired"), first);
        ingress->retire(first);
        const quint64 live = ingress->bindLive(&wan);
        emit wan.lineReceived(line("H00000012"), live);
        emit wan.lineReceived(line("M10000001|New session"), live);
        emit wan.lineReceived(line("S0|slice 3 waveform_status snr=4"), live);
        emit wan.lineReceived(line("S0|interlock band 9 tx1_enabled=1"), live);
        emit wan.lineReceived(line("S0|interlock band 9 tune_tx_suppress=1"), live);
        QCoreApplication::sendPostedEvents();
        QCOMPARE(order, QStringList({QStringLiteral("H"), QStringLiteral("New session"), QStringLiteral("3"),
                                     QStringLiteral("partial"), QStringLiteral("9")}));
    }

    // On SmartLink the lifecycle takes the same queued hop as the lines, so a
    // line the radio sent before closing lands before the session ends, and
    // nothing from the closed session lands after it.
    void wanLifecycleKeepsWireOrder()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        WanConnection& wan = FlexWanSessionTestAccess::connect(model);
        const quint64 epoch = wan.lineEpoch();
        emit wan.lineReceived(line("S0|profile global current=Before close"), epoch);
        emit wan.disconnected();
        emit wan.lineReceived(line("S0|profile global current=After close"), epoch);
        QCoreApplication::sendPostedEvents();
        QCOMPARE(model.activeGlobalProfile(), QStringLiteral("Before close"));
    }

    // A SmartLink reply answers after the status lines read ahead of it, as on
    // the LAN, where replies take the same queued hop as status.
    void wanReplyKeepsWireOrder()
    {
        WanConnection wan;
        FlexStatusIngress ingress;
        ingress.bindLive(&wan);
        QStringList order;
        connect(&ingress, &FlexStatusIngress::transmitChanged, &ingress,
                [&order] { order << QStringLiteral("transmit"); });
        connect(&ingress, &FlexStatusIngress::lineAccepted, &ingress, [&order](const ParsedMessage& msg) {
            if (msg.type == MessageType::Response) { order << QStringLiteral("reply line"); }
        });
        WanConnectionTestAccess::expect(wan, 3, [&order] { order << QStringLiteral("reply"); });
        WanConnectionTestAccess::feed(wan, QStringLiteral("S0|transmit rfpower=5"));
        WanConnectionTestAccess::feed(wan, QStringLiteral("R3|0|"));
        QCoreApplication::sendPostedEvents();
        QCOMPARE(order, QStringList({QStringLiteral("transmit"), QStringLiteral("reply line"),
                                     QStringLiteral("reply")}));
    }

    // A reply queued by a session that has since ended is never answered.
    void wanReplyDiesWithItsSession()
    {
        WanConnection wan;
        int completions = 0;
        int result = 0;
        FlexCommandTestAccess::insertReply(wan, 4, [&](int code, const QString&) {
            ++completions;
            result = code;
        });
        WanConnectionTestAccess::feed(wan, QStringLiteral("R4|0|"));
        wan.disconnectFromRadio();   // resets the session before the queued reply runs
        QCOMPARE(completions, 1);
        QCOMPARE(result, -1); // Written, but no accepted reply before retirement: unknown.
        bool misrouted = false;   // the next session reuses the sequence
        WanConnectionTestAccess::expect(wan, 4, [&misrouted] { misrouted = true; });
        QCoreApplication::sendPostedEvents();
        QCOMPARE(completions, 1);
        QCOMPARE(result, -1);
        QVERIFY(!misrouted);
    }

    // A disconnect that lands after a new connect has begun ends the old
    // session only: the new connect's lines still reach the model.
    void lateDisconnectKeepsTheNewSession()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-late"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        RadioConnection* lan = static_cast<FlexBackend*>(model.backend())->connection();
        SessionControlTestAccess::connectedAt(model, SessionControlTestAccess::beginConnect(model));
        const quint64 next = SessionControlTestAccess::beginConnect(model);   // a quick reconnect
        QVERIFY(QMetaObject::invokeMethod(&model, "onDisconnected", Qt::DirectConnection));
        emit lan->lineReceived(line("S0|profile global current=New session"), next);
        QCoreApplication::sendPostedEvents();
        QCOMPARE(model.activeGlobalProfile(), QStringLiteral("New session"));
    }

    // MainWindow reuses one WanConnection; a disconnect queued by the previous
    // SmartLink session cannot end the session bound after it.
    void reusedWanRefusesEarlierLifecycle()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-reuse"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        WanConnection& wan = FlexWanSessionTestAccess::connect(model);
        emit wan.disconnected();                                  // queued, not yet run
        FlexWanSessionTestAccess::connect(model);   // the next session
        QCoreApplication::sendPostedEvents();
        emit wan.lineReceived(line("S0|profile global current=Second session"), wan.lineEpoch());
        QCoreApplication::sendPostedEvents();
        QCOMPARE(model.activeGlobalProfile(), QStringLiteral("Second session"));
    }

    // Leaving SmartLink for the LAN takes the WAN route with it.
    void leavingWanDropsItsRoute()
    {
        TestSettingsProfile profile(QStringLiteral("flex-status-ingress-leave"));
        QVERIFY(profile.isValid());
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
        WanConnection& wan = FlexWanSessionTestAccess::connect(model);
        FlexWanSessionTestAccess::finish(model);
        emit wan.lineReceived(line("S0|profile global current=Stray"), wan.lineEpoch());
        QCoreApplication::sendPostedEvents();
        QVERIFY(model.activeGlobalProfile() != QLatin1String("Stray"));
    }
};

QTEST_GUILESS_MAIN(FlexStatusIngressTest)
#include "flex_status_ingress_test.moc"
