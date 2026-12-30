#include "models/RadioModel.h"

#include <QPointer>
#include <QThread>

namespace AetherSDR {

ReceiveDispatch RadioModel::requestWaveformSession(const WaveformSessionRequest& request,
                                                   QObject* replyContext,
                                                   const RadioControlCompletion& completion)
{
    if (QThread::currentThread() != thread()) { return ReceiveDispatch::Unsupported; }
    const QPointer<RadioModel> alive(this);
    const RadioControlSession session = controlSession();
    const RadioControlCompletion reply = fencedSetupCompletion(replyContext, completion, true);
    const auto refuse = [&] {
        if (reply) {
            reply({RadioControlReply::Kind::Refused, -1,
                   QStringLiteral("Waveform session request not dispatched.")});
        }
        // Logged, not announced: the host and the codec drive these steps,
        // not a control the operator just moved.
        if (alive) {
            reportReceiveDispatch(ReceiveDispatch::Unsupported, QStringLiteral("waveform session"),
                                  /*operatorOrigin=*/false);
        }
        return ReceiveDispatch::Unsupported;
    };
    if (!m_backend || !request.valid() || !backendCapabilities().waveformHost.has_value()
        || !controlSessionCurrent(session)) {
        return refuse();
    }
    const RadioControlFence current = [alive, session] {
        return alive && alive->controlSessionCurrent(session);
    };
    const ReceiveDispatch result = m_backend->requestWaveformSession(request, reply, current);
    if (result == ReceiveDispatch::Unsupported && alive) { return refuse(); }
    return result;
}

void RadioModel::submitWaveformAudio(const QString& name, WaveformAudioPath path,
                                     const std::vector<float>& mono)
{
    if (QThread::currentThread() != thread() || !m_backend || mono.empty()) { return; }
    m_backend->submitWaveformAudio(name, path, mono);
}

// IRadioBackend contract rule 5: each relay captures the generation and drops a
// delivery from a backend that has since been torn down.
void RadioModel::wireBackendWaveformSessions()
{
    const quint64 generation = m_backendReceiverGeneration;
    connect(m_backend.get(), &IRadioBackend::waveformSessionEvent, this,
            [this, generation](const WaveformSessionEvent& event) {
        if (generation == m_backendReceiverGeneration) { emit waveformSessionEvent(event); }
    });
    connect(m_backend.get(), &IRadioBackend::waveformRxBlock, this,
            [this, generation](const WaveformRxBlock& block) {
        if (generation == m_backendReceiverGeneration) { emit waveformRxBlock(block); }
    });
    connect(m_backend.get(), &IRadioBackend::waveformTxClock, this,
            [this, generation](const QString& name, int samples, bool synthesized) {
        if (generation == m_backendReceiverGeneration) {
            emit waveformTxClock(name, samples, synthesized);
        }
    });
}

} // namespace AetherSDR
