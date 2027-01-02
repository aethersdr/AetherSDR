#pragma once

#include <algorithm>

namespace AetherSDR {

enum class SharedTxMeterSource { Radio, Amplifier, RadioKeyBlocked, Kxpa100, PassiveAmplifier };

// How the shared meters qualify the TX power of an amplifier with no data
// link: an estimate, or a measurement made outside the amplifier. Under either,
// the radio's SWR is the amplifier input's, so the shared meters show no SWR
// and no reflected power.
enum class TxPowerQualifier { None, Estimated, Measured };

// A passive amplifier's qualifier: Measured only for a fresh calibrated
// measurement; an uncalibrated one leaves the estimate primary.
inline TxPowerQualifier passiveAmpTxPowerQualifier(bool calibratedMeasurement)
{
    return calibratedMeasurement ? TxPowerQualifier::Measured : TxPowerQualifier::Estimated;
}

struct SharedTxMeterSelection {
    SharedTxMeterSource source{SharedTxMeterSource::Radio};
    int maxWatts{100};
    bool highPowerAmplifier{false};
    // Above 0: maxWatts is a fitted arc (a passive amplifier) whose red zone
    // starts here, at the amplifier's nominal output.
    int fittedRedStartWatts{0};
};

// The S-Meter arc for a passive amplifier: the smallest that holds its
// maximum output. The radio's 120 W, 600 W and the amplifier's 2000 W arcs,
// with 150 W and 200 W between so that a 100 W amplifier saturating at
// 125 W does not land on the 600 W arc; above 2000 W, the next 500 W.
inline int passiveAmpArcWatts(int maxWatts)
{
    static constexpr int kArcs[] = {120, 150, 200, 600, 2000};
    for (const int arc : kArcs) {
        if (maxWatts <= arc) {
            return arc;
        }
    }
    return ((maxWatts + 499) / 500) * 500;
}

// The KAT500 key-line override applies to the KPA500 path. A separately
// selected radio-integrated amplifier retains its existing meter priority.
// A passive amplifier (no data link) is an estimate, so every measured
// amplifier source wins over it; its arc is the smallest that holds the
// larger of its nominal and maximum output, red from its nominal output.
inline SharedTxMeterSelection selectSharedTxMeters(int radioMaxWatts, bool amplifierActive,
                                                   bool kpa500Active, bool keyBlockConfirmed,
                                                   bool kxpa100Active = false,
                                                   bool passiveAmpActive = false,
                                                   int passiveAmpScaleWatts = 0,
                                                   int passiveAmpNominalWatts = 0)
{
    if (amplifierActive) {
        return {SharedTxMeterSource::Amplifier, radioMaxWatts, true};
    }
    if (kpa500Active) {
        if (keyBlockConfirmed) {
            return {SharedTxMeterSource::RadioKeyBlocked, radioMaxWatts, false};
        }
        return {SharedTxMeterSource::Amplifier, 500, false};
    }
    if (kxpa100Active) {
        return {SharedTxMeterSource::Kxpa100, 100, false};
    }
    if (passiveAmpActive && passiveAmpScaleWatts > 0) {
        const int arc = passiveAmpArcWatts(passiveAmpScaleWatts);
        const int red = passiveAmpNominalWatts > 0 ? std::min(passiveAmpNominalWatts, arc) : arc;
        return {SharedTxMeterSource::PassiveAmplifier, arc, false, red};
    }
    return {SharedTxMeterSource::Radio, radioMaxWatts, false};
}

} // namespace AetherSDR
