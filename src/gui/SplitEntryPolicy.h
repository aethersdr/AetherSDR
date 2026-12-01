#pragma once

// How the SPLIT control enters a split, or why it cannot (#7669). One answer
// for enterSplit() and splitEntryBlocker(), so the badge, its menu and the
// action never disagree.
namespace AetherSDR::SplitEntryPolicy {

enum class Route {
    Refused,
    SliceOnSamePan,     // a new slice on the RX slice's pan (independent slices)
    ReceiverOnNewPan,   // a new receiver with its own pan (one receiver per pan)
};

enum class Refusal {
    None,
    AlreadyActive,      // a split is running or being set up
    Unsupported,        // the radio cannot give split a transmit slice
    NoFreeSlice,        // every slice or receiver is in use
    NoSlice,            // the slice to split does not exist
    TransmitKeyed,      // TX cannot move to a new slice while keyed
};

struct Inputs {
    bool splitActive{false};
    bool connected{false};
    bool canTransmit{false};
    bool canCreateSlices{false};
    bool canCreatePan{false};          // pan lifecycle declares Create
    bool txMoveRefusedWhileKeyed{false}; // keyed now, and the radio refuses a TX move
    int slices{0};
    int maxSlices{1};
    bool rxSliceExists{false};
};

struct Decision {
    Route route{Route::Refused};
    Refusal refusal{Refusal::None};
};

constexpr Decision decide(const Inputs& in) noexcept
{
    if (in.splitActive) { return {Route::Refused, Refusal::AlreadyActive}; }
    if (!in.connected || !in.canTransmit || !in.canCreateSlices) {
        return {Route::Refused, Refusal::Unsupported};
    }
    if (in.slices >= in.maxSlices) { return {Route::Refused, Refusal::NoFreeSlice}; }
    if (!in.rxSliceExists) { return {Route::Refused, Refusal::NoSlice}; }
    return {Route::SliceOnSamePan, Refusal::None};
}

} // namespace AetherSDR::SplitEntryPolicy
