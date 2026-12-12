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

// The single ordinary writer for Icom CI-V traffic. Meters, front-panel
// reconciliation, startup snapshots and operator commands share one serial
// command plane; direct sends cause bursts, stale reads and, for PTT, an old RX
// answer arriving after a newer TX request. Owns policy only — the backend
// supplies the monotonic clock and writes dispatches through IcomSession — so
// pacing, coalescing and lost/late replies are deterministic unit tests.
class IcomCivScheduler {
public:
    enum class Priority : std::uint8_t {
        Emergency = 0,   // fail-safe unkey / teardown; bypasses pacing
        Operator = 1,    // direct operator write and its confirmation
        Ptt = 2,         // radio-authoritative PTT fallback poll
        ActiveMeter = 3, // visible RX/TX instrumentation
        Control = 4,     // periodic front-panel reconciliation
        Maintenance = 5, // startup/scope housekeeping
    };

    struct Request {
        std::vector<std::uint8_t> frame;
        std::string key;
        Priority priority = Priority::Control;
        bool expectsReply = false;
        // Ordinary writes complete with CI-V FB/FA rather than a keyed state
        // frame.  They still occupy the one command/reply slot so their ACK
        // cannot be mistaken for the reply to a later read.
        bool acceptsGenericReply = false;
        std::uint8_t replyCmd = 0;
        bool replyHasSub = false;
        std::uint8_t replySub = 0;
        std::vector<std::uint8_t> replyDataPrefix;
        // A write supersedes all older observations of the same semantic key.
        bool supersedes = false;
        // Reads and repeated slider writes collapse to the newest queued item.
        bool coalesce = true;
        bool isWrite = false;
        bool allowDuringTx = false;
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

    // Bounded, payload-free lifecycle events for transactions that actually
    // reached the wire. A timed-out transaction can have a second event if its
    // reply later arrives. Raw CI-V bytes remain available through `civ trace
    // all`; this history answers the different post-mortem question: how long
    // did each semantic command wait, how long did its reply take, and how did
    // it terminate? Keeping only the semantic key avoids placing frequencies,
    // memories, or text payloads into the default support log.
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
        std::uint64_t eventId = 0; // Lifetime-unique, including after reset/history clear.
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
        std::uint64_t refusals = 0;
        std::uint64_t txDeferredRequeues = 0;
        std::uint64_t responseSamples = 0;
        std::int64_t totalResponseMs = 0;
        std::int64_t lastResponseMs = -1;
        std::int64_t maxResponseMs = -1;
        std::int64_t lastResponseAtMs = 0;
        std::string lastCompletedKey;
        // Command byte of the frame that lastCompletedKey retired. The key is
        // semantic and deliberately coarse (a frequency READ and WRITE share
        // "frequency"); a consumer that must tell them apart reads this.
        std::uint8_t lastCompletedCmd = 0;
        std::string lastTimeoutKey;
        std::string lastRefusedKey;
        std::size_t queueDepth = 0;
        bool readInFlight = false;
        std::size_t inFlightCount = 0;
        std::string inFlightKey;
        std::int64_t lastDispatchMs = 0;
        int readTimeoutMs = 350;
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

    // Returns the semantic generation assigned to the request.  A return of
    // zero means an identical read was already queued/in flight and this one
    // was coalesced away.
    std::uint64_t enqueue(Request request, std::int64_t nowMs);
    [[nodiscard]] std::optional<Dispatch> takeNext(std::int64_t nowMs);
    // A transport retry belongs to one unexpired, unsuperseded write.
    [[nodiscard]] const Request* replayableWrite(std::uint64_t sequence, std::int64_t nowMs) const;
    [[nodiscard]] Observation observe(const CivFrame& frame, std::int64_t nowMs);

    void setLinkMetrics(int rttMs, int jitterMs) noexcept;
    [[nodiscard]] int readTimeoutMs() const noexcept { return m_readTimeoutMs; }
    [[nodiscard]] int pipelinedReadGapMs() const noexcept;
    [[nodiscard]] int pipelinedReadGapMs(Priority priority) const noexcept;
    [[nodiscard]] std::int64_t nextDispatchDelayMs(std::int64_t nowMs) const noexcept;
    void setMaxReadInFlight(std::size_t maxReads) noexcept;
    [[nodiscard]] std::size_t maxReadInFlight() const noexcept { return m_maxReadInFlight; }
    void setInteractiveQuietUntil(std::int64_t nowMs, std::int64_t durationMs) noexcept;
    [[nodiscard]] bool isInteractiveQuiet(std::int64_t nowMs) const noexcept;
    void setTxActive(bool active) noexcept;
    [[nodiscard]] bool isTxActive() const noexcept { return m_txActive; }

