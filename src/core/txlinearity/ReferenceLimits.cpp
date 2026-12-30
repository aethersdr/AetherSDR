#include "ReferenceLimits.h"

#include <cmath>
#include <cstdio>

namespace AetherSDR::txlin {

double csiLimitDbcPerTone(int order)
{
    switch (order) {
    case 3: return -36.0;
    case 5: return -42.0;
    case 7: return -48.0;
    default: return 0.0;
    }
}

const char* csiSource()
{
    return "ARRL Clean Signal Initiative, QST April 2026, p. 42-44";
}

LimitCheck checkCsiLimits(const LinearityResult& result)
{
    LimitCheck out;
    if (!result.valid) {
        out.text = "No verdict: " + result.invalidReason;
        return out;
    }
    if (result.clipped) {
        out.text = "No verdict: the feedback receiver may be overloaded";
        return out;
    }
    bool seen[3] = {false, false, false};
    bool floorTooHigh = false;
    bool first = true;
    for (const ImdProduct& p : result.products) {
        const double limit = csiLimitDbcPerTone(p.order);
        if (limit == 0.0) {
            continue;
        }
        const double margin = limit - p.dbcPerTone;
        if (p.limitedByNoiseFloor && margin < 0.0) {
            // The floor itself is over the limit, so the product is unknown.
            floorTooHigh = true;
            continue;
        }
        seen[(p.order - 3) / 2] = true;
        if (first || margin < out.worstMarginDb) {
            first = false;
            out.worstMarginDb = margin;
            out.worstOrder = p.order;
        }
    }
    if (!first && out.worstMarginDb < 0.0) {
        out.verdict = Verdict::OverLimits;
        char text[96];
        std::snprintf(text, sizeof(text), "IMD%d is %.1f dB over the ARRL CSI limit",
                      out.worstOrder, -out.worstMarginDb);
        out.text = text;
        return out;
    }
    if (floorTooHigh || !seen[0] || !seen[1] || !seen[2]) {
        out.text = floorTooHigh
            ? "No verdict: the noise floor is above the limits. Use less attenuation"
            : "No verdict: not every product up to IMD7 was measured";
        return out;
    }
    out.verdict = Verdict::WithinLimits;
    char text[96];
    std::snprintf(text, sizeof(text), "Within the ARRL CSI limits, IMD%d closest at %.1f dB",
                  out.worstOrder, out.worstMarginDb);
    out.text = text;
    return out;
}

}  // namespace AetherSDR::txlin
