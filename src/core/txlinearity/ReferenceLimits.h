#pragma once

#include "TxLinearityTypes.h"

#include <string>
#include <vector>

// The published limits a two-tone result is compared with: the ARRL Clean
// Signal Initiative transmit IMD mask, QST April 2026, pages 42-44: third,
// fifth and seventh order at -36, -42 and -48 dBc. The mask in its Figure 4
// draws each tone at 0 dB, so dBc there means relative to ONE tone.
// Only the ARRL Lab certifies, on every band, and the program covers
// transceivers, not amplifiers. A single measurement here is not compliance.
namespace AetherSDR::txlin {

enum class Verdict {
    None,        // no trustworthy answer; `text` says why
    WithinLimits,
    OverLimits,
};

struct LimitCheck {
    Verdict verdict = Verdict::None;
    std::string text;
    int worstOrder = 0;          // the order closest to or furthest over its limit
    double worstMarginDb = 0.0;  // positive: better than the limit
};

[[nodiscard]] double csiLimitDbcPerTone(int order);   // 0 for an order without a limit
[[nodiscard]] LimitCheck checkCsiLimits(const LinearityResult& result);
[[nodiscard]] const char* csiSource();

}  // namespace AetherSDR::txlin
