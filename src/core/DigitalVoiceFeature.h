#pragma once

#include "DigitalVoiceModeRegistry.h"

#include <QString>
#include <QStringList>

#include <algorithm>
#include <optional>

namespace AetherSDR {

#ifdef AETHER_ENABLE_DIGITAL_VOICE_HELPER
inline constexpr bool kLocalDigitalVoiceWaveformAvailable = true;
#else
inline constexpr bool kLocalDigitalVoiceWaveformAvailable = false;
#endif

inline QStringList filterUnavailableDigitalVoiceModes(QStringList modes)
{
    QStringList filteredModes;
    for (const QString& mode : modes) {
        if (!filteredModes.contains(mode)) {
            filteredModes.append(mode);
        }
    }
    modes = filteredModes;
#ifndef AETHER_ENABLE_RADE_V2
    modes.removeAll(QStringLiteral("RAD2"));
#endif

    if constexpr (!kLocalDigitalVoiceWaveformAvailable) {
        // Only the modes that actually NEED the helper. The test used to be
        // "is it a digital-voice mode", which was the same thing while D-STAR
        // was the only one — and would silently strip RAD2, whose codec is
        // in-process, out of every mode list on a build without the helper.
        for (const DigitalVoiceModeDescriptor& mode
             : DigitalVoiceModeRegistry::supportedModes()) {
            if (mode.requiresLocalHelper) {
                modes.removeAll(mode.radioMode);
            }
        }
    }
    return modes;
}

// The modes with a keyboard shortcut (mode_<x>) and a MIDI trigger
// (global.mode<X>), in Mode Up / Down order. One list for both, so a mode is
// added in one place.
inline QStringList modeActionModes()
{
    return filterUnavailableDigitalVoiceModes(
        {"USB", "LSB", "CW", "CWL", "AM", "SAM", "FM", "NFM",
         "DFM", "DSTR", "DIGU", "DIGL", "RTTY", "FDVU", "FDVL", "RAD2"});
}

// Whether a slice can be put in radioMode right now. A digital-voice mode is
// accepted only while it runs (D-STAR's helper, RAD2's registration):
// SliceModel::setMode() is refused by DigitalVoiceModeRegistry::transferSlice()
// otherwise and the slice keeps its mode. Every other mode is left to the radio.
inline bool digitalVoiceModeSelectable(const QString& radioMode)
{
    const std::optional<DigitalVoiceModeId> id =
        DigitalVoiceModeRegistry::modeForRadioMode(radioMode);
    if (!id.has_value()) {
        // An old quick-mode button (see quickModeAssignment()), not a mode the
        // radio knows.
        return radioMode != QLatin1String("RADE") && radioMode != QLatin1String("RAD2");
    }
    if (!kLocalDigitalVoiceWaveformAvailable
        && DigitalVoiceModeRegistry::descriptor(id.value()).requiresLocalHelper) {
        return false;
    }
    return DigitalVoiceModeRegistry::instance().isModeActive(id.value());
}

// A VFO quick-mode button's saved assignment. "RADE" was V1's button, which RAD2
// replaces. A build without RAD2 keeps it, and the button then does nothing.
inline QString quickModeAssignment(const QString& saved)
{
#ifdef AETHER_ENABLE_RADE_V2
    if (saved == QLatin1String("RADE")) {
        return DigitalVoiceModeRegistry::descriptor(DigitalVoiceModeId::RadeV2).radioMode;
    }
#endif
    return saved;
}

// What a quick-mode button can be assigned: RAD2 only while the radio offers it.
inline QStringList quickModeChoices()
{
    QStringList modes = filterUnavailableDigitalVoiceModes(
        {"USB", "LSB", "SSB", "CW", "AM", "SAM",
         "FM", "NFM", "DFM", "DSTR", "RTTY", "DIGU", "DIGL", "DIG"});
#ifdef AETHER_ENABLE_RADE_V2
    const QString rad2 =
        DigitalVoiceModeRegistry::descriptor(DigitalVoiceModeId::RadeV2).radioMode;
    if (digitalVoiceModeSelectable(rad2)) { modes.append(rad2); }
#endif
    return modes;
}

// Modes a waveform adds to the radio (FreeDV's on a Flex, or RAD2). A
// cycle stop only when the radio reports them: an empty mode_list must not
// offer a mode the backend does not have.
inline bool isRadioWaveformMode(const QString& mode)
{
    return mode == QLatin1String("FDVU") || mode == QLatin1String("FDVL")
        || mode == QLatin1String("RAD2");
}

// The Mode Up / Down step: the next entry of modes after currentMode in
// direction (+1 / -1), skipping any the slice cannot be put in right now.
// Stepping onto a refused mode left the slice where it was, so every later
// press asked for the same mode again (#6034). radioModes is the slice's
// mode_list as the radio reports it; when it is not empty, entries the radio
// does not report are skipped too (a FLEX-8400 has no CWL and turns a request
// for it into DIGU). Empty radioModes (no list reported yet, or a backend that
// reports none) keeps the list except the radio-waveform modes. An unknown
// currentMode is treated as index 0 before stepping, preserving the previous
// cycle behavior. Empty when no entry is selectable.
inline QString nextCycledMode(const QStringList& modes, const QString& currentMode,
                              int direction, const QStringList& radioModes = {})
{
    const int count = static_cast<int>(modes.size());
    int idx = std::max(0, static_cast<int>(modes.indexOf(currentMode.toUpper())));
    for (int tries = 0; tries < count; ++tries) {
        idx = (idx + direction + count) % count;
        if (radioModes.isEmpty() ? isRadioWaveformMode(modes[idx])
                                 : !radioModes.contains(modes[idx])) {
            continue;
        }
        if (digitalVoiceModeSelectable(modes[idx])) {
            return modes[idx];
        }
    }
    return {};
}

} // namespace AetherSDR
