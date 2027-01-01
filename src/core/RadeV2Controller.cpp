#include "core/RadeV2Controller.h"

#ifdef AETHER_ENABLE_RADE_V2

#include "core/AppActivity.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/DigitalVoiceModeRegistry.h"
#include "core/LogManager.h"
#include "core/RADEV2Engine.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TunerModel.h"

#include <QRandomGenerator>
#include <QSemaphore>
#include <QThread>

#include <algorithm>
#include <memory>
#include <utility>

namespace AetherSDR {

namespace {
constexpr auto kRad2 = "RAD2";
// The ~120 ms end-of-over tail plus the audio queued ahead of it. Longer than the
// host's own 500 ms, which starts later and says more about what went wrong.
constexpr int kUnkeyDeadlineMs = 750;
// Packets come 187 times a second, but the first second of a stream is dropped.
constexpr int kReceiveWindowMs = 5000;
// The radio asks for audio every 5.3 ms while it is keyed. Counted in checks and not
// in time: after a stall of this thread, the first check comes before the packets
// that waited.
constexpr int kTxClockCheckMs = 250;
constexpr int kTxClockMisses = 4;
// How long after an over the radio's report of its unkey can still come.
constexpr int kLateUnkeyMs = 1000;
// The filter a FLEX-8400 gives a slice it creates in RAD2. It applies the registered
// rx_filter only when a slice changes to the mode.
constexpr int kCreatedFilterLowHz = 0;
constexpr int kCreatedFilterHighHz = 3000;
}

RadeV2Controller::RadeV2Controller(RadioModel& radio, QObject* parent)
    : QObject(parent), m_radio(radio)
{
    connect(&radio, &RadioModel::txOwnerChanged, this, [this](bool other) {
        if (other && m_txActive) { cancelOver(QStringLiteral("transmit ownership lost")); }
    });
    m_unkeyDeadline.setSingleShot(true);
    m_unkeyDeadline.setInterval(kUnkeyDeadlineMs);
    connect(&m_unkeyDeadline, &QTimer::timeout, this, [this] {
        qCWarning(lcRade) << "RAD2 end-of-over did not finish in" << kUnkeyDeadlineMs
                          << "ms; unkeying without it";
        cancelOver(QStringLiteral("end-of-over deadline"));
    });
    m_receiveWindow.setInterval(kReceiveWindowMs);
    connect(&m_receiveWindow, &QTimer::timeout, this, &RadeV2Controller::checkReceiving);
    m_txClockWatch.setInterval(kTxClockCheckMs);
    connect(&m_txClockWatch, &QTimer::timeout, this, &RadeV2Controller::checkTxClock);
    // Said again when the operator asks for it: the first message is long gone.
    connect(&DigitalVoiceModeRegistry::instance(), &DigitalVoiceModeRegistry::inactiveModeRequested,
            this, [this](DigitalVoiceModeId id) {
        if (m_elsewhere && id == DigitalVoiceModeId::RadeV2) { emit providedElsewhere(true); }
    });
    connect(&m_radio, &RadioModel::waveformSessionEvent, this, &RadeV2Controller::onSessionEvent);
    connect(&m_radio, &RadioModel::waveformRxBlock, this, [this](const WaveformRxBlock& block) {
        if (!m_engine || block.name != m_waveformName) { return; }
        m_dataInWindow = true;
        if (std::exchange(m_noData, false)) {
            qCInfo(lcRade) << "RAD2 is receiving waveform data";
            emit receivingData(true);
        }
        RADEV2Engine* engine = m_engine;
        QMetaObject::invokeMethod(engine, [engine, iq = block.iq] { engine->onRxPassband(iq); },
                                  Qt::QueuedConnection);
    });
    connect(&m_radio, &RadioModel::waveformTxClock, this,
            [this](const QString& name, int samples, bool synthesized) {
        if (!m_engine || name != m_waveformName) { return; }
        m_txClockSeen = m_txClockSeen || !synthesized;
        RADEV2Engine* engine = m_engine;
        QMetaObject::invokeMethod(engine, [engine, samples, synthesized] {
            engine->onTxClockTick(samples, synthesized);
        }, Qt::QueuedConnection);
    });
}

RadeV2Controller::~RadeV2Controller()
{
    deactivate();
}

void RadeV2Controller::setAudioEngine(AudioEngine* audio)
{
    m_audio = audio;
}

// RFC §10.1, derived from the V2 OFDM source rather than from V1, whose modem
// is wider and carries pilots:
//
//   Nc=14 carriers, 62.5 Hz spacing, indices 17–30 = 1062.5–1875.0 Hz
//   null-to-null occupancy ~1000–1937.5 Hz, centroid 1468.75 Hz (not 1500)
//   receiver acquisition range ±31.25 Hz
//
// rx_filter [800, 2200] leaves ~181 Hz of guard below the modem's own BPF edge
// and ~244 Hz above, both far beyond what the receiver can acquire over, so
// nothing decodable is clipped. Measured flat 1000–2000 Hz with a brick-wall
// transition (RFC §10.3). The name and the modes come from the registry: RAD2
// on DIGU, the data variant on every band, with no DIGL (§10.1, §10.11).
WaveformSpec RadeV2Controller::waveformSpec()
{
    const DigitalVoiceModeDescriptor& mode =
        DigitalVoiceModeRegistry::descriptor(DigitalVoiceModeId::RadeV2);
    WaveformSpec spec;
    spec.name = QStringLiteral("%1-%2").arg(mode.waveformName)
                    .arg(QRandomGenerator::system()->bounded(0x100000), 5, 16, QLatin1Char('0'));
    spec.radioMode = mode.radioMode;
    spec.underlyingMode = mode.underlyingMode;
    spec.version = QStringLiteral("0.0.1");
    spec.rxFilterLowHz = 800;
    spec.rxFilterHighHz = 2200;
    spec.rxFilterDepth = 256;
    spec.transmits = true;
    return spec;
}

void RadeV2Controller::ensureRegistered()
{
    if (m_registered || m_registering || m_elsewhere || !m_radio.isConnected()
        || !m_radio.backendCapabilities().waveformHost.has_value()) {
        return;
    }
    if (!RADEV2Engine::isAvailable()) {
        qCWarning(lcRade) << "RAD2 is not offered: this build has no RADE V2 codec";
        return;
    }
    const WaveformSpec spec = waveformSpec();
    m_waveformName = spec.name;
    m_registering = true;
    const ReceiveDispatch dispatched = m_radio.requestWaveformSession(
        {WaveformSessionRequest::Action::Open, spec.name, spec, {}}, this,
        [this](const RadioControlReply& reply) {
            m_registering = false;
            if (reply.kind != RadioControlReply::Kind::Accepted) {
                // The visible symptom of a failed registration is a mode that
                // never appears, which looks like nothing happening at all.
                qCWarning(lcRade) << "RAD2 waveform registration failed —" << reply.message
                                  << "— RAD2 will not be offered";
                if (reply.kind == RadioControlReply::Kind::Failed) { emit unavailable(reply.message); }
            }
        });
    if (dispatched == ReceiveDispatch::Unsupported) { m_registering = false; }
}

void RadeV2Controller::teardown()
{
    deactivate();
    if (m_registered || m_registering || m_elsewhere) {
        request(WaveformSessionRequest::Action::Close);
    }
    m_registered = false;
    m_registering = false;
    m_elsewhere = false;
    // Release the registry claim taken on registration, or the next session,
    // and any other digital-voice mode, finds RAD2 still holding it.
    DigitalVoiceModeRegistry::instance().deactivateMode(DigitalVoiceModeId::RadeV2);
}

void RadeV2Controller::request(WaveformSessionRequest::Action action, const QString& reason)
{
    m_radio.requestWaveformSession({action, m_waveformName, {}, reason});
}

void RadeV2Controller::onSessionEvent(const WaveformSessionEvent& event)
{
    if (event.name != m_waveformName) { return; }
    using Kind = WaveformSessionEvent::Kind;
    switch (event.kind) {
    case Kind::Opened: {
        m_registered = true;
        if (std::exchange(m_elsewhere, false)) { emit providedElsewhere(false); }
        // Registering with the radio is only half of it. SliceModel::setMode()
        // resolves RAD2 through the registry and refuses unless the mode is
        // running; refused, it returns early, so the mode combo shows RAD2
        // while the slice stays in USB and keying sends nothing. D-STAR
        // satisfies the same gate when its helper starts.
        DigitalVoiceModeRegistry& registry = DigitalVoiceModeRegistry::instance();
        registry.activateMode(DigitalVoiceModeId::RadeV2);
        qCInfo(lcRade) << "RAD2 waveform registered; the radio offers it in each slice's mode list";
        // A slice can be in RAD2 already: the radio restores one as soon as
        // `waveform create` answers, and another client may have provided it. Its
        // report could not claim the slice then, so it is applied again. The first
        // slice keeps the mode; a second goes back to the mode it had.
        const QList<SliceModel*> slices = m_radio.slices();
        for (SliceModel* slice : slices) {
            if (slice->mode().compare(QLatin1String(kRad2), Qt::CaseInsensitive) != 0) { continue; }
            SliceDelta report;
            report.mode = slice->mode();
            slice->applyChanges(report);
        }
        if (const int id = registry.activeSliceId(DigitalVoiceModeId::RadeV2); id >= 0) {
            activate(id);
        }
        break;
    }
    case Kind::Failed:
        qCWarning(lcRade) << "RAD2 waveform failed —" << event.message;
        // A first registration reports its refusal as the reply to the request. One
        // that was waiting for another program had its reply when it began to wait.
        if (std::exchange(m_elsewhere, false)) { emit unavailable(event.message); }
        break;
    case Kind::Yielded:
        qCInfo(lcRade) << "another client already provides RAD2 on this radio; waiting for it";
        m_registered = false;
        m_elsewhere = true;
        if (m_txActive) { m_radio.cancelLocalTransmit(); }
        deactivate();
        leaveForeignRad2();
        emit providedElsewhere(true);
        break;
    case Kind::Closed:
        m_registered = false;
        m_elsewhere = false;
        deactivate();
        DigitalVoiceModeRegistry::instance().deactivateMode(DigitalVoiceModeId::RadeV2);
        break;
    case Kind::ReadyToUnkey:
        onReadyToUnkey();
        break;
    case Kind::TxStateChanged:
    case Kind::TxCancelled:
        break;
    }
}

// A slice of ours in another client's RAD2 sends it our receive audio, mixed into its
// own on one stream, and would ask it for our transmit audio.
void RadeV2Controller::leaveForeignRad2()
{
    DigitalVoiceModeRegistry& registry = DigitalVoiceModeRegistry::instance();
    const std::optional<DigitalVoiceSliceClaim> claim =
        registry.deactivateMode(DigitalVoiceModeId::RadeV2);
    const QList<SliceModel*> slices = m_radio.slices();
    for (SliceModel* slice : slices) {
        if (slice->mode().compare(QLatin1String(kRad2), Qt::CaseInsensitive) != 0) { continue; }
        const bool claimed = claim && claim->sliceId == slice->sliceId()
            && claim->instance == slice->digitalVoiceInstance() && !claim->previousMode.isEmpty();
        slice->setMode(claimed ? claim->previousMode
                               : DigitalVoiceModeRegistry::descriptor(
                                     DigitalVoiceModeId::RadeV2).underlyingMode);
    }
}

// Without a codec the slice would be silent, and transmit an empty carrier.
void RadeV2Controller::leaveWithoutCodec(int sliceId)
{
    qCWarning(lcRade) << "RAD2 has no codec running; slice" << sliceId << "leaves the mode";
    // From inside the report that put the slice there, so not at once.
    const SliceModel* original = m_radio.slice(sliceId);
    if (!original) { return; }
    QMetaObject::invokeMethod(this, [this, sliceId, instance = original->digitalVoiceInstance()] {
        if (m_engine && m_sliceId == sliceId) { return; }  // it has one by now
        SliceModel* slice = m_radio.slice(sliceId);
        if (!slice || slice->digitalVoiceInstance() != instance
            || slice->mode().compare(QLatin1String(kRad2), Qt::CaseInsensitive) != 0) {
            return;
        }
        const std::optional<DigitalVoiceSliceClaim> claim =
            DigitalVoiceModeRegistry::instance().activeClaim();
        const bool claimed = claim && claim->mode == DigitalVoiceModeId::RadeV2
            && claim->sliceId == sliceId && claim->instance == instance && !claim->previousMode.isEmpty();
        slice->setMode(claimed ? claim->previousMode
                               : DigitalVoiceModeRegistry::descriptor(
                                     DigitalVoiceModeId::RadeV2).underlyingMode);
        emit codecFailed();
    }, Qt::QueuedConnection);
}

void RadeV2Controller::activate(int sliceId)
{
    if (m_elsewhere) {
        // From inside the report that put the slice there, so not at once.
        QMetaObject::invokeMethod(this, [this] {
            if (m_elsewhere) { leaveForeignRad2(); }
        }, Qt::QueuedConnection);
        return;
    }
    if (m_sliceId == sliceId && m_engine) { return; }
    if (m_sliceId >= 0 && m_sliceId != sliceId) { deactivate(); }

    SliceModel* slice = m_radio.slice(sliceId);
    if (!slice) { return; }

    // Normally registered already: the slice could not be in RAD2 otherwise.
    // Kept for the radio restoring the mode across a reconnect.
    ensureRegistered();
    if (!m_registered) {
        if (m_registering) { return; }  // started on Opened
        qCWarning(lcRade) << "slice" << sliceId << "is in RAD2 but no waveform is registered";
        return;
    }
    if (m_wedged) {
        leaveWithoutCodec(sliceId);
        return;
    }

    m_sliceId = sliceId;

    // Any other filter is the operator's, or the registered one already.
    if (slice->filterLow() == kCreatedFilterLowHz && slice->filterHigh() == kCreatedFilterHighHz) {
        const WaveformSpec spec = waveformSpec();
        slice->setFilterWidth(spec.rxFilterLowHz, spec.rxFilterHighHz);
    }

    m_engine = new RADEV2Engine;  // no parent: moved to the worker
    m_thread = new QThread(this);
    m_thread->setObjectName(QStringLiteral("RADEV2Engine"));
    m_engine->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_engine, &QObject::deleteLater);
    AetherSDR::startStreamThread(m_thread);   // High QoS; see AppActivity.h

