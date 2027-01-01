// Lifecycle test for the demo-mode SimBackend (RFC #4288, Phase 1 skeleton).
// Verifies the IRadioBackend contract a demo radio must honor: connect emits
// connected + an initial radio/slice snapshot, capabilities are RX-only, a
// second connect is idempotent, slice intents echo back (radio-authoritative),
// disconnect removes the slice + reconnect works, and TX stays fail-closed.

#include "core/backends/sim/SimBackend.h"
#include "core/backends/sim/DemoRadioConstants.h"
#include "core/backends/flex/PanadapterStream.h"
#include <QEvent>
#include <memory>
#include "core/backends/sim/SimSignalSource.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QSignalSpy>
#include <QTimer>

#include <climits>
#include <cmath>
#include <cstdio>
#include <utility>

using AetherSDR::NoiseMixer;
using AetherSDR::RadioCapabilities;
using AetherSDR::RadioConnectRequest;
using AetherSDR::RadioDelta;
using AetherSDR::SimBackend;
using AetherSDR::SliceDelta;

namespace {

int g_failed = 0;

void connectDemoSession(SimBackend& sim)
{
    RadioConnectRequest request;
    request.serial = SimBackend::demoSerial();
    request.host = QStringLiteral("127.0.0.1");
    request.port = 4992;
    QSignalSpy connected(&sim, &SimBackend::connected);
    sim.connectRadio(request);
    if (connected.isEmpty()) { connected.wait(2000); }
}


void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) {
        ++g_failed;
    }
}

// isRunning() reads the socket, which belongs to the stream's own thread.
bool streamIsRunning(AetherSDR::PanadapterStream* stream)
{
    bool running = true;   // a failed invoke must not look like "not running"
    QMetaObject::invokeMethod(stream, [stream, &running] { running = stream->isRunning(); },
                              Qt::BlockingQueuedConnection);
    return running;
}

void testConnectEmitsInitialState()
{
    SimBackend sim;
    QSignalSpy connectedSpy(&sim, &SimBackend::connected);
    QSignalSpy radioSpy(&sim, &SimBackend::radioChanged);
    QSignalSpy sliceSpy(&sim, &SimBackend::sliceObserved);
    QSignalSpy waterfallSpy(&sim, &SimBackend::panWaterfallLineDurationChanged);

    report("starts disconnected", !sim.isConnected());
    report("Demo serial remains compatible with saved selections",
           SimBackend::demoSerial() == QStringLiteral("DEMO-0001"));
    // The pan span and the spectrum span are one value with two units; if they
    // ever stop agreeing the demo birdie lands outside the RX passband.
    report("Demo pan span is 8 kHz, stated in MHz",
           AetherSDR::DemoRadio::kPanBandwidthMhz == 0.008);
    report("the spectrum span is that same 8 kHz, stated in Hz",
           AetherSDR::DemoRadio::kAudioSpanHz == 8000.0);

    sim.connectRadio(RadioConnectRequest{});

    report("connect() emits connected once", connectedSpy.count() == 1);
    report("connect() reports connected", sim.isConnected());
    report("connect() emits a radio-global snapshot", radioSpy.count() == 1);
    report("connect() emits an initial slice", sliceSpy.count() == 1);
    report("connect() emits one initial waterfall rate", waterfallSpy.count() == 1);
    if (waterfallSpy.count() == 1) {
        report("waterfall rate belongs to the initial Demo pan",
               waterfallSpy.first().at(0).toString() == QStringLiteral("0x40000000"));
        report("waterfall rate is 100, not the 48 ms row cadence",
               waterfallSpy.first().at(1).toInt() == 100);
    }

    if (radioSpy.count() == 1) {
        const auto delta = radioSpy.first().at(0).value<RadioDelta>();
        report("radio snapshot carries the demo model",
               delta.model.has_value()
                   && delta.model.value() == SimBackend::demoModelName());
    }
    if (sliceSpy.count() == 1) {
        const auto observed = sliceSpy.first().at(0).value<AetherSDR::SliceObservation>();
        const int sliceId = observed.sliceId;
        const SliceDelta& delta = observed.values;
        report("initial slice has live session ownership", sim.connectionSession()
               && observed.statusEpoch == sim.connectionSession()->epoch
               && observed.ownerHandle == 0xDE300001u && delta.panId == QStringLiteral("0x40000000"));
        report("initial slice is slice 0", sliceId == 0);
        report("initial slice is active with a frequency + mode",
               delta.active.value_or(false) && delta.frequency.has_value()
                   && delta.mode.has_value());
    }
}

