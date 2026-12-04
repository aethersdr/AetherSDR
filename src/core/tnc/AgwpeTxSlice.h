#pragma once

#include <QString>

namespace AetherSDR {

// The slice the modem transmits on, as the radio side reports it.
struct AgwpeTxSlice {
    bool attached{false};  // a slice is attached to the modem
    bool isTxSlice{false}; // ...and it is the radio's TX slice
    QString letter;        // "A", "B", ...
    double frequencyMhz{0.0};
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
