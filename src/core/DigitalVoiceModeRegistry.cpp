#include "DigitalVoiceModeRegistry.h"

#include <QMutexLocker>

#include <utility>

namespace AetherSDR {

namespace {

const QList<DigitalVoiceModeDescriptor> kSupportedModes {
    {
        DigitalVoiceModeId::DStar,
        QStringLiteral("DStar"),
        QStringLiteral("D-STAR"),
        QStringLiteral("DSTR"),
        QStringLiteral("DFM"),
        QStringLiteral("AetherDStar"),
        /*requiresLocalHelper=*/true      // the ThumbDV vocoder helper
    },
#ifdef AETHER_ENABLE_RADE_V2
    {
        DigitalVoiceModeId::RadeV2,
        QStringLiteral("RadeV2"),
        QStringLiteral("RADE V2"),
        QStringLiteral("RAD2"),
        // DIGU, not USB (RFC §10.1, corrected 2026-07-26): DIGU on every band,
        // and there is deliberately no DIGL variant — the modem is not
        // sideband-symmetric and §10.11 established upper sideband is correct.
        QStringLiteral("DIGU"),
        // The name RAD2 registers under (RadeV2Controller builds its
        // WaveformSpec from this entry).
        QStringLiteral("AetherRADEv2"),
        // In-process codec — no helper. See the field's comment: this is the
        // difference between RAD2 appearing in the mode list and vanishing from
        // it silently on a build without the D-STAR helper.
        /*requiresLocalHelper=*/false
    },
#endif
};

} // namespace

DigitalVoiceModeRegistry& DigitalVoiceModeRegistry::instance()
{
    static DigitalVoiceModeRegistry registry;
    return registry;
}

const QList<DigitalVoiceModeDescriptor>& DigitalVoiceModeRegistry::supportedModes()
{
    return kSupportedModes;
}

const DigitalVoiceModeDescriptor& DigitalVoiceModeRegistry::descriptor(
    DigitalVoiceModeId id)
{
    for (const DigitalVoiceModeDescriptor& mode : kSupportedModes) {
        if (mode.id == id) {
            return mode;
        }
    }
    return kSupportedModes.first();
}

std::optional<DigitalVoiceModeId> DigitalVoiceModeRegistry::modeForRadioMode(
    const QString& radioMode)
{
    for (const DigitalVoiceModeDescriptor& mode : kSupportedModes) {
        if (mode.radioMode.compare(radioMode, Qt::CaseInsensitive) == 0) {
            return mode.id;
        }
    }
    return std::nullopt;
}

void DigitalVoiceModeRegistry::activateMode(DigitalVoiceModeId id)
{
    QMutexLocker locker(&m_mutex);
    if (!m_activeModes.contains(id)) {
        m_activeModes.append(id);
    }
}

std::optional<DigitalVoiceSliceClaim> DigitalVoiceModeRegistry::deactivateMode(
    DigitalVoiceModeId id)
{
    std::optional<DigitalVoiceSliceClaim> claim;
    {
        QMutexLocker locker(&m_mutex);
        m_activeModes.removeAll(id);
        if (!m_claim.has_value() || m_claim->mode != id) {
            return std::nullopt;
        }
        claim = std::exchange(m_claim, std::nullopt);
    }
    emit activeSliceChanged(-1);
    return claim;
}

bool DigitalVoiceModeRegistry::claimSlice(DigitalVoiceModeId id,
                                          int sliceId,
                                          QString* error)
{
    return claimSlice(id, sliceId, descriptor(id).underlyingMode, error);
}

bool DigitalVoiceModeRegistry::claimSlice(DigitalVoiceModeId id,
                                          int sliceId,
                                          const QString& previousMode,
                                          QString* error, quint64 instance)
{
    return transferSlice(id, sliceId, previousMode, nullptr, error, instance);
}

bool DigitalVoiceModeRegistry::transferSlice(
    DigitalVoiceModeId id,
    int sliceId,
    const QString& previousMode,
    std::optional<DigitalVoiceSliceClaim>* displaced,
    QString* error, quint64 instance)
{
    bool changed = false;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_activeModes.contains(id)) {
            locker.unlock();
            emit inactiveModeRequested(id);
            if (error) {
                *error = QStringLiteral("The requested digital-voice mode is not running");
            }
            return false;
        }
        const bool moved = m_claim && (m_claim->sliceId != sliceId || m_claim->instance != instance);
        if (moved && displaced == nullptr) {
            if (error) {
                *error = QStringLiteral("Digital voice is already active on slice %1")
                    .arg(m_claim->sliceId);
            }
            return false;
        }
        if (displaced != nullptr) {
            *displaced = moved ? m_claim : std::nullopt;
        }
        QString restoreMode = previousMode.trimmed().toUpper();
        if (restoreMode.isEmpty() || modeForRadioMode(restoreMode).has_value()) {
            restoreMode = descriptor(id).underlyingMode;
        }
        // A slice going from one digital-voice mode to another keeps the mode it
        // had before the first.
        if (m_claim.has_value() && !moved && !m_claim->previousMode.isEmpty()) {
            restoreMode = m_claim->previousMode;
        }
        changed = !m_claim.has_value() || moved || m_claim->mode != id;
        m_claim = DigitalVoiceSliceClaim{id, sliceId, restoreMode, instance};
    }
    if (changed) {
        emit activeSliceChanged(sliceId);
    }
    return true;
}

void DigitalVoiceModeRegistry::releaseSlice(int sliceId, quint64 instance)
{
    {
        QMutexLocker locker(&m_mutex);
        if (!m_claim || m_claim->sliceId != sliceId || m_claim->instance != instance) {
            return;
        }
        m_claim.reset();
    }
    emit activeSliceChanged(-1);
}

bool DigitalVoiceModeRegistry::isModeActive(DigitalVoiceModeId id) const
{
    QMutexLocker locker(&m_mutex);
    return m_activeModes.contains(id);
}

bool DigitalVoiceModeRegistry::sendsOnlyPcMicrophone(const QString& radioMode) const
{
#ifdef AETHER_ENABLE_RADE_V2
    return modeForRadioMode(radioMode) == DigitalVoiceModeId::RadeV2
        && isModeActive(DigitalVoiceModeId::RadeV2);
#else
    Q_UNUSED(radioMode);
    return false;
#endif
}

int DigitalVoiceModeRegistry::activeSliceId() const
{
    QMutexLocker locker(&m_mutex);
    return m_claim.has_value() ? m_claim->sliceId : -1;
}

int DigitalVoiceModeRegistry::activeSliceId(DigitalVoiceModeId id) const
{
    QMutexLocker locker(&m_mutex);
    return m_claim.has_value() && m_claim->mode == id ? m_claim->sliceId : -1;
}

std::optional<DigitalVoiceSliceClaim> DigitalVoiceModeRegistry::activeClaim() const
{
    QMutexLocker locker(&m_mutex);
    return m_claim;
}

} // namespace AetherSDR
