// Regression guard for the RADE V2 transport, and above all for §7.1 T3.
//
// T1: there is no free-running transmit clock anywhere in the system — the only
//     timebase is inbound `tx_stream_in`.
// T2: that stream is started AND STOPPED by the radio, at key and unkey.
// T3: therefore the ~120 ms EOO tail cannot go out on the normal path. By the
//     time it is due, nothing is driving the pump. Holding PTT longer does not
//     help; the radio is not asking us for anything.
//
// ─── Why this file is written the way it is ────────────────────────────────
// A test that keys, waits out the tail duration, and unkeys PASSES WITH THE
// ENTIRE DRAIN MECHANISM DELETED — because while PTT is held the real clock is
// still running, so ticks keep arriving and nothing looks wrong. That is the
// exact shape of the bug T3 warns about, reproduced in the test that was
// supposed to catch it.
//
// So the assertions here are specifically that ticks continue while INBOUND HAS
// STOPPED, and `tailIsNotDrivenByInbound` proves the ticks were synthesized by
// checking the stream received no datagrams at all during the drain. That is
// the difference between testing the tail and testing the transmitter.

#include <algorithm>
#include <vector>

#include <QNetworkDatagram>
#include <QSignalSpy>
#include <QUdpSocket>
#include <QtEndian>
#include <QtTest>

#include "core/backends/flex/FlexWaveformRxPacer.h"
#include "core/backends/flex/FlexWaveformSilenceGate.h"
#include "core/backends/flex/FlexWaveformStream.h"
#include "core/backends/flex/FlexWaveformTransport.h"

using AetherSDR::FlexWaveformProvider;
using AetherSDR::FlexWaveformRxPacer;
using AetherSDR::FlexWaveformSilenceGate;
using AetherSDR::FlexWaveformStream;
using AetherSDR::FlexWaveformTransport;

namespace {

// Verbatim from the live FLEX-8400 (fw 4.2.20.41343).
const char* kCreateReply =
    "tx_stream_in_id=0X81000005 rx_stream_in_id=0X81000004 "
    "tx_stream_out_id=0X1000005 rx_stream_out_id=0X1000004 "
    "byte_stream_in_id=0X80100002 byte_stream_out_id=0X100002";

constexpr quint32 kTxStreamIn = 0x81000005u;
constexpr quint32 kRxStreamIn = 0x81000004u;

AetherSDR::WaveformSpec testSpec() {
    AetherSDR::WaveformSpec spec;
    spec.name = QStringLiteral("AetherRADEv2");
    spec.radioMode = QStringLiteral("RAD2");
    spec.underlyingMode = QStringLiteral("DIGU");
    spec.version = QStringLiteral("0.0.1");
    spec.rxFilterLowHz = 800;
    spec.rxFilterHighHz = 2200;
    spec.rxFilterDepth = 256;
    return spec;
}

// A command sink that answers like the radio: the create reply above, code 0
// for everything else. Records what was asked, so ordering can be checked.
FlexWaveformProvider::CommandSink makeSink(QStringList* log) {
    return [log](const QString& cmd, FlexWaveformProvider::ReplyFn reply) {
        if (log) log->append(cmd);
        if (!reply) return;
        if (cmd.startsWith(QLatin1String("waveform create")))
            reply(0, QString::fromLatin1(kCreateReply));
        else
            reply(0, QString());
    };
}

// One tx_stream_in datagram, as the radio would send it: type 3, 128 samples.
QByteArray txClockDatagram(int count, quint32 streamId = kTxStreamIn) {
    QByteArray d;
    d.resize(28 + 128 * 8);
    d.fill('\0');
    char* p = d.data();
    const quint32 word0 = 0x30000000u | (static_cast<quint32>(count & 0x0F) << 16);
    qToBigEndian(word0, p);
    qToBigEndian(streamId, p + 4);
    qToBigEndian(quint32(0x001C2Du), p + 8);
    qToBigEndian(quint32(FlexWaveformStream::kPccIfNarrow), p + 12);
    return d;
}

// A block as the codec hands it over, counting up from `from` so any sample
// lost, repeated or moved shows.
std::vector<float> ramp(int from, int count) {
    std::vector<float> v;
    for (int i = 0; i < count; ++i) v.push_back(static_cast<float>(from + i));
    return v;
}

}  // namespace

