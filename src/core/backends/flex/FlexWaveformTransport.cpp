#include "core/backends/flex/FlexWaveformTransport.h"


#include <algorithm>
#include <utility>

#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QTimer>

#include "core/backends/flex/FlexWaveformRxPacer.h"
#include "core/backends/flex/FlexWaveformSilenceGate.h"
#include "core/backends/flex/FlexWaveformStream.h"

namespace AetherSDR {

Q_LOGGING_CATEGORY(lcFlexWaveformTx, "aether.flex.waveform.tx")

namespace {
// One packet's worth of clock, at the measured rate: 128 samples / 24 kHz.
// The drain timer fires faster than this and emits however many periods are
// actually owed, so the tail does not drift with timer jitter.
constexpr int    kSamplesPerTick = FlexWaveformStream::kTxSamplesPerPkt;
constexpr double kTickMs         = 1000.0 * kSamplesPerTick
                                 / FlexWaveformStream::kRxSampleRateHz;   // 5.333
constexpr int    kDrainTimerMs   = 2;
// The radio sends a tick every 5.3 ms while it is keyed. Past this gap it has
// stopped, rather than jittered, and the drain clocks the tail itself.
constexpr int    kRadioQuietMs   = 40;
constexpr int    kDefaultTailTimeoutMs = 500;   // EOO is ~120 ms; backstop only
// Silence sent ahead of each over, 80 ms, for the radio to hold in reserve. Where a
// packet of ours comes late the radio plays silence instead, and that moves everything
// after it, which costs the far end its sync. We answer each of its packets with one of
// ours, so the reserve never grows by itself. Answers ran up to 49 ms late when the
// main thread was busy. The over starts, and the unkey completes, later by this much.
constexpr int    kTxReserveTicks = 15;
// A packet from the radio asks for 128 samples. No tick to the codec is larger than this.
constexpr int    kMaxTickSamples = 8 * kSamplesPerTick;
// With no receive packet for this long, the slice left the mode or we transmitted, and the
// decoded audio still waiting is from before that.
constexpr int    kRxStaleMs      = 500;
static_assert(FlexWaveformStream::kRxSampleRateHz == WaveformSpec::kSampleRateHz,
              "the seam promises the rate the stream carries");
}  // namespace

struct FlexWaveformTransport::Private {
    FlexWaveformProvider* provider = nullptr;
    FlexWaveformStream*   stream   = nullptr;

    TxState txState = TxState::Idle;
    QHostAddress radioAddr;

    QTimer*       drainTimer = nullptr;
    QElapsedTimer radioClock;     // since the radio's last tick
    QElapsedTimer drainClock;     // paces the synthesized ticks; restarted by real ones
    QElapsedTimer drainDeadline;  // started once per drain; nothing restarts it
    qint64        ticksEmitted = 0;
    // Synthesized ticks that a late packet from the radio may still ask for again.
    qint64        ticksAhead = 0;
    bool          txReserveOwed = false;  // from beginTx() to the over's first tick
    // What the radio has queued to play, in packets: one less for each request, one more
    // for each packet sent. Requests can reach us late and all at once, so it is only right
    // once we have caught up with them.
    int           radioQueued = 0;
    // Ticks the codec has not answered yet.
    int           answersDue = 0;
    // Of those, the ones the radio has already filled with silence. As many of the oldest
    // are dropped, or the rest of the over, and the unkey, would be later by them.
    int           answersLate = 0;
    // This over's, for its line in the log.
    quint64       txSent = 0;
    quint64       txFailed = 0;
    quint64       txDropped = 0;

    bool sendTx(const std::vector<float>& mono) {
        const bool sent = stream->emitTxReturn(mono);
        ++(sent ? txSent : txFailed);
        if (sent) ++radioQueued;
        return sent;
    }

    QElapsedTimer rxClock;        // since the radio's last receive packet
    int           tailTimeoutMs = kDefaultTailTimeoutMs;

