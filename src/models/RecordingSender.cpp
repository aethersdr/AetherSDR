#include "models/RecordingSender.h"

#include "core/ClientPuduMonitor.h"
#include "core/GeneratedAudioTransmitter.h"
#include "core/VoiceKeyerTxRoute.h"
#include "models/BandSettings.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "models/VoiceKeyerController.h"

#include <utility>

namespace AetherSDR {

namespace {

// The transmitter takes stereo float at the recording's own rate.
QByteArray floatStereo(const QByteArray& int16Stereo)
{
    const qsizetype samples = int16Stereo.size() / qsizetype(sizeof(qint16));
    QByteArray out(samples * qsizetype(sizeof(float)), Qt::Uninitialized);
    const auto* in = reinterpret_cast<const qint16*>(int16Stereo.constData());
    auto* to = reinterpret_cast<float*>(out.data());
    for (qsizetype i = 0; i < samples; ++i) {
        to[i] = float(in[i]) / 32768.0f;
    }
    return out;
}

} // namespace

RecordingSender::RecordingSender(RadioModel& radio, ClientPuduMonitor& monitor,
                                 VoiceKeyerController& keyer, QObject* parent)
    : QObject(parent), m_radio(radio), m_monitor(monitor), m_keyer(keyer)
{
    connect(&m_keyer.transmitter(), &GeneratedAudioTransmitter::finished, this,
            [this](GeneratedAudioTransmitter::Outcome outcome, const QString& reason) {
        onFinished(outcome == GeneratedAudioTransmitter::Outcome::Failed, reason);
    });
    connect(&m_radio, &RadioModel::localTransmitEngaged, this, &RecordingSender::onOperatorKeyed);
    m_radio.setPlaybackOnAir({
        [this](const TxCoordinator::Request* request) {
            return m_sending && !(request && m_keyer.route().keysWith(*request));
        },
        [this] { stop(); }});
    // After the radio's report is done with.
    connect(&m_radio, &RadioModel::ownedHardwarePttReported, this, [this] { stop(); },
            Qt::QueuedConnection);
    // Why the last one ended is old news with the next recording or playback.
    const auto forget = [this] {
        if (!m_sending && !m_notice.isEmpty()) {
            m_notice.clear();
            emit changed();
        }
    };
    connect(&m_monitor, &ClientPuduMonitor::recordingStarted, this, forget);
    connect(&m_monitor, &ClientPuduMonitor::playbackStarted, this, forget);
    // A lit MOX switched off: the operator ends what is on the air.
    connect(&m_radio, &RadioModel::unheldMoxReleased, this, [this] { stop(); });
}

RecordingSender::~RecordingSender()
{
    m_radio.setPlaybackOnAir({});
    blockSignals(true);   // whoever listens may hold this by the pointer being cleared
    stop();
}

bool RecordingSender::canSend() const
{
    return m_monitor.hasChainRecording();
}

void RecordingSender::toggle()
{
    if (m_sending) {
        stop();
    } else {
        start();
    }
}

void RecordingSender::toggleFrom(const TxCoordinator::Request& origin)
{
    if (m_sending) {
        stop();
    } else {
        start(&origin);
    }
}

void RecordingSender::start(const TxCoordinator::Request* origin)
{
    if (!canSend()) {
        return;
    }
    m_notice.clear();
    m_monitor.stopPlayback();
    // Its own copy: the next REC writes over the recording.
    const QByteArray pcm = floatStereo(m_monitor.chainRecording());
    m_sending = true;
    watchSlice();
    QString error;
    bool started = m_keyer.canSendRecording(error);
    if (started) {
        // The route's own key-down skips the band-edge check, which MOX makes.
        const QString routeRefusal = m_keyer.route().startRefusal();
        error = routeRefusal.isEmpty() ? m_radio.voiceTransmitRefusal() : routeRefusal;
        GeneratedAudioTransmitter& tx = m_keyer.transmitter();
        started = error.isEmpty() && (origin ? tx.start(pcm, error, *origin) : tx.start(pcm, error));
    }
    if (!started) {
        onFinished(true, error);
        return;
    }
    if (m_sending) {   // not ended while it started
        m_notice = tr("Transmitting a recording");
        emit changed();
    }
}

void RecordingSender::stop(const QString& notice)
{
    if (!m_sending) {
        return;
    }
    m_keyer.transmitter().stop();
    if (!notice.isEmpty()) {
        m_notice = notice;
        emit changed();
    }
}

// Another band, mode or transmit slice is another transmission.
void RecordingSender::watchSlice()
{
    SliceModel* slice = m_radio.txSlice();
    if (!slice) {
        return;   // the route refuses
    }
    const QString mode = slice->mode();
    const QString band = BandSettings::bandForFrequency(slice->frequency());
    m_watch << connect(slice, &SliceModel::modeChanged, this, [this, mode](const QString& now) {
        if (now != mode) { stop(tr("Stopped: the mode changed")); }
    });
    m_watch << connect(slice, &SliceModel::frequencyChanged, this, [this, band](double mhz) {
        if (BandSettings::bandForFrequency(mhz) != band) { stop(tr("Stopped: the band changed")); }
    });
    const auto sliceGone = [this] { stop(tr("Stopped: the transmit slice changed")); };
    m_watch << connect(slice, &SliceModel::txSliceChanged, this, [sliceGone](bool tx) {
        if (!tx) { sliceGone(); }
    });
    m_watch << connect(slice, &QObject::destroyed, this, sliceGone);
    m_watch << connect(&m_radio, &RadioModel::sliceRemoved, this, [sliceGone, id = slice->sliceId()](int gone) {
        if (gone == id) { sliceGone(); }
    });
}

// A tune, an ATU cycle or any other key-down that was accepted beside it.
void RecordingSender::onOperatorKeyed()
{
    using Source = TransmitModel::PttSource;
    const Source source = m_radio.transmitModel().activePttSource();
    if (source != Source::Dax && source != Source::Wspr) {
        stop();
    }
}

void RecordingSender::onFinished(bool failed, const QString& reason)
{
    if (!std::exchange(m_sending, false)) {
        return;   // a voice keyer message
    }
    for (const QMetaObject::Connection& c : std::exchange(m_watch, {})) {
        disconnect(c);
    }
    m_notice = failed ? reason : QString();
    emit changed();
}

} // namespace AetherSDR
