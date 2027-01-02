// AetherTX's SEND (RFC #8355) through the real RadioModel, voice keyer route
// and transmitter: one click sends the recording once, what stops it, and who
// has the transmitter when the operator keys over it.
// Socket-free: the backend records the commands, and nothing is connected.
// Run: ./build/recording_sender_test

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientPuduMonitor.h"
#include "core/VoiceKeyerTxRoute.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/RadioCapabilities.h"
#include "core/backends/TransmitServiceStatus.h"
#include "models/DvkModel.h"
#include "models/RadioModel.h"
#include "models/RecordingSender.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "models/TxController.h"
#include "models/VoiceKeyerController.h"

#include <QCoreApplication>
#include <QTest>

#include <cstdio>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool ok, const char* what, const QString& detail = {})
{
    std::printf("%s %s %s\n", ok ? "[ OK ]" : "[FAIL]", what, ok ? "" : qPrintable(detail));
    failures += ok ? 0 : 1;
}

class RecordingBackend final : public IRadioBackend {
public:
    QStringList wire;
    bool connected{false};
    bool hostModulates{true};
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps;
        caps.canTransmit = true;
        caps.hostModulates = hostModulates;
        return caps;
    }
    bool isConnected() const override { return connected; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool on, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override
    {
        wire << (on ? QStringLiteral("key") : QStringLiteral("unkey"));
    }
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

struct Bench {
    AudioEngine audio;
    RadioModel radio;
    RecordingBackend* backend{nullptr};
    ClientPuduMonitor monitor;
    std::unique_ptr<VoiceKeyerController> keyer;
    std::unique_ptr<RecordingSender> sender;

    Bench()
    {
        auto owned = std::make_unique<RecordingBackend>();
        backend = owned.get();
        radio.setBackendForTest(std::move(owned), QStringLiteral("test"));
        radio.automationApplySliceFixture(0, QStringLiteral("A"));
        report([](SliceDelta& d) { d.txSlice = true; d.mode = QStringLiteral("USB"); d.frequency = 14.2; });
        radio.transmitModel().setTxModeGetter([] { return QStringLiteral("USB"); });
        backend->connected = true;   // the fixture wants no live radio
        keyer = std::make_unique<VoiceKeyerController>(radio, &audio, nullptr);
        sender = std::make_unique<RecordingSender>(radio, monitor, *keyer);
        monitor.startRecording();
        monitor.feedTxPostDsp(QByteArray(5 * 24000 * 4, 1));   // 5 s
        monitor.stopRecording();
        backend->wire.clear();
    }
    template <typename Edit> void report(Edit edit)
    {
        SliceDelta d;
        edit(d);
        radio.slice(0)->applyChanges(d);
    }
    bool keyed() const { return !backend->wire.isEmpty() && backend->wire.last() == QLatin1String("key"); }
    bool onAir()
    {
        sender->toggle();
        return QTest::qWaitFor([this] { return keyed(); }, 5000) && sender->sending() && audio.isDaxTxMode();
    }
    // Ended, unkeyed, the microphone is the input again, and nothing resumes.
    bool over()
    {
        QTest::qWaitFor([this] { return !sender->sending() && !keyed() && !audio.isDaxTxMode(); }, 5000);
        QTest::qWait(200);   // and stays so
        return !sender->sending() && !keyed() && !audio.isDaxTxMode() && backend->wire.count(QStringLiteral("key")) == 1;
    }
    QString state() const
    {
        return QStringLiteral("%1 sending=%2 dax=%3 notice=%4").arg(backend->wire.join(','))
            .arg(sender->sending()).arg(audio.isDaxTxMode()).arg(sender->notice());
    }
};

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("recording_sender_test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    {
        Bench b;
        const bool on = b.onAir();
        check(on && b.sender->notice() == QLatin1String("Transmitting a recording"), "a click keys and says so", b.state());
        b.sender->toggle();
        check(b.over(), "a second click ends it", b.state());
    }
    {
        Bench b;
        bool on = b.onAir();
        b.report([](SliceDelta& d) { d.frequency = 14.25; });
        on = on && b.sender->sending();
        b.report([](SliceDelta& d) { d.frequency = 7.1; });
        check(on && b.over() && b.sender->notice().contains(QLatin1String("band")), "another band ends it, tuning does not", b.state());
    }
    {
        Bench b;
        const bool on = b.onAir();
        b.report([](SliceDelta& d) { d.mode = QStringLiteral("LSB"); });
        check(on && b.over(), "another mode ends it, USB to LSB too", b.state());
    }
    {
        Bench b;
        const bool on = b.onAir();
        b.report([](SliceDelta& d) { d.txSlice = false; });
        check(on && b.over(), "another transmit slice ends it", b.state());
    }
    {
        Bench b;
        const bool on = b.onAir();
        emit b.radio.connectionStateChanged(false);
        check(on && b.over() && !b.sender->notice().isEmpty(), "a lost connection ends it and says so", b.state());
    }
    {
        Bench b;
        const bool on = b.onAir();
        b.radio.localTxController()->capture(TxController::Activity::Mox).stop();
        check(on && b.over(), "switching the lit MOX off ends it", b.state());
    }
    {
        Bench b;
        const bool on = b.onAir();
        const TxController::Input ptt = b.radio.localTxController()->capture(TxController::Activity::Mox);
        const bool accepted = ptt.start();
        QTest::qWait(400);
        check(on && accepted && !b.sender->sending() && !b.audio.isDaxTxMode() && b.keyed()
                  && !b.backend->wire.contains(QStringLiteral("unkey")),
              "the operator's PTT takes over without an unkey", b.state());
        ptt.stop();
        QTest::qWait(400);
        check(!b.keyed() && !b.sender->sending(), "and their release unkeys", b.state());
    }
    {
        Bench b;
        b.sender->toggle();   // before the radio is keyed
        const TxController::Input ptt = b.radio.localTxController()->capture(TxController::Activity::Mox);
        const bool accepted = ptt.start();
        QTest::qWait(400);
        check(accepted && !b.sender->sending() && !b.audio.isDaxTxMode() && b.keyed(),
              "PTT before the recording is on the air has the microphone", b.state());
        ptt.stop();
    }
    // PTT at the radio, which a Flex reports as an interlock source.
    {
        Bench b;
        const bool on = b.onAir();
        emit b.radio.ownedHardwarePttReported();
        check(on && b.over(), "PTT reported by the radio ends the recording", b.state());
    }
    {
        Bench b;
        const bool on = b.onAir();
        emit b.radio.sliceRemoved(0);
        check(on && b.over() && !b.sender->notice().isEmpty(), "closing the transmit slice ends it", b.state());
    }
    {
        Bench b;
        b.report([](SliceDelta& d) { d.frequency = 14.3495; });
        b.sender->toggle();
        check(!b.sender->sending() && !b.sender->notice().isEmpty(), "a filter past the band edge is refused, as for MOX", b.state());
    }
    // A hand-over that came before there was anything to hand over does not
    // reach the next message, whichever way that one is admitted.
    {
        Bench b;
        b.backend->hostModulates = false;
        b.radio.transmitModel().setDax(false);
        VoiceKeyerTxRoute& route = b.keyer->route();
        route.admitOperation();
        const TxController::Input ptt = b.radio.localTxController()->capture(TxController::Activity::Mox);
        (void)ptt.start();
        route.handOverToMicrophone();
        route.keyOff();
        const TxCoordinator::Producer device = b.radio.registerTxProducer(&b.monitor);
        const bool admitted = route.admitOperationFrom(device.request());
        route.claimAudioPath();
        route.releaseAudioPath();
        check(admitted && b.radio.transmitModel().daxOn(), "a hand-over does not reach a later message", b.state());
        ptt.stop();
    }
    // The microphone may feed the transmitter for as long as they hold PTT, as
    // MainWindow::wireTxAudioAuthority() licenses it.
    {
        Bench b;
        const TxCoordinator::Producer microphone = b.radio.registerTxProducer(&b.audio);
        TxCoordinator::Context media;
        QObject::connect(&b.radio, &RadioModel::localTransmitEngaged, &b.audio,
                         [&] { media = b.radio.captureTxMedia(microphone); });
        const auto licensed = [&] { return media.permitsDispatch(TxCoordinator::monotonicMs()); };
        const bool on = b.onAir();
        const TxController::Input ptt = b.radio.localTxController()->capture(TxController::Activity::Mox);
        (void)ptt.start();
        QTest::qWait(400);
        const bool talking = !b.sender->sending() && licensed();
        ptt.stop();
        QTest::qWait(400);
        check(on && talking && !licensed(), "their microphone is licensed from the takeover to the release", b.state());
    }
    // The radio's own keyer, bound but disabled: not in the way.
    {
        Bench b;
        DvkStatusObservation dvk;
        dvk.state = DvkStatusObservation::State::Disabled;
        b.radio.dvkModel().applyObservation(dvk);
        check(b.onAir(), "a disabled radio keyer does not block SEND", b.state());
        b.sender->stop();
        dvk.state = DvkStatusObservation::State::Playback;
        dvk.id = 1;
        b.radio.dvkModel().applyObservation(dvk);
        b.sender->toggle();
        check(!b.sender->sending() && !b.sender->notice().isEmpty(), "a playing one does", b.state());
    }
    {
        Bench b;
        const bool on = b.onAir();
        b.report([](SliceDelta& d) { d.mode = QStringLiteral("LSB"); });
        const bool said = !b.sender->notice().isEmpty();
        b.monitor.startRecording();
        check(on && said && b.sender->notice().isEmpty(), "the next recording clears the reason", b.state());
        b.monitor.stopRecording();
    }
    {
        Bench b;
        const bool on = b.onAir();
        QObject::connect(b.sender.get(), &RecordingSender::changed, b.sender.get(),
                         [&] { failures += b.sender ? 0 : 1; });
        b.sender.reset();   // the application closes
        QTest::qWait(200);
        check(on && !b.keyed() && !b.audio.isDaxTxMode(), "closing the application unkeys", b.backend->wire.join(','));
    }
    // A radio that modulates from its DAX stream: its flag must follow the
    // operator at once, and must not at any other end.
    for (const bool operatorKeys : {true, false}) {
        Bench b;
        b.backend->hostModulates = false;
        b.radio.transmitModel().setDax(false);
        VoiceKeyerTxRoute& route = b.keyer->route();
        route.admitOperation();
        route.claimAudioPath();
        const bool on = route.keyOn() && b.radio.transmitModel().daxOn();
        const TxController::Input ptt = b.radio.localTxController()->capture(TxController::Activity::Mox);
        if (operatorKeys) { (void)ptt.start(); }
        bool offWhileKeyed = false;
        QObject::connect(&b.radio.transmitModel(), &TransmitModel::micStateChanged, &b.audio,
                         [&] { offWhileKeyed |= b.keyed() && !b.radio.transmitModel().daxOn(); });
        route.handOverToMicrophone();
        route.keyOff();
        route.releaseAudioPath();
        check(on && b.keyed() == operatorKeys && !b.radio.transmitModel().daxOn() && offWhileKeyed == operatorKeys,
              operatorKeys ? "DAX goes off under the operator's PTT" : "without it the radio unkeys, and DAX stays on until then", b.state());
        ptt.stop();
    }

    std::printf("%d failed\n", failures);
    return failures ? 1 : 0;
}
