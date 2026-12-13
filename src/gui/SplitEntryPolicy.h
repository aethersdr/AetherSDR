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
    bool canSplitOnNewReceiver{false}; // pan lifecycle declares splitOnNewReceiver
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
    if (!in.connected || !in.canTransmit) { return {Route::Refused, Refusal::Unsupported}; }
    // One receiver per pan (HL2): the TX side is a second receiver with its own
    // pan, the route TCI split already takes. It needs native pan creation and
    // a backend that declares the route.
    const Route route = in.canCreateSlices ? Route::SliceOnSamePan
                      : (in.canCreatePan && in.canSplitOnNewReceiver) ? Route::ReceiverOnNewPan
                                                                       : Route::Refused;
    if (route == Route::Refused) { return {Route::Refused, Refusal::Unsupported}; }
    if (in.slices >= in.maxSlices) { return {Route::Refused, Refusal::NoFreeSlice}; }
    if (!in.rxSliceExists) { return {Route::Refused, Refusal::NoSlice}; }
    // Asked before anything is opened: a receiver opened for a TX move the radio
    // then refuses would be left behind for nothing (#7553).
    if (in.txMoveRefusedWhileKeyed) { return {Route::Refused, Refusal::TransmitKeyed}; }
    return {route, Refusal::None};
}

} // namespace AetherSDR::SplitEntryPolicy