void testCapabilitiesAreReceiveOnly()
{
    SimBackend sim;
    const RadioCapabilities caps = sim.capabilities();
    report("demo does not advertise independent slice creation", !caps.canCreateSlices);
    report("capabilities family is 'sim'", caps.family == QStringLiteral("sim"));
    report("a demo radio cannot transmit (Principle VI)", !caps.canTransmit);
    report("TX power is zero when RX-only", caps.txPowerMaxWatts == 0.0);
    report("advertises at least one slice", caps.maxSlices >= 1);
    report("demo declares the noise controls namespace",
           caps.extensionNamespaces == QVector<QString>{QStringLiteral("sim")});
    report("demo has no profile store or radio-owned DAX streams",
           !caps.hasProfiles && !caps.hasDaxStreams);
    report("demo has no firmware DSP, extended DSP or host blanker",
           !caps.hasRadioSideDsp && !caps.hasExtendedDsp && !caps.hasHostNoiseBlanker);
    report("demo has no PA rail, temperature or fan telemetry",
           !caps.hasSupplyVoltageTelemetry && !caps.hasPaTemperatureTelemetry
               && !caps.hasMainFanTelemetry);
    report("demo does not expose voice keying or full duplex",
           !caps.hasVoiceKeyer && !caps.hasFullDuplex);
}

void testSecondConnectIsIdempotent()
{
    SimBackend sim;
    sim.connectRadio(RadioConnectRequest{});
    QSignalSpy connectedSpy(&sim, &SimBackend::connected);
    QSignalSpy sliceSpy(&sim, &SimBackend::sliceObserved);

    sim.connectRadio(RadioConnectRequest{});   // already connected

    report("second connect emits no extra connected signal",
           connectedSpy.count() == 0);
    report("second connect does not re-emit the initial slice",
           sliceSpy.count() == 0);
    report("still connected after redundant connect", sim.isConnected());
}

void testSliceIntentEchoesBack()
{
    SimBackend sim;
    sim.connectRadio(RadioConnectRequest{});
    QSignalSpy sliceSpy(&sim, &SimBackend::sliceChanged);

    sim.setSliceFrequency(0, 7'074'000.0);   // 7.074 MHz, in Hz
    report("frequency intent echoes a slice update", sliceSpy.count() == 1);
    if (sliceSpy.count() == 1) {
        const auto delta = sliceSpy.first().at(1).value<SliceDelta>();
        report("echoed frequency is the requested value (MHz)",
               delta.frequency.has_value()
                   && qFuzzyCompare(delta.frequency.value(), 7.074));
    }

    sim.setSliceMode(0, QStringLiteral("CW"));
    report("mode intent echoes a slice update", sliceSpy.count() == 2);

    sim.setSliceFrequency(1, 14'000'000.0);   // unknown slice id
    report("intent on an unknown slice id is ignored", sliceSpy.count() == 2);
}

void testRttyPassbandSavedAndRestored()
{
    SimBackend sim;
    sim.connectRadio(RadioConnectRequest{});
    sim.setSliceFilter(0, 200, 2400);
    QSignalSpy sliceSpy(&sim, &SimBackend::sliceChanged);
    auto filterOf = [&](int i) {
        const auto d = sliceSpy.at(i).at(1).value<SliceDelta>();
        return std::pair{d.filterLow.value_or(INT_MIN), d.filterHigh.value_or(INT_MIN)};
    };

    sim.setSliceMode(0, QStringLiteral("RTTY"));
    report("entering RTTY reports the FLEX-8400 passband",
           sliceSpy.count() == 1 && filterOf(0) == std::pair{-285, 115});
    sim.setSliceMode(0, QStringLiteral("RTTY"));
    report("re-sending RTTY does not report a passband",
           sliceSpy.count() == 2
               && !sliceSpy.at(1).at(1).value<SliceDelta>().filterLow.has_value());
    sim.setSliceMode(0, QStringLiteral("USB"));
    report("leaving RTTY restores the previous passband",
           sliceSpy.count() == 3 && filterOf(2) == std::pair{200, 2400});
}

