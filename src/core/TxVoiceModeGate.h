#pragma once

// Whether voice processing may touch this transmission at all. The one place
// that answers it for radio-owned voice stages; WDSP's TXA stages run in every
// mode (TXA.c xtxa), so the host has to.

#include "core/backends/TxAudioSource.h"
#include "models/ModeVocabulary.h"

#include <QString>
#include <QStringList>

namespace AetherSDR {

// `knownModes` is the backend's accepted vocabulary, `receiveOnlyModes` its
// declared list. Fails closed on everything else, unknown sources included.
// Microphone counts as voice only when it came through the strip: the AX.25
// modem and QSO playback carry that tag but enter after it (sendModemTxAudio).
// FT8 sent over TCI in USB looks like TCI voice; mode and source cannot tell.
inline bool txVoiceStagesAllowed(const QString& mode, TxAudioSource source,
                                 bool sourcePassesStrip,
                                 const QStringList& knownModes,
                                 const QStringList& receiveOnlyModes)
{
    switch (source) {
    case TxAudioSource::Microphone:
        if (!sourcePassesStrip)
            return false;
        break;
    case TxAudioSource::ClientLeveled:   // TCI voice; the mode decides
        break;
    case TxAudioSource::EngineGenerated:
        return false;
    default:
        return false;
    }
    return knownModes.contains(mode, Qt::CaseInsensitive)
        && isVoiceTransmitMode(mode.toUpper(), receiveOnlyModes);
}

// The mode half of the same question, for AetherTX's AetherVoice stage: may it
// touch microphone audio while the transmit slice is in `mode`? An empty mode
// means there is no transmit slice, so nothing can go out; the stage then stays
// audible in REC / PLAY.
inline bool txAetherVoiceAllowed(const QString& mode, const QStringList& receiveOnlyModes)
{
    return mode.isEmpty() || isVoiceTransmitMode(mode.toUpper(), receiveOnlyModes);
}

}  // namespace AetherSDR
