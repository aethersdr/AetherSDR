#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace AetherSDR::OmPower {
// ON8AJ's captured and tested OM3500A Kenwood FA read query. Not a general CAT server.
// This helper cannot send TX, RX, frequency-setting or other radio commands.
inline std::optional<std::string> catFrequencyReply(std::string_view command, std::int64_t hz)
{
    if (command != "FA;" || hz < 1800000 || hz > 29700000) return std::nullopt;
    const auto value = std::to_string(hz);
    return "FA" + std::string(11 - value.size(), '0') + value + ";";
}
}
