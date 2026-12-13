#pragma once

// The HL2 transmit-path level calculations, as pure functions. Hl2Backend
// calls these directly so the tests exercise the same expressions it runs.
// Reasoning lives at Hl2Backend::setMicGain and Hl2Backend::publishTelemetry.

#include <cmath>
#include <cstddef>
#include <string_view>
#include <utility>

namespace AetherSDR::hl2 {

// ---- Microphone gain -------------------------------------------------------

// The MIC slider is the client PC mic gain, as on a Flex with a PC microphone:
// a 0..100 % attenuator in TxVoiceProcessor after the strip (gui/PcMicGain.h).
// The modulator's mic gain is unity for every source. A radio with nothing
// stored starts here, the Flex PcMicGain default.
inline constexpr int kMicLevelDefaultPercent = 100;

// The slider's attenuation in dB (0 at 100 %); -100 stands for the mute at 0,
// so a health row stays numeric.
[[nodiscard]] inline double micPercentToGainDb(int percent) noexcept
{
    if (percent <= 0)
        return -100.0;
    const int clamped = percent > 100 ? 100 : percent;
    return 20.0 * std::log10(static_cast<double>(clamped) / 100.0);
}

// ---- Persisted level migration ---------------------------------------------

// What a legacy stored `micLevel` means. Curve 1: +/-20 dB about 50 at
// 0.4 dB/step. Curve 2: lower leg unchanged, upper leg +40 dB at 0.8 dB/step,
// applied in the modulator. Curve 3: the client attenuator in percent. The
// percent is now stored under `micPercent` and micLevel is no longer written
// (an older build would read it as curve-2 gain); this constant only reads
// legacy documents. A curve number, not a schema version.
inline constexpr int kMicLevelCurve = 3;

// A curve-2 position as dB of modulator gain. Kept only to migrate stored
// levels (micPercentFromCurve2); nothing applies it on the air.
[[nodiscard]] constexpr double micSliderToGainDb(int level) noexcept
{
    const int clamped = level < 0 ? 0 : (level > 100 ? 100 : level);
    const double fromUnity = static_cast<double>(clamped) - 50.0;
    return fromUnity <= 0.0 ? fromUnity * 0.4 : fromUnity * 0.8;
}

// A curve-2 position as a linear multiplier; 0 was a mute.
[[nodiscard]] inline double micSliderToLinear(int level) noexcept
{
    if (level <= 0)
        return 0.0;
    return std::pow(10.0, micSliderToGainDb(level) / 20.0);
}

// A curve-1 or curve-2 position on curve 3 (the two agree at and below 50).
// Gain (above 50) cannot be expressed by an attenuator and becomes 100 %; at or
// below 50 the percent with the same attenuation, nearest; 0 stays a mute.
[[nodiscard]] inline int micPercentFromCurve2(int level) noexcept
{
    if (level > 50)
        return 100;
    if (level <= 0)
        return 0;
    return static_cast<int>(std::lround(100.0 * micSliderToLinear(level)));
}

// ---- Forward-power peak hold -----------------------------------------------

// One step of the TX forward-power peak hold, in watts. Forward power is one
// unaveraged 12-bit I2C ADC sample (rtl/slow_adc.v), re-sampled every other EP6
// response (control.v:261); the input is each publish window's maximum. Instant
// attack and exponential release carry the max across an over. Unkeyed, the
// reading follows the instant sample so the gauge drops when TX stops.
[[nodiscard]] constexpr double fwdPeakHoldStep(double previousPeakW,
                                               double instantW,
                                               bool keyed,
                                               double releaseAlpha) noexcept
{
    if (!keyed)
        return instantW;
    if (instantW >= previousPeakW)
        return instantW;
    return previousPeakW + releaseAlpha * (instantW - previousPeakW);
}

// ---- Transmit passband -----------------------------------------------------

// The default TX audio passband for a mode, in Hz. Lives here so
// hl2_txdsp_test's sweep uses these pairs rather than a copy. ASCII-uppercases
// its input to stay Qt-free (Hl2Backend wraps it for QString). This is the
// mode default only: Hl2Backend::effectiveTxPassband returns the operator's
// setTxFilter override instead for USB/LSB.
[[nodiscard]] constexpr std::pair<int, int>
defaultTxPassbandForModeName(std::string_view mode) noexcept
{
    constexpr auto eq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size())
            return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            char c = a[i];
            if (c >= 'a' && c <= 'z')
                c = static_cast<char>(c - 'a' + 'A');
            if (c != b[i])
                return false;
        }
        return true;
    };
    if (eq(mode, "DIGU") || eq(mode, "DIGL")) return {150, 3000};
    if (eq(mode, "CWU") || eq(mode, "CW") || eq(mode, "CWL")) return {300, 900};
    if (eq(mode, "AM") || eq(mode, "SAM") || eq(mode, "DSB")) return {100, 3000};
    if (eq(mode, "FM") || eq(mode, "NFM")) return {100, 3000};
    return {300, 2700};   // USB/LSB and anything else: the voice default
}

// TXA's AM carrier level and FM peak deviation: create_txa()'s own values.
// 0.5 makes full-scale audio exactly 100 % modulation at the PEP of a
// full-scale SSB peak (carrier is a quarter of PEP). 5000 Hz matches the RX FM
// detector; it is the deviation for unit audio after TXA's pre-emphasis, so
// speech deviates less. No operator control reaches either value.
inline constexpr double kTxAmCarrierLevel = 0.5;
inline constexpr double kTxFmDeviationHz = 5000.0;

}  // namespace AetherSDR::hl2
