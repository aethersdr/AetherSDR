#include "models/RadioModel.h"

#include <QThread>

namespace AetherSDR {

ReceiveDispatch RadioModel::requestPredistortion(const PredistortionRequest& request)
{
    if (QThread::currentThread() != thread() || !m_backend || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    // Letting go is always allowed.
    if (request.action != PredistortionRequest::Action::Release) {
        const auto& host = backendCapabilities().desktopPredistortion;
        if (!host || !host->built || !controlSessionCurrent(controlSession())) {
            return ReceiveDispatch::Unsupported;
        }
    }
    return m_backend->requestPredistortion(request);
}

void RadioModel::submitPredistortionFeedback(std::span<const float> iq, double fullScale, bool gap)
{
    if (QThread::currentThread() == thread() && m_backend) {
        m_backend->submitPredistortionFeedback(iq, fullScale, gap);
    }
}

void RadioModel::wireBackendPredistortion()
{
    connect(m_backend.get(), &IRadioBackend::predistortionStatusChanged, this,
            [this, generation = m_backendReceiverGeneration](const PredistortionStatus& status) {
        if (generation == m_backendReceiverGeneration) { emit predistortionStatusChanged(status); }
    });
}

} // namespace AetherSDR
