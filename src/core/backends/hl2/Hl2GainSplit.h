#pragma once

namespace AetherSDR::hl2 {

struct EffectiveLnaGain {
    int effectiveDb = 0;
    int appliedOffsetDb = 0;
    bool floorReached = false;
};

constexpr EffectiveLnaGain effectiveLnaGain(int baselineDb,
                                            int requestedOffsetDb,
                                            int minDb,
                                            int maxDb) noexcept
{
    EffectiveLnaGain out;
    const int offset = requestedOffsetDb < 0 ? 0 : requestedOffsetDb;
    const int base = baselineDb < minDb ? minDb : (baselineDb > maxDb ? maxDb : baselineDb);
    int effective = base - offset;
    if (effective < minDb) {
        effective = minDb;
        out.floorReached = true;
    }
    if (effective > maxDb) {
        effective = maxDb;
    }
    out.effectiveDb = effective;
    out.appliedOffsetDb = base - effective;
    return out;
}

}
