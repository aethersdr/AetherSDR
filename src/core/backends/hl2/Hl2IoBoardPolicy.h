#pragma once

#include <cstdint>
#include <utility>

namespace AetherSDR::hl2 {

enum class IoBoardAction { Send, Coalesce, DropDisconnected };

[[nodiscard]] constexpr IoBoardAction ioBoardAction(bool connected,
                                                    bool throttleActive,
                                                    bool bandChanged) noexcept
{
    if (!connected) {
        return IoBoardAction::DropDisconnected;
    }
    if (throttleActive && !bandChanged) {
        return IoBoardAction::Coalesce;
    }
    return IoBoardAction::Send;
}

class IoBoardSchedule {
public:
    [[nodiscard]] IoBoardAction request(bool connected, bool throttleActive,
                                        bool bandChanged, std::uint64_t hz) noexcept
    {
        const IoBoardAction action = ioBoardAction(connected, throttleActive, bandChanged);
        m_pendingHz = action == IoBoardAction::Coalesce ? hz : 0;
        return action;
    }

    [[nodiscard]] std::uint64_t takePending() noexcept
    {
        return std::exchange(m_pendingHz, 0);
    }

    void reset() noexcept { m_pendingHz = 0; }

private:
    std::uint64_t m_pendingHz = 0;
};

}
