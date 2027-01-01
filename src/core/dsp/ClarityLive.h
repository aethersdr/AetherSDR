#pragma once

#include <array>
#include <cstdint>

namespace AetherSDR {

// What the clarity stage is doing to the voice right now, for a display. Every
// number is the engine's own, from its newest 8 ms hop.
struct ClarityLive {
    static constexpr int kMaxBands = 48;

    std::uint32_t hops{0};  // changes while the stage runs
    int bands{0};           // 0: nothing to show
    bool speech{false};     // the newest hop was loud enough to be speech
    int lowHz{0};           // the audio band the stage sends now
    int highHz{0};
    std::array<float, kMaxBands> hz{};       // band center
    // What the network adds to the band at the current amount, in dB. The slow
    // matching of the microphone's level is not in it.
    std::array<float, kMaxBands> gainDb{};
    std::array<float, kMaxBands> levelDb{};  // the band's voice, against the tracked speech level
};

}  // namespace AetherSDR
