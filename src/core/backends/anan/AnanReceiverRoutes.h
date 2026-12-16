#pragma once

#include "core/backends/anan/P2Protocol.h"

#include <array>
#include <cstddef>

namespace AetherSDR::anan {

struct ReceiverRoute {
    int ddc = 0;
    int adc = 0;
};

inline constexpr std::array<ReceiverRoute, 2> kReceiverRoutes{{
    {2, 0},
    {3, 1},
}};

inline constexpr ReceiverRoute kRx1Route = kReceiverRoutes[0];

namespace detail {
constexpr bool receiverRoutesValid()
{
    for (std::size_t i = 0; i < kReceiverRoutes.size(); ++i) {
        const ReceiverRoute& r = kReceiverRoutes[i];
        if (r.ddc < 0 || r.ddc >= kMaxDdcs || r.adc < 0 || r.adc > 1)
            return false;
        for (std::size_t j = 0; j < i; ++j) {
            if (kReceiverRoutes[j].ddc == r.ddc)
                return false;
        }
    }
    return true;
}
}

static_assert(detail::receiverRoutesValid(),
              "kReceiverRoutes: a DDC outside 0..kMaxDdcs-1, an ADC other than 0/1, or a shared DDC");

}
