#pragma once

#include "core/tnc/Ax25DecodedFrame.h"

#include <QString>
#include <QStringList>

// What the radio and modem should be set to for a packet connect on a given
// frequency, so a host program (Pat) that only tunes never leaves AetherModem
// at the wrong baud or the slice in a mode that transmits mic audio.
//
//   * 29 MHz and up (10 m FM through UHF): 1200 baud AFSK over FM. The slice
//     must be in DFM (FM-D on an Icom: data audio, not the mic), simplex.
//   * Below 29 MHz: 300 baud HF packet in DIGU (USB-D).
//
// Falls back to FM / USB only when the radio reports a mode list without the
// data mode; an empty list (not yet reported) is treated as offering it. The
// Hermes Lite 2 and ANAN publish no DFM, so they get FM at 29 MHz and up. That
// is safe there: they modulate on the host, and AudioEngine::sendModemTxAudio()
// marks modem audio as not passing the strip, so the voice stages stay out of
// it in any mode (txVoiceStagesAllowed()).

namespace AetherSDR::agwpe {

constexpr double kFmPacketMinMhz = 29.0; // 10 m FM sub-band starts here

struct AutoSetup {
    Ax25ModemProfile profile{Ax25ModemProfile::Hf300};
    QString mode;
    bool simplex{false}; // clear any repeater offset
};

inline AutoSetup recommendedSetup(double frequencyMhz, const QStringList& radioModes)
{
    auto offers = [&](const QString& mode) {
        return radioModes.isEmpty() || radioModes.contains(mode, Qt::CaseInsensitive);
    };
    AutoSetup s;
    if (frequencyMhz >= kFmPacketMinMhz) {
        s.profile = Ax25ModemProfile::Vhf1200;
        s.mode = offers(QStringLiteral("DFM")) ? QStringLiteral("DFM") : QStringLiteral("FM");
        s.simplex = true;
    } else {
        s.profile = Ax25ModemProfile::Hf300;
        s.mode = offers(QStringLiteral("DIGU")) ? QStringLiteral("DIGU") : QStringLiteral("USB");
    }
    return s;
}

} // namespace AetherSDR::agwpe
