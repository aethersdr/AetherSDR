#pragma once

#include <QString>
#include <QtGlobal>

namespace AetherSDR {

// The slice the modem transmits on, as the radio side reports it, plus the
// modem's baud rate: together, the channel an AGWPE session runs on.
struct AgwpeTxSlice {
    bool attached{false};  // a slice is attached to the modem
    bool isTxSlice{false}; // ...and it is the radio's TX slice
    QString letter;        // "A", "B", ...
    double frequencyMhz{0.0};
    QString mode;          // "DIGU", "DFM", ...
    int xitHz{0};          // transmit offset from XIT; 0 while XIT is off
    int baud{0};           // AetherModem's baud rate (300, 1200); 0 = unknown
};

namespace agwpe {

// Why an AGWPE host may not key on this slice ("" = it may). The host keys
// only while the attached slice is already the radio's TX slice: the modem's
// TX path would otherwise move the TX slice to it without telling anyone.
inline QString txSliceBlockReason(const AgwpeTxSlice& slice)
{
    if (!slice.attached)
        return QStringLiteral("no slice is attached to AetherModem");
    if (!slice.isTxSlice) {
        return QStringLiteral("slice %1 (%2 MHz) is not the TX slice")
            .arg(slice.letter)
            .arg(slice.frequencyMhz, 0, 'f', 3);
    }
    return {};
}

// How the channel changed since the session's first frame ("" = it did not).
// A session that keeps going after a retune, an XIT change or a mode change
// transmits on a frequency, or in a mode, nobody chose for it (the #7159
// rule), so the session is dropped without keying when this is non-empty. The comparison
// starts at the first SABM (or the UA to an inbound call), so the port's own
// setup before it does not count.
inline QString channelChangeReason(const AgwpeTxSlice& before, const AgwpeTxSlice& now)
{
    if (!now.attached || now.letter != before.letter)
        return QStringLiteral("the slice attached to AetherModem changed");
    // The radio reports whole hertz; anything beyond half a hertz is a retune.
    if (qAbs(now.frequencyMhz - before.frequencyMhz) > 0.5e-6) {
        return QStringLiteral("slice %1 retuned from %2 to %3 MHz")
            .arg(now.letter)
            .arg(before.frequencyMhz, 0, 'f', 6)
            .arg(now.frequencyMhz, 0, 'f', 6);
    }
    if (now.mode.compare(before.mode, Qt::CaseInsensitive) != 0) {
        return QStringLiteral("slice %1 changed mode from %2 to %3")
            .arg(now.letter, before.mode, now.mode);
    }
    if (now.xitHz != before.xitHz) {
        return QStringLiteral("slice %1 changed XIT from %2 to %3 Hz")
            .arg(now.letter)
            .arg(before.xitHz)
            .arg(now.xitHz);
    }
    if (before.baud > 0 && now.baud != before.baud) {
        return QStringLiteral("AetherModem changed from %1 to %2 baud")
            .arg(before.baud)
            .arg(now.baud);
    }
    return {};
}

// The transmit part of the AGWPE status line.
inline QString txStatus(bool allowed, const AgwpeTxSlice& slice)
{
    if (!allowed)
        return QStringLiteral("transmit NOT allowed");
    if (const QString why = txSliceBlockReason(slice); !why.isEmpty())
        return QStringLiteral("transmit allowed, but %1").arg(why);
    return QStringLiteral("transmit allowed on slice %1, %2 MHz")
        .arg(slice.letter)
        .arg(slice.frequencyMhz, 0, 'f', 3);
}

} // namespace agwpe
} // namespace AetherSDR