    // Return every request removed by reset with its terminal disposition.
    // Dispatch policy is deliberately unchanged; this is lifecycle accounting
    // for callers that must distinguish teardown cancellation from link failure.
    [[nodiscard]] ResetResult reset(
        TerminalOutcome outcome = TerminalOutcome::Cancelled) noexcept;
    [[nodiscard]] Stats stats() const;
    [[nodiscard]] const std::deque<TransactionEvent>& recentTransactions() const noexcept
    {
        return m_recentTransactions;
    }
    void clearTransactionHistory() noexcept { m_recentTransactions.clear(); }
    [[nodiscard]] bool idle() const noexcept { return m_queue.empty() && m_inFlight.empty(); }
    [[nodiscard]] bool hasPendingKeyPrefix(
        std::string_view prefix, std::int64_t nowMs) const noexcept;
    // Remove every QUEUED request carrying this semantic key; one already in
    // flight is left to complete. Returns how many were removed.
    std::size_t cancelQueued(std::string_view key) noexcept;
    // Drop pending requests and make later replies to dispatched requests stale.
    void invalidateMatching(const std::function<bool(const Request&)>& matches);
    // A request carrying exactly this key is queued or in flight.
    [[nodiscard]] bool hasQueuedOrInFlight(std::string_view key) const noexcept;

    static constexpr int kSlotMs = 25;
    static constexpr int kMinPipelinedReadGapLanMs = 15;
    static constexpr int kMinPipelinedReadGapWanMs = 20;
    static constexpr int kMinTxMeterPipelinedGapMs = 12;
    static constexpr int kMinTxMeterPipelinedGapWanMs = 18;
    static constexpr int kTxPipelineWanRttThresholdMs = 50;
    static constexpr int kWanRttThresholdMs = 60;
    static constexpr int kReadTimeoutMs = 350;
    static constexpr int kMaxReadTimeoutMs = 2500;
    static constexpr std::size_t kMaxReadInFlightLimit = 3;
    static constexpr int kPriorityAgingMs = 1000;
    static constexpr int kMeterQueueBudgetMs = 100;
    // Ceiling on how long overdue meters may hold background work off; without it
    // fast-replenishing meters starve background aging forever. 1500 ms measured
    // over 60 s of TX with every meter visible: worst forward-power age 620/710/1190
    // ms at 63/75/100 ms RTT (same as an unbounded hold at 63/75 ms), with control
    // reconciliation landing ~39-45 times a minute. Higher values gain no freshness.
    static constexpr int kBackgroundStarvationCeilingMs = 1500;
    // How long a timed-out or displaced transaction stays recognisable, so a
    // late answer is still generation-checked rather than adopted as fresh
    // radio truth. Comfortably longer than kReadTimeoutMs and shorter than the
    // slowest reconciliation interval, so it never spans two generations of
    // the same register.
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

    [[nodiscard]] static bool isWriteRequest(const Request& request) noexcept;
    [[nodiscard]] static bool sameReplyShape(const Request& a, const Request& b) noexcept;
    [[nodiscard]] bool isPausedBackgroundRead(const Request& request,
                                              std::int64_t nowMs) const noexcept;
    [[nodiscard]] bool hasWriteInFlight() const noexcept;
    [[nodiscard]] bool matches(const CivFrame& frame, const Queued& request) const noexcept;
    [[nodiscard]] Priority effectivePriority(const Queued& request,
                                             std::int64_t nowMs,
                                             bool yieldToMeters) const noexcept;
    void expireRead(std::int64_t nowMs);
    void dropStaleExpired(std::int64_t nowMs);
    void syncInFlightStats();
    void recordTransaction(const Queued& request, Completion completion,
                           std::int64_t completedAtMs, std::int64_t responseMs = -1);
    void noteResponse(const Queued& request, std::int64_t nowMs);

    // Bounded: one ordinary transaction is outstanding at a time and each entry
    // lives only kLateReplyGraceMs, so this cannot grow with queue depth.
    static constexpr std::size_t kMaxExpiredTracked = 16;
    static constexpr std::size_t kTransactionHistoryMax = 128;

    std::deque<Queued> m_queue;
    std::vector<Queued> m_inFlight;
    std::deque<Expired> m_expired;
    std::unordered_map<std::string, std::uint64_t> m_generations;
    std::uint64_t m_sequence = 0; // Unique across resets while transport retries can exist.
    std::int64_t m_lastDispatchMs = 0;
    std::int64_t m_lastReplyAtMs = -1;
    std::int64_t m_interactiveQuietUntilMs = 0;
    int m_lastRttMs = -1;
    int m_readTimeoutMs = kReadTimeoutMs;
    std::size_t m_maxReadInFlight = 1;
    bool m_txActive = false;
    // Background aging may win one meter-band slot, then yields until an
    // actual meter is dispatched. PTT/operator traffic does not reset it.
    bool m_backgroundSinceMeter = false;
    // When background work last reached the radio, so yielding to overdue
    // meters stays a delay rather than an indefinite hold.
    std::int64_t m_lastBackgroundDispatchMs = 0;
    Stats m_stats;
    std::uint64_t m_transactionEventId = 0;
    std::deque<TransactionEvent> m_recentTransactions;
};

}  // namespace AetherSDR::icom
