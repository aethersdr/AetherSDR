#pragma once

#include <QString>

namespace AetherSDR::DemoRadio {

// Reserved for Demo selections, including saved connections.
inline QString serial()
{
    return QStringLiteral("DEMO-0001");
}

// Flex's line_duration field is a 1..100 rate, NOT a millisecond interval.
// Demo produces its own cadence; 100 leaves those rows ungated (#4606).
inline constexpr int kWaterfallRate = 100;

// The displayed span and the audio scene share the same ±4 kHz window.
inline constexpr double kPanBandwidthMhz = 0.008;

// The same span in Hz, for the spectrum renderer. Exact in IEEE-754 double:
// 0.008 * 1e6 == 8000.0, so this is the identical quantity, not a rounding of
// it.
inline constexpr double kAudioSpanHz = kPanBandwidthMhz * 1e6;

} // namespace AetherSDR::DemoRadio