    bool started = false;
    RADEV2Engine* engine = m_engine;
    QMetaObject::invokeMethod(engine, [engine, &started] { started = engine->start(); },
                              Qt::BlockingQueuedConnection);
    if (!started) {
        m_sliceId = -1;  // never engaged
        deactivate();
        leaveWithoutCodec(sliceId);
        return;
    }

    // Codec → radio. Each crosses from the worker to this thread.
    const QString name = m_waveformName;
    connect(m_engine, &RADEV2Engine::decodedAudioReady, this,
            [this, name](const std::vector<float>& mono) {
        m_radio.submitWaveformAudio(name, WaveformAudioPath::Receive, mono);
    });
    connect(m_engine, &RADEV2Engine::txBegun, this, [this](quint64 over) { m_codecOver = over; });
    connect(m_engine, &RADEV2Engine::modulatedAudioReady, this,
            [this, name](const std::vector<float>& mono) {
        // What a stalled codec still held for an earlier over, its end-of-over
        // included, must not go out in this one.
        if (m_codecOver != m_over) { return; }
        m_radio.submitWaveformAudio(name, WaveformAudioPath::Transmit, mono);
    });
    // §7.1 T3: the codec, not the PTT hook, starts the drain, because only the
    // codec knows when the over is really over. Nothing else starts the host's
    // synthesized clock, and without it the tail never goes out and
    // ReadyToUnkey never arrives.
    //
    // Only for the over being ended: a codec that stalled past the deadline can
    // report the old tail after the operator has keyed again.
    connect(m_engine, &RADEV2Engine::txTailQueued, this, [this] {
        if (m_unkeyPending && m_codecOver == m_over) {
            request(WaveformSessionRequest::Action::EndTx);
        }
    });
    connect(m_engine, &RADEV2Engine::txTailComplete, this, [this] {
        if (m_unkeyPending && m_codecOver == m_over) {
            request(WaveformSessionRequest::Action::TailComplete);
        }
    });

