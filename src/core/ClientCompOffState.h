#pragma once

#include <algorithm>

namespace AetherSDR {

// Settings and AetherTX profiles from before "off means off". A Compressor
// that was off still ran its Drive, Phase and limiter; now off is out of the
// audio. Whoever used one of them gets the stage switched on at 1:1 instead,
// where the same samples come out.
struct ClientCompOffState {
    bool enabled{false};
    float ratio{3.0f};
    float makeupDb{0.0f};
    float driveDb{0.0f};
    int phaseRotatorStages{0};
    bool limiterEnabled{true};
    float limiterCeilingDb{-1.0f};

    // What nobody changed is not a choice: the limiter was on by default.
    [[nodiscard]] bool usedWhileOff() const noexcept
    {
        return !enabled
            && (driveDb > 0.0f || phaseRotatorStages > 0
                || (limiterEnabled && limiterCeilingDb != ClientCompOffState{}.limiterCeilingDb));
    }

    // Drive becomes Makeup. While the stage was off Drive applied once and
    // Makeup not at all; while it is on Makeup applies, and Drive twice.
    void keepSound() noexcept
    {
        enabled = true;
        ratio = 1.0f;
        makeupDb = std::clamp(driveDb, 0.0f, 18.0f);
        driveDb = 0.0f;
    }
};

} // namespace AetherSDR
