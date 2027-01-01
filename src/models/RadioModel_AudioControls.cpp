#include "RadioModel.h"
#include "core/ClientEq.h"
#include "core/LogManager.h"
#include "core/backends/TransmitDelta.h"

#include <QPointer>
#include <QThread>
#include <QTimer>
#include <memory>
#include <optional>
#include <utility>

#include <algorithm>

namespace AetherSDR {

void RadioModel::resetAudioControls()
{
    m_txAudioSession.microphone.revoke();
    m_txAudioSession = {};
    emit txAudioSessionChanged(m_txAudioSession);
    m_remoteRxCreateGuard.revoke();
    m_remoteRxAllocationPending = false;
    ++m_remoteRxRequestRevision;
    m_remoteRxRestartAfterCancel = false;
    const auto pending = std::exchange(m_audioPending, {});
    for (PanadapterModel* pan : m_panadapters) { pan->cancelIqBinding(); }
    for (const AudioControlGuard& guard : m_graphicEqGuards) { guard.revoke(); }
    m_graphicEqGuards.clear();
    m_processingDispatched = {};
    m_audioStreams.clear();
    m_audioRetirements.clear();
    ++m_audioRetirementEpoch;
    for (const auto& request : pending) {
        request->request.guard.revoke();
        request->answered = true;
        if (request->deadline) { request->deadline->stop(); request->deadline->deleteLater(); }
    }
    const QPointer<RadioModel> alive(this);
    for (const auto& request : pending) {
        if (!request->completed) {
            request->completed = true;
            if (request->completion) {
                request->completion({{RadioControlReply::Kind::Cancelled, -1, QStringLiteral("audio session retired")}, 0});
            }
            if (!alive) { return; }
        }
    }
}

bool RadioModel::panHasIqStream(const QString& panId, int channel) const
{
    return std::any_of(m_daxStreamDebug.cbegin(), m_daxStreamDebug.cend(), [&](const DaxStreamDebugState& s) {
        // Not on a panadapter yet: it may be meant for this one.
        const bool unbound = s.panId.isEmpty() || s.panId.toUInt(nullptr, 0) == 0;
        return s.type == QLatin1String("dax_iq") && s.daxIqChannel == channel && (unbound || s.panId == panId);
    });
}

void RadioModel::retireDaxStream(quint32 id)
{
    m_nudgedDaxStreams.remove(id);
    if (m_daxReceive) {
        m_daxReceive->unregisterDaxStream(id);
        m_daxReceive->unregisterIqStream(id);
    }
    m_daxIqModel.handleStreamRemoved(id);
}

void RadioModel::applyDaxStreamDelta(const AudioStreamDelta& delta)
{
    const quint32 id = delta.streamId;
    if (!id || !m_daxReceive) { return; }
    const auto it = m_audioStreams.constFind(id);
    if (delta.removed || delta.invalidOwner || delta.orphaned) {
        retireDaxStream(id);
        return;
    }
    if (it == m_audioStreams.cend()) { return; }
    const AudioStreamIdentity identity = it.value();
    if (identity.kind != AudioStreamKind::DaxReceive && identity.kind != AudioStreamKind::Iq) { return; }
    if (identity.owner && identity.owner != ourClientHandle()) {
        retireDaxStream(id);
        return;
    }
    const int channel = identity.channel;
    if (channel < 1 || channel > 8) { return; }
    if (identity.kind == AudioStreamKind::Iq) {
        if (channel > DaxIqModel::NUM_CHANNELS) { return; }
        AudioStreamDelta report = delta;
        report.channel = channel;
        m_daxIqModel.applyStreamDelta(report);
        const auto& stream = m_daxIqModel.stream(channel);
        if (m_daxReceive && stream.exists && stream.streamId == id) {
            m_daxReceive->registerIqStream(id, channel, stream.panId, stream.sampleRate);
        }
        return;
    }

    // Only our own allocation may need the legacy one-shot binding nudge.
    // The reply can precede status on WAN. A transient empty slice echo
    // must never turn a reassertion into an unbind/rebind loop.
    const bool managed = m_daxReceive->registerDaxStream(id, channel);
    if (!managed || delta.sliceBound.value_or(!delta.channel || delta.kind != AudioStreamKind::DaxReceive) || m_nudgedDaxStreams.contains(id)
        || !isConnected() || !m_backend) { return; }
    for (auto* slice : slices()) {
        if (slice && slice->daxChannel() == channel && sliceMayBelongToUs(slice->sliceId())) {
            m_nudgedDaxStreams.insert(id);
            m_backend->requestSliceControl(slice->sliceId(), {SliceControlRequest::Field::DaxChannel, channel});
            break;
        }
    }
}

void RadioModel::reconcileMicrophoneRoute(const AudioStreamDelta& delta, quint32 localHandle)
{
    // Zero is unknown on either side. Only a known mismatch contradicts
    // the allocation confirmed by the create reply.
    const quint32 owner = delta.clientHandle.value_or(0);
    if (m_txAudioSession.microphone.current() && delta.streamId == m_txAudioSession.microphone.streamId
        && (delta.removed || delta.invalidOwner || delta.orphaned
            || (delta.kind && *delta.kind != AudioStreamKind::RemoteTransmit)
            || (owner && localHandle && owner != localHandle))) {
        m_txAudioSession.microphone.revoke();
        m_txAudioSession.microphone = {};
        emit txAudioSessionChanged(m_txAudioSession);
    }
}

void RadioModel::applyAudioStreamDelta(const AudioStreamDelta& delta)
{
    reconcileMicrophoneRoute(delta, clientHandle());
    if (delta.removed || delta.invalidOwner || delta.orphaned) {
        m_audioStreams.remove(delta.streamId);
        m_audioRetirements.insert(delta.streamId, ++m_audioRetirementSerial);
        if (m_audioRetirements.size() > 256) {
            m_audioRetirements.clear();
            ++m_audioRetirementEpoch;
        }
        for (const auto& pending : m_audioPending) {
            if (pending->request.streamId == delta.streamId) { pending->request.guard.revoke(); }
        }
        return;
    }
    auto stream = m_audioStreams.find(delta.streamId);
    if (stream == m_audioStreams.end()) {
        // Owner 0 is unknown (no client_handle yet, or 0x0): the model's
        // adopters decide whether such a stream is ours, as they do for pans.
        if (!delta.kind || m_audioStreams.size() >= 64) { return; }
        stream = m_audioStreams.insert(delta.streamId,
            {*delta.kind, delta.channel.value_or(0), delta.clientHandle.value_or(0), ++m_audioRetirementSerial});
    } else if ((delta.kind && *delta.kind != stream->kind)
        || (delta.clientHandle && stream->owner != 0 && *delta.clientHandle != stream->owner)
        || (delta.channel && stream->channel != 0 && *delta.channel != stream->channel)) {
        const bool wasDax = stream->kind == AudioStreamKind::DaxReceive || stream->kind == AudioStreamKind::Iq;
        if (delta.kind && *delta.kind != stream->kind) { stream->channel = 0; }
        stream->incarnation = ++m_audioRetirementSerial;
        m_audioRetirements.insert(delta.streamId, m_audioRetirementSerial);
        if (m_audioRetirements.size() > 256) {
            m_audioRetirements.clear();
            ++m_audioRetirementEpoch;
        }
        for (const auto& pending : m_audioPending) {
            if (pending->request.streamId == delta.streamId) { pending->request.guard.revoke(); }
        }
        if (wasDax) {
            const quint64 revision = stream->incarnation;
            retireDaxStream(delta.streamId);
            stream = m_audioStreams.find(delta.streamId);
            if (stream == m_audioStreams.end() || stream->incarnation != revision) { return; }
        }
    }
    if (delta.kind) { stream->kind = *delta.kind; }
    if (delta.channel) { stream->channel = *delta.channel; }
    if (delta.clientHandle) { stream->owner = *delta.clientHandle; }
}

ReceiveDispatch RadioModel::requestAudioStream(AudioStreamRequest request, const AudioStreamCompletion& completion)
{
    const auto refuse = [&completion](const QString& reason) {
        if (completion) { completion({{RadioControlReply::Kind::Refused, -1, reason}, 0}); }
        return ReceiveDispatch::Unsupported;
    };
    if (QThread::currentThread() != thread()) { return refuse(QStringLiteral("audio request is off-thread")); }
    const RadioControlSession session = controlSession();
    const std::optional<AudioStreamControl> control = backendCapabilities().audioStreamControl;
    if (!request.valid() || !m_backend || !controlSessionCurrent(session) || !control
        || !control->supports(request.kind) || m_audioPending.size() >= 64 || clientHandle() == 0
        || (request.kind == AudioStreamKind::Iq && request.action == AudioStreamAction::Create
            && backendCapabilities().daxIqSampleRates.isEmpty())
        || (request.kind == AudioStreamKind::Iq && request.action == AudioStreamAction::SetIqRate
            && !backendCapabilities().daxIqSampleRates.contains(request.sampleRate))) {
        return refuse(QStringLiteral("audio stream request unavailable"));
    }
    if (request.action == AudioStreamAction::Create) {
        for (const auto& pending : m_audioPending) {
            if (pending->request.action == AudioStreamAction::Create && pending->request.kind == request.kind
                && pending->request.channel == request.channel) {
                return refuse(QStringLiteral("waiting for the previous stream allocation to settle"));
            }
        }
    }
    quint64 incarnation = 0;
    if (request.action != AudioStreamAction::Create) {
        const auto stream = m_audioStreams.constFind(request.streamId);
        if (stream == m_audioStreams.cend() || stream->kind != request.kind
            || (stream->owner != 0 && stream->owner != clientHandle())
            || (request.channel != 0 && stream->channel != 0 && stream->channel != request.channel)) {
            return refuse(QStringLiteral("audio stream identity is not owned by this client"));
        }
        incarnation = stream->incarnation;
        for (const auto& pending : m_audioPending) {
            if (pending->request.streamId == request.streamId
                && (request.action == AudioStreamAction::Remove
                    || pending->request.action == AudioStreamAction::SetIqRate)) {
                pending->request.guard.revoke();
            }
        }
    }
    if (!request.guard.present()) { request.guard = AudioControlGuard::create(30000); }
    if (!request.guard.permits()) { return refuse(QStringLiteral("audio request has expired")); }
    const quint64 ticket = ++m_audioTicket;
    const auto pending = std::make_shared<PendingAudioControl>(PendingAudioControl{
        request, session, m_audioRetirementSerial, m_audioRetirementEpoch, incarnation, completion});
    m_audioPending.insert(ticket, pending);
    const QPointer<RadioModel> alive(this);
    const auto finish = [alive, pending, ticket](AudioStreamReply reply) {
        if (!alive || pending->answered) { return; }
        pending->answered = true;
        const bool unknownAllocation = pending->request.action == AudioStreamAction::Create
            && reply.streamId == 0 && reply.result.code == 0;
        if (!unknownAllocation) { alive->m_audioPending.remove(ticket); }
        if (pending->deadline) { pending->deadline->stop(); pending->deadline->deleteLater(); }
        const bool sameSession = alive->controlSessionCurrent(pending->session);
        bool current = sameSession && pending->request.guard.permits();
        if (reply.streamId != 0 && pending->request.action == AudioStreamAction::Create) {
            const auto existing = alive->m_audioStreams.constFind(reply.streamId);
            const bool identitySafe = sameSession && pending->retirementEpoch == alive->m_audioRetirementEpoch
                && alive->m_audioRetirements.value(reply.streamId) <= pending->retirementSerial
                && (existing == alive->m_audioStreams.cend()
                    || ((existing->owner == 0 || existing->owner == alive->clientHandle())
                    && existing->kind == pending->request.kind
                        && existing->incarnation > pending->retirementSerial
                        && (existing->channel == 0 || existing->channel == pending->request.channel)));
            if (identitySafe && reply.result.code == 0 && alive->m_audioStreams.size() < 64) {
                if (existing == alive->m_audioStreams.cend()) {
                    alive->m_audioStreams.insert(reply.streamId, {pending->request.kind, pending->request.channel,
                        alive->clientHandle(), ++alive->m_audioRetirementSerial});
                }
                if ((!current || pending->completed) && pending->request.kind != AudioStreamKind::DaxTransmit) {
                    bool newerCreate = false;
                    for (auto it = alive->m_audioPending.cbegin(); it != alive->m_audioPending.cend(); ++it) {
                        newerCreate = newerCreate || (it.key() > ticket
                            && it.value()->request.action == AudioStreamAction::Create
                            && it.value()->request.kind == pending->request.kind
                            && it.value()->request.channel == pending->request.channel);
                    }
                    if (!newerCreate) {
                        alive->requestAudioStream({pending->request.kind, AudioStreamAction::Remove, reply.streamId,
                            pending->request.channel});
                    }
                    if (!alive) { return; }
                }
            } else { current = false; }
        } else if (reply.streamId != 0) {
            const auto existing = alive->m_audioStreams.constFind(reply.streamId);
            current = current && existing != alive->m_audioStreams.cend()
                && existing->incarnation == pending->incarnation
                && (existing->owner == 0 || existing->owner == alive->clientHandle());
        }
        if (!current) { reply.result.kind = RadioControlReply::Kind::Cancelled; }
        if (!pending->completed) {
            pending->completed = true;
            if (pending->completion) { pending->completion(reply); }
        }
    };
    QTimer* deadline = new QTimer(this);
    deadline->setObjectName(QStringLiteral("audioControlDeadline"));
    deadline->setSingleShot(true);
    pending->deadline = deadline;
    connect(deadline, &QTimer::timeout, this, [alive, pending, ticket] {
        if (!alive) { return; }
        if (pending->deadline) { pending->deadline->deleteLater(); }
        if (!pending->completed) {
            pending->request.guard.revoke();
            pending->completed = true;
            if (pending->request.action != AudioStreamAction::Create) { alive->m_audioPending.remove(ticket); }
            if (pending->completion) {
                pending->completion({{RadioControlReply::Kind::Failed, -1,
                    QStringLiteral("audio stream request timed out; allocation remains unconfirmed")}, 0});
            }
        }
    });
    deadline->start(30000);
    const ReceiveDispatch result = m_backend->requestAudioStream(request, finish);
    if (result == ReceiveDispatch::Unsupported && !pending->completed) {
        finish({{RadioControlReply::Kind::Refused, -1, QStringLiteral("audio stream request not dispatched")}, 0});
    }
    return result;
}

bool RadioModel::suspendWsprProcessing(WsprProcessing& saved, const RadioControlFence& current)
{
    if (QThread::currentThread() != thread() || saved.processor || saved.expander
        || saved.vox || saved.txEq) {
        return false;
    }
    const QPointer<RadioModel> alive(this);
    const RadioControlSession session = controlSession();
    const auto valid = [&] {
        return alive && controlSessionCurrent(session) && current()
            && !m_transmitModel.isTransmitting() && !m_transmitModel.isTuning();
    };
    if (!valid()) { return false; }
    const RadioCapabilities caps = backendCapabilities();
    if (!caps.wsprProcessingControl) { return true; }
    using Field = RadioCapabilities::WsprProcessingControl::Field;
    using Tx = TransmitControlRequest::Field;
    const auto& bypass = caps.wsprProcessingControl->bypass;
    // Validate the complete profile before touching any station setting.
    if (!caps.canTransmit
        || (bypass.contains(Field::Processor) && !caps.speechProcessorControl)
        || (bypass.contains(Field::Expander) && !caps.hasDownwardExpander)
        || (bypass.contains(Field::Vox) && !caps.voxControl)
        || (bypass.contains(Field::TxEq) && !caps.ownsGraphicEq(GraphicEqRequest::Path::Transmit))) {
        return false;
    }

    saved.session = session;
    auto& tx = m_transmitModel;
    // A setter may synchronously cancel the beacon. Record the expected
    // revision first so that even a partial preparation can be unwound.
    const auto suspend = [&](Field feature, Tx field, bool enabled, auto setter, auto member) {
        if (!bypass.contains(feature) || !enabled) { return true; }
        const auto& revision = tx.m_controlIntentRevisions[static_cast<size_t>(field)];
        const quint64 expected = revision + 1;
        const bool voxWasConfirmed = tx.voxStateConfirmed();
        saved.*member = expected;
        (tx.*setter)(false);
        if (!valid() || revision != expected) { return false; }
        if (m_processingDispatched.*member == expected) { return true; }

        // A synchronous refusal changed only the optimistic model. Undo it
        // locally, without sending an enable to a radio we never disabled.
        (saved.*member).reset();
        TransmitDelta rollback;
        if (field == Tx::ProcessorEnabled) {
            rollback.speechProcEnable = true;
        } else if (field == Tx::ExpanderEnabled) {
            rollback.compander = true;
        } else {
            // The optimistic setter clears confirmation. Any confirmation
            // received during dispatch is newer than the saved state.
            if (tx.voxStateConfirmed()) { return false; }
            tx.m_voxEnable = true;
            tx.m_voxUnconfirmed = !voxWasConfirmed;
            emit tx.phoneStateChanged();
            return false;
        }
        tx.applyChanges(rollback);
        return false;
    };
    if (!suspend(Field::Processor, Tx::ProcessorEnabled, tx.speechProcessorEnable(),
                 &TransmitModel::setSpeechProcessorEnable, &WsprProcessing::processor)
        || !suspend(Field::Expander, Tx::ExpanderEnabled, tx.dexpOn(),
                    &TransmitModel::setDexp, &WsprProcessing::expander)
        || !suspend(Field::Vox, Tx::VoxEnabled, tx.voxEnable(),
                    &TransmitModel::setVoxEnable, &WsprProcessing::vox)) {
        return false;
    }
    if (bypass.contains(Field::TxEq) && m_equalizerModel.txEnabled()) {
        const quint64 expected = m_equalizerModel.txEnableIntentMark() + 1;
        saved.txEq = expected;
        m_equalizerModel.setTxEnabled(false);
        if (!valid() || m_equalizerModel.txEnableIntentMark() != expected) { return false; }
        if (m_processingDispatched.txEq != expected) {
            saved.txEq.reset();
            auto state = m_equalizerModel.state();
            state.txEnabled = true;
            m_equalizerModel.restoreState(state);
            return false;
        }
    }
    return (!bypass.contains(Field::Processor) || !tx.speechProcessorEnable())
        && (!bypass.contains(Field::Expander) || !tx.dexpOn())
        && (!bypass.contains(Field::Vox) || !tx.voxEnable())
        && (!bypass.contains(Field::TxEq) || !m_equalizerModel.txEnabled());
}

void RadioModel::restoreWsprProcessing(WsprProcessing saved, const RadioControlFence& current)
{
    if (QThread::currentThread() != thread()) { return; }
    const QPointer<RadioModel> alive(this);
    const auto valid = [&] {
        return alive && controlSessionCurrent(saved.session) && current();
    };
    using Tx = TransmitControlRequest::Field;
    auto& tx = m_transmitModel;
    const auto restore = [&](std::optional<quint64> revision, Tx field, auto setter) {
        if (revision && valid() && *revision == tx.m_controlIntentRevisions[static_cast<size_t>(field)]) {
            (tx.*setter)(true);
        }
    };
    restore(saved.processor, Tx::ProcessorEnabled, &TransmitModel::setSpeechProcessorEnable);
    restore(saved.expander, Tx::ExpanderEnabled, &TransmitModel::setDexp);
    restore(saved.vox, Tx::VoxEnabled, &TransmitModel::setVoxEnable);
    if (saved.txEq && valid() && *saved.txEq == m_equalizerModel.txEnableIntentMark()) {
        m_equalizerModel.setTxEnabled(true);
    }
}

bool RadioModel::applyClientGraphicEq(GraphicEqRequest::Path path, ClientEq& eq) const
{
    using Path = GraphicEqRequest::Path;
    // The selected backend retains its EQ paths across disconnects. Local
    // sliders must still drive ClientEq, including on receive-only radios.
    if (QThread::currentThread() != thread() || !m_backend
        || (path != Path::Receive && path != Path::Transmit)
        || backendCapabilities().ownsGraphicEq(path)) {
        return false;
    }
    // ClientEq shares the first eight slots with the graphic EQ. Q 1.4
    // spans one octave between adjacent centres. Keep flat bands active so
    // returning a slider to zero also clears the previous gain.
    static constexpr float kCentresHz[EqualizerModel::BandCount] = {
        63.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f
    };
    const bool transmit = path == Path::Transmit;
    for (int i = 0; i < EqualizerModel::BandCount; ++i) {
        const auto band = static_cast<EqualizerModel::Band>(i);
        const int gainDb = transmit ? m_equalizerModel.txBand(band) : m_equalizerModel.rxBand(band);
        ClientEq::BandParams p;
        p.freqHz = kCentresHz[i];
        p.gainDb = static_cast<float>(gainDb);
        p.q = 1.4f;
        p.type = ClientEq::FilterType::Peak;
        p.enabled = true;
        eq.setBand(i, p);
    }
    if (eq.activeBandCount() < EqualizerModel::BandCount) {
        eq.setActiveBandCount(EqualizerModel::BandCount);
    }
    eq.setEnabled(transmit ? m_equalizerModel.txEnabled() : m_equalizerModel.rxEnabled());
    return true;
}

ReceiveDispatch RadioModel::requestGraphicEq(GraphicEqRequest request)
{
    if (QThread::currentThread() != thread() || !request.valid()) { return ReceiveDispatch::Unsupported; }
    const std::optional<GraphicEqControl> control = backendCapabilities().radioGraphicEqControl;
    if (!control) { return ReceiveDispatch::LocalOnly; }
    if (!controlSessionCurrent(controlSession()) || !control->paths.contains(request.path)) {
        return ReceiveDispatch::Unsupported;
    }
    const int key = int(request.path) * 9 + (request.field == GraphicEqRequest::Field::Enabled ? 8 : request.band);
    m_graphicEqGuards.value(key).revoke();
    request.guard = AudioControlGuard::create(30000);
    m_graphicEqGuards.insert(key, request.guard);
    const QPointer<RadioModel> alive(this);
    const quint64 revision = m_equalizerModel.txEnableIntentMark();
    const ReceiveDispatch result = m_backend->requestGraphicEq(request);
    if (alive && result == ReceiveDispatch::Dispatched && request.guard.permits()
        && request.path == GraphicEqRequest::Path::Transmit
        && request.field == GraphicEqRequest::Field::Enabled
        && m_equalizerModel.txEnableIntentMark() == revision) {
        m_processingDispatched.txEq = revision;
    }
    return result;
}

ReceiveDispatch RadioModel::requestPanIqBinding(PanadapterModel* pan, int channel)
{
    if (!pan || clientHandle() == 0 || !pan->ownedByClient(clientHandle())) { return ReceiveDispatch::Unsupported; }
    return requestPanDisplay(pan, {PanDisplayField::DaxIqChannel, channel});
}

void RadioModel::reassertSliceAudio(SliceModel* source)
{
    if (source && m_backend && controlSessionCurrent(controlSession()) && slice(source->sliceId()) == source
        && sliceMayBelongToUs(source->sliceId()) && !source->flexAudioMute() && !source->audioMute() && !source->externalReceiveReplacementActive()) {
        m_backend->requestSliceAudio(source->sliceId(), {SliceAudioRequest::Field::Mute, 0});
    }
}

} // namespace AetherSDR