void testDisconnectAndReconnect()
{
    SimBackend sim;
    sim.connectRadio(RadioConnectRequest{});
    QSignalSpy removedSpy(&sim, &SimBackend::sliceRemoved);
    QSignalSpy disconnectedSpy(&sim, &SimBackend::disconnected);

    sim.disconnectRadio();
    report("disconnect removes the slice", removedSpy.count() == 1);
    report("disconnect emits disconnected", disconnectedSpy.count() == 1);
    report("reports disconnected", !sim.isConnected());

    // Intents while disconnected are inert.
    QSignalSpy sliceSpy(&sim, &SimBackend::sliceChanged);
    sim.setSliceFrequency(0, 10'000'000.0);
    report("slice intent while disconnected is ignored", sliceSpy.count() == 0);

    QSignalSpy observed(&sim, &SimBackend::sliceObserved);
    // Reconnect brings the radio back to life.
    QSignalSpy connectedSpy(&sim, &SimBackend::connected);
    sim.connectRadio(RadioConnectRequest{});
    report("reconnect works", sim.isConnected() && connectedSpy.count() == 1);
    report("reconnect re-emits the initial slice", observed.count() == 1 && sliceSpy.isEmpty());
}

void testKeyingIsAlwaysInert()
{
    SimBackend sim;
    sim.connectRadio(RadioConnectRequest{});
    // No transmit-related signal exists to fire; the contract is simply that
    // setKeying never drives a transmit path. This asserts it does not crash or
    // change connection state — the real TX guard lives above the seam.
    sim.setKeying(true, {});
    sim.setKeying(false, {});
    report("setKeying is a safe no-op on an RX-only sim", sim.isConnected());
}

// Negative checks must keep processing events even when no frame arrives.
static int pumpFrames(QSignalSpy& spy, int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
    return spy.count();
}

bool waitForAudio(QSignalSpy& spy)
{
    // Worker startup and its two initial timer ticks have no 40 ms deadline.
    return !spy.isEmpty() || spy.wait(2000);
}

void testEmitsAudioWhenConnected()
{
    SimBackend sim;
    QSignalSpy audioSpy(&sim, &SimBackend::audioFrameReady);
    // Before connect: no audio.
    pumpFrames(audioSpy, 30);
    report("no audio before connect", audioSpy.count() == 0);

    sim.connectRadio({});
    const bool hasAudio = waitForAudio(audioSpy);
    report("audioFrameReady fires once connected", hasAudio);
    if (!hasAudio) {
        return;
    }

    // Format: 24 kHz STEREO float32 => kFrameLen * 2 channels * 4 bytes.
    const int expectBytes =
        NoiseMixer::kFrameLen * 2 * static_cast<int>(sizeof(float));
    const auto lastArgs = audioSpy.constLast();
    const int bytes = lastArgs.isEmpty() ? -1 : lastArgs.at(0).value<AetherSDR::PcmFrame>().legacyStereo24().size();
    report("audio frame is 24 kHz stereo float32 sized", bytes == expectBytes);
}

void testKeyingMutesAudio()
{
    SimBackend sim;
    sim.connectRadio({});
    QSignalSpy audioSpy(&sim, &SimBackend::audioFrameReady);
    sim.setKeying(true, {});                  // muted while "keyed" (Principle VI)
    const bool hasAudio = waitForAudio(audioSpy);
    // Frames still FLOW (stream stays alive) but are all-zero when keyed.
    bool allSilent = hasAudio;
    for (const auto& call : audioSpy) {
        const QByteArray pcm = call.at(0).value<AetherSDR::PcmFrame>().legacyStereo24();
        const auto* f = reinterpret_cast<const float*>(pcm.constData());
        const int n = pcm.size() / static_cast<int>(sizeof(float));
        for (int i = 0; i < n; ++i)
            if (f[i] != 0.0f) { allSilent = false; break; }
        if (!allSilent) break;
    }
    report("keyed audio is silence (never sounds live on TX)", allSilent);
}

