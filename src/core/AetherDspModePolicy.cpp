#include "AetherDspModePolicy.h"

#include "models/ModeVocabulary.h"

namespace AetherSDR {

bool aetherDspModeRequiresDisable(QStringView mode)
{
    // A slice can be audible before its initial mode arrives. Do not change
    // the operator's NR selection while that mode is still unknown.
    if (mode.isEmpty()) {
        return false;
    }

    // Automatic speech NR is limited to the shared analog-voice table;
    // waveform authors can register arbitrary digital mode names, and DFM is
    // FM data.
    return !isAnalogVoiceMode(mode);
}

namespace {

bool audible(const AetherDspSliceAudioState& slice)
{
    return slice.receiving && !slice.muted && slice.gain > 0.0f;
}

} // namespace

AetherDspMixState aetherDspMixState(const QList<AetherDspSliceAudioState>& slices)
{
    AetherDspMixState state;
    bool otherRestriction = false;
    bool mainCw = false;
    bool mainVoice = false;
    for (const AetherDspSliceAudioState& slice : slices) {
        // An unknown mode decides nothing until it arrives.
        if (!audible(slice) || slice.mode.isEmpty()) {
            continue;
        }
        const bool cw = isCwMode(slice.mode);
        if (aetherDspModeRequiresDisable(slice.mode)) {
            state.restricted = true;
            otherRestriction = otherRestriction || !cw;
        }
        if (!slice.ownSource) {
            mainCw = mainCw || cw;
            mainVoice = mainVoice || !cw;
        }
    }
    state.cwOnly = state.restricted && !otherRestriction && !(mainCw && mainVoice);
    state.mainRxCw = mainCw && !mainVoice;
    return state;
}

bool aetherDspMixRequiresDisable(const QList<AetherDspSliceAudioState>& slices)
{
    return aetherDspMixState(slices).restricted;
}

bool aetherDspMethodRunsInCw(QStringView method)
{
    return method == QLatin1String("NNR");
}

AetherDspModePolicy::Action AetherDspModePolicy::update(
    bool restricted, QStringView enabledMethod, bool cwOnly)
{
    const QString enabled = enabledMethod.toString();
    const bool nowCwOnly = restricted && cwOnly;
    const bool enteredCwOnly = nowCwOnly && !m_cwOnly;
    const bool leftCwOnly = !nowCwOnly && m_cwOnly;
    m_cwOnly = nowCwOnly;
    const bool exemptHere = nowCwOnly && aetherDspMethodRunsInCw(enabled);
    if (restricted != m_restricted) {
        m_restricted = restricted;
        if (!restricted) {
            m_userOverride = false;
            m_overrideWhileCwOnly = false;
            if (!m_autoDisabledMethod.isEmpty()) {
                return {ActionKind::Enable, m_autoDisabledMethod};
            }
            return {};
        }
    }

    // A CW-capable method chosen while the mix was cwOnly was chosen for CW;
    // a digital mode taking over restricts it like any other method.
    if (restricted && leftCwOnly && m_overrideWhileCwOnly
        && aetherDspMethodRunsInCw(enabled)) {
        m_userOverride = false;
        m_overrideWhileCwOnly = false;
    }

    // Keep the remembered method until a method is observed running in a
    // compatible mode: the queued restore itself, or a different method a
    // profile or preset load switched on without a user gesture. While the
    // queued enable is still in flight nothing is enabled, so the memory also
    // preserves the intended restart state if the app closes in that interval.
    if (!restricted && !m_autoDisabledMethod.isEmpty() && !enabled.isEmpty()) {
        m_autoDisabledMethod.clear();
    }

    // A CW-capable method a digital slice switched off comes back once the
    // mix is cwOnly. On the transition itself the disable may still be queued
    // and the method still read as enabled, so restore it regardless; after
    // that, forget it once it is seen running.
    if (nowCwOnly && aetherDspMethodRunsInCw(m_autoDisabledMethod) && !m_userOverride) {
        if (enteredCwOnly || enabled.isEmpty()) {
            return {ActionKind::Enable, m_autoDisabledMethod};
        }
        if (exemptHere && enabled == m_autoDisabledMethod) {
            m_autoDisabledMethod.clear();
        }
    }

    // Disable any audible method under restriction unless the user chose it
    // there. That covers a restriction that recurs after a restore but before
    // the queued enable is observed (rapid mode churn), and a different method
    // a profile or preset load switched on while restricted: either would
    // otherwise keep processing a CW/digital stream. The method disabled last
    // is the one remembered. `!enabled.isEmpty()` already means a method is
    // on, so there is nothing to re-emit once it is off.
    if (restricted && !m_userOverride && !enabled.isEmpty() && !exemptHere) {
        m_autoDisabledMethod = enabled;
        return {ActionKind::Disable, enabled};
    }

    return {};
}

void AetherDspModePolicy::noteUserOverride()
{
    // A manual selection owns persistence and the next restriction, even if
    // the queued automatic restore has not yet been observed in voice mode.
    m_autoDisabledMethod.clear();
    if (!m_restricted) {
        return;
    }
    m_userOverride = true;
    m_overrideWhileCwOnly = m_cwOnly;
}

QString AetherDspModePolicy::methodForPersistence(QStringView enabledMethod) const
{
    return m_autoDisabledMethod.isEmpty()
        ? enabledMethod.toString()
        : m_autoDisabledMethod;
}

} // namespace AetherSDR