class FlexWaveformTransportTest : public QObject {
    Q_OBJECT

private slots:
    void bindsBeforeRegisteringAndUdpPortIsLast();
    void wiresOnlyInboundStreamIds();
    void realClockDrivesTicksWhileKeyed();
    void tailIsEmittedAfterInboundStops();   // §7.1 T3 — the load-bearing one
    void tailIsNotDrivenByInbound();         // proves the above is real
    void tailTimeoutReleasesPtt();
    void tailTimeoutHoldsWhileTheRadioClocks();
    void onlyTheRadioClocksWhileItClocks();
    void cancelReleasesPttAndStopsEmitting();// §7.1 T8
    void unkeyWithoutKeyStillAnswers();
    void ignoresTxClockFromAnotherHost();    // Principle VII
    void pacerKeepsBurstyAudioWhole();
    void pacerRefillsAfterRunningDry();
    void pacerPlaysAudioTooShortToFillIt();
    void pacerDropsTheOldestWhenTooFarBehind();
    void pausesBecomeTrueSilence();
    void theGateLeavesSpeechAlone();
    void theGateDoesNotClick();
    void whatTheRadioGetsIsGated();
    void steadySendsOnePacketPerPacketReceived();
    void everyOverStartsWithAReserve();
};

void FlexWaveformTransportTest::bindsBeforeRegisteringAndUdpPortIsLast() {
    QStringList log;
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(&log));
    QSignalSpy readySpy(&t, &FlexWaveformTransport::ready);

    QVERIFY(t.start(testSpec(), 0));
    QCOMPARE(readySpy.count(), 1);

    // §7.1 R1 — the port must exist before registration, because `udpport` is
    // the LAST thing sent. That ordering is why the provider and the stream are
    // separate objects.
    const quint16 port = t.stream()->boundPort();
    QVERIFY(port != 0);

    // Note: QStringList::indexOf(QRegularExpression) matches the WHOLE string,
    // not a substring, so find by predicate instead.
    const auto findFirst = [&log](const QString& needle) {
        for (int i = 0; i < log.size(); ++i)
            if (log.at(i).contains(needle)) return i;
        return -1;
    };
    const int createAt = findFirst(QStringLiteral("waveform create"));
    const int udpAt    = findFirst(QStringLiteral("udpport="));
    QVERIFY(createAt >= 0);
    QVERIFY(udpAt >= 0);
    QVERIFY2(udpAt > createAt, "udpport must follow create");
    QCOMPARE(udpAt, log.size() - 1);          // and be last
    QVERIFY(log.last().contains(QString::number(port)));

    // §7.1 R4 — tx_filter is accepted and ignored, so it is never sent.
    for (const QString& c : log)
        QVERIFY2(!c.contains(QLatin1String("tx_filter")),
                 "tx_filter is accepted-and-ignored (§7.1 R4); sending it implies "
                 "a control we do not have");
}

void FlexWaveformTransportTest::wiresOnlyInboundStreamIds() {
    // §7.1 E1 — emit on the INBOUND ids; the *_out ids are measured silent.
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));

    QCOMPARE(t.stream()->rxStreamId(), 0x81000004u);
    QCOMPARE(t.stream()->txStreamId(), kTxStreamIn);
    // Both carry the inbound high bit; neither is an *_out value.
    QVERIFY(t.stream()->rxStreamId() & 0x80000000u);
    QVERIFY(t.stream()->txStreamId() & 0x80000000u);
    QVERIFY(t.stream()->rxStreamId() != 0x01000004u);
    QVERIFY(t.stream()->txStreamId() != 0x01000005u);
}

