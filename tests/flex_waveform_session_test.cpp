// FlexBackend::requestWaveformSession: the client-hosted waveform seam.
//
// The wire sequence is the one FlexWaveformTransport already sent when the GUI
// drove it directly; what is new is that FlexBackend owns it. So these pin the
// sequence through the seam, the refusal paths that keep anything malformed off
// the wire, and the lifetime rules: a reply that lands after the session closed,
// and a backend destroyed with a session open.

#include <QtTest>

#include "core/backends/WaveformSession.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/sim/SimBackend.h"

Q_DECLARE_METATYPE(AetherSDR::WaveformSessionRequest)

using namespace AetherSDR;

namespace {

const char* kCreateReply =
    "tx_stream_in_id=0X81000005 rx_stream_in_id=0X81000004 "
    "tx_stream_out_id=0X1000005 rx_stream_out_id=0X1000004 "
    "byte_stream_in_id=0X80100002 byte_stream_out_id=0X100002";

WaveformSpec rad2()
{
    WaveformSpec spec;
    spec.name = QStringLiteral("AetherRADEv2");
    spec.radioMode = QStringLiteral("RAD2");
    spec.underlyingMode = QStringLiteral("DIGU");
    spec.version = QStringLiteral("0.0.1");
    spec.rxFilterLowHz = 800;
    spec.rxFilterHighHz = 2200;
    spec.rxFilterDepth = 256;
    return spec;
}

WaveformSessionRequest open(const WaveformSpec& spec = rad2())
{
    return {WaveformSessionRequest::Action::Open, spec.name, spec, {}};
}

WaveformSessionRequest step(WaveformSessionRequest::Action action)
{
    return {action, rad2().name, {}, {}};
}

// Answers like the radio, or holds the create reply for the test to release.
struct FakeRadio {
    QStringList log;
    int creates() const { return int(log.filter(QStringLiteral("waveform create")).size()); }
    int removes() const { return int(log.filter(QStringLiteral("waveform remove")).size()); }
    int createCode = 0;
    bool holdCreate = false;
    FlexBackend::CommandReply heldCreate;
    QString refuseStep;  // the `waveform set` containing this is rejected

    std::function<bool(const QString&, FlexBackend::CommandReply)> sink()
    {
        return [this](const QString& command, FlexBackend::CommandReply reply) {
            log.append(command);
            if (!reply) { return true; }
            if (command.startsWith(QLatin1String("waveform create"))) {
                if (holdCreate) {
                    heldCreate = reply;
                } else {
                    reply(createCode, createCode == 0 ? QString::fromLatin1(kCreateReply) : QString());
                }
            } else if (!refuseStep.isEmpty() && command.contains(refuseStep)) {
                reply(0x50000016, {});
            } else {
                reply(0, {});
            }
            return true;
        };
    }
};

std::unique_ptr<FlexBackend> makeBackend(FakeRadio& radio)
{
    auto backend = std::make_unique<FlexBackend>();
    backend->setCommandSinkForTest(radio.sink());
    backend->setWaveformRadioAddressForTest(QHostAddress::LocalHost);
    backend->setWaveformCreateRetryForTest(0, 0);
    return backend;
}

QList<WaveformSessionEvent::Kind> kinds(const QSignalSpy& spy)
{
    QList<WaveformSessionEvent::Kind> out;
    for (const auto& args : spy) { out.append(args.at(0).value<WaveformSessionEvent>().kind); }
    return out;
}

} // namespace

class FlexWaveformSessionTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        qRegisterMetaType<WaveformSessionEvent>();
        qRegisterMetaType<WaveformRxBlock>();
    }

    void openSendsTheMeasuredSequence()
    {
        FakeRadio radio;
        auto backend = makeBackend(radio);
        QVERIFY(backend->capabilities().waveformHost.has_value());
        QSignalSpy events(backend.get(), &IRadioBackend::waveformSessionEvent);
        std::optional<RadioControlReply> answer;

        QCOMPARE(backend->requestWaveformSession(open(), [&](const RadioControlReply& r) { answer = r; }),
                 ReceiveDispatch::Dispatched);

        QVERIFY(answer && answer->kind == RadioControlReply::Kind::Accepted);
        QCOMPARE(kinds(events), QList<WaveformSessionEvent::Kind>{WaveformSessionEvent::Kind::Opened});
        // No `remove` first: the name may be another client's.
        QCOMPARE(radio.log.size(), 6);
        QCOMPARE(radio.log.at(0), QStringLiteral(
            "waveform create name=AetherRADEv2 mode=RAD2 underlying_mode=DIGU version=0.0.1"));
        QCOMPARE(radio.log.at(1), QStringLiteral("waveform set AetherRADEv2 tx=1"));
        QCOMPARE(radio.log.at(2), QStringLiteral("waveform set AetherRADEv2 rx_filter low_cut=800"));
        QCOMPARE(radio.log.at(3), QStringLiteral("waveform set AetherRADEv2 rx_filter high_cut=2200"));
        QCOMPARE(radio.log.at(4), QStringLiteral("waveform set AetherRADEv2 rx_filter depth=256"));
        QVERIFY(radio.log.at(5).startsWith(QStringLiteral("waveform set AetherRADEv2 udpport=")));
    }

    void refusesWhatMustNotReachTheWire_data()
    {
        QTest::addColumn<WaveformSessionRequest>("request");
        auto spaced = rad2();
        spaced.name = QStringLiteral("Aether RADE");
        auto lower = rad2();
        lower.radioMode = QStringLiteral("rad2");
        auto injected = rad2();
        injected.underlyingMode = QStringLiteral("DIGU\nradio reboot");
        auto filter = rad2();
        filter.rxFilterHighHz = 13000;  // past the 24 kHz stream's Nyquist
        auto same = rad2();
        same.underlyingMode = same.radioMode;
        QTest::newRow("name with a space") << open(spaced);
        QTest::newRow("lowercase mode") << open(lower);
        QTest::newRow("line break in a mode") << open(injected);
        QTest::newRow("filter past Nyquist") << open(filter);
        QTest::newRow("mode rides on itself") << open(same);
        auto mismatch = open();
        mismatch.name = QStringLiteral("Other");
        QTest::newRow("request names another spec") << mismatch;
    }
    void refusesWhatMustNotReachTheWire()
    {
        QFETCH(WaveformSessionRequest, request);
        FakeRadio radio;
        auto backend = makeBackend(radio);
        QCOMPARE(backend->requestWaveformSession(request), ReceiveDispatch::Unsupported);
        QVERIFY(radio.log.isEmpty());
    }

    void refusesAStaleFenceAndASecondOpen()
    {
        FakeRadio radio;
        auto backend = makeBackend(radio);
        QCOMPARE(backend->requestWaveformSession(open(), {}, [] { return false; }),
                 ReceiveDispatch::Unsupported);
        QVERIFY(radio.log.isEmpty());

        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        const int sent = radio.log.size();
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Unsupported);
        QCOMPARE(radio.log.size(), sent);
    }

    void stepsNeedAnOpenWaveform()
    {
        FakeRadio radio;
        auto backend = makeBackend(radio);
        QCOMPARE(backend->requestWaveformSession(step(WaveformSessionRequest::Action::BeginTx)),
                 ReceiveDispatch::Unsupported);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        WaveformSessionRequest other = step(WaveformSessionRequest::Action::BeginTx);
        other.name = QStringLiteral("Other");
        QCOMPARE(backend->requestWaveformSession(other), ReceiveDispatch::Unsupported);
    }

    void rejectedCreateFailsClosesAndAllowsARetry()
    {
        FakeRadio radio;
        radio.createCode = 0x50000016;
        auto backend = makeBackend(radio);
        QSignalSpy events(backend.get(), &IRadioBackend::waveformSessionEvent);
        std::optional<RadioControlReply> answer;

        QCOMPARE(backend->requestWaveformSession(open(), [&](const RadioControlReply& r) { answer = r; }),
                 ReceiveDispatch::Dispatched);
        QVERIFY(answer && answer->kind == RadioControlReply::Kind::Failed);
        QCOMPARE(kinds(events), (QList<WaveformSessionEvent::Kind>{
            WaveformSessionEvent::Kind::Failed, WaveformSessionEvent::Kind::Closed}));
        QVERIFY2(radio.removes() == 0, "removed a waveform that belongs to another client");

        radio.createCode = 0;
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
    }

    // After a dropped connection the radio may still hold our old registration.
    void aRefusedNameIsRetriedUntilItIsFree()
    {
        FakeRadio radio;
        radio.createCode = 0x50000016;
        auto backend = makeBackend(radio);
        backend->setWaveformCreateRetryForTest(1000, 1);
        QSignalSpy events(backend.get(), &IRadioBackend::waveformSessionEvent);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        QTRY_VERIFY(radio.creates() >= 3);
        QCOMPARE(events.count(), 0);

        radio.createCode = 0;
        QTRY_COMPARE(kinds(events),
                     QList<WaveformSessionEvent::Kind>{WaveformSessionEvent::Kind::Opened});
        QCOMPARE(radio.removes(), 0);
    }

    void retriesRunOut()
    {
        FakeRadio radio;
        radio.createCode = 0x50000016;
        auto backend = makeBackend(radio);
        backend->setWaveformCreateRetryForTest(2, 1);
        std::optional<RadioControlReply> answer;
        QCOMPARE(backend->requestWaveformSession(open(), [&](const RadioControlReply& r) { answer = r; }),
                 ReceiveDispatch::Dispatched);
        QTRY_VERIFY(answer.has_value());
        QCOMPARE(answer->kind, RadioControlReply::Kind::Failed);
        QVERIFY(answer->message.contains(QStringLiteral("0x50000016")));
        QCOMPARE(radio.creates(), 3);
        QCOMPARE(radio.removes(), 0);
    }

    void closingStopsTheRetries()
    {
        FakeRadio radio;
        radio.createCode = 0x50000016;
        auto backend = makeBackend(radio);
        backend->setWaveformCreateRetryForTest(1000, 1);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        QTRY_VERIFY(radio.creates() >= 2);
        QCOMPARE(backend->requestWaveformSession(step(WaveformSessionRequest::Action::Close)),
                 ReceiveDispatch::Dispatched);
        const int sent = radio.creates();
        QTest::qWait(50);
        QCOMPARE(radio.creates(), sent);
        QCOMPARE(radio.removes(), 0);
    }

    // Left behind, it would refuse our own next attempt.
    void aHalfFinishedRegistrationIsTakenBack()
    {
        FakeRadio radio;
        radio.refuseStep = QStringLiteral("rx_filter depth");
        auto backend = makeBackend(radio);
        QSignalSpy events(backend.get(), &IRadioBackend::waveformSessionEvent);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        QCOMPARE(kinds(events), (QList<WaveformSessionEvent::Kind>{
            WaveformSessionEvent::Kind::Failed, WaveformSessionEvent::Kind::Closed}));
        QCOMPARE(radio.removes(), 1);
    }

    void closeUnregistersAndReportsClosed()
    {
        FakeRadio radio;
        auto backend = makeBackend(radio);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        QSignalSpy events(backend.get(), &IRadioBackend::waveformSessionEvent);
        radio.log.clear();

        QCOMPARE(backend->requestWaveformSession(step(WaveformSessionRequest::Action::Close)),
                 ReceiveDispatch::Dispatched);
        QCOMPARE(radio.log, QStringList{QStringLiteral("waveform remove AetherRADEv2")});
        QVERIFY(kinds(events).contains(WaveformSessionEvent::Kind::Closed));
        QCOMPARE(kinds(events).last(), WaveformSessionEvent::Kind::Closed);
    }

    // Rule 6 of the seam: Closed is the last thing a waveform reports, and whoever hosts it
    // hears that before it hears that the radio is gone.
    void aRadioDisconnectClosesTheWaveformFirst()
    {
        FakeRadio radio;
        auto backend = makeBackend(radio);
        QSignalSpy connected(backend.get(), &IRadioBackend::connected);
        RadioConnectRequest request;
        request.serial = SimBackend::demoSerial();
        backend->connectRadio(request);
        QTRY_COMPARE(connected.count(), 1);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);

        QStringList order;
        connect(backend.get(), &IRadioBackend::waveformSessionEvent, this,
                [&order](const WaveformSessionEvent& event) {
                    order.append(event.kind == WaveformSessionEvent::Kind::Closed
                                     ? event.name + QStringLiteral(" closed: ") + event.message
                                     : QStringLiteral("other event"));
                });
        connect(backend.get(), &IRadioBackend::disconnected, this,
                [&order] { order.append(QStringLiteral("disconnected")); });
        radio.log.clear();
        backend->disconnectRadio();
        QTRY_VERIFY(order.contains(QStringLiteral("disconnected")));
        QCOMPARE(order, (QStringList{QStringLiteral("AetherRADEv2 closed: radio disconnected"),
                                     QStringLiteral("disconnected")}));
        QCOMPARE(radio.log.filter(QStringLiteral("waveform remove AetherRADEv2")).size(), 1);
    }

    void txStepsReportStateAndReadyToUnkey()
    {
        using Action = WaveformSessionRequest::Action;
        FakeRadio radio;
        auto backend = makeBackend(radio);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        QSignalSpy events(backend.get(), &IRadioBackend::waveformSessionEvent);

        QCOMPARE(backend->requestWaveformSession(step(Action::BeginTx)), ReceiveDispatch::Dispatched);
        QCOMPARE(backend->requestWaveformSession(step(Action::EndTx)), ReceiveDispatch::Dispatched);
        QCOMPARE(backend->requestWaveformSession(step(Action::TailComplete)), ReceiveDispatch::Dispatched);

        QList<WaveformTxState> states;
        bool readyAfterIdle = false;
        for (const auto& args : events) {
            const auto event = args.at(0).value<WaveformSessionEvent>();
            if (event.kind == WaveformSessionEvent::Kind::TxStateChanged) { states.append(event.txState); }
            if (event.kind == WaveformSessionEvent::Kind::ReadyToUnkey) {
                readyAfterIdle = !states.isEmpty() && states.last() == WaveformTxState::Idle;
            }
        }
        QCOMPARE(states, (QList<WaveformTxState>{WaveformTxState::Voice, WaveformTxState::Draining,
                                                 WaveformTxState::Idle}));
        QVERIFY(readyAfterIdle);
    }

    void aReplyAfterCloseLandsNowhere_data()
    {
        QTest::addColumn<int>("code");
        QTest::addColumn<int>("removes");
        QTest::newRow("the name became ours") << 0 << 1;
        QTest::newRow("the name is another client's") << 0x50000016 << 0;
    }
    void aReplyAfterCloseLandsNowhere()
    {
        QFETCH(int, code);
        QFETCH(int, removes);
        FakeRadio radio;
        radio.holdCreate = true;
        auto backend = makeBackend(radio);
        QSignalSpy events(backend.get(), &IRadioBackend::waveformSessionEvent);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        QVERIFY(radio.heldCreate);

        QCOMPARE(backend->requestWaveformSession(step(WaveformSessionRequest::Action::Close)),
                 ReceiveDispatch::Dispatched);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(radio.removes(), 0);  // not known yet whose the name is
        radio.heldCreate(code, code == 0 ? QString::fromLatin1(kCreateReply) : QString());
        QCOMPARE(radio.removes(), removes);

        QVERIFY(!kinds(events).contains(WaveformSessionEvent::Kind::Opened));
    }

    void aReplyAfterTheBackendIsGoneIsIgnored()
    {
        FakeRadio radio;
        radio.holdCreate = true;
        auto backend = makeBackend(radio);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        backend.reset();
        radio.heldCreate(0, QString::fromLatin1(kCreateReply));
        QCOMPARE(radio.removes(), 0);  // nothing left to send it through
    }

    void destroyingTheBackendUnregistersSilently()
    {
        FakeRadio radio;
        auto backend = makeBackend(radio);
        QCOMPARE(backend->requestWaveformSession(open()), ReceiveDispatch::Dispatched);
        QSignalSpy events(backend.get(), &IRadioBackend::waveformSessionEvent);
        radio.log.clear();

        backend.reset();
        QCOMPARE(radio.log, QStringList{QStringLiteral("waveform remove AetherRADEv2")});
        QCOMPARE(events.count(), 0);
    }
};

QTEST_MAIN(FlexWaveformSessionTest)
#include "flex_waveform_session_test.moc"