    connect(m_engine, &RADEV2Engine::syncChanged, this, [this](bool synced) {
        if (synced) { setTuneHint(0); }
        emit syncChanged(synced);
    });
    connect(m_engine, &RADEV2Engine::snrChanged, this, &RadeV2Controller::snrChanged);
    connect(m_engine, &RADEV2Engine::freqOffsetChanged, this, &RadeV2Controller::freqOffsetChanged);
    connect(m_engine, &RADEV2Engine::tuneHintChanged, this, [this](int direction) {
        setTuneHint((m_txActive || m_radio.isRadioTransmitting()) ? 0 : direction);
    });
    connect(m_engine, &RADEV2Engine::textDecoded, this, &RadeV2Controller::textDecoded);

    // §7.1b: sync alone checks nothing. A conjugation error acquires and stays
    // acquired; SNR is the only tell, so the two are always logged together.
    connect(m_engine, &RADEV2Engine::syncChanged, this, [this](bool synced) {
        qCInfo(lcRade) << "RADE V2: sync" << synced << "snr"
                       << (m_engine ? m_engine->snrDb() : 0.0f) << "dB";
    });

    emit engaged(sliceId);

    // §9: the transmit clock comes from the radio and the audio from the PC mic.
    // AudioEngine emits txRawPcmReady while updateTxRouting() has the raw-mic tap
    // on.
    if (m_audio) {
        connect(m_audio, &AudioEngine::txRawPcmReady, m_engine, &RADEV2Engine::feedTxAudio,
                Qt::QueuedConnection);
    }