void testDisconnectStopsAudio()
{
    SimBackend sim;
    sim.connectRadio({});
    QSignalSpy audioSpy(&sim, &SimBackend::audioFrameReady);
    report("audio flowing while connected", waitForAudio(audioSpy));
    sim.disconnectRadio();
    audioSpy.clear();
    pumpFrames(audioSpy, 40);
    report("audio stops after disconnect", audioSpy.count() == 0);
}

// pcmSession() is protected; the rows below must be stamped with it.
class SessionPeekSim : public SimBackend {
public:
    using AetherSDR::IRadioBackend::pcmSession;
};

QByteArray oneSpectrumRow()
{
    return QByteArray(1024 * int(sizeof(float)), '\0');
}

// Rule 6 on the RadioModel path (#6084): the backend closes its forward gate
// BEFORE it announces disconnected(). Emitting from this thread runs the
// handler direct, so this pins that ordering, not the queued interleaving;
// the ordering is the fix, since one handler leaves no gap to land in.
void testNoSpectrumForwardedOnceDisconnectedIsAnnounced()
{
    SessionPeekSim sim;
    sim.connectRadio({});
    QSignalSpy spectrumSpy(&sim, &SimBackend::spectrumFrameReady);
    bool connectedDuringAnnouncement = true;
    QObject::connect(&sim, &SimBackend::disconnected, &sim, [&sim, &connectedDuringAnnouncement] {
        connectedDuringAnnouncement = sim.isConnected();
        emit sim.signalSourceForTest()->spectrumFrameReady(0, sim.pcmSession(), oneSpectrumRow(), sim.panRevisionForTest());
    }, Qt::DirectConnection);

    sim.disconnectRadio();

    report("the gate is closed before disconnected() is announced",
           !connectedDuringAnnouncement);
    report("a spectrum row landing inside disconnected() is dropped",
           spectrumSpy.count() == 0);
}

// The session half (#6084): a row the previous session's worker queued that
// lands after a reconnect is dropped on identity; a live-session row still
// goes through, so the drop is not vacuous.
void testStaleSessionSpectrumIsDropped()
{
    SessionPeekSim sim;
    sim.connectRadio({});
    const quint64 firstSession = sim.pcmSession();
    sim.disconnectRadio();
    sim.connectRadio({});
    const quint64 liveSession = sim.pcmSession();
    report("a reconnect starts a new session", liveSession != firstSession);

    // Silence the live worker and drain what it already queued, so only the
    // rows emitted below can reach the spy.
    QMetaObject::invokeMethod(sim.signalSourceForTest(), &AetherSDR::SimSignalSource::stop,
                              Qt::BlockingQueuedConnection);
    QCoreApplication::processEvents();
    QSignalSpy spectrumSpy(&sim, &SimBackend::spectrumFrameReady);
    emit sim.signalSourceForTest()->spectrumFrameReady(0, firstSession, oneSpectrumRow(), sim.panRevisionForTest());
    report("a previous session's spectrum row is dropped", spectrumSpy.count() == 0);
    emit sim.signalSourceForTest()->spectrumFrameReady(0, liveSession, oneSpectrumRow(), sim.panRevisionForTest());
    report("the live session's spectrum row is forwarded", spectrumSpy.count() == 1);
}

// The connect-side mirror (#6095): on the RadioModel path, the gate is open
// before connected() is announced, so a connected() handler sees
// isConnected(). Emitting from this thread runs the handler direct.
void testConnectedIsAnnouncedWithTheGateOpen()
{
    SimBackend sim;
    bool connectedDuringAnnouncement = false;
    QObject::connect(&sim, &SimBackend::connected, &sim, [&sim, &connectedDuringAnnouncement] {
        connectedDuringAnnouncement = sim.isConnected();
    }, Qt::DirectConnection);

    connectDemoSession(sim);

    report("the gate is open before connected() is announced", connectedDuringAnnouncement);
    sim.disconnectRadio();
    QCoreApplication::processEvents();
}

