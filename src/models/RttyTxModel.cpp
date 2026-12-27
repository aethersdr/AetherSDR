#include "models/RttyTxModel.h"

#include "core/LogManager.h"
#include "core/RttyTxRoute.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <algorithm>
#include <limits>

namespace AetherSDR {

namespace {

// The transmitter's cushion against GUI-thread stalls. A stall longer than it
// leaves a gap in the keying, which a decoder copies as a broken character.
constexpr int kLeadBufferMs = 300;
constexpr int kPollMs = 20;

GeneratedAudioTiming rttyTiming()
{
    GeneratedAudioTiming t;
    t.leadBufferMs = kLeadBufferMs;
    return t;
}

} // namespace

RttyTxModel::RttyTxModel(RadioModel& radio, AudioEngine* audio, QObject* parent)
    : QObject(parent)
    , m_radio(radio)
    , m_config(RttyTxConfig::load(radio.settingsScope()))
{
    m_route = new RttyTxRoute(m_radio, audio, this);
    wireTransmitter();
    watchSlices();
    m_pollTimer.setInterval(kPollMs);
    connect(&m_pollTimer, &QTimer::timeout, this, &RttyTxModel::poll);
}

void RttyTxModel::wireTransmitter()
{
    // As VoiceKeyerController: the transmitter is parented to the route, so it
    // never outlives what it calls.
    m_tx = new GeneratedAudioTransmitter(m_route, m_route, rttyTiming());
    auto* tx = m_tx;
    auto& txModel = m_radio.transmitModel();
    connect(&m_radio, &RadioModel::daxTxOwnershipChanged, this, &RttyTxModel::onStreamOwnershipChanged);
    connect(&m_radio, &RadioModel::txAudioFinished, tx, &GeneratedAudioTransmitter::onAudioFinished);
    connect(&m_radio, &RadioModel::radioTransmittingChanged, tx, &GeneratedAudioTransmitter::onRadioKeyed);
    connect(&m_radio, &RadioModel::radioTransmitConfirmed, tx, &GeneratedAudioTransmitter::onRadioKeyed);
    connect(&txModel, &TransmitModel::pttBlocked, tx, &GeneratedAudioTransmitter::onPttBlocked);
    connect(&txModel, &TransmitModel::moxChanged, tx, [tx](bool on) {
        if (!on) {
            tx->onKeyReleased();
        }
    });
    connect(&m_radio, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (!connected) {
            m_tx->abort(tr("The radio disconnected."));
        }
        reloadConfig();
        emit availabilityChanged();
    });
    // The radio's identity, which its settings are stored under, comes later.
    connect(&m_radio, &RadioModel::infoChanged, this, &RttyTxModel::reloadConfig);
    connect(&m_radio, &RadioModel::radioTransmittingChanged, this, &RttyTxModel::availabilityChanged);
    // A radio swap changes whether the pane may transmit at all.
    connect(&m_radio, &RadioModel::capabilitiesChanged, this, &RttyTxModel::availabilityChanged);
    connect(&txModel, &TransmitModel::transmittingChanged, this, &RttyTxModel::availabilityChanged);
    connect(tx, &GeneratedAudioTransmitter::phaseChanged, this,
            [this](GeneratedAudioTransmitter::Phase phase) {
        if (phase == GeneratedAudioTransmitter::Phase::Sending) {
            m_playClock.start();
            emit keyed();
        }
    });
    connect(tx, &GeneratedAudioTransmitter::finished, this, &RttyTxModel::onFinished);
}

void RttyTxModel::watchSlices()
{
    const auto watch = [this](SliceModel* slice) {
        connect(slice, &SliceModel::modeChanged, this, &RttyTxModel::onSliceStateChanged);
        connect(slice, &SliceModel::txSliceChanged, this, &RttyTxModel::onSliceStateChanged);
    };
    for (SliceModel* slice : m_radio.slices()) {
        watch(slice);
    }
    connect(&m_radio, &RadioModel::sliceAdded, this, [this, watch](SliceModel* slice) {
        watch(slice);
        onSliceStateChanged();
    });
    connect(&m_radio, &RadioModel::sliceRemoved, this, &RttyTxModel::onSliceStateChanged);
    // A reconnect gives a slice its slot back without adding a new one.
    connect(&m_radio, &RadioModel::slotOccupancyChanged, this, &RttyTxModel::onSliceStateChanged);
}

void RttyTxModel::reloadConfig()
{
    const RttyTxConfig config = RttyTxConfig::load(m_radio.settingsScope());
    if (config == m_config) {
        return;
    }
    m_config = config;
    emit configChanged();
}

void RttyTxModel::setPaneSlice(const SliceModel* slice)
{
    m_route->setPaneSlice(slice);
    onSliceStateChanged();
}

void RttyTxModel::onSliceStateChanged()
{
    if (isTransmitting()) {
        const QString refusal = m_route->sliceRefusal();
        if (!refusal.isEmpty()) {
            m_tx->abort(refusal);
        }
    }
    emit availabilityChanged();
}

void RttyTxModel::onStreamOwnershipChanged()
{
    // As the voice keyer: the stream's create reply comes before the radio
    // confirms it. Once keyed, RadioModel itself unkeys an input whose stream
    // is lost (noteDaxTxInput()).
    if (m_tx->phase() != GeneratedAudioTransmitter::Phase::WaitingForStream) {
        return;
    }
    if (m_route->streamReady()) {
        m_tx->onStreamReady();
    } else if (m_radio.noticeDaxTxKeyRefused(QStringLiteral("RTTY"), true)) {
        m_tx->abort(tr("The radio's DAX TX stream is not selected."));
    }
}