    m_sliceTxConn = connect(slice, &SliceModel::txSliceChanged, this, [this] {
        updateTxRouting();
        adoptTransmission();
    });
    updateTxRouting();

    // Layer 3: MOX edges and PTT intent. Keying takes media authority from
    // TxCoordinator. Transmit ending while an over is still open is an unkey this
    // class did not finish: an interlock, a stop, the time-out, a lost connection,
    // or PTT released at the radio. The carrier is already gone or going, so there
    // is no tail to send and nothing to hold. Layer 2 is onReadyToUnkey().
    m_producer = m_radio.registerTxProducer(m_engine);
    m_hardwareMic = m_radio.registerTxProducer(m_engine, true);
    m_pttIntentConn = connect(&m_radio, &RadioModel::localTransmitEngaged, this,
                              &RadeV2Controller::beginOver);
    m_moxConn = connect(&m_radio.transmitModel(), &TransmitModel::moxChanged, this,
                        [this](bool tx) {
        if (!m_engine) { return; }
        if (tx) {
            setTuneHint(0);
            // TUNE and the ATU key the radio's own carrier: there is no over to send.
            // PTT still starts one, through localTransmitEngaged. Nor for CW text or
            // another keyer, which must not open the microphone.
            if (!tuning() && m_radio.pttForMicrophone()) { beginOver(); }
        } else {
            m_overWaiting = false;
            if (m_txActive) { cancelOver(QStringLiteral("transmit was ended")); }
        }
    });
    // An unkey from the radio's side: PTT released at the radio, or another client.
    // The radio holds UNKEY_REQUESTED, with RF up, for as long as its transmit
    // packets are answered (up to 10.2 s on a FLEX-8400), and transmit is not
    // reported ended until READY. So the answers stop here.
    m_interlockConn = connect(&m_radio, &RadioModel::ownInterlockStateReported, this,
                              &RadeV2Controller::onInterlock);
    m_txInhibitConn = connect(&m_radio, &RadioModel::panTransmitInhibitChanged, this, [this] {
        if (m_unkeyPending && transmitInhibited()) {
            cancelOver(QStringLiteral("transmit is inhibited"));
        }
    });