// A connected() slot sees the session's pan list already reset (#6095): a pan
// it creates is minted after pan 0 and survives the announcement.
void testPanCreatedInsideConnectedSurvives()
{
    SimBackend sim;
    bool created = false;
    QStringList order;
    QObject::connect(&sim, &SimBackend::displayObserved, &sim, [&](const AetherSDR::DisplayObservation& observation) {
        order << observation.id;
    });
    QObject::connect(&sim, &SimBackend::connected, &sim, [&sim, &created] {
        created = sim.createPanadapter();
    }, Qt::DirectConnection);

    connectDemoSession(sim);

    report("a connected() slot can create a pan", created);
    report("primary pair precedes observer-created pair",
           order == QStringList{"0x40000000", "0x42000000", "0x40000001", "0x42000001"});
    report("the pan a connected() slot created keeps its id",
           sim.removePanadapter(QStringLiteral("0x40000001")));
    sim.disconnectRadio();
    QCoreApplication::processEvents();
}

// The worker must be started with the session connected() just opened; a
// stale stamp would drop every spectrum row of the session with no error.
void testFirstSpectrumRowAfterQueuedConnectIsForwarded()
{
    SimBackend sim;
    QSignalSpy spectrumSpy(&sim, &SimBackend::spectrumFrameReady);
    connectDemoSession(sim);

    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (spectrumSpy.count() > 0) loop.quit();
    });
    QTimer::singleShot(2000, &loop, &QEventLoop::quit);
    poll.start(5);
    loop.exec();

    report("a spectrum row after a queued connect is forwarded", spectrumSpy.count() > 0);
    sim.disconnectRadio();
    QCoreApplication::processEvents();
}

void testQueuedSessionLifecycle()
{
    SimBackend sim;
    RadioConnectRequest request;
    request.serial = SimBackend::demoSerial();
    QStringList order;
    quint64 previous = 0;
    bool valid = true;
    QObject::connect(&sim, &SimBackend::connectionSessionStarting, &sim, [&](quint64 epoch) {
        valid &= epoch > previous && !sim.isConnected() && !sim.connectionSession()
            && !sim.startReceiveTransport().ready;
        previous = epoch;
        order << QStringLiteral("starting");
    });
    QObject::connect(&sim, &SimBackend::connectionVersionReceived, &sim, [&](const QString& version) {
        valid &= version == QStringLiteral("1.4.0.0");
        order << QStringLiteral("version");
    });
    QObject::connect(&sim, &SimBackend::radioChanged, &sim, [&](const RadioDelta& radio) {
        valid &= radio.model == SimBackend::demoModelName();
        order << QStringLiteral("identity");
    });
    QObject::connect(&sim, &SimBackend::connected, &sim, [&] {
        const auto snapshot = sim.connectionSession();
        const auto receive = sim.startReceiveTransport(true);
        valid &= snapshot && snapshot->clientHandle == 0xDE300001u && snapshot->epoch == previous
            && snapshot->transport == AetherSDR::ConnectionSession::Transport::Synthetic
            && snapshot->remoteAddress.isNull() && snapshot->localAddress.isNull()
            && !snapshot->localPort && receive.ready && !receive.localPort
            && receive.transport == AetherSDR::ReceiveTransportResult::Transport::Synthetic
            && !streamIsRunning(sim.panStream());
        order << QStringLiteral("connected");
    });
    QObject::connect(&sim, &SimBackend::displayObserved, &sim, [&](const AetherSDR::DisplayObservation& display) {
        const bool pan = display.kind == AetherSDR::DisplayObservation::Kind::Panadapter;
        valid &= display.ownerHandle == 0xDE300001u && display.statusEpoch == previous
            && display.id == (pan ? QStringLiteral("0x40000000") : QStringLiteral("0x42000000"))
            && display.pairedId == (pan ? QStringLiteral("0x42000000") : QStringLiteral("0x40000000"));
        order << (pan ? QStringLiteral("pan") : QStringLiteral("waterfall"));
    });
    QObject::connect(&sim, &SimBackend::panCenterBandwidthChanged, &sim,
                     [&](const QString& id, double, double span) {
        valid &= id == QStringLiteral("0x40000000") && span == 0.008;
        order << QStringLiteral("geometry");
    });
    QObject::connect(&sim, &SimBackend::sliceObserved, &sim, [&](const AetherSDR::SliceObservation& slice) {
        valid &= slice.values.inUse.value_or(false) && slice.sliceId == 0 && slice.statusEpoch == previous;
        order << QStringLiteral("slice");
    });
    QObject::connect(&sim, &SimBackend::disconnected, &sim, [&] {
        valid &= !sim.connectionSession() && !sim.startReceiveTransport().ready;
        order << QStringLiteral("ended");
    });

    const QStringList expected{"starting", "ended", "starting", "version", "identity", "connected",
                               "pan", "waterfall", "geometry", "slice", "ended"};
    for (int n = 0; n < 100; ++n) {
        order.clear();
        sim.connectRadio(request);
        sim.connectRadio(request);
        valid &= !sim.isConnected();
        sim.disconnectRadio();
        sim.connectRadio(request);
        QCoreApplication::sendPostedEvents(&sim, QEvent::MetaCall);
        valid &= sim.isConnected();
        sim.connectRadio(request);
        sim.disconnectRadio();
        sim.disconnectRadio();
        valid &= order == expected;
    }
    report("100 cancelled, replaced and duplicate starts have ordered, single deliveries", valid);
}

