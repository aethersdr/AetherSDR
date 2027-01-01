#pragma once

namespace AetherSDR {

// The local helper uses the Flex waveform API. Keep disconnected browsing
// permissive, but never advertise it in a build that omits the helper.
inline constexpr bool dstarTabAvailable(bool connected, bool hasWaveforms,
                                        bool helperAvailable)
{
    return helperAvailable && (!connected || hasWaveforms);
}

} // namespace AetherSDR