    applyTxCallsign();

    // Leaving RAD2 by any route (another client, a profile load, TCI) is the
    // deactivation. §7.1 N1: the radio reverts the slice on its own, so this
    // tears down our side only.
    m_sliceModeConn = connect(slice, &SliceModel::modeChanged, this, [this](const QString& mode) {
        if (mode.compare(QLatin1String(kRad2), Qt::CaseInsensitive) != 0) { deactivate(); }
    });

    m_dataInWindow = false;
    m_noData = false;
    m_txInWindow = m_radio.isRadioTransmitting();
    m_radioTxConn = connect(&m_radio, &RadioModel::radioTransmittingChanged, this,
                            [this](bool tx) {
        m_txInWindow = m_txInWindow || tx;
        if (tx) { setTuneHint(0); }
    });
    m_receiveWindow.start();

    qCInfo(lcRade) << "RADE V2 codec running on slice" << sliceId;
    adoptTransmission();
}

// A radio can register the waveform and then send its data where we cannot hear
// it: a relay or a firewall that does not pass the waveform's own UDP port. It
// reports nothing, so the missing packets are the only sign.
void RadeV2Controller::checkReceiving()
{
    const bool data = std::exchange(m_dataInWindow, false);
    const bool transmitting = m_radio.isRadioTransmitting();
    // Carried into the next window, which began while the radio was transmitting.
    const bool transmitted = std::exchange(m_txInWindow, transmitting) || transmitting;
    if (data || transmitted) { return; }
    if (!std::exchange(m_noData, true)) {
        qCWarning(lcRade) << "RAD2 is selected on slice" << m_sliceId
                          << "but no waveform data has arrived from the radio in"
                          << m_receiveWindow.interval() << "ms";
    }
    emit receivingData(false);
}

void RadeV2Controller::watchTxClock()
{
    m_txClockSeen = false;
    m_txClockMisses = 0;
    m_txClockWatch.start();
}

bool RadeV2Controller::carrierUp() const
{
    return m_ownsTx && m_radio.isRadioTransmitting() && m_radio.txOwnedByUs();
}

void RadeV2Controller::onInterlock(const QString& state)
{
    // First, so that a TRANSMITTING counts for the over begun here. The model sends the held
    // key-on for the same reports, or has already ended transmit instead.
    if ((state == QLatin1String("READY") || state == QLatin1String("RECEIVE")
         || state == QLatin1String("TRANSMITTING"))
        && std::exchange(m_overWaiting, false) && m_radio.transmitModel().isTransmitting()) {
        beginOver();
    }
    // Only UNKEY_REQUESTED itself holds RF up while it is answered. PTT_REQUESTED can last
    // as long as an amplifier needs.
    if (state != QLatin1String("UNKEY_REQUESTED")) { m_unkeySwallowed = false; }
    if (state == QLatin1String("TRANSMITTING")) {
        if (!m_ownsTx) { return; }
        // Also with no over open: whatever keyed the radio, nothing else would notice.
        const bool first = !std::exchange(m_radioKeyed, true);
        if (first || !m_txClockWatch.isActive()) { watchTxClock(); }
    } else if (state == QLatin1String("UNKEY_REQUESTED")) {
        const bool late = std::exchange(m_lateUnkeyDue, false);
        if (!m_txActive) {
            m_unkeyReported = true;
            return;
        }
        if ((!m_radioKeyed || late) && m_overEnded.isValid()
            && m_overEnded.elapsed() < kLateUnkeyMs) {
            // The previous over's: this one has not been reported yet, or the TRANSMITTING
            // that was is the previous one's too. The check unkeys if the radio stays there.
            m_radioKeyed = false;
            m_unkeySwallowed = true;
            watchTxClock();
            return;
        }
        m_unkeyReported = true;
        cancelOver(QStringLiteral("the radio is unkeying"));
    } else if (state == QLatin1String("READY") || state == QLatin1String("RECEIVE")) {
        // Nothing of the previous over's is still to come.
        m_lateUnkeyDue = false;
        if (!m_txActive) { m_unkeyReported = true; }
    }
}

