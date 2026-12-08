#pragma once

namespace AetherSDR::hl2 {

inline constexpr int kRxGainDuringTxCapDb = 8;

constexpr bool rxGainDuringTxEngaged(int rxGainDb, bool pureSignal) noexcept
{
    return !pureSignal && rxGainDb > kRxGainDuringTxCapDb;
}

constexpr int rxGainDuringTxDb(int rxGainDb, bool pureSignal) noexcept
{
    return rxGainDuringTxEngaged(rxGainDb, pureSignal) ? kRxGainDuringTxCapDb : rxGainDb;
}

constexpr int rxGainDuringTxShortfallDb(int rxGainDb, bool pureSignal) noexcept
{
    return rxGainDb - rxGainDuringTxDb(rxGainDb, pureSignal);
}

}