void FlexWaveformTransportTest::realClockDrivesTicksWhileKeyed() {
    // §7.1 T1 — inbound tx_stream_in is the clock. Establishes the positive
    // control: without this, a null result in the T3 tests would say nothing.
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));
    const quint16 port = t.stream()->boundPort();

    QSignalSpy tickSpy(&t, &FlexWaveformTransport::txClockTick);
    t.beginTx();
    QCOMPARE(t.txState(), FlexWaveformTransport::TxState::Voice);

    QUdpSocket radio;
    for (int i = 0; i < 5; ++i)
        radio.writeDatagram(txClockDatagram(i), QHostAddress::LocalHost, port);
    QTRY_COMPARE(tickSpy.count(), 5);

    // Real ticks are flagged as such — the codec has to be able to tell a voice
    // frame from a synthesized tail tick.
    for (const auto& args : tickSpy) {
        QCOMPARE(args.at(0).toInt(), 128);
        QCOMPARE(args.at(1).toBool(), false);
    }
}

void FlexWaveformTransportTest::tailIsEmittedAfterInboundStops() {
    // ─────────────────────────────────────────────────────────────────────
    // §7.1 T3. The whole point of the transport.
    //
    // Key, let the radio drive a few frames, then STOP SENDING ENTIRELY — which
    // is what the radio does at unkey (T2) — and unkey. The tail must still be
    // clocked out. If the drain mechanism is missing, tick production stops
    // dead here and this fails.
    // ─────────────────────────────────────────────────────────────────────
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));
    const quint16 port = t.stream()->boundPort();

    QUdpSocket radio;
    t.beginTx();
    for (int i = 0; i < 4; ++i)
        radio.writeDatagram(txClockDatagram(i), QHostAddress::LocalHost, port);

    QSignalSpy tickSpy(&t, &FlexWaveformTransport::txClockTick);
    QTRY_COMPARE(tickSpy.count(), 4);
    tickSpy.clear();

    // From here the radio sends NOTHING. Only the transport can produce ticks.
    QSignalSpy unkeySpy(&t, &FlexWaveformTransport::readyToUnkey);
    t.requestEndTx();
    QCOMPARE(t.txState(), FlexWaveformTransport::TxState::Draining);

    // The EOO is ~120 ms at 128 samples / 24 kHz ≈ 5.33 ms per tick, so ~22
    // ticks. Assert a clear majority of that rather than an exact count, since
    // timer granularity is not the thing under test.
    QTRY_VERIFY_WITH_TIMEOUT(tickSpy.count() >= 15, 400);
    QVERIFY2(tickSpy.count() > 0,
             "no ticks after inbound stopped — the EOO tail would be silently "
             "truncated (§7.1 T3); holding PTT alone emits nothing");

    // Every one of them must be flagged synthesized.
    for (const auto& args : tickSpy)
        QCOMPARE(args.at(1).toBool(), true);

    // And the codec ending the tail must release PTT.
    QCOMPARE(unkeySpy.count(), 0);
    t.notifyTxTailComplete();
    QCOMPARE(unkeySpy.count(), 1);
    QCOMPARE(t.txState(), FlexWaveformTransport::TxState::Idle);
}

void FlexWaveformTransportTest::tailIsNotDrivenByInbound() {
    // Proves the previous test is not measuring the transmitter.
    //
    // The naive version of that test keeps PTT held and therefore keeps the
    // REAL clock running, so it passes with the drain mechanism deleted. Here
    // we assert the stream received no datagrams whatsoever during the drain —
    // so every tick counted above was necessarily synthesized.
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));

    t.beginTx();
    const quint64 datagramsAtUnkey = t.stream()->stats().datagrams;

    QSignalSpy tickSpy(&t, &FlexWaveformTransport::txClockTick);
    t.requestEndTx();
    QTRY_VERIFY_WITH_TIMEOUT(tickSpy.count() >= 10, 400);

    QCOMPARE(t.stream()->stats().datagrams, datagramsAtUnkey);
    QVERIFY2(tickSpy.count() >= 10,
             "ticks must come from the drain timer, with zero inbound packets");
}