    FlexWaveformSilenceGate silenceGate;
    FlexWaveformRxPacer     rxPacer;
};

FlexWaveformTransport::FlexWaveformTransport(QObject* parent)
    : QObject(parent), d(new Private) {
    d->provider = new FlexWaveformProvider(this);
    d->stream   = new FlexWaveformStream(this);

    connect(d->provider, &FlexWaveformProvider::registered,
            this, &FlexWaveformTransport::onRegistered);
    connect(d->provider, &FlexWaveformProvider::failed,
            this, &FlexWaveformTransport::failed);
    connect(d->provider, &FlexWaveformProvider::yielded,
            this, &FlexWaveformTransport::yielded);

    // RX is a straight relay: the stream has already handled framing and the
    // X2 conjugation, so there is nothing left for the transport to do to it.
    connect(d->stream, &FlexWaveformStream::rxPassband,
            this, &FlexWaveformTransport::rxPassband);
    connect(d->stream, &FlexWaveformStream::rxPassband, this,
            [this](const std::vector<std::complex<float>>& block) {
        onRxClock(static_cast<int>(block.size()));
    });

    // §7.1 T1 — the radio's packets ARE the transmit clock.
    connect(d->stream, &FlexWaveformStream::txClockPacket,
            this, &FlexWaveformTransport::onTxClockPacket);

    d->drainTimer = new QTimer(this);
    d->drainTimer->setTimerType(Qt::PreciseTimer);
    d->drainTimer->setInterval(kDrainTimerMs);
    connect(d->drainTimer, &QTimer::timeout, this, &FlexWaveformTransport::driveDrain);
}

FlexWaveformTransport::~FlexWaveformTransport() {
    stop();
    delete d;
}

void FlexWaveformTransport::setCommandSink(FlexWaveformProvider::CommandSink sink) {
    d->provider->setCommandSink(std::move(sink));
}

void FlexWaveformTransport::setRadioAddress(const QHostAddress& addr) {
    d->radioAddr = addr;
    d->stream->setRadioAddress(addr);
}

bool FlexWaveformTransport::start(const WaveformSpec& spec, quint16 preferredUdpPort) {
    // §7.1 R1 — bind FIRST. `udpport` is the last thing registration sends, so
    // the number has to exist before the conversation starts. This ordering is
    // the reason the provider and the stream are separate objects at all.
    const quint16 port = d->stream->open(preferredUdpPort);
    if (port == 0) {
        emit failed(QStringLiteral("could not bind a UDP port for the waveform streams"));
        return false;
    }
    qCDebug(lcFlexWaveformTx) << "bound" << port << "— registering";
    d->provider->registerWaveform(spec, port);
    return true;
}

void FlexWaveformTransport::stop() {
    d->drainTimer->stop();
    d->provider->removeWaveform();
    d->stream->close();
    setTxState(TxState::Idle);
    if (const auto s = d->rxPacer.stats(); s.underruns > 0 || s.droppedSamples > 0) {
        qCDebug(lcFlexWaveformTx) << "receive audio: ran dry" << s.underruns << "times, dropped"
                                  << s.droppedSamples << "samples";
    }
    d->rxPacer = {};
    d->silenceGate.reset();
}

void FlexWaveformTransport::onRegistered(const WaveformStreams& streams) {
    // §7.1 E1 — the INBOUND ids, and only those. The stream's emit API takes no
    // id precisely so the *_out values cannot be wired here by accident.
    // §7.1 R6 — re-read on every registration; they are recycled.
    d->stream->setRxStreamId(streams.rxStreamIn);
    d->stream->setTxStreamId(streams.txStreamIn);
    if (!d->radioAddr.isNull())
        d->stream->setRadioAddress(d->radioAddr);
    qCDebug(lcFlexWaveformTx) << "ready";
    emit ready();
}

FlexWaveformTransport::TxState FlexWaveformTransport::txState() const {
    return d->txState;
}

void FlexWaveformTransport::setTxState(TxState next) {
    if (d->txState == next) return;
    d->txState = next;
    emit txStateChanged(next);
}

void FlexWaveformTransport::setTailTimeoutMs(int ms) {
    d->tailTimeoutMs = ms < 0 ? 0 : ms;
}

int FlexWaveformTransport::tailTimeoutMs() const { return d->tailTimeoutMs; }

FlexWaveformProvider* FlexWaveformTransport::provider() const { return d->provider; }
FlexWaveformStream*   FlexWaveformTransport::stream() const   { return d->stream; }

void FlexWaveformTransport::beginTx() {
    d->drainTimer->stop();
    // §7.1 T2 — nothing flows until the radio starts it. Entering Voice here is
    // a statement of intent; the first real tick still comes from the radio.
    d->txReserveOwed = true;
    d->answersDue = 0;
    d->answersLate = 0;
    d->ticksAhead = 0;
    d->txSent = d->txFailed = d->txDropped = 0;
    setTxState(TxState::Voice);
    qCDebug(lcFlexWaveformTx) << "tx begin";
}

void FlexWaveformTransport::onTxClockPacket(int samples) {
    const bool answering = d->txState == TxState::Voice || d->txState == TxState::Draining;
    // After a pause the radio has stopped and started again, with nothing queued. During an
    // over the pause was this thread's, and the count still holds.
    if ((!answering || d->txReserveOwed)
        && (!d->radioClock.isValid() || d->radioClock.elapsed() >= kRadioQuietMs)) {
        d->radioQueued = 0;
    }
    d->radioClock.start();
    if (d->txState == TxState::Draining && d->ticksAhead > 0) {
        // Not quiet after all, only heard late: this thread was held up. This packet has
        // been counted, and has had its tick, already.
        --d->ticksAhead;
        d->drainClock.restart();
        d->ticksEmitted = 0;
        return;
    }
    const bool ranDry = d->radioQueued == 0;
    if (!ranDry) --d->radioQueued;

    // Between overs nothing is answered. The radio holds UNKEY_REQUESTED, with RF
    // up, for as long as it gets audio back, so an over that ended without its tail
    // must not go on being fed.
    if (!answering) return;

    // A real tick during Draining is the normal case, not the exception: PTT is
    // held until the tail is out, so the radio is still keyed and still asking.
    // Its cadence is authoritative and ours only fills in, so our pacing starts
    // again from here. The deadline does not: a radio that keeps clocking must
    // not postpone the unkey.
    if (d->txState == TxState::Draining) {
        d->drainClock.restart();
        d->ticksEmitted = 0;
    }

    if (std::exchange(d->txReserveOwed, false) || (ranDry && d->txState == TxState::Voice)) {
        // What the radio holds and what the codec still has to send it. Keyed again before
        // the radio stopped, it holds some of the last reserve.
        int ahead = d->radioQueued + d->answersDue - d->answersLate;
        if (ranDry && ahead > kTxReserveTicks) {
            // Everything is only late. The radio plays silence for this packet, so one
            // answer has lost its place.
            ++d->answersLate;
        } else if (ahead < kTxReserveTicks) {
            // The start of the over, or sends have failed.
            const std::vector<float> silence(kSamplesPerTick, 0.0f);
            while (ahead < kTxReserveTicks && d->sendTx(silence)) { ++ahead; }
        }
    }

    ++d->answersDue;
    emit txClockTick(samples > 0 ? std::min(samples, kMaxTickSamples) : kSamplesPerTick,
                     /*synthesized=*/false);
}

void FlexWaveformTransport::requestEndTx() {
    if (d->txState != TxState::Voice) {
        // Nothing keyed — there is no tail to flush, so unkeying is immediately
        // safe. Still answer, so the caller's wait-for-readyToUnkey() contract
        // holds in every path rather than only the interesting one.
        emit readyToUnkey();
        return;
    }

    // ─────────────────────────────────────────────────────────────────────
    // §7.1 T3 — THE TRAP.
    //
    // The radio may have stopped, or be about to stop, delivering tx_stream_in:
    // a hardware or interlock unkey does not wait for our tail.
    // With no free-running clock (T1), the ~120 ms EOO tail would simply never
    // be emitted: the pump has nothing driving it. The far end then never sees
    // an end-of-over.
    //
    // So from here, once the radio goes quiet, the transport synthesizes the
    // clock itself, exactly as the
    // vendored D-Star provider does when it stamps its own buffer descriptors
    // during drain. That mechanism is the design we reuse (§10.5 item 4); the
    // code is reimplemented, not linked (§11).
    //
    // A test that keys, waits out the tail duration, then unkeys will pass even
    // with this entire branch deleted — because while PTT is held the REAL
    // clock is still running. The guard has to prove ticks continue with
    // inbound stopped.
    // ─────────────────────────────────────────────────────────────────────
    setTxState(TxState::Draining);
    // The end-of-over goes out whole, late or not: the far end looks for it.
    d->answersLate = 0;
    d->ticksAhead = 0;
    d->ticksEmitted = 0;
    d->drainClock.start();
    d->drainDeadline.start();
    d->drainTimer->start();
    qCDebug(lcFlexWaveformTx) << "tx end requested — draining tail (synthesized clock)";
}

void FlexWaveformTransport::driveDrain() {
    if (d->txState != TxState::Draining) {
        d->drainTimer->stop();
        return;
    }

    // Safety backstop before anything else. A codec that never reports
    // completion must not hold the transmitter keyed: a truncated EOO is a
    // decode problem, a stuck carrier is an interference problem.
    if (d->tailTimeoutMs > 0 && d->drainDeadline.elapsed() > d->tailTimeoutMs) {
        qCWarning(lcFlexWaveformTx) << "tail timeout after" << d->drainDeadline.elapsed()
                              << "ms — unkeying with the EOO incomplete";
        finishDrain("timeout");
        return;
    }

    // While the radio clocks, only the radio clocks. A tick of ours on top of a
    // merely late one would push the tail out faster than the radio plays it.
    if (d->radioClock.isValid() && d->radioClock.elapsed() < kRadioQuietMs) return;

    // Emit however many ticks are owed rather than one per timer fire, so the
    // tail keeps the modem's real cadence under timer jitter instead of
    // drifting slow.
    const qint64 owed = static_cast<qint64>(d->drainClock.elapsed() / kTickMs) - d->ticksEmitted;
    for (qint64 i = 0; i < owed; ++i) {
        d->ticksEmitted++;
        d->ticksAhead++;
        d->answersDue++;
        if (d->radioQueued > 0) d->radioQueued--;
        emit txClockTick(kSamplesPerTick, /*synthesized=*/true);
        if (d->txState != TxState::Draining) return;   // codec finished mid-burst
    }
}

void FlexWaveformTransport::notifyTxTailComplete() {
    if (d->txState != TxState::Draining) return;
    finishDrain("codec reported tail complete");
}

void FlexWaveformTransport::finishDrain(const char* why) {
    d->drainTimer->stop();
    setTxState(TxState::Idle);
    qCDebug(lcFlexWaveformTx) << "drain finished:" << why << "— safe to unkey";

    // §10.19 — what we EMIT decodes and what comes off the air does not, so the
    // damage is downstream of this socket. A send that never left is a hole in the
    // radio's playout that nothing on our side would otherwise reveal.
    //
    // Logged as a warning only when non-zero: a clean over should not add noise
    // to the log, but a dirty one must not stay quiet.
    if (d->txFailed > 0 || d->txDropped > 0) {
        qCWarning(lcFlexWaveformTx) << "tx sent" << d->txSent << "packets;" << d->txFailed
                                    << "could not be sent," << d->txDropped
                                    << "were dropped as too late — each is a gap in the signal";
    } else {
        qCInfo(lcFlexWaveformTx) << "tx sent" << d->txSent << "packets without a gap";
    }

    emit readyToUnkey();
}

void FlexWaveformTransport::cancelTx(const QString& reason) {
    // §7.1 T8 — TX_FAULT / TIMEOUT / STUCK_INPUT. Unlike the drain path this
    // does NOT try to flush a tail: a cancel means the transmit chain is
    // already wrong, and the right move is to stop rather than to keep feeding
    // it. readyToUnkey() still fires, because whoever is holding PTT is holding
    // it on our say-so and must be released on every exit path.
    d->drainTimer->stop();
    setTxState(TxState::Cancelled);
    qCWarning(lcFlexWaveformTx) << "tx cancelled:" << reason;
    emit txCancelled(reason);
    // Before the signal that lets the next over start.
    setTxState(TxState::Idle);
    emit readyToUnkey();
}

void FlexWaveformTransport::submitDecodedAudio(const std::vector<float>& mono) {
    if (mono.empty()) return;
    // §7.1 E1/E2 — inbound id, stereo audio, no conjugation. All of that lives
    // in the stream; the transport must not "help" by pre-converting.
    d->rxPacer.push(d->silenceGate.process(mono));
}

// The radio's receive packets are its sample clock: 128 samples in is room for
// 128 samples out.
void FlexWaveformTransport::onRxClock(int samples) {
    if (d->rxClock.isValid() && d->rxClock.elapsed() >= kRxStaleMs) {
        d->rxPacer.clear();
        d->silenceGate.reset();
    }
    d->rxClock.start();
    if (samples > 0) d->stream->emitRxReturn(d->rxPacer.pull(static_cast<std::size_t>(samples)));
}

void FlexWaveformTransport::submitModulatedAudio(const std::vector<float>& mono) {
    if (mono.empty()) return;
    // §7.1 T8, and audio that was on its way here when the over ended.
    if (d->txState != TxState::Voice && d->txState != TxState::Draining) return;
    if (d->answersDue > 0) --d->answersDue;
    if (d->answersLate > 0) {
        --d->answersLate;
        ++d->txDropped;
        return;
    }
    d->sendTx(mono);
}

}  // namespace AetherSDR