// The radio sends transmit audio requests only to the client it takes for RAD2's
// provider. Without them the carrier is up with nothing on it.
void RadeV2Controller::checkTxClock()
{
    if (m_overWaiting) {
        if (++m_txClockMisses < kTxClockMisses) { return; }
        m_txClockWatch.stop();
        m_overWaiting = false;
        qCWarning(lcRade) << "RAD2 was keyed but the radio has not finished the last over in"
                          << kTxClockCheckMs * kTxClockMisses << "ms; unkeying";
        m_radio.cancelLocalTransmit();
        return;
    }
    if (m_unkeyPending || (!m_txActive && !carrierUp())) {
        m_txClockWatch.stop();
        return;
    }
    // An over the radio has not reported yet, or no longer does, has no carrier to watch.
    // Except while it is still unkeying from what we took for the last one: answered, it
    // keeps RF up.
    if (tuning() || (m_txActive && !carrierUp() && !m_unkeySwallowed)) {
        m_txClockMisses = 0;
        return;
    }
    if (std::exchange(m_txClockSeen, false) && m_txActive && !m_unkeySwallowed) {
        m_txClockMisses = 0;
        return;
    }
    if (++m_txClockMisses < kTxClockMisses) { return; }
    m_txClockWatch.stop();
    qCWarning(lcRade) << (m_unkeySwallowed ? "the radio has not left the last over in"
                          : m_txActive ? "RAD2 is keyed but the radio has asked for no audio in"
                                     : "the radio transmits on the RAD2 slice with no over open for")
                      << kTxClockCheckMs * kTxClockMisses << "ms; unkeying";
    const bool over = m_txActive && !m_unkeySwallowed;
    // cancelOver() follows from the unkey this reports.
    m_radio.cancelLocalTransmit();
    // Otherwise it was a keyer RAD2 has no part in, or an unkey.
    if (over) { emit overNotClocked(); }
}

// Follows the TX slice. The operator can transmit on another slice while RAD2
// goes on receiving; that over needs the ordinary voice path and an unkey that
// nothing delays.
void RadeV2Controller::updateTxRouting()
{
    const SliceModel* slice = m_radio.slice(m_sliceId);
    const bool owns = m_engine && slice && slice->isTxSlice();
    if (owns == m_ownsTx) { return; }
    m_ownsTx = owns;

    if (!owns) {
        m_overWaiting = false;
        m_radio.transmitModel().clearPttOffHook();
        if (m_txActive) {
            // Transmit moved away mid-over. The far end loses the end-of-over;
            // an unkey already held must still be let go.
            cancelOver(QStringLiteral("the TX slice moved"));
        }
        // The raw-mic tap: on, AudioEngine emits txRawPcmReady and skips the voice
        // path, which is all V2 wants and nothing any other slice can use.
        if (m_audio) { m_audio->setRadeMode(false); }
        emit microphoneTaken(false);
        return;
    }

    if (m_audio) { m_audio->setRadeMode(true); }
    emit microphoneTaken(true);
    // §7.1 T3: after the operator unkeys, the ~120 ms end-of-over tail still
    // has to go out, so the unkey is intercepted, the tail is clocked out, and
    // only ReadyToUnkey releases the transmitter.
    //
    // Layer 1: the PTT-off hook runs before setMox(false), so the carrier is
    // still up while the tail drains.
    m_radio.transmitModel().setPttOffHook([this](TransmitModel::PttRelease release) {
        if (m_unkeyPending) { return; }
        if (!m_txActive) {  // the over was cancelled: no tail to wait for
            release.release();
            return;
        }
        // Captured, not rebuilt later: it carries the fence for this over.
        m_pttRelease = std::move(release);
        holdUnkey();
        // The end-of-over never delays a safety unkey (Principle VI).
        if (transmitInhibited()) { cancelOver(QStringLiteral("transmit is inhibited")); }
    });
}

bool RadeV2Controller::transmitInhibited() const
{
    const SliceModel* slice = m_radio.slice(m_sliceId);
    return slice && m_radio.panTransmitInhibited(slice->panId());
}

bool RadeV2Controller::tuning() const
{
    const TransmitModel& tx = m_radio.transmitModel();
    return tx.isTuning() || tx.atuStatus() == ATUStatus::InProgress
        || m_radio.tunerModel().isTuning();
}

// Transmit was already on when RAD2 took it: the TX slice moved here, or this slice
// entered the mode.
void RadeV2Controller::adoptTransmission()
{
    if (!m_engine || !m_ownsTx || m_txActive) { return; }
    if (tuning() || !m_radio.transmitModel().isTransmitting()) {
        // Our own DAX transmission is on the air without the model saying so.
        if (carrierUp()) { watchTxClock(); }
        return;
    }
    if (m_radio.pttForMicrophone() && !m_radio.isRadioTransmitting()) {
        // Keyed right after the change was asked for. The radio had that first.
        beginOver();
        return;
    }
    // A recording, packet, CW or a program's own audio, none of which RAD2 sends. Or the
    // radio was on the air in another mode: a FLEX-8400 then asks for RAD2's audio and
    // puts out no power, so an over would be lost without a sign.
    qCWarning(lcRade) << "the radio was transmitting when RAD2 took it; unkeying";
    m_radio.cancelLocalTransmit();
    emit transmissionStopped();
}

