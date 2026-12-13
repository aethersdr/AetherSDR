#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/backends/icom/CivCodec.h"
#include "core/TxCoordinator.h"

namespace AetherSDR::icom {

class IcomCivScheduler {
public:
    enum class Priority : std::uint8_t {
        Emergency = 0,
        Operator = 1,
        Ptt = 2,
        ActiveMeter = 3,
        Control = 4,
        Maintenance = 5,
    };

    struct Request {
        std::vector<std::uint8_t> frame;
        std::string key;
        Priority priority = Priority::Control;
        bool expectsReply = false;
        bool acceptsGenericReply = false;
        std::uint8_t replyCmd = 0;
        bool replyHasSub = false;
        std::uint8_t replySub = 0;
        std::vector<std::uint8_t> replyDataPrefix;
        bool supersedes = false;
        bool coalesce = true;
        std::int64_t notBeforeMs = 0;
        std::optional<int> requiredTxReceiver;
        std::optional<TxCoordinator::Command> txCommand;
    };

    struct Dispatch {
        std::vector<std::uint8_t> frame;
        std::string key;
        Priority priority = Priority::Control;
        std::uint64_t generation = 0;
        std::uint64_t sequence = 0;
        bool supersedes = false;
        std::optional<TxCoordinator::Command> txCommand;
    };

    enum class Observation : std::uint8_t {
        Unmatched,
        Accepted,
        Stale,
    };

    enum class Completion : std::uint8_t {
        Reply,
        StaleReply,
        LateReply,
        LateStaleReply,
        Timeout,
        Displaced,
        NoReply,
    };

    struct TransactionEvent {
        std::uint64_t eventId = 0;
        std::string key;
        Priority priority = Priority::Control;
        std::uint64_t generation = 0;
        Completion completion = Completion::Reply;
        std::int64_t completedAtMs = 0;
        std::int64_t queueWaitMs = -1;
        std::int64_t responseMs = -1;
    };

    struct Stats {
        std::uint64_t queued = 0;
        std::uint64_t dispatched = 0;
        std::uint64_t coalesced = 0;
        std::uint64_t replies = 0;
        std::uint64_t staleReplies = 0;
        std::uint64_t lateReplies = 0;
        std::uint64_t unmatchedFrames = 0;
        std::uint64_t timeouts = 0;
        std::uint64_t responseSamples = 0;
        std::int64_t totalResponseMs = 0;
        std::int64_t lastResponseMs = -1;
        std::int64_t maxResponseMs = -1;
        std::int64_t lastResponseAtMs = 0;
        std::string lastCompletedKey;
        std::uint8_t lastCompletedCmd = 0;
        std::string lastTimeoutKey;
        std::size_t queueDepth = 0;
        bool readInFlight = false;
        std::string inFlightKey;
        std::int64_t lastDispatchMs = 0;
    };

    enum class TerminalOutcome : std::uint8_t {
        Cancelled,
        Failed,
    };

    struct TerminalRequest {
        std::string key;
        std::uint64_t generation = 0;
        bool wasInFlight = false;
        TerminalOutcome outcome = TerminalOutcome::Cancelled;
    };

    struct ResetResult {
        std::vector<TerminalRequest> requests;
    };

    std::uint64_t enqueue(Request request, std::int64_t nowMs);
    [[nodiscard]] std::optional<Dispatch> takeNext(std::int64_t nowMs);
    [[nodiscard]] const Request* replayableWrite(std::uint64_t sequence, std::int64_t nowMs) const;
    [[nodiscard]] Observation observe(const CivFrame& frame, std::int64_t nowMs);

    [[nodiscard]] ResetResult reset(
        TerminalOutcome outcome = TerminalOutcome::Cancelled) noexcept;
    [[nodiscard]] Stats stats() const;
    [[nodiscard]] const std::deque<TransactionEvent>& recentTransactions() const noexcept
    {
        return m_recentTransactions;
    }
    void clearTransactionHistory() noexcept { m_recentTransactions.clear(); }
    [[nodiscard]] bool idle() const noexcept { return m_queue.empty() && !m_inFlight; }
    [[nodiscard]] bool awaitingRead(std::string_view key) const noexcept
    {
        return m_inFlight && m_inFlight->request.key == key
            && !m_inFlight->request.acceptsGenericReply;
    }
    [[nodiscard]] bool hasPendingKeyPrefix(
        std::string_view prefix, std::int64_t nowMs) const noexcept;
    std::size_t cancelQueued(std::string_view key) noexcept;
    void invalidateMatching(const std::function<bool(const Request&)>& matches);
    [[nodiscard]] bool hasQueuedOrInFlight(std::string_view key) const noexcept;

    static constexpr int kSlotMs = 25;
    static constexpr int kReadTimeoutMs = 350;
    static constexpr int kPriorityAgingMs = 1000;
    static constexpr int kMeterQueueBudgetMs = 100;
    static constexpr int kBackgroundStarvationCeilingMs = 1500;
    static constexpr int kLateReplyGraceMs = 2000;

private:
    friend struct IcomCivBackendTestAccess;

    struct Queued {
        Request request;
        std::uint64_t generation = 0;
        std::uint64_t sequence = 0;
        std::int64_t enqueuedAtMs = 0;
        std::int64_t dispatchedAtMs = -1;
    };

    struct Expired {
        Queued request;
        std::int64_t forgetAtMs = 0;
    };

    [[nodiscard]] static bool sameReplyShape(const Request& a, const Request& b) noexcept;
    [[nodiscard]] bool matches(const CivFrame& frame, const Queued& request) const noexcept;
    [[nodiscard]] Priority effectivePriority(const Queued& request,
                                             std::int64_t nowMs,
                                             bool yieldToMeters) const noexcept;
    void expireRead(std::int64_t nowMs);
    void dropStaleExpired(std::int64_t nowMs);
    void recordTransaction(const Queued& request, Completion completion,
                           std::int64_t completedAtMs, std::int64_t responseMs = -1);
    void noteResponse(const Queued& request, std::int64_t nowMs);

    static constexpr std::size_t kMaxExpiredTracked = 16;
    static constexpr std::size_t kTransactionHistoryMax = 128;

    std::deque<Queued> m_queue;
    std::optional<Queued> m_inFlight;
    std::deque<Expired> m_expired;
    std::unordered_map<std::string, std::uint64_t> m_generations;
    std::uint64_t m_sequence = 0;
    std::int64_t m_lastDispatchMs = 0;
    std::int64_t m_inFlightAtMs = 0;
    bool m_backgroundSinceMeter = false;
    std::int64_t m_lastBackgroundDispatchMs = 0;
    Stats m_stats;
    std::uint64_t m_transactionEventId = 0;
    std::deque<TransactionEvent> m_recentTransactions;
};

}
