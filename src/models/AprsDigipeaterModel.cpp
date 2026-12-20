#include "models/AprsDigipeaterModel.h"

namespace AetherSDR {
AprsDigipeaterModel::AprsDigipeaterModel(QObject* parent) : QObject(parent)
{
    connect(&m_beacon, &AprsBeacon::transmitFrame, this,
            [this](const QByteArray& raw, const TxCoordinator::Request& input) { enqueue(raw, true, input); });
    connect(&m_beacon, &AprsBeacon::activity, this, &AprsDigipeaterModel::activity);
}

void AprsDigipeaterModel::setEnabled(bool on)
{
    on = on && m_baud == 1200 && m_engine.myAddress().isValid();
    const bool wasEnabled = m_enabled;
    m_enabled = on;
    if (!on) {
        m_beacon.setEnabled(false);
        m_queue.removeIf([](const PendingFrame& frame) { return frame.digi; });
        if (wasEnabled) {
            emit disarmed();
        }
    }
}

void AprsDigipeaterModel::setBaud(int baud)
{
    m_baud = baud;
    if (baud != 1200) {
        setEnabled(false);
    }
}

void AprsDigipeaterModel::setMyAddress(const ax25::Address& address)
{
    if (!(address == m_engine.myAddress())) {
        setEnabled(false);
    }
    m_engine.setMyAddress(address);
    m_beacon.setMyAddress(address);
}

void AprsDigipeaterModel::enqueue(const QByteArray& raw, bool digi,
                                const TxCoordinator::Request& input,
                                const kiss::TxParameters& kiss)
{
    if (raw.isEmpty() || (digi && !m_enabled)) {
        return;
    }
    // All non-digipeat sources, including KISS, share this queue. Match
    // endpoints in arrival order, without comparing N(R). Only another
    // RR response with F=1 can replace one that owes a final response.
    if (!digi && !m_queue.isEmpty()) {
        const auto incoming = ax25::Frame::decode(raw);
        if (incoming && (incoming->type == ax25::FrameType::RR || incoming->type == ax25::FrameType::I)) {
            const bool incomingPolledRrResp =
                incoming->type == ax25::FrameType::RR && !incoming->command && incoming->pollFinal;
            m_queue.removeIf([&](const PendingFrame& queued) {
                if (queued.digi) {
                    return false;
                }
                const auto f = ax25::Frame::decode(queued.raw);
                if (!f || f->type != ax25::FrameType::RR || f->command) {
                    return false;
                }
                if (!(f->src == incoming->src) || !(f->dest == incoming->dest)) {
                    return false;
                }
                return !f->pollFinal || incomingPolledRrResp;
            });
        }
    }
    if (m_queue.size() >= kMaxQueueDepth) {
        const QByteArray oldest = m_queue.dequeue().raw;
        emit discarded(oldest);
        emit activity(QStringLiteral("Modem TX queue full; dropping oldest pending frame."));
    }
    m_queue.enqueue({raw, digi, input, kiss, ++m_lastFrameId});
    emit queued();
}

CsmaGate::Decision AprsDigipeaterModel::checkChannel(qint64 nowMs, bool channelBusy)
{
    const PendingFrame& frame = m_queue.head();
    // The last frame may have keyed, been dropped, purged or replaced.
    if (frame.id != m_waitingFrameId) {
        m_waitingFrameId = frame.id;
        m_channelAccess.finishFrame();
    }
    if (frame.kiss.fullDuplex) {
        return {};
    }
    CsmaGate::Params params;
    params.dwaitMs = m_baud <= 300 ? kHfDwaitMs : kVhfDwaitMs;
    params.slotMs = frame.kiss.slotTimeMs.value_or(params.slotMs);
    params.persistence = frame.kiss.persistence.value_or(params.persistence);
    params.draw = !frame.digi;
    return m_channelAccess.evaluate(nowMs, channelBusy, params);
}

void AprsDigipeaterModel::receiveFrame(const QByteArray& raw)
{
    const auto frame = ax25::Frame::decode(raw);
    if (!frame || frame->type != ax25::FrameType::UI || frame->info.isEmpty()) {
        return;
    }
    emit heard(frame->src.toString(), AprsFillInDigipeater::tnc2(*frame));
    if (!m_enabled) {
        return;
    }
    const auto decision = m_engine.consider(*frame);
    if (decision.outgoing) {
        enqueue(decision.outgoing->encode(), true, m_txProgram.derive());
        emit repeated(AprsFillInDigipeater::tnc2(*decision.outgoing));
    } else if (decision.drop == AprsFillInDigipeater::Drop::Duplicate
               || decision.drop == AprsFillInDigipeater::Drop::NoAliasMatch) {
        emit dropped();
    }
}
} // namespace AetherSDR