void RadeV2Controller::beginOver()
{
    if (!m_engine || !m_ownsTx) { return; }
    if (m_txActive && !m_unkeyPending) { return; }
    if (!m_txActive && m_radio.isRadioUnkeying() && m_radio.txOwnedByUs()) {
        // Answering the radio now would keep it in the last over. The model holds the
        // key-on as well; onInterlock() goes on from here.
        if (!std::exchange(m_overWaiting, true)) { watchTxClock(); }
        return;
    }
    // Keyed again during the tail, the radio never left TRANSMITTING, so it will not
    // report it again.
    if (!m_txActive) {
        // Had the radio reported TRANSMITTING for the last over, its unkey would come before
        // this over's and be told apart by that.
        m_lateUnkeyDue = !m_radioKeyed && !m_unkeyReported && m_overEnded.isValid()
            && m_overEnded.elapsed() < kLateUnkeyMs;
        m_radioKeyed = false;
        m_unkeyReported = false;
        m_unkeySwallowed = false;
        // The radio may take both overs for one, and then reports nothing more.
        if (carrierUp()) { watchTxClock(); } else { m_txClockWatch.stop(); }
    } else if (m_radioKeyed) {
        watchTxClock();
    }
    m_txActive = true;
    setTuneHint(0);
    m_unkeyPending = false;
    m_unkeyDeadline.stop();
    m_pttRelease = {};  // the previous over's, if this one cut its tail short
    request(WaveformSessionRequest::Action::BeginTx);
    // Radio-side PTT has no local key operation. Only an owned hardware
    // report can use the coordinator's continuous microphone authority.
    if (m_producer) {
        TxCoordinator::Context context = m_radio.captureTxMedia(*m_producer);
        if (!context.permitsDispatch(TxCoordinator::monotonicMs())
            && m_hardwareMic && m_radio.ownedHardwarePtt()) {
            context = m_radio.captureTxMedia(*m_hardwareMic);
        }
        setRawMicrophoneContext(context);
    }
    // flush() is terminal inside the codec, so a new over resets it (§7.1 T9).
    RADEV2Engine* engine = m_engine;
    QMetaObject::invokeMethod(engine, [engine, over = ++m_over] { engine->beginTx(over); },
                              Qt::QueuedConnection);
}

// Queued ahead of any release, which may let the next over begin.
void RadeV2Controller::cancelCodecOver()
{
    if (RADEV2Engine* engine = m_engine) {
        QMetaObject::invokeMethod(engine, [engine] { engine->cancelTx(); }, Qt::QueuedConnection);
    }
}

// Only for a release that came through the PTT-off hook, which is the ordinary end
// of an over. Every forced unkey goes to cancelOver() instead.
void RadeV2Controller::holdUnkey()
{
    m_unkeyPending = true;
    m_unkeyDeadline.start();
    setRawMicrophoneContext({});
    if (!m_engine) { return; }
    RADEV2Engine* engine = m_engine;
    QMetaObject::invokeMethod(engine, [engine] { engine->endTx(); }, Qt::QueuedConnection);
}

// Layer 2: the tail is out (complete, timed out, cancelled, or never keyed).
// Only now may the carrier drop, and a stuck codec cannot hold it up: the host
// times the tail out, and m_unkeyDeadline covers the wait before the host starts.
void RadeV2Controller::onReadyToUnkey()
{
    if (!m_unkeyPending) { return; }
    m_unkeyDeadline.stop();
    m_txClockWatch.stop();
    m_unkeyPending = false;
    m_txActive = false;
    m_overEnded.start();
    setRawMicrophoneContext({});
    // After a time-out the codec still holds the rest of the over. After a whole tail
    // there is nothing left to drop.
    cancelCodecOver();
    // The captured release is fenced to the over whose tail just drained, so it
    // does nothing if that over was superseded or already stopped. Never a bare
    // setTransmit(false): it could end a newer over.
    std::exchange(m_pttRelease, {}).release();
    // Until the radio reports the unkey, should the release have done nothing.
    if (!m_txActive && carrierUp()) { watchTxClock(); }
}

// Ends the over without its tail, and lets go of an unkey already held.
void RadeV2Controller::cancelOver(const QString& reason)
{
    m_txActive = false;  // first: the release below reports transmit off again
    m_txClockWatch.stop();  // or its misses would count against the next over
    m_overEnded.start();
    setRawMicrophoneContext({});
    cancelCodecOver();
    request(WaveformSessionRequest::Action::CancelTx, reason);
    onReadyToUnkey();  // no-op if the host answered the cancel; covers a closed session
    if (!m_txActive && carrierUp()) { watchTxClock(); }
}

