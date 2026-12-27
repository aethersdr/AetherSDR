#include "core/RttyTxRoute.h"

#include "core/AudioEngine.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

namespace AetherSDR {

namespace {
const QString kRttyMode = QStringLiteral("RTTY");
}

RttyTxRoute::RttyTxRoute(RadioModel& radio, AudioEngine* audio, QObject* parent)
    : QObject(parent), m_radio(radio), m_audio(audio) {}

RttyTxRoute::~RttyTxRoute() = default;

void RttyTxRoute::setPaneSlice(const SliceModel* slice)
{
    m_paneSlice = slice;
}

QString RttyTxRoute::familyRefusal() const
{
    if (!m_radio.isConnected()) {
        return tr("Connect to a radio to transmit.");
    }
    const RadioCapabilities caps = m_radio.backendCapabilities();
    if (!caps.canTransmit) {
        return tr("This radio cannot transmit.");
    }
    if (!caps.hasDaxStreams) {
        return tr("RTTY transmit works on FlexRadio only for now.");
    }
    if (modeIsReceiveOnly(caps, kRttyMode)) {
        return tr("This radio receives RTTY but cannot transmit it.");
    }
    return {};
}

QString RttyTxRoute::sliceRefusal() const
{
    if (!m_radio.isConnected() || !m_audio) {
        return tr("Connect to a radio to transmit.");
    }
    if (QString refusal = familyRefusal(); !refusal.isEmpty()) {
        return refusal;
    }
    const SliceModel* tx = m_radio.txSlice();
    if (!tx) {
        return tr("No transmit slice is assigned.");
    }
    if (!m_paneSlice) {
        return tr("Open the RTTY pane on the transmit slice to transmit.");
    }
    if (m_paneSlice != tx) {
        return tr("Slice %1 is the transmit slice.").arg(tx->letter());
    }
    if (tx->mode() != kRttyMode) {
        return tr("The transmit slice is in %1; RTTY transmit needs RTTY mode.").arg(tx->mode());
    }
    return {};
}

QString RttyTxRoute::startRefusal() const
{
    if (QString refusal = sliceRefusal(); !refusal.isEmpty()) {
        return refusal;
    }
    if (m_radio.isRadioTransmitting() || m_radio.transmitModel().isTransmitting()) {
        return tr("The radio is already transmitting.");
    }
    if (m_radio.transmitSliceChanging()) {
        return tr("The transmit slice is changing.");
    }
    return {};
}

bool RttyTxRoute::streamReady() const
{
    return m_audio && m_radio.daxTxStreamReady();
}

bool RttyTxRoute::requestStream()
{
    return m_radio.ensureDaxTxStream(DaxTxRequestReason::RttyTx);
}

void RttyTxRoute::claimAudioPath()
{
    if (m_audio) {
        m_prevAudioDax = m_audio->isDaxTxMode();
        m_audio->setDaxTxMode(true);   // keeps the microphone off the wire
    }
    m_radio.acquireTransmitDax(RadioModel::DaxTxFlagHolder::Rtty);
}

void RttyTxRoute::releaseAudioPath()
{
    m_radio.releaseTransmitDax(RadioModel::DaxTxFlagHolder::Rtty);
    if (m_audio) {
        m_audio->setDaxTxMode(m_prevAudioDax);
    }
}

bool RttyTxRoute::admitOperation()
{
    if (!m_producer.valid()) {
        m_producer = m_radio.registerTxProducer(this);
    }
    return admitOperationFrom(m_producer.request());
}

bool RttyTxRoute::admitOperationFrom(const TxCoordinator::Request& origin)
{
    // From a mapped key or controller, the device's own request: closing the
    // device discards it, and keyOn() after the settle hop has nothing to key.
    m_keyRefusal.clear();
    m_radio.clearRttyEndReason();
    if (!origin.valid()) {
        return false;
    }
    m_request = origin;
    m_radio.noteDaxTxInput(m_request);
    return true;
}

bool RttyTxRoute::keyOn()
{
    // The slice may have changed, or a switch wired to the radio been pressed,
    // since the start: the settle time, or seconds of waiting for the stream,
    // have passed.
    m_keyRefusal = startRefusal();
    if (!m_keyRefusal.isEmpty() || !m_request.valid()) {
        return false;
    }
    if (!m_radio.requestProducerPttOn(m_request, TransmitModel::PttSource::Dax,
                                      TxCoordinator::Activity::Rtty)) {
        return false;   // the request stays ours until keyOff() hands it back
    }
    m_pttRequested = true;
    // Captured while the operation this request admitted is live; a context
    // taken before the key is not yet dispatchable.
    m_context = m_radio.captureDaxTxMedia(m_request);
    if (!m_context.permitsDispatch(TxCoordinator::monotonicMs())) {
        keyOff();   // keyed with nothing licensed to send: no silent carrier
        return false;
    }
    return true;
}

void RttyTxRoute::keyOff()
{
    if (m_pttRequested) {
        m_radio.requestProducerPttOff(m_request, TransmitModel::PttSource::Dax);
        // No finger is on this key, so nothing is left to release after a host
        // time-out. Said again once the caller has returned: from inside that
        // stop, or another source's key-down, the release above does not count.
        QMetaObject::invokeMethod(&m_radio, [radio = &m_radio, request = m_request] {
            radio->noteTxInputReleased(request);
        }, Qt::QueuedConnection);
    } else if (m_request.valid()) {
        // Never keyed, so this only closes the request. A mapped control holds a
        // copy, and an open one blocks DAX TX stream selection.
        m_radio.requestProducerPttOff(m_request, TransmitModel::PttSource::Dax);
    }
    m_pttRequested = false;
    // Blocks already queued hold their own copy of the context; clearing it
    // only stops NEW audio being licensed after the key is released.
    m_context = {};
    m_request = {};
}

bool RttyTxRoute::isKeyed() const
{
    return m_radio.transmitModel().isTransmitting();
}

bool RttyTxRoute::waitsForRadioPtt() const
{
    return m_radio.backendCapabilities().hasRadioPttReadback;
}

bool RttyTxRoute::isRadioKeyed() const
{
    return m_radio.isRadioTransmitting();
}

void RttyTxRoute::sendAudio(const QByteArray& float32Stereo24k)
{
    QMetaObject::invokeMethod(m_audio, [audio = m_audio, pcm = float32Stereo24k, context = m_context] {
        if (audio) {
            audio->sendModemTxAudio(pcm, context);
        }
    }, Qt::QueuedConnection);
}

bool RttyTxRoute::finishAudio(quint64 token)
{
    return QMetaObject::invokeMethod(m_audio, [audio = m_audio, token, context = m_context] {
        if (audio) {
            audio->finishModemTxAudio(token, context);
        }
    }, Qt::QueuedConnection);
}

void RttyTxRoute::clearAudio()
{
    if (m_audio) {
        m_audio->clearTxAccumulators();   // self-marshals
    }
}

} // namespace AetherSDR
