#pragma once

#include <cstdint>

namespace AetherSDR::hl2 {

enum class DspSetupAction {
    None,
    Warn,
    Fail,
};

inline constexpr std::int64_t kDspSetupWarnMs = 10'000;
inline constexpr std::int64_t kDspSetupFailMs = 600'000;

inline constexpr std::int64_t kDspSetupWarnRepeatMs = 30'000;

inline DspSetupAction dspSetupAction(std::int64_t elapsedMs,
                                     std::int64_t warnMs = kDspSetupWarnMs,
                                     std::int64_t failMs = kDspSetupFailMs)
{
    if (elapsedMs >= failMs) {
        return DspSetupAction::Fail;
    }
    if (elapsedMs >= warnMs) {
        return DspSetupAction::Warn;
    }
    return DspSetupAction::None;
}

inline std::int64_t dspSetupNextCheckMs(std::int64_t elapsedMs,
                                        std::int64_t warnMs = kDspSetupWarnMs,
                                        std::int64_t failMs = kDspSetupFailMs,
                                        std::int64_t repeatMs = kDspSetupWarnRepeatMs)
{
    if (elapsedMs < warnMs) {
        return warnMs - elapsedMs;
    }
    if (elapsedMs >= failMs) {
        return 0;
    }
    const std::int64_t remaining = failMs - elapsedMs;
    if (repeatMs <= 0) {
        return remaining;
    }
    return remaining < repeatMs ? remaining : repeatMs;
}

}