void testReentrantSessionChanges()
{
    RadioConnectRequest request;
    request.serial = SimBackend::demoSerial();
    SimBackend sim;
    QSignalSpy initial(&sim, &SimBackend::sliceObserved);
    QObject::connect(&sim, &SimBackend::connected, &sim, [&] {
        sim.disconnectRadio();
        sim.connectRadio(request);
    }, Qt::SingleShotConnection);
    sim.connectRadio({});
    report("a cancelled announcement publishes no slice", initial.isEmpty());
    QCoreApplication::sendPostedEvents(&sim, QEvent::MetaCall);
    report("only the replacement publishes a slice", sim.isConnected() && initial.size() == 1);
    sim.invokeExtension("sim", "disconnect", 1);
    sim.disconnectRadio();
    sim.connectRadio({});
    QCoreApplication::sendPostedEvents(&sim, QEvent::MetaCall);
    report("a queued fault cannot close a replacement", sim.isConnected() && initial.size() == 2);

    auto doomed = std::make_unique<SimBackend>();
    QObject::connect(doomed.get(), &SimBackend::displayObserved, &sim, [&] { doomed.reset(); });
    doomed->connectRadio({});
    report("a display callback may destroy the session", !doomed);
}

void testPanReuseAndFaults()
{
    SessionPeekSim sim;
    sim.connectRadio({});
    QMetaObject::invokeMethod(sim.signalSourceForTest(), &AetherSDR::SimSignalSource::stop,
                              Qt::BlockingQueuedConnection);
    QCoreApplication::processEvents();
    QSignalSpy rows(&sim, &SimBackend::spectrumFrameReady);
    QSignalSpy displays(&sim, &SimBackend::displayObserved);
    report("primary pan is protected", !sim.removePanadapter(QStringLiteral("0x40000000")));
    report("secondary pan created", sim.createPanadapter());
    const quint64 retired = sim.panRevisionForTest();
    report("secondary slot can be reused", sim.removePanadapter(QStringLiteral("0x40000001"))
           && sim.createPanadapter() && displays.size() == 6);
    emit sim.signalSourceForTest()->spectrumFrameReady(1, sim.pcmSession(), oneSpectrumRow(), retired);
    report("old row cannot render in a reused pan", rows.isEmpty());
    emit sim.signalSourceForTest()->spectrumFrameReady(1, sim.pcmSession(), oneSpectrumRow(), sim.panRevisionForTest());
    report("a fresh row reaches the reused pan", rows.size() == 1);
    for (int i = 2; i < sim.capabilities().maxPanadapters; ++i) {
        report("available slot accepted", sim.createPanadapter());
    }
    report("display limit enforced", !sim.createPanadapter());

    QSignalSpy reports(&sim, &SimBackend::sliceObserved);
    QSignalSpy changes(&sim, &SimBackend::sliceChanged);
    QSignalSpy results(&sim, &SimBackend::extensionResult);
    sim.invokeExtension("sim", "malformed", 1);
    report("malformed sends one invalid observation", results.size() == 1
           && reports.size() == 1 && changes.isEmpty()
           && std::isnan(reports.first().first().value<AetherSDR::SliceObservation>()
                             .values.frequency.value_or(0.0)));
    reports.clear();
    sim.invokeExtension("sim", "dropslice", 2);
    sim.invokeExtension("sim", "clear", 3);
    sim.setSliceFrequency(0, 7'100'000);
    report("clear and tuning cannot resurrect a dropped slice", reports.size() == 1
           && reports.first().first().value<AetherSDR::SliceObservation>().values.inUse == false
           && changes.isEmpty());
    sim.disconnectRadio();
    sim.connectRadio({});
    report("reconnect restores the unmodified receiver", reports.size() == 2
           && reports.last().first().value<AetherSDR::SliceObservation>().values.frequency == 14.1);
}

