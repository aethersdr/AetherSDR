#include "RadioModel.h"

#include "core/DigitalVoiceModeRegistry.h"
#include "core/DigitalVoiceWaveformProcess.h"

#include <QPointer>
#include <QThread>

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
    if (QThread::currentThread() != thread() || !canStartDigitalVoice()) {
        if (reason) { *reason = tr("D-STAR requires an available local helper and a directly connected waveform radio."); }
        return false;
    }
    const RadioControlFence current = sessionControlFence();
    m_dstarModel.cancelSerialProbe();
    if (!current()) { return false; }
    auto& helper = DigitalVoiceWaveformProcess::instance();
    const bool accepted = helper.startForRadio(&m_dstarModel, m_sessionCommands, radioAddress(), callsign());
    if (!accepted && reason) { *reason = helper.lastError(); }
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
        m_voiceSelectionGuard.cancel();
        m_voiceSelectionGuard = m_sessionCommands.request();
        const SessionCommandGuard guard = m_voiceSelectionGuard;
        const quint64 revision = ++m_voiceSelectionRevision;
        const QPointer<RadioModel> self(this);
        const auto finished = [self, revision, guard](const RadioControlReply& result) {
            if (result.kind != RadioControlReply::Kind::Accepted) {
                guard.cancel();
                // An unknown outcome may already have reached the helper.
                // Only a new choice or an explicit key request refreshes it.
                if (self && self->m_voiceSelectionRevision == revision
                    && result.kind != RadioControlReply::Kind::Failed) {
                    self->m_voiceSelection.reset();
                }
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
            *key = key->withKeyingPermit([guard] { return guard.current(); });
        }
    }
    const QPointer<RadioModel> self(this);
    const quint64 revision = m_voiceSelectionRevision;
    applyPendingDStarRuntimeConfiguration();
    return self && revision == m_voiceSelectionRevision
        && (!key || m_voiceSelectionGuard.current());
}

} // namespace AetherSDR