void FlexWaveformTransportTest::tailTimeoutReleasesPtt() {
    // Safety backstop. A codec that never reports completion must not hold the
    // transmitter keyed: a truncated EOO is a decode problem, a stuck carrier
    // is an interference problem.
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));
    t.setTailTimeoutMs(60);

    QSignalSpy unkeySpy(&t, &FlexWaveformTransport::readyToUnkey);
    t.beginTx();
    t.requestEndTx();

    // notifyTxTailComplete() is deliberately never called.
    QTRY_VERIFY_WITH_TIMEOUT(unkeySpy.count() == 1, 1000);
    QCOMPARE(t.txState(), FlexWaveformTransport::TxState::Idle);
}

// PTT is held through the tail, so the radio keeps sending its clock: this, not
// silence, is the normal drain. Each packet restarts our pacing and must not
// restart the timeout.
void FlexWaveformTransportTest::tailTimeoutHoldsWhileTheRadioClocks() {
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));
    t.setRadioAddress(QHostAddress::LocalHost);
    t.setTailTimeoutMs(100);

    QUdpSocket radio;
    int count = 0;
    QTimer clock;
    clock.setTimerType(Qt::PreciseTimer);
    connect(&clock, &QTimer::timeout, this, [&] {
        radio.writeDatagram(txClockDatagram(count++), QHostAddress::LocalHost,
                            t.stream()->boundPort());
    });
    QSignalSpy unkeySpy(&t, &FlexWaveformTransport::readyToUnkey);
    t.beginTx();
    clock.start(5);
    QTRY_VERIFY(t.stream()->stats().datagrams > 3);
    t.requestEndTx();
    QTRY_VERIFY_WITH_TIMEOUT(unkeySpy.count() == 1, 1000);
    QVERIFY(clock.isActive());

    // The radio stays keyed for as long as it is answered, so after the time-out it
    // may neither reach the codec nor get what the codec had already produced.
    QSignalSpy tickSpy(&t, &FlexWaveformTransport::txClockTick);
    const quint64 emitted = t.stream()->stats().emitted;
    const auto datagrams = t.stream()->stats().datagrams;
    t.submitModulatedAudio(std::vector<float>(256, 0.1f));
    QTRY_VERIFY(t.stream()->stats().datagrams > datagrams + 5);
    QCOMPARE(tickSpy.count(), 0);
    QCOMPARE(quint64(t.stream()->stats().emitted), emitted);

    // The next over is answered again.
    t.beginTx();
    QTRY_VERIFY(tickSpy.count() > 0);
    t.submitModulatedAudio(std::vector<float>(256, 0.1f));
    QVERIFY(quint64(t.stream()->stats().emitted) > emitted);
}

// A synthesized tick on top of each real one would clock the tail out faster
// than the radio plays it.
void FlexWaveformTransportTest::onlyTheRadioClocksWhileItClocks() {
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));
    t.setRadioAddress(QHostAddress::LocalHost);
    t.setTailTimeoutMs(5000);

    QUdpSocket radio;
    int count = 0;
    QTimer clock;
    clock.setTimerType(Qt::PreciseTimer);
    connect(&clock, &QTimer::timeout, this, [&] {
        radio.writeDatagram(txClockDatagram(count++), QHostAddress::LocalHost,
                            t.stream()->boundPort());
    });
    t.beginTx();
    clock.start(8);  // late against the 5.3 ms period, but not stopped
    QTRY_VERIFY(t.stream()->stats().datagrams > 3);

    int synthesized = 0;
    connect(&t, &FlexWaveformTransport::txClockTick, this,
            [&synthesized](int, bool s) { synthesized += s ? 1 : 0; });
    t.requestEndTx();
    QTest::qWait(250);
    QVERIFY2(synthesized <= 10, qPrintable(QString::number(synthesized)));

    clock.stop();
    const int before = synthesized;
    QTRY_VERIFY(synthesized > before + 20);
}

