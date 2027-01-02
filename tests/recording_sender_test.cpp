// AetherTX's SEND (RFC #8355) through the real RadioModel, voice keyer route
// and transmitter: one click sends the recording once, and what stops it.
// Socket-free: the backend records the commands, and nothing is connected.
// Run: ./build/recording_sender_test

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientPuduMonitor.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/RadioCapabilities.h"
#include "core/backends/TransmitDelta.h"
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
    bool reportsPtt{false};
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps;
        caps.canTransmit = true;
        caps.hostModulates = hostModulates;
        if (reportsPtt) { caps.radioPttObservation.emplace(); }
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
    // The operator's PTT is an unkey: no microphone, however long it is held,
    // and the next press keys as usual. Before the radio is keyed, too.
    for (const bool keyedFirst : {true, false}) {
        Bench b;
        const TxCoordinator::Producer microphone = b.radio.registerTxProducer(&b.audio);
        TxCoordinator::Context media;
        QObject::connect(&b.radio, &RadioModel::localTransmitEngaged, &b.audio,
                         [&] { media = b.radio.captureTxMedia(microphone); });
        if (keyedFirst) { (void)b.onAir(); } else { b.sender->toggle(); }
        const bool was = b.sender->sending();
        const TxController::Input ptt = b.radio.localTxController()->capture(TxController::Activity::Mox);
        const bool accepted = ptt.start();
        QTest::qWaitFor([&] { return !b.keyed() && !b.audio.isDaxTxMode(); }, 5000);
        QTest::qWait(400);   // still held
        const bool quiet = !b.keyed() && !b.sender->sending() && !media.permitsDispatch(TxCoordinator::monotonicMs());
        ptt.stop();
        check(was && !accepted && quiet && b.backend->wire.count(QStringLiteral("key")) == (keyedFirst ? 1 : 0),
              keyedFirst ? "the operator's PTT unkeys" : "PTT before the radio is keyed ends it", b.state());
        const TxController::Input next = b.radio.localTxController()->capture(TxController::Activity::Mox);
        check(next.start() && b.keyed(), "the next press keys as usual", b.state());
        next.stop();
    }
    // PTT at the radio: a Flex reports it as an interlock source.
    {
        Bench b;
        const bool on = b.onAir();
        emit b.radio.ownedHardwarePttReported();
        check(on && b.over(), "PTT reported by the radio ends the recording", b.state());
    }
    {   // ... and an HL2 on its PTT line.
        Bench b;
        const bool on = b.onAir();
        TransmitDelta d;
        d.radioPtt = true;
        b.radio.applyBackendTransmitDeltaForTest(d);
        check(on && b.over(), "an HL2's PTT line ends it", b.state());
    }
    // Every other way to key goes by whose key it is, before SEND has keyed, too.
    for (const bool keyedFirst : {true, false}) {
        const QString when = keyedFirst ? QStringLiteral("on the air") : QStringLiteral("before it keyed");
        const int keys = keyedFirst ? 1 : 0;
        const auto begin = [&](Bench& b) {
            if (keyedFirst) { return b.onAir(); }
            b.sender->toggle();
            return b.sender->sending();
        };
        const auto quiet = [&](Bench& b) {
            QTest::qWaitFor([&] { return !b.sender->sending() && !b.keyed(); }, 5000);
            QTest::qWait(400);
            return !b.sender->sending() && !b.keyed() && !b.audio.isDaxTxMode()
                && b.backend->wire.count(QStringLiteral("key")) == keys;
        };
        {
            Bench b;
            const TxCoordinator::Producer cat = b.radio.registerTxProducer();
            const TxCoordinator::Request press = cat.request();
            const bool on = begin(b);
            const bool keyed = b.radio.setProducerTransmit(press, true, TransmitModel::PttSource::Cat);
            check(on && !keyed && quiet(b), qPrintable("CAT's PTT unkeys, " + when), b.state());
            const TxCoordinator::Request next = cat.request();
            check(b.radio.setProducerTransmit(next, true, TransmitModel::PttSource::Cat) && b.keyed(),
                  "CAT's next one keys", b.state());
            (void)b.radio.setProducerTransmit(next, false, TransmitModel::PttSource::Cat);
        }
        {
            Bench b;
            b.backend->reportsPtt = true;
            const bool on = begin(b);
            TransmitDelta d;
            d.radioPtt = true;
            b.radio.applyBackendTransmitDeltaForTest(d);
            check(on && quiet(b), qPrintable("the radio's PTT line unkeys, " + when), b.state());
        }
        {
            Bench b;
            int resynced = 0;
            const bool on = begin(b);
            QObject::connect(&b.radio.transmitModel(), &TransmitModel::moxChanged, &b.radio,
                             [&](bool mox) { resynced += mox ? 0 : 1; });
            b.radio.setTransmit(true);
            check(on && quiet(b) && resynced > 0, qPrintable("a MIDI MOX press unkeys and puts the button back, " + when), b.state());
        }
        {
            Bench b;
            const bool on = begin(b);
            b.radio.setTransmit(false);
            check(on && quiet(b), qPrintable("a MIDI MOX switched off ends it, " + when), b.state());
        }
        {   // A program with its own audio: refused, and the recording goes on.
            Bench b;
            const TxCoordinator::Producer program = b.radio.registerTxProducer();
            const bool on = begin(b);
            const bool keyed = b.radio.setProducerTransmit(program.request(), true, TransmitModel::PttSource::Dax)
                || b.radio.requestProducerPttOn(program.request(), TransmitModel::PttSource::Dax);
            const bool still = QTest::qWaitFor([&] { return b.keyed(); }, 5000) && b.sender->sending();
            b.sender->stop();
            check(on && !keyed && still && b.over(), qPrintable("a program's audio is not mixed in, " + when), b.state());
        }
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
    // Automation's SEND ends when its permission does.
    {
        Bench b;
        auto bridge = std::make_shared<TxController>(&b.radio);
        b.sender->toggleFrom(bridge->captureProgram(TxController::Activity::Mox).request());
        const bool on = QTest::qWaitFor([&] { return b.keyed(); }, 5000);
        bridge->invalidate();
        check(on && b.over(), "automation losing its permission unkeys", b.state());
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
    std::printf("%d failed\n", failures);
    return failures ? 1 : 0;
}