RttyTxModel::Tones RttyTxModel::tonesFor(const SliceModel& slice, bool reverse)
{
    const double mark = slice.rttyMark();
    const double space = mark + slice.rttyShift();
    return reverse ? Tones{space, mark} : Tones{mark, space};
}

QString RttyTxModel::startRefusal() const
{
    return m_route->startRefusal();
}

bool RttyTxModel::transmitSupported() const
{
    return m_route->familyRefusal().isEmpty();
}

bool RttyTxModel::transmit(double baud, bool reverse, QString& error,
                           const TxCoordinator::Request* origin)
{
    if (isTransmitting()) {
        stopAfterQueue();
        return true;
    }
    error = startRefusal();
    if (!error.isEmpty()) {
        return false;
    }
    const Tones tones = tonesFor(*m_radio.txSlice(), reverse);   // the pane's slice, or refused above
    if (!m_stream.begin(tones.markHz, tones.spaceHz, baud, m_config.modem, m_config.driveDbFs,
                        m_config.idleLimitS * 1000)) {
        error = tr("Mark %1 Hz and space %2 Hz at %3 baud cannot be sent.")
                    .arg(tones.markHz).arg(tones.spaceHz).arg(baud);
        return false;
    }
    m_playedFrames = 0;
    m_playClock.invalidate();
    const bool started = origin ? m_tx->start(m_stream, error, *origin) : m_tx->start(m_stream, error);
    if (!started) {
        return false;
    }
    m_pollTimer.start();
    qCInfo(lcDax).noquote() << "RTTY TX: start mark" << tones.markHz << "space" << tones.spaceHz
                            << "baud" << baud << "drive" << m_config.driveDbFs << "dBFS";
    emit transmittingChanged(true);
    return true;
}

bool RttyTxModel::send(double baud, bool reverse, QString& error, const TxCoordinator::Request* origin)
{
    if (!isTransmitting()) {
        if (m_stream.pending().isEmpty()) {
            error = tr("There is no text to send.");
            return false;
        }
        if (!transmit(baud, reverse, error, origin)) {
            return false;
        }
    }
    stopAfterQueue();
    return true;
}

void RttyTxModel::stopAfterQueue()
{
    if (!isTransmitting() || m_stream.endRequested()) {
        return;
    }
    qCInfo(lcDax) << "RTTY TX: stop after" << m_stream.pending().size() << "characters";
    m_stream.requestEnd();
    emit stopRequestedChanged();
}

void RttyTxModel::abort()
{
    if (!isTransmitting()) {
        return;
    }
    qCInfo(lcDax) << "RTTY TX: abort";
    m_tx->stop();
}

void RttyTxModel::append(const QString& text)
{
    if (text.isEmpty()) {
        return;
    }
    m_stream.append(text);
    reportPending();
}

bool RttyTxModel::removeLast()
{
    const bool removed = m_stream.removeLast();
    reportPending();
    return removed;
}

void RttyTxModel::setPending(const QString& text)
{
    m_stream.setPending(text);
    reportPending();
}

bool RttyTxModel::setConfig(const RttyTxConfig& config)
{
    const RttyTxConfig wanted = config.clamped();
    if (!wanted.save(m_radio.settingsScope())) {
        return false;
    }
    m_config = wanted;
    return true;
}

void RttyTxModel::poll()
{
    if (m_playClock.isValid()) {
        const qint64 elapsed = m_playClock.elapsed() * RttyTxStream::kSampleRate / 1000;
        const qint64 sent = qint64(m_tx->sentMs()) * RttyTxStream::kSampleRate / 1000;
        m_playedFrames = std::max(m_playedFrames, std::min(elapsed, sent));
        const QString text = m_stream.markPlayed(m_playedFrames);
        if (!text.isEmpty()) {
            emit textSent(text);
        }
    }
    reportPending();
    if (isTransmitting() && m_stream.idleExpired() && !m_stream.endRequested()
        && m_stream.pending().isEmpty()) {
        m_tx->abort(tr("Nothing was typed for %1 s.").arg(m_config.idleLimitS));
    }
}

void RttyTxModel::reportPending()
{
    if (m_stream.pending() == m_reportedPending) {
        return;
    }
    m_reportedPending = m_stream.pending();
    emit pendingChanged(m_reportedPending);
}

void RttyTxModel::onFinished(GeneratedAudioTransmitter::Outcome outcome, const QString& reason)
{
    using Outcome = GeneratedAudioTransmitter::Outcome;
    m_pollTimer.stop();
    QString text;
    if (outcome == Outcome::Completed) {
        // Drained and past the tail: all of it has gone out.
        text = m_stream.markPlayed(std::numeric_limits<int64_t>::max());
    } else {
        text = m_stream.markPlayed(m_playedFrames);
        m_stream.reclaimUnplayed();
    }
    if (!text.isEmpty()) {
        emit textSent(text);
    }
    reportPending();

    const QString why = !m_route->keyRefusal().isEmpty() ? m_route->keyRefusal()
        : !m_radio.rttyEndReason().isEmpty() ? m_radio.rttyEndReason() : reason;
    qCInfo(lcDax).noquote() << "RTTY TX: end"
                            << (outcome == Outcome::Completed ? "completed" : "stopped") << why;
    emit transmittingChanged(false);
    emit availabilityChanged();
    emit overEnded(why);
}

} // namespace AetherSDR
