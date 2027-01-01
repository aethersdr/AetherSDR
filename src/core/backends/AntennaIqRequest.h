#pragma once

#include <QString>

#include <cmath>
#include <functional>

#include "core/backends/RadioControlTypes.h"

namespace AetherSDR {

// IQ from one more antenna, for the computer's use only (#8354). Where the
// radio needs a panadapter for it, the backend keeps that to itself: it is
// never reported, so nothing shows it, counts it or can open it.
struct AntennaIqRequest {
    double centerMhz{0.0};
    double bandwidthMhz{0.2};
    QString antenna;
    // The gain this antenna already has: a FLEX keeps one per band and antenna,
    // so another value here also changes the receiver that listens on it.
    int rfGain{0};
    int iqChannel{0};  // the DAX IQ channel that carries it

    bool valid() const
    {
        return std::isfinite(centerMhz) && centerMhz > 0.0 && std::isfinite(bandwidthMhz)
            && bandwidthMhz > 0.0 && iqChannel > 0 && !antenna.isEmpty()
            && !antenna.contains(QLatin1Char(' '));
    }
};

// `sourceId` is what the IQ stream reports as its source.
using AntennaIqCompletion =
    std::function<void(const RadioControlReply& result, const QString& sourceId)>;

} // namespace AetherSDR
