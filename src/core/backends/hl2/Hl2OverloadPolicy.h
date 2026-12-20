#pragma once

#include <cstdint>

namespace AetherSDR::hl2 {

struct AdcOverloadWarn {
    bool warn = false;
    bool aggregate = false;
    int  count = 0;
    bool restartClock = false;
};

inline AdcOverloadWarn adcOverloadWarn(int assertions,
                                       bool clockValid,
                                       std::int64_t elapsedMs,
                                       std::int64_t intervalMs)
{
    AdcOverloadWarn out;
    if (assertions <= 0) {
        return out;
    }
    const bool windowOpen = clockValid && elapsedMs < intervalMs;
    if (windowOpen) {
        return out;
    }
    out.warn = true;
    out.count = assertions;
    out.aggregate = assertions > 1;
    out.restartClock = true;
    return out;
}

}
