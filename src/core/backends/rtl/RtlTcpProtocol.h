#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace AetherSDR::rtl::tcp {

// rtl_tcp wire format (rtl-sdr-blog aed0ea19, src/rtl_tcp.c). The server sends
// one 12-byte greeting, then unsigned 8-bit IQ with no framing. The client
// sends 5-byte commands; none is ever acknowledged.
inline constexpr std::size_t kGreetingSize = 12;
inline constexpr std::size_t kCommandSize = 5;

// enum rtlsdr_tuner values, as carried in the greeting.
enum class Tuner : std::uint32_t { Unknown, E4000, Fc0012, Fc0013, Fc2580, R820T, R828D };

enum class Command : std::uint8_t {
    CenterHz = 0x01,
    SampleRateHz = 0x02,
    ManualGain = 0x03,
    GainTenths = 0x04,
    Ppm = 0x05,
    Agc = 0x08,
    DirectSampling = 0x09,
    OffsetTuning = 0x0a,
};

struct Greeting {
    std::uint32_t tuner = 0;
    std::uint32_t gainCount = 0;
};

// Stock librtlsdr reports a single zero step for FC2580 and unknown tuners.
// Reject counts that disagree with the local table before sending any controls.
std::vector<int> tunerGainsTenths(const Greeting& greeting);

constexpr std::uint32_t readBigEndian(std::span<const std::uint8_t, 4> bytes)
{
    return std::uint32_t(bytes[0]) << 24 | std::uint32_t(bytes[1]) << 16
        | std::uint32_t(bytes[2]) << 8 | std::uint32_t(bytes[3]);
}

inline std::optional<Greeting> parseGreeting(std::span<const std::uint8_t> bytes)
{
    if (bytes.size() < kGreetingSize || bytes[0] != 'R' || bytes[1] != 'T'
        || bytes[2] != 'L' || bytes[3] != '0') {
        return std::nullopt;
    }
    const Greeting greeting{readBigEndian(bytes.subspan<4, 4>()), readBigEndian(bytes.subspan<8, 4>())};
    if (tunerGainsTenths(greeting).empty()) { return std::nullopt; }
    return greeting;
}

// Collects a greeting that may arrive in pieces, and refuses another protocol
// at the first byte that differs instead of waiting for twelve.
class GreetingReader {
public:
    enum class State { Incomplete, Refused, Complete };

    std::size_t missing() const { return kGreetingSize - m_size; }
    template<typename Read>
    State readFrom(Read read)
    {
        std::array<std::uint8_t, kGreetingSize> bytes{};
        const auto count = read(bytes.data(), missing());
        if (count < 0 || std::size_t(count) > missing()) { return State::Refused; }
        return add(std::span(bytes).first(std::size_t(count)));
    }
    State add(std::span<const std::uint8_t> bytes)
    {
        const std::size_t count = std::min(bytes.size(), missing());
        std::copy_n(bytes.begin(), count, m_bytes.begin() + std::ptrdiff_t(m_size));
        m_size += count;
        constexpr std::array<std::uint8_t, 4> kMagic{'R', 'T', 'L', '0'};
        const std::size_t checked = std::min(m_size, kMagic.size());
        if (!std::equal(m_bytes.begin(), m_bytes.begin() + std::ptrdiff_t(checked), kMagic.begin())) {
            return State::Refused;
        }
        if (m_size < kGreetingSize) { return State::Incomplete; }
        return greeting() ? State::Complete : State::Refused;
    }
    std::optional<Greeting> greeting() const
    {
        return parseGreeting(std::span(m_bytes).first(m_size));
    }

private:
    std::array<std::uint8_t, kGreetingSize> m_bytes{};
    std::size_t m_size = 0;
};

// Signed parameters (ppm, gain) travel as their two's-complement bits.
constexpr std::array<std::uint8_t, kCommandSize> encodeCommand(Command command, std::int64_t value)
{
    const auto bits = static_cast<std::uint32_t>(value);
    return {static_cast<std::uint8_t>(command), static_cast<std::uint8_t>(bits >> 24),
        static_cast<std::uint8_t>(bits >> 16), static_cast<std::uint8_t>(bits >> 8),
        static_cast<std::uint8_t>(bits)};
}

constexpr bool isR82xx(std::uint32_t tuner)
{
    return tuner == std::uint32_t(Tuner::R820T) || tuner == std::uint32_t(Tuner::R828D);
}

const char* tunerName(std::uint32_t tuner);

} // namespace AetherSDR::rtl::tcp
