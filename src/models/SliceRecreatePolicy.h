#pragma once

#include <QString>
#include <cmath>

namespace AetherSDR::SliceRecreatePolicy {

enum class Action {
    // The radio can restore our pan without a slice. Creating another pan
    // then leaves the restored one empty and consumes a second display (#3212).
    ReuseRestoredPan,
    // Only a client with no owned pan needs a new display.
    CreateNewPan,
};

struct Inputs {
    bool hasRestoredPan{false};
    // PanadapterModel starts at 14.1 MHz. Only a confirmed center can
    // identify a receiver. A zero or invalid center keeps the pan and
    // falls back to the operator dial, then the default frequency.
    double restoredPanCenterMhz{0.0};
    // The operator's previous dial, from this session or the last clean close.
    double lastFreqMhz{0.0};
    QString lastMode;
    bool receiverAtPanCenter{false};
};

struct Decision {
    Action action{Action::CreateNewPan};
    double freqMhz{14.225000};
    QString mode{QStringLiteral("USB")};
    QString antenna{QStringLiteral("ANT1")};
};

// Six fractional MHz digits encode whole Hz. Reject values that would
// become zero or overflow when the create request is converted to Hz.
inline bool usableFrequency(double mhz)
{
    return std::isfinite(mhz * 1.0e6) && mhz >= 0.000001;
}

// Reuse the restored pan even when it has no operator slice (#3212).
// Its center describes the operator's view unless a reserved receiver
// sits there, in which case the operator's own dial takes precedence.
inline Decision decide(const Inputs& in)
{
    Decision d;
    d.mode = in.lastMode.isEmpty() ? QStringLiteral("USB") : in.lastMode;
    const bool haveDial = usableFrequency(in.lastFreqMhz);
    if (in.hasRestoredPan) {
        d.action = Action::ReuseRestoredPan;
        if (usableFrequency(in.restoredPanCenterMhz) && !(in.receiverAtPanCenter && haveDial)) {
            d.freqMhz = in.restoredPanCenterMhz;
            return d;
        }
    }
    if (haveDial) {
        d.freqMhz = in.lastFreqMhz;
    }
    return d;
}

}  // namespace AetherSDR::SliceRecreatePolicy
