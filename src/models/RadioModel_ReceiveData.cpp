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
    if (ownsReceivePan(pan) && pixels > 1) { m_backend->setReceiveHeight(pan->panStreamId(), pixels); }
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

static bool matchesDisplay(const PanadapterModel* pan, const ReceivePanMapping& mapping)
{
    return pan && pan->centerKnown() && mapping.ordinal
        && qRound64(pan->centerMhz() * 1e6) == mapping.centerHz
        && qRound64(pan->bandwidthMhz() * 1e6) == mapping.bandwidthHz;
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
        quint32 stream = frame.streamId;
        PanDelivery delivery;
        if (!frame.mapping.id.isEmpty()) {
            const auto* pan = model->resolveBackendPan(frame.mapping.id);
            if (!matchesDisplay(pan, frame.mapping)) { return; }
            stream = pan->panStreamId();
            delivery.ordinal = frame.mapping.ordinal;
            delivery.presented = frame.mapping.presented;
            delivery.height = frame.mapping.height;
        }
        delivery.valid = [lease = frame.lease] { return lease->current(); };
        emit model->panFeedSpectrumReady(stream, frame.binsDbm, frame.emittedNs, frame.decodeScale, delivery);
    });
    connect(m_backend.get(), &IRadioBackend::receiveWaterfallReady, this,
            [model, generation](const ReceiveWaterfallRow& row) {
        if (!model || generation != model->m_backendReceiverGeneration || !row.current()) { return; }
        PanDelivery delivery;
        delivery.valid = [lease = row.lease] { return lease->current(); };
        if (!row.mapping.id.isEmpty()) {
            const auto* pan = model->resolveBackendPan(row.mapping.id);
            if (!matchesDisplay(pan, row.mapping) || !pan->wfStreamId()) { return; }
            delivery.ordinal = row.mapping.ordinal;
            delivery.presented = row.mapping.presented;
            if (row.mapping.hasBlack) { delivery.black = row.autoBlack; }
            emit model->panFeedWaterfallRowReady(pan->wfStreamId(), row.intensity, row.lowMhz,
                row.highMhz, row.timecode, row.emittedNs, row.mapping.coherent, delivery);
            return;
        }
        delivery.black = row.autoBlack;
        emit model->panFeedWaterfallAutoBlackLevel(row.streamId, row.autoBlack);
        if (!model || generation != model->m_backendReceiverGeneration || !row.current()) { return; }
        emit model->panFeedWaterfallRowReady(row.streamId, row.intensity, row.lowMhz,
                                           row.highMhz, row.timecode, row.emittedNs, false, delivery);
    });
    connect(m_backend.get(), &IRadioBackend::receiveMetersReady, this,
            [model, generation](const ReceiveMeterBatch& batch) {
        if (!model || generation != model->m_backendReceiverGeneration || !batch.current()) { return; }
        model->m_meterModel.updateReceivedValues(batch);
    });
}

} // namespace AetherSDR