void RadeV2Controller::setRawMicrophoneContext(const TxCoordinator::Context& context)
{
    if (!m_audio) { return; }
    AudioEngine* audio = m_audio.data();
    QMetaObject::invokeMethod(audio, [audio, context] { audio->setRawMicrophoneContext(context); },
                              Qt::QueuedConnection);
}

void RadeV2Controller::applyTxCallsign()
{
    auto& settings = AppSettings::instance();
    QString callsign;
    if (settings.value("FreeDvUseRadioCallsign", "True").toString() == "True"
        && !m_radio.callsign().isEmpty()) {
        callsign = m_radio.callsign();
    } else {
        callsign = settings.value("FreeDvMyCallsign", "").toString().trimmed().toUpper();
    }
    if (callsign.isEmpty()) {
        // The data symbol is sticky (rade_tx_v2.c:48): never setting it sends a
        // continuous run of -1, with nothing to starve and no underrun to
        // report, so the channel looks alive and carries nothing.
        qCWarning(lcRade) << "RAD2 TX callsign not set — the inline data channel will "
                             "transmit nothing; configure callsign in SpotHub FreeDV tab";
        return;
    }
    RADEV2Engine* engine = m_engine;
    QMetaObject::invokeMethod(engine, [engine, callsign] { engine->setTxCallsign(callsign); },
                              Qt::QueuedConnection);
}

void RadeV2Controller::setTuneHint(int direction)
{
    const int clamped = std::clamp(direction, -1, 1);
    if (clamped == m_tuneHint) { return; }
    m_tuneHint = clamped;
    emit tuneHintChanged(clamped);
}

void RadeV2Controller::deactivate()
{
    if (m_sliceId < 0 && !m_engine) { return; }

    setTuneHint(0);
    m_receiveWindow.stop();
    m_noData = false;
    disconnect(m_radioTxConn);
    disconnect(m_sliceModeConn);
    disconnect(m_sliceTxConn);
    if (m_sliceId >= 0) { emit disengaged(m_sliceId); }
    m_sliceId = -1;

    m_radio.transmitModel().clearPttOffHook();
    disconnect(m_pttIntentConn);
    disconnect(m_moxConn);
    disconnect(m_interlockConn);
    disconnect(m_txInhibitConn);
    m_overWaiting = false;
    if (m_txActive || m_unkeyPending) {
        // Leaving RAD2 mid-over (a mode change, a disconnect) would otherwise leave
        // the host answering the radio, and a held unkey with nothing to release it.
        cancelOver(QStringLiteral("RAD2 ended"));
    }
    m_txClockWatch.stop();
    const bool hadMicrophone = std::exchange(m_ownsTx, false);
    m_producer.reset();
    m_hardwareMic.reset();

    if (m_audio) {
        // The microphone context is already revoked, queued to the audio thread that
        // reads it: every path that ends an over does so.
        m_audio->setRadeMode(false);
        if (m_engine) { disconnect(m_audio, &AudioEngine::txRawPcmReady, m_engine, nullptr); }
    }
    if (hadMicrophone) { emit microphoneTaken(false); }

    // The registration deliberately survives. Leaving RAD2 must not stop RAD2
    // being offered, or the operator could never switch back; only teardown()
    // unregisters.
    if (m_engine) {
        disconnect(m_engine, nullptr, this, nullptr);
        auto stopped = std::make_shared<QSemaphore>();
        QMetaObject::invokeMethod(m_engine, [engine = m_engine, stopped] {
            engine->stop();
            stopped->release();
        }, Qt::QueuedConnection);
        // This wait stops every timer that could unkey, so a stalled codec must not
        // hold it with the transmitter up, whichever slice it is on. Only another
        // client's transmission is left alone.
        const bool inTime = stopped->tryAcquire(1, kUnkeyDeadlineMs);
        m_engine = nullptr;  // deleteLater on thread finish owns it
        QThread* thread = std::exchange(m_thread, nullptr);
        thread->quit();
        if (inTime && thread->wait(2000)) {
            delete thread;
        } else {
            // Not waited for any longer: a codec that never answers would hang the
            // application. Nor deleted while it runs, not even at exit.
            qCWarning(lcRade) << "RADE V2 codec did not stop; left behind";
            thread->setParent(nullptr);
            connect(thread, &QThread::finished, thread, &QObject::deleteLater);
            m_wedged = thread;
            if (thread->isFinished()) { thread->deleteLater(); }
            if (!m_radio.isRadioTransmitting() || m_radio.txOwnedByUs()) {
                m_radio.cancelLocalTransmit();
            }
        }
    }
    qCInfo(lcRade) << "RADE V2 deactivated";
}

} // namespace AetherSDR

#endif // AETHER_ENABLE_RADE_V2
