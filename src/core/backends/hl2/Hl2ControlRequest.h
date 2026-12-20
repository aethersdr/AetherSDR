#pragma once

#include <cstdint>
#include <optional>

#include "core/backends/hl2/MetisProtocol.h"

namespace AetherSDR::hl2 {

class Hl2ControlRequest {
public:
    enum class Echo {
        Exact,
        SubsystemRead,
    };

    enum class State {
        Idle,
        Queued,
        Awaiting,
        Settled,
        Quarantine,
    };

    enum class Outcome {
        Answered,
        Refused,
        TimedOut,
    };

    struct Request {
        int           addr = 0;
        std::uint32_t data = 0;
        Echo          echo = Echo::Exact;
    };

    struct Reply {
        Outcome       outcome = Outcome::TimedOut;
        int           addr = 0;
        std::uint32_t data = 0;
    };

    static constexpr int kDefaultDeadlineFrames = 32;
    static constexpr int kDefaultQuarantineFrames = 32;

    static constexpr int kFloorReferenceRateHz = 48000;
    static constexpr int kDefaultFloorMs =
        kDefaultDeadlineFrames * ep6RoundsPerFrame(1) * 1000 / kFloorReferenceRateHz;
    static_assert(kDefaultFloorMs == 42, "the floor is the 48 kHz / 1 RX frame budget");

    Hl2ControlRequest() = default;
    Hl2ControlRequest(int deadlineFrames, int quarantineFrames, int floorMs) noexcept
        : m_deadlineFrames(deadlineFrames > 0 ? deadlineFrames : 1)
        , m_quarantineFrames(quarantineFrames > 0 ? quarantineFrames : 0)
        , m_floorMs(floorMs > 0 ? floorMs : 0)
    {}

    [[nodiscard]] static constexpr bool isRequestableAddress(int addr) noexcept
    {
        return addr >= 0 && addr < kRespAddrError;
    }

    [[nodiscard]] bool arm(const Request& r) noexcept;

    [[nodiscard]] State state() const noexcept { return m_state; }
    [[nodiscard]] const Request& outstanding() const noexcept { return m_request; }

    [[nodiscard]] std::optional<Cc> wireBank() const noexcept;

    void onRequestSent(std::int64_t nowMs) noexcept;

    void onEp6Frame(std::int64_t nowMs) noexcept;

    bool onResponse(const Ep6Response& r) noexcept;

    [[nodiscard]] bool matches(const Ep6Response& r) const noexcept;

    [[nodiscard]] std::optional<Reply> takeReply() noexcept;

    void reset() noexcept;

    [[nodiscard]] std::uint64_t answered() const noexcept { return m_answered; }
    [[nodiscard]] std::uint64_t refusals() const noexcept { return m_refusals; }
    [[nodiscard]] std::uint64_t timeouts() const noexcept { return m_timeouts; }
    [[nodiscard]] std::uint64_t staleAcks() const noexcept { return m_staleAcks; }

private:
    void settle(Outcome outcome, std::uint32_t data) noexcept;

    State   m_state = State::Idle;
    Request m_request{};
    Reply   m_reply{};
    int     m_framesLeft = 0;
    std::int64_t m_floorAtMs = 0;

    int m_deadlineFrames   = kDefaultDeadlineFrames;
    int m_quarantineFrames = kDefaultQuarantineFrames;
    int m_floorMs          = kDefaultFloorMs;

    std::uint64_t m_answered  = 0;
    std::uint64_t m_refusals  = 0;
    std::uint64_t m_timeouts  = 0;
    std::uint64_t m_staleAcks = 0;
};

}
