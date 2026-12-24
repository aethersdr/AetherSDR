#pragma once

namespace AetherSDR {

enum class SharedTxMeterSource { Radio, Amplifier, RadioKeyBlocked, Kxpa100, PassiveAmplifier };

// How the shared meters qualify the TX power of an amplifier with no data
// link: an estimate, or a measurement made outside the amplifier, calibrated or
// not. Under each, the radio's SWR is the amplifier input's, so the shared
// meters show no SWR and no reflected power.
enum class TxPowerQualifier { None, Estimated, Measured, MeasuredUncalibrated };

struct SharedTxMeterSelection {
    SharedTxMeterSource source{SharedTxMeterSource::Radio};
    int maxWatts{100};
    bool highPowerAmplifier{false};
};

// The KAT500 key-line override applies to the KPA500 path. A separately
// selected radio-integrated amplifier retains its existing meter priority.
// A passive amplifier (no data link) is an estimate, so every measured
// amplifier source wins over it; its scale is the larger of its nominal and
// maximum output.
inline SharedTxMeterSelection selectSharedTxMeters(int radioMaxWatts, bool amplifierActive,
                                                   bool kpa500Active, bool keyBlockConfirmed,
                                                   bool kxpa100Active = false,
                                                   bool passiveAmpActive = false,
                                                   int passiveAmpScaleWatts = 0)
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
        // Above 500 W only the amplifier arc holds it.
        return {SharedTxMeterSource::PassiveAmplifier, passiveAmpScaleWatts,
                passiveAmpScaleWatts > 500};
    }
    return {SharedTxMeterSource::Radio, radioMaxWatts, false};
}

} // namespace AetherSDR
