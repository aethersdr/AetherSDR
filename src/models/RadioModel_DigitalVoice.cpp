#include "RadioModel.h"

#include "core/DigitalVoiceModeRegistry.h"
#include "core/DigitalVoiceWaveformProcess.h"

#include <QPointer>
#include <QThread>

#include <atomic>
#include <memory>

namespace AetherSDR {

bool RadioModel::canStartDigitalVoice() const
{
    if (!m_digitalVoiceHelperEnabled || !m_backend || isWan() || !sessionControlFence()()) {
        return false;
    }
    const auto caps = backendCapabilities();
    const auto& helper = DigitalVoiceWaveformProcess::instance();
    return caps.hasWaveforms && caps.digitalVoiceControl == DigitalVoiceControl::DStar
        && !radioAddress().isNull() && m_dstarModel.helperAvailable()
        && helper.state() != DigitalVoiceWaveformProcess::State::Stopping
        && (!helper.isActive() || helper.currentFor(&m_dstarModel));
}

bool RadioModel::startDigitalVoice(QString* reason)
{
    const QString unavailable =
        tr("D-STAR requires an available local helper and a directly connected waveform radio.");
    if (reason) { *reason = unavailable; }
    if (QThread::currentThread() != thread() || !canStartDigitalVoice()) { return false; }
    const RadioControlFence current = sessionControlFence();
    m_dstarModel.cancelSerialProbe();
    if (!current()) { return false; }
    auto& helper = DigitalVoiceWaveformProcess::instance();
    const bool accepted = helper.startForRadio(&m_dstarModel, m_sessionCommands, radioAddress(), callsign());
    if (reason) { *reason = accepted ? QString() : helper.lastError(); }
    if (!accepted && reason && reason->isEmpty()) { *reason = unavailable; }
    return accepted;
}

void RadioModel::stopDigitalVoice(bool waitForExit)
{
    auto& helper = DigitalVoiceWaveformProcess::instance();
    if (waitForExit) { helper.stopAndWait(&m_dstarModel); }
    else { helper.stop(&m_dstarModel); }
}

void RadioModel::restoreDigitalVoiceSlice(int id, quint64 instance, const QString& previousMode)
{
    SliceModel* original = slice(id);
    if (!original || original->digitalVoiceInstance() != instance || !sliceOwnedByUs(id)
        || !sessionControlFence()() || !DigitalVoiceModeRegistry::modeForRadioMode(original->mode())) {
        return;
    }
    const auto current = DigitalVoiceModeRegistry::instance().activeClaim();
    if (current && current->instance == instance) { return; }
    // The registry normalizes the prior mode on entry and preserves it across
    // a transition between two digital voice modes on the same slice.
    if (!previousMode.isEmpty() && !DigitalVoiceModeRegistry::modeForRadioMode(previousMode)) {
        original->setMode(previousMode);
    }
}

SliceModel* RadioModel::controlledDStarSlice() const
{
    const auto& helper = DigitalVoiceWaveformProcess::instance();
    if (!helper.currentFor(&m_dstarModel) || !helper.registrationVerified()
        || helper.state() != DigitalVoiceWaveformProcess::State::Running
        || isWan() || !sessionControlFence()()) {
        return nullptr;
    }
    const auto claim = DigitalVoiceModeRegistry::instance().activeClaim();
    if (!claim || claim->mode != DigitalVoiceModeId::DStar) { return nullptr; }
    SliceModel* target = slice(claim->sliceId);
    if (!target || target->digitalVoiceInstance() != claim->instance
        || target->mode().compare(DigitalVoiceModeRegistry::descriptor(claim->mode).radioMode,
                                  Qt::CaseInsensitive) != 0 || !sliceOwnedByUs(claim->sliceId)) {
        return nullptr;
    }
    return target;
}

void RadioModel::resetDigitalVoiceControls()
{
    m_voiceSelectionGuard.cancel();
    m_voiceConfigGuard.cancel();
    ++m_voiceSelectionRevision;
    ++m_voiceConfigRevision;
    m_voiceTarget.reset();
    m_voiceSelection.reset();
    m_dstarRuntimeConfigurationPending = false;
}

void RadioModel::scheduleDStarRuntimeConfiguration()
{
    m_voiceConfigGuard.cancel();
    ++m_voiceConfigRevision;
    m_dstarRuntimeConfigurationPending = true;
    applyPendingDStarRuntimeConfiguration();
}

void RadioModel::applyPendingDStarRuntimeConfiguration()
{
    if (!m_dstarRuntimeConfigurationPending || !m_voiceTarget || !m_voiceSelection
        || m_transmitModel.isTransmitting() || m_radioTransmitting) {
        return;
    }
    SliceModel* controlled = controlledDStarSlice();
    if (!controlled || controlled->digitalVoiceInstance() != m_voiceTarget->instance
        || clientHandle() != m_voiceTarget->owner) {
        return;
    }
    const DStarConfiguration config = m_dstarModel.configuration(callsign());
    if (!m_dstarModel.configurationError(config, callsign()).isEmpty()) { return; }
    const DigitalVoiceRequest request{controlled->sliceId(), m_voiceTarget->owner,
        DStarHeader{config.myCall, config.myCallSuffix, config.urCall, config.rpt1, config.rpt2, config.message}};
    const quint64 revision = ++m_voiceConfigRevision;
    const QPointer<RadioModel> self(this);
    m_voiceConfigGuard = m_sessionCommands.request();
    const RadioControlFence fence = sessionControlFence().withWriteGuard(m_voiceConfigGuard);
    m_dstarRuntimeConfigurationPending = false;
    const auto finished = [self, revision](const RadioControlReply& result) {
        if (self && revision == self->m_voiceConfigRevision
            && (result.kind == RadioControlReply::Kind::Cancelled
                || result.kind == RadioControlReply::Kind::Refused)) {
            self->m_dstarRuntimeConfigurationPending = true;
        }
    };
    if (m_backend->requestDigitalVoice(request, fence, finished) != ReceiveDispatch::Dispatched) {
        finished({RadioControlReply::Kind::Cancelled, 0, {}});
    }
}

bool RadioModel::digitalVoiceKeyPending() const
{
    return m_voiceKeyRevision != 0 && m_voiceKeyEpoch == m_txCommandEpoch && m_transmitModel.isTransmitting();
}

void RadioModel::notifyDigitalVoiceSelectionFailed()
{
    emitInterlockNotification(tr("D-STAR slice selection failed. Release PTT and try again."),
                              QStringLiteral("dstar-selection"));
}

// The selection ahead of a key failed after both were queued. The key command may
// already be at the radio, so end the over the way an operator Stop does.
void RadioModel::failDigitalVoiceKey()
{
    const bool pending = digitalVoiceKeyPending();
    m_voiceKeyRevision = 0;
    if (!pending) { return; }
    const QPointer<RadioModel> self(this);
    cancelLocalTransmit();
    if (self) { notifyDigitalVoiceSelectionFailed(); }
}

bool RadioModel::syncDigitalVoiceTxSelection(TxCoordinator::Operation* key)
{
    SliceModel* controlled = controlledDStarSlice();
    if (!controlled) {
        if (m_voiceTarget) { resetDigitalVoiceControls(); }
        return true;
    }

    const VoiceTarget target{DigitalVoiceWaveformProcess::instance().runId(),
                             controlled->digitalVoiceInstance(), clientHandle()};
    if (m_voiceTarget != target) {
        resetDigitalVoiceControls();
        m_voiceTarget = target;
        m_dstarRuntimeConfigurationPending = true;
    }
    DigitalVoiceSelection selection;
    if (const auto* selected = txSlice()) {
        selection.selectedSlice = selected->sliceId();
        selection.active = selected == controlled;
    }

    // The helper is a different client. Its own TX slice can disagree with
    // ours. Always refresh our choice immediately ahead of a key request.
    if (key || m_voiceSelection != selection) {
        // A newer choice follows the one a key is waiting behind. Cancelling
        // that one would also cancel the key.
        if (key || !digitalVoiceKeyPending()) { m_voiceSelectionGuard.cancel(); }
        m_voiceSelectionGuard = m_sessionCommands.request();
        const SessionCommandGuard guard = m_voiceSelectionGuard;
        const quint64 revision = ++m_voiceSelectionRevision;
        const QPointer<RadioModel> self(this);
        const auto accepted = std::make_shared<std::atomic_bool>(false);
        const auto finished = [self, revision, guard, accepted](const RadioControlReply& result) {
            const bool confirmed = result.kind == RadioControlReply::Kind::Accepted && guard.current();
            accepted->store(confirmed, std::memory_order_release);
            if (result.kind != RadioControlReply::Kind::Accepted) {
                guard.cancel();
                // An unknown outcome may already have reached the helper.
                // Only a new choice or an explicit key request refreshes it.
                if (self && self->m_voiceSelectionRevision == revision
                    && result.kind != RadioControlReply::Kind::Failed) {
                    self->m_voiceSelection.reset();
                }
            }
            if (!self || self->m_voiceKeyRevision != revision) { return; }
            if (confirmed) {
                self->m_voiceKeyRevision = 0;
            } else if (result.kind != RadioControlReply::Kind::Failed) {
                // An unknown outcome is not a refusal and leaves the over alone.
                self->failDigitalVoiceKey();
            }
        };
        const DigitalVoiceRequest request{controlled->sliceId(), target.owner, selection};
        const RadioControlFence fence = sessionControlFence().withWriteGuard(guard);
        m_voiceSelection = selection;
        if (m_backend->requestDigitalVoice(request, fence, finished) != ReceiveDispatch::Dispatched) {
            finished({RadioControlReply::Kind::Cancelled, 0, {}});
            return false;
        }
        if (!self || !guard.current() || revision != m_voiceSelectionRevision) { return false; }
        if (key) {
            // Once accepted, a later choice cannot take the permit away again.
            const SessionCommandGuard session = m_sessionCommands;
            *key = key->withKeyingPermit([guard, accepted, session] {
                return guard.current() || (accepted->load(std::memory_order_acquire) && session.current());
            });
            m_voiceKeyRevision = revision;
            m_voiceKeyEpoch = m_txCommandEpoch;
        }
    }
    const QPointer<RadioModel> self(this);
    const quint64 revision = m_voiceSelectionRevision;
    applyPendingDStarRuntimeConfiguration();
    if (!self) { return false; }
    const bool current = revision == m_voiceSelectionRevision && (!key || m_voiceSelectionGuard.current());
    // The caller undoes a key that was refused here.
    if (key && !current) { m_voiceKeyRevision = 0; }
    return current;
}

} // namespace AetherSDR