void FlexWaveformTransportTest::cancelReleasesPttAndStopsEmitting() {
    // §7.1 T8 — TX_FAULT / TIMEOUT / STUCK_INPUT all drive to CANCEL. A cancel
    // does not try to flush a tail: the chain is already wrong. But PTT is
    // still held on our say-so, so it must be released on this path too.
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));
    t.setRadioAddress(QHostAddress::LocalHost);

    QSignalSpy cancelSpy(&t, &FlexWaveformTransport::txCancelled);
    QSignalSpy unkeySpy(&t, &FlexWaveformTransport::readyToUnkey);

    t.beginTx();
    t.requestEndTx();
    QCOMPARE(t.txState(), FlexWaveformTransport::TxState::Draining);

    t.cancelTx(QStringLiteral("STUCK_INPUT"));
    QCOMPARE(cancelSpy.count(), 1);
    QCOMPARE(cancelSpy.first().at(0).toString(), QStringLiteral("STUCK_INPUT"));
    QCOMPARE(unkeySpy.count(), 1);

    // Drain must have stopped: no further ticks.
    QSignalSpy tickSpy(&t, &FlexWaveformTransport::txClockTick);
    QTest::qWait(60);
    QCOMPARE(tickSpy.count(), 0);
}

void FlexWaveformTransportTest::unkeyWithoutKeyStillAnswers() {
    // The caller's contract is "wait for readyToUnkey() before dropping PTT".
    // That has to hold on every path, including the uninteresting one, or a
    // caller that waits will hang.
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));

    QSignalSpy unkeySpy(&t, &FlexWaveformTransport::readyToUnkey);
    t.requestEndTx();
    QCOMPARE(unkeySpy.count(), 1);
    QCOMPARE(t.txState(), FlexWaveformTransport::TxState::Idle);
}

void FlexWaveformTransportTest::ignoresTxClockFromAnotherHost() {
    // The port is bound on every interface and a stream id is not a secret, so
    // the sender address is what keeps another host from driving the transmit
    // clock. The second half is the control: the same packets, from the radio's
    // address, do tick.
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    QVERIFY(t.start(testSpec(), 0));
    const quint16 port = t.stream()->boundPort();
    QSignalSpy tickSpy(&t, &FlexWaveformTransport::txClockTick);
    t.beginTx();

    t.setRadioAddress(QHostAddress(QStringLiteral("192.0.2.1")));  // TEST-NET-1
    QUdpSocket other;
    for (int i = 0; i < 3; ++i)
        other.writeDatagram(txClockDatagram(i), QHostAddress::LocalHost, port);
    QTRY_COMPARE(t.stream()->stats().foreignSender, quint64(3));
    QCOMPARE(tickSpy.count(), 0);

    t.setRadioAddress(QHostAddress::LocalHost);
    for (int i = 3; i < 5; ++i)
        other.writeDatagram(txClockDatagram(i), QHostAddress::LocalHost, port);
    QTRY_COMPARE(tickSpy.count(), 2);
}

// 960 samples every 7.5 packets, the shape the codec produces: once playing, the
// output is the input with nothing missing and no silence in it.
void FlexWaveformTransportTest::pacerKeepsBurstyAudioWhole() {
    FlexWaveformRxPacer pacer;
    std::vector<float> heard;
    int decoded = 1;
    int owed = 0;
    for (int packet = 0; packet < 300; ++packet) {
        owed += 128;
        if (owed >= 960) {
            owed -= 960;
            pacer.push(ramp(decoded, 960));
            decoded += 960;
        }
        const auto out = pacer.pull(128);
        QCOMPARE(out.size(), std::size_t(128));
        heard.insert(heard.end(), out.begin(), out.end());
    }
    const auto first = std::find_if(heard.begin(), heard.end(), [](float s) { return s != 0.0f; });
    const std::vector<float> played(first, heard.end());
    // Two 40 ms blocks to fill it, so sound starts within 100 ms.
    QVERIFY(first - heard.begin() <= 2400);
    QCOMPARE(played, ramp(1, static_cast<int>(played.size())));
    QCOMPARE(pacer.stats().underruns, std::size_t(0));
}

