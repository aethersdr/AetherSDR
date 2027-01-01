#pragma once

#include "core/backends/RadioCapabilities.h"

#include <QString>

namespace AetherSDR::TransmitInhibitPolicy {

// Match SmartSDR's MOX keying in DIGU/DIGL. The radio's transmit dax flag
// chooses the selected DAX TX stream when enabled and the mic input when
// disabled. Host-modulated and seam-fed radios keep the voice preflight.
inline bool moxKeysRadioDax(const RadioCapabilities& caps)
{
    return caps.hasDaxStreams && !caps.hostModulates && !caps.takesTxAudioOverSeam;
}

inline bool shouldRestoreInhibitedTxSlice(const QString& inhibitedPanId,
                                          const QString& restoreSlicePanId,
                                          bool restoreSliceMayBelongToUs,
                                          int restoreSliceId,
                                          int currentTxSliceId)
{
    const QString trimmedPanId = inhibitedPanId.trimmed();
    return !trimmedPanId.isEmpty()
        && restoreSliceId >= 0
        && restoreSliceMayBelongToUs
        && restoreSlicePanId == trimmedPanId
        && (currentTxSliceId < 0 || currentTxSliceId == restoreSliceId);
}

} // namespace AetherSDR::TransmitInhibitPolicy
