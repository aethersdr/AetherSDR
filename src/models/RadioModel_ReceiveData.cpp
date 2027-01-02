#include "models/RadioModel.h"
#include "models/PanadapterModel.h"
#include <QDateTime>
#include <QPointer>

namespace AetherSDR {

std::optional<ReceiveTelemetry> RadioModel::backendReceiveTelemetry() const
{
    return m_backend ? m_backend->receiveTelemetry() : std::nullopt;
}

bool RadioModel::ownsReceivePan(const PanadapterModel* pan) const
{
    return m_backend && pan && pan->panStreamId() && m_panadapters.value(pan->panId()) == pan
        && pan->ownedByClient(clientHandle());
}

SpectrumDecodeScale RadioModel::setReceiveRange(PanadapterModel* pan, float low, float high, bool waitForEcho)
{
    if (!ownsReceivePan(pan)) { return {}; }
    return m_backend->setReceiveRange(pan->panStreamId(), low, high, waitForEcho);
}

void RadioModel::cancelReceiveRange(PanadapterModel* pan)
{
    if (ownsReceivePan(pan)) { m_backend->cancelReceiveRange(pan->panStreamId()); }
}

void RadioModel::setReceiveHeight(PanadapterModel* pan, int pixels)
{
    if (!ownsReceivePan(pan) || pixels <= 1) { return; }
    // Keep the model in step with the decoder. A radio need not report a new
    // height back, and a stale model would hide the next change from the resize
    // fallback, leaving the decoder on the old height (#8024).
    pan->setFftYPixels(pixels);
    m_backend->setReceiveHeight(pan->panStreamId(), pixels);
}

void RadioModel::setReceiveBufferBytes(int bytes)
{
    if (m_backend) { m_backend->setReceiveBufferBytes(bytes); }
}

void RadioModel::setReceiveConcealment(bool enabled)
{
    if (m_backend) { m_backend->setReceiveConcealment(enabled); }
}

std::optional<ReceiveStreamDiagnostics> RadioModel::receiveStreamDiagnostics() const
{
    return m_backend ? m_backend->receiveStreamDiagnostics() : std::nullopt;
}

void RadioModel::resetReceiveOrphans()
{
    if (m_backend) { m_backend->resetReceiveOrphans(); }
}

void RadioModel::wireBackendReceiveData()
{
    const quint64 generation = m_backendReceiverGeneration;
    const QPointer<RadioModel> model(this);
    connect(m_backend.get(), &IRadioBackend::receiveBufferChanged, this, [model, generation] {
        if (model && generation == model->m_backendReceiverGeneration) { emit model->receiveBufferChanged(); }
    });
    connect(m_backend.get(), &IRadioBackend::receiveSpectrumReady, this,
            [model, generation](const ReceiveSpectrumFrame& frame) {
        if (!model || generation != model->m_backendReceiverGeneration || !frame.current()) { return; }
        model->m_lastSpectrumMs = QDateTime::currentMSecsSinceEpoch();
        emit model->panFeedSpectrumReady(frame.streamId, frame.binsDbm, frame.emittedNs, frame.decodeScale);
    });
    connect(m_backend.get(), &IRadioBackend::receiveWaterfallReady, this,
            [model, generation](const ReceiveWaterfallRow& row) {
        if (!model || generation != model->m_backendReceiverGeneration || !row.current()) { return; }
        emit model->panFeedWaterfallAutoBlackLevel(row.streamId, row.autoBlack);
        if (!model || generation != model->m_backendReceiverGeneration || !row.current()) { return; }
        emit model->panFeedWaterfallRowReady(row.streamId, row.intensity, row.lowMhz,
                                           row.highMhz, row.timecode, row.emittedNs);
    });
    connect(m_backend.get(), &IRadioBackend::receiveMetersReady, this,
            [model, generation](const ReceiveMeterBatch& batch) {
        if (!model || generation != model->m_backendReceiverGeneration || !batch.current()) { return; }
        model->m_meterModel.updateReceivedValues(batch);
    });
}

} // namespace AetherSDR