void FlexWaveformTransportTest::pacerRefillsAfterRunningDry() {
    FlexWaveformRxPacer pacer;
    pacer.push(ramp(1, 1440 + 40));
    for (int i = 0; i < 11; ++i) pacer.pull(128);
    // 72 left: they still play, then silence.
    const auto last = pacer.pull(128);
    QCOMPARE(last[71], 1480.0f);
    QCOMPARE(last[72], 0.0f);
    QCOMPARE(pacer.stats().underruns, std::size_t(1));
    // One more block is not enough to start again; two are.
    pacer.push(ramp(1, 960));
    QCOMPARE(pacer.pull(128)[0], 0.0f);
    pacer.push(ramp(961, 960));
    QCOMPARE(pacer.pull(128), ramp(1, 128));
}

void FlexWaveformTransportTest::pacerPlaysAudioTooShortToFillIt() {
    FlexWaveformRxPacer pacer;
    pacer.push(ramp(1, 960));
    int silent = 0;
    while (silent < 100 && pacer.pull(128)[0] == 0.0f) ++silent;
    QCOMPARE(silent, 29);
}

void FlexWaveformTransportTest::pacerDropsTheOldestWhenTooFarBehind() {
    FlexWaveformRxPacer pacer;
    pacer.push(ramp(1, 6000));
    QCOMPARE(pacer.depth(), std::size_t(6000));
    pacer.push(ramp(6001, 1));
    QCOMPARE(pacer.depth(), std::size_t(1440));
    QCOMPARE(pacer.stats().droppedSamples, std::size_t(4561));
    QCOMPARE(pacer.pull(1)[0], 4562.0f);
}

// -100 dBFS is what the codec leaves in a pause.
void FlexWaveformTransportTest::pausesBecomeTrueSilence() {
    const std::vector<float> speech(128, 0.1f), residue(128, 1.0e-5f), silence(128, 0.0f);
    FlexWaveformSilenceGate gate;
    QCOMPARE(gate.process(residue), silence);  // closed until there is speech
    gate.process(speech);
    // Held for 20 ms, faded out over one block, then nothing at all.
    for (int i = 0; i < 4; ++i) QCOMPARE(gate.process(residue), residue);
    const auto fade = gate.process(residue);
    QVERIFY(fade.front() > 0.9e-5f);
    QCOMPARE(fade.back(), 0.0f);
    for (int i = 0; i < 50; ++i) QCOMPARE(gate.process(residue), silence);
}

void FlexWaveformTransportTest::theGateLeavesSpeechAlone() {
    // -70 dBFS: a quiet word ending, above the threshold.
    const std::vector<float> loud(128, 0.1f), faint(128, 3.2e-4f), residue(128, 1.0e-5f);
    FlexWaveformSilenceGate gate;
    gate.process(loud);
    for (int i = 0; i < 50; ++i) QCOMPARE(gate.process(faint), faint);
    // A dip shorter than the hold does not close it, however often it happens.
    for (int i = 0; i < 20; ++i) {
        for (int k = 0; k < 4; ++k) QCOMPARE(gate.process(residue), residue);
        QCOMPARE(gate.process(loud), loud);
    }
}

void FlexWaveformTransportTest::theGateDoesNotClick() {
    const std::vector<float> loud(128, 0.1f);
    FlexWaveformSilenceGate gate;
    const auto first = gate.process(loud);
    QCOMPARE(first[0], 0.0f);
    for (std::size_t i = 1; i < first.size(); ++i) QVERIFY(first[i] - first[i - 1] < 0.004f);
    // Full level again within the ramp, so the word's start is kept.
    QCOMPARE(first[32], 0.1f);
}