void testDisconnectFaultRepliesBeforeDisconnected()
{
    SimBackend sim;
    sim.connectRadio({});
    QStringList order;
    QObject::connect(&sim, &SimBackend::extensionResult, &sim,
                     [&order](quint64, const QVariant&) { order << QStringLiteral("result"); },
                     Qt::DirectConnection);
    QObject::connect(&sim, &SimBackend::disconnected, &sim,
                     [&order] { order << QStringLiteral("disconnected"); },
                     Qt::DirectConnection);

    sim.invokeExtension(QStringLiteral("sim"), QStringLiteral("disconnect"), 7, {});
    QCoreApplication::processEvents();

    report("sim disconnect replies, then disconnects",
           order == QStringList{QStringLiteral("result"), QStringLiteral("disconnected")});
    report("sim disconnect leaves the backend disconnected", !sim.isConnected());
}

// The bridge dispatches `sim` with requestId 0 (doSimFault): no reply is
// emitted, and the queued teardown still lands.
void testDisconnectFaultWithoutReplyStillDisconnects()
{
    SimBackend sim;
    sim.connectRadio({});
    QSignalSpy resultSpy(&sim, &SimBackend::extensionResult);
    QSignalSpy errorSpy(&sim, &SimBackend::extensionError);
    QSignalSpy disconnectedSpy(&sim, &SimBackend::disconnected);

    sim.invokeExtension(QStringLiteral("sim"), QStringLiteral("disconnect"), 0, {});
    QCoreApplication::processEvents();

    report("sim disconnect with requestId 0 emits no reply",
           resultSpy.isEmpty() && errorSpy.isEmpty());
    report("sim disconnect with requestId 0 still disconnects",
           disconnectedSpy.count() == 1 && !sim.isConnected());
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // QSignalSpy stores emitted args as QVariant; register the delta types so
    // .value<T>() round-trips (belt-and-braces alongside Q_DECLARE_METATYPE).
    qRegisterMetaType<RadioDelta>();
    qRegisterMetaType<SliceDelta>();

    testConnectEmitsInitialState();
    testCapabilitiesAreReceiveOnly();
    testSecondConnectIsIdempotent();
    testSliceIntentEchoesBack();
    testRttyPassbandSavedAndRestored();
    testDisconnectAndReconnect();
    testKeyingIsAlwaysInert();
    testEmitsAudioWhenConnected();
    testKeyingMutesAudio();
    testDisconnectStopsAudio();
    testNoSpectrumForwardedOnceDisconnectedIsAnnounced();
    testStaleSessionSpectrumIsDropped();
    testConnectedIsAnnouncedWithTheGateOpen();
    testPanCreatedInsideConnectedSurvives();
    testFirstSpectrumRowAfterQueuedConnectIsForwarded();
    testQueuedSessionLifecycle();
    testReentrantSessionChanges();
    testPanReuseAndFaults();
    testDisconnectFaultRepliesBeforeDisconnected();
    testDisconnectFaultWithoutReplyStillDisconnects();

    if (g_failed == 0) {
        std::printf("All SimBackend lifecycle checks passed\n");
    }
    return g_failed == 0 ? 0 : 1;
}
