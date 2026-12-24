#pragma once

namespace AetherSDR {

template <typename Slice>
Slice* midiToggleTarget(Slice* active, Slice* tx, bool splitShown)
{
    return tx && !splitShown ? tx : active;
}

}  // namespace AetherSDR