void FlexWaveformTransportTest::steadySendsOnePacketPerPacketReceived() {
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    t.setRadioAddress(QHostAddress::LocalHost);
    t.stream()->setSettleMs(0);
    QVERIFY(t.start(testSpec(), 0));

    // Decoded audio alone sends nothing: it waits for the radio's clock.
    for (int i = 0; i < 20; ++i) t.submitDecodedAudio(std::vector<float>(128, 0.1f));
    QCOMPARE(t.stream()->stats().emitted, quint64(0));

    QUdpSocket radio;
    for (int i = 0; i < 5; ++i)
        radio.writeDatagram(txClockDatagram(i, kRxStreamIn), QHostAddress::LocalHost,
                            t.stream()->boundPort());
    QTRY_COMPARE(t.stream()->stats().accepted, quint64(5));
    QCOMPARE(t.stream()->stats().emitted, quint64(5));
}

// Read off the wire, so it covers the gate, the pacer and the order they run in.
void FlexWaveformTransportTest::whatTheRadioGetsIsGated() {
    QUdpSocket radio;
    if (!radio.bind(QHostAddress::LocalHost, FlexWaveformStream::kVitaOutPort))
        QSKIP("UDP port 4991 is in use on this machine");
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    t.setRadioAddress(QHostAddress::LocalHost);
    t.stream()->setSettleMs(0);
    QVERIFY(t.start(testSpec(), 0));

    // A pause as the codec leaves it, then speech: 12 packets of each.
    for (int i = 0; i < 12; ++i) t.submitDecodedAudio(std::vector<float>(128, 1.0e-5f));
    for (int i = 0; i < 12; ++i) t.submitDecodedAudio(std::vector<float>(128, 0.1f));
    int silent = 0;
    int loud = 0;
    for (int i = 0; i < 24; ++i) {
        radio.writeDatagram(txClockDatagram(i, kRxStreamIn), QHostAddress::LocalHost,
                            t.stream()->boundPort());
        QTRY_VERIFY(radio.hasPendingDatagrams());
        const QByteArray payload = radio.receiveDatagram().data().mid(28);
        QCOMPARE(payload.size(), 128 * 8);
        if (payload.count('\0') == payload.size()) ++silent; else ++loud;
    }
    QCOMPARE(silent, 12);
    QCOMPARE(loud, 12);
}

// Read off the wire: the reserve goes out once per over, ahead of the first answer,
// and nothing goes out before the radio asks.
void FlexWaveformTransportTest::everyOverStartsWithAReserve() {
    QUdpSocket radio;
    if (!radio.bind(QHostAddress::LocalHost, FlexWaveformStream::kVitaOutPort))
        QSKIP("UDP port 4991 is in use on this machine");
    FlexWaveformTransport t;
    t.setCommandSink(makeSink(nullptr));
    t.setRadioAddress(QHostAddress::LocalHost);
    QVERIFY(t.start(testSpec(), 0));
    connect(&t, &FlexWaveformTransport::txClockTick, &t,
            [&t] { t.submitModulatedAudio(std::vector<float>(128, 0.1f)); });

    for (int over = 0; over < 2; ++over) {
        const quint64 before = t.stream()->stats().emitted;
        t.beginTx();
        QTest::qWait(20);
        QCOMPARE(t.stream()->stats().emitted, before);

        for (int i = 0; i < 4; ++i)
            radio.writeDatagram(txClockDatagram(i), QHostAddress::LocalHost,
                                t.stream()->boundPort());
        QTRY_COMPARE(t.stream()->stats().emitted, before + 15 + 4);

        QByteArray order;
        for (int i = 0; i < 19; ++i) {
            QTRY_VERIFY(radio.hasPendingDatagrams());
            const QByteArray payload = radio.receiveDatagram().data().mid(28);
            QCOMPARE(payload.size(), 128 * 8);
            order += payload.count('\0') == payload.size() ? '0' : 'A';
        }
        QCOMPARE(order, QByteArray("000000000000000AAAA"));
        t.cancelTx(QStringLiteral("end of over"));
    }
}

QTEST_MAIN(FlexWaveformTransportTest)
#include "flex_waveform_transport_test.moc"
