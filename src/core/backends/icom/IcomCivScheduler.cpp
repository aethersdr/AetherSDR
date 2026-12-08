#include "core/backends/icom/IcomCivScheduler.h"

#include <algorithm>
#include <utility>

namespace AetherSDR::icom {

void IcomCivScheduler::setLinkMetrics(int rttMs, int jitterMs) noexcept
{
    m_lastRttMs = rttMs;
    if (rttMs < 0) {
        m_readTimeoutMs = kReadTimeoutMs;
        m_stats.readTimeoutMs = m_readTimeoutMs;
        return;
    }
    const std::int64_t safeRtt = std::max(0, rttMs);
    const std::int64_t safeJitter = std::max(0, jitterMs);
    const std::int64_t computed = std::max<std::int64_t>(
        kReadTimeoutMs, 3 * safeRtt + 4 * safeJitter + 250);
    m_readTimeoutMs = static_cast<int>(std::clamp<std::int64_t>(
        computed, kReadTimeoutMs, kMaxReadTimeoutMs));
    m_stats.readTimeoutMs = m_readTimeoutMs;
}

int IcomCivScheduler::pipelinedReadGapMs() const noexcept
{
    return m_lastRttMs > kWanRttThresholdMs
        ? kMinPipelinedReadGapWanMs
        : kMinPipelinedReadGapLanMs;
}

int IcomCivScheduler::pipelinedReadGapMs(Priority priority) const noexcept
{
    if (m_txActive && priority == Priority::ActiveMeter) {
        return m_lastRttMs > kTxPipelineWanRttThresholdMs
            ? kMinTxMeterPipelinedGapWanMs
            : kMinTxMeterPipelinedGapMs;
    }
    return pipelinedReadGapMs();
}

std::int64_t IcomCivScheduler::nextDispatchDelayMs(std::int64_t nowMs) const noexcept
{
    if (m_queue.empty()) {
        return -1;
    }
    const bool writeInFlight = hasWriteInFlight();
    const bool slotClearByReply = m_lastReplyAtMs >= m_lastDispatchMs;
    std::int64_t minDelay = -1;
    const auto consider = [&minDelay](std::int64_t delay) {
        if (delay <= 0) {
            return;
        }
        if (minDelay < 0 || delay < minDelay) {
            minDelay = delay;
        }
    };

    for (const Queued& queued : m_queue) {
        const bool emergency = queued.request.priority == Priority::Emergency;
        const bool candidateWrite = isWriteRequest(queued.request);
        if (!candidateWrite && queued.request.priority >= Priority::Control
            && m_txActive && !queued.request.allowDuringTx) {
            continue;
        }

        std::int64_t wait = std::max<std::int64_t>(0, queued.request.notBeforeMs - nowMs);
        if (!candidateWrite && queued.request.priority >= Priority::Control
            && nowMs < m_interactiveQuietUntilMs) {
            wait = std::max(wait, m_interactiveQuietUntilMs - nowMs);
        }

        if (!emergency) {
            if (candidateWrite) {
                if (!m_inFlight.empty()) {
                    continue;
                }
                if (!slotClearByReply && m_lastDispatchMs > 0) {
                    wait = std::max(wait, m_lastDispatchMs + kSlotMs - nowMs);
                }
            } else {
                if (writeInFlight || m_inFlight.size() >= m_maxReadInFlight) {
                    continue;
                }
                if (!m_inFlight.empty()) {
                    if (m_lastDispatchMs > 0) {
                        wait = std::max(wait,
                            m_lastDispatchMs + pipelinedReadGapMs(queued.request.priority) - nowMs);
                    }
                } else if (!slotClearByReply && m_lastDispatchMs > 0) {
                    wait = std::max(wait, m_lastDispatchMs + kSlotMs - nowMs);
                }
            }
        }
        consider(wait);
    }
    return minDelay;
}

void IcomCivScheduler::setMaxReadInFlight(std::size_t maxReads) noexcept
{
    m_maxReadInFlight = std::clamp<std::size_t>(maxReads, 1, kMaxReadInFlightLimit);
}

void IcomCivScheduler::setInteractiveQuietUntil(std::int64_t nowMs,
                                                std::int64_t durationMs) noexcept
{
    if (durationMs <= 0) {
        m_interactiveQuietUntilMs = 0;
        return;
    }
    m_interactiveQuietUntilMs = std::max(m_interactiveQuietUntilMs, nowMs + durationMs);
}

bool IcomCivScheduler::isInteractiveQuiet(std::int64_t nowMs) const noexcept
{
    return nowMs < m_interactiveQuietUntilMs;
}

void IcomCivScheduler::setTxActive(bool active) noexcept
{
    m_txActive = active;
}

bool IcomCivScheduler::isWriteRequest(const Request& request) noexcept
{
    return request.isWrite || !request.expectsReply || request.acceptsGenericReply
        || request.supersedes || request.txCommand.has_value()
        || request.priority == Priority::Emergency;
}

bool IcomCivScheduler::isPausedBackgroundRead(const Request& request,
                                              std::int64_t nowMs) const noexcept
{
    if (isWriteRequest(request) || request.priority < Priority::Control) {
        return false;
    }
    if (isInteractiveQuiet(nowMs)) {
        return true;
    }
    if (m_txActive && !request.allowDuringTx) {
        return true;
    }
    return false;
}

bool IcomCivScheduler::hasWriteInFlight() const noexcept
{
    return std::any_of(m_inFlight.cbegin(), m_inFlight.cend(),
                       [](const Queued& queued) { return isWriteRequest(queued.request); });
}

void IcomCivScheduler::syncInFlightStats()
{
    m_stats.readInFlight = !m_inFlight.empty();
    m_stats.inFlightCount = m_inFlight.size();
    m_stats.inFlightKey = m_inFlight.empty() ? std::string{} : m_inFlight.front().request.key;
    m_stats.readTimeoutMs = m_readTimeoutMs;
}

void IcomCivScheduler::recordTransaction(const Queued& request,
                                         Completion completion,
                                         std::int64_t completedAtMs,
                                         std::int64_t responseMs)
{
    TransactionEvent event;
    event.eventId = ++m_transactionEventId;
    event.key = request.request.key;
    event.priority = request.request.priority;
    event.generation = request.generation;
    event.completion = completion;
    event.completedAtMs = completedAtMs;
    event.queueWaitMs = request.dispatchedAtMs >= 0
        ? std::max<std::int64_t>(0, request.dispatchedAtMs - request.enqueuedAtMs)
        : -1;
    event.responseMs = responseMs;
    m_recentTransactions.push_back(std::move(event));
    while (m_recentTransactions.size() > kTransactionHistoryMax) {
        m_recentTransactions.pop_front();
    }
}

void IcomCivScheduler::noteResponse(const Queued& request, std::int64_t nowMs)
{
    if (request.dispatchedAtMs < 0) {
        return;
    }
    const std::int64_t responseMs = std::max<std::int64_t>(0, nowMs - request.dispatchedAtMs);
    ++m_stats.responseSamples;
    m_stats.totalResponseMs += responseMs;
    m_stats.lastResponseMs = responseMs;
    m_stats.maxResponseMs = std::max(m_stats.maxResponseMs, responseMs);
    m_stats.lastResponseAtMs = nowMs;
    m_stats.lastCompletedKey = request.request.key;
    m_stats.lastCompletedCmd = request.request.frame.size() > 4
        ? request.request.frame[4] : std::uint8_t{0};
}

// Two requests are duplicates only if they ask the SAME register the same way.
//
// The semantic key is deliberately coarse — 04, 06, 26 and the transceive
// forms all key on "mode" — because that coarseness is what makes an operator
// mode write supersede an in-flight mode read of any form.  Coalescing must
// not inherit it: 04 (mode) and 26 (mode + DATA + filter) are different
// registers, and sendConnectReadBurst queues both on purpose so 26 can correct
// 04 when they disagree.  Collapsing them by key alone silently deleted one of
// the two, and which one survived depended on enqueue order.
bool IcomCivScheduler::sameReplyShape(const Request& a, const Request& b) noexcept
{
    return a.expectsReply == b.expectsReply
        && a.acceptsGenericReply == b.acceptsGenericReply
        && a.replyCmd == b.replyCmd
        && a.replyHasSub == b.replyHasSub
        && (!a.replyHasSub || a.replySub == b.replySub)
        && a.replyDataPrefix == b.replyDataPrefix;
}

std::uint64_t IcomCivScheduler::enqueue(Request request, std::int64_t nowMs)
{
    if (request.frame.empty() || request.key.empty()) {
        return 0;
    }

    std::uint64_t& currentGeneration = m_generations[request.key];
    if (currentGeneration == 0) {
        currentGeneration = 1;
    }
    if (request.supersedes) {
        ++currentGeneration;
    }

    // Clamp BEFORE coalescing: queued entries hold clamped notBeforeMs, so comparing
    // against an unclamped 0 makes the "equal-or-better already queued" test fail,
    // re-pushing the entry and resetting enqueuedAtMs — which effectivePriority()
    // ages on, so a request re-queued faster than kPriorityAgingMs would never age.
    if (request.notBeforeMs < nowMs) {
        request.notBeforeMs = nowMs;
    }

    if (request.coalesce) {
        // A duplicate read in flight is already the freshest read for this
        // generation.  Do not accumulate a second copy behind it.
        if (!request.supersedes
            && std::any_of(m_inFlight.cbegin(), m_inFlight.cend(),
                           [&](const Queued& inFlight) {
                               return inFlight.request.key == request.key
                                   && inFlight.generation == currentGeneration
                                   && sameReplyShape(inFlight.request, request);
                           })) {
            ++m_stats.coalesced;
            return 0;
        }

        for (auto it = m_queue.begin(); it != m_queue.end();) {
            if (it->request.key != request.key) {
                ++it;
                continue;
            }
            // A newer write replaces an older queued write.  A confirmation
            // read must coexist with the write it confirms, so only collapse
            // requests with the same reply-bearing shape.
            if (!sameReplyShape(it->request, request)) {
                ++it;
                continue;
            }
            // A new write generation and its confirmation replace an older
            // queued generation.  This is what makes a fast slider converge
            // on its newest value rather than preserving the first unsent one.
            if (it->generation < currentGeneration) {
                it = m_queue.erase(it);
                ++m_stats.coalesced;
                continue;
            }
            if (it->request.priority <= request.priority
                && it->request.notBeforeMs <= request.notBeforeMs) {
                ++m_stats.coalesced;
                return 0;
            }
            it = m_queue.erase(it);
            ++m_stats.coalesced;
        }
    }

    m_queue.push_back(Queued{std::move(request), currentGeneration, ++m_sequence, nowMs});
    ++m_stats.queued;
    m_stats.queueDepth = m_queue.size();
    return currentGeneration;
}

bool IcomCivScheduler::hasPendingKeyPrefix(
    std::string_view prefix, std::int64_t nowMs) const noexcept
{
    const auto matchesPrefix = [prefix](const Queued& queued) {
        return queued.request.key.starts_with(prefix);
    };
    return std::any_of(m_inFlight.cbegin(), m_inFlight.cend(), matchesPrefix)
        || std::any_of(m_queue.cbegin(), m_queue.cend(), matchesPrefix)
        || std::any_of(m_expired.cbegin(), m_expired.cend(),
                       [matchesPrefix, nowMs](const Expired& expired) {
                           return expired.forgetAtMs > nowMs
                               && matchesPrefix(expired.request);
                       });
}

const IcomCivScheduler::Request* IcomCivScheduler::replayableWrite(std::uint64_t sequence,
                                                                   std::int64_t nowMs) const
{
    for (const Queued& inFlight : m_inFlight) {
        if (inFlight.sequence != sequence) {
            continue;
        }
        const auto genIt = m_generations.find(inFlight.request.key);
        if (!inFlight.request.acceptsGenericReply
            || nowMs - inFlight.dispatchedAtMs >= m_readTimeoutMs
            || genIt == m_generations.end()
            || inFlight.generation != genIt->second) {
            return nullptr;
        }
        return &inFlight.request;
    }
    return nullptr;
}

void IcomCivScheduler::expireRead(std::int64_t nowMs)
{
    if (m_inFlight.empty()) {
        return;
    }
    // A timed-out transaction is no longer in flight, but the radio may still
    // answer it — a late reply is exactly what kReadTimeoutMs exists to stop
    // waiting for, not a promise that it will never arrive.  Remember it so
    // observe() can still recognise the answer and reject it against a newer
    // generation.  Without this the SAME frame was Stale at 349 ms and
    // unmatched-therefore-authoritative at 351 ms, which let an obsolete read
    // overwrite a newer operator write on every register except PTT (which the
    // backend's separate intent window happens to cover).
    bool changed = false;
    for (auto it = m_inFlight.begin(); it != m_inFlight.end();) {
        if (nowMs - it->dispatchedAtMs < m_readTimeoutMs) {
            ++it;
            continue;
        }
        Queued expired = std::move(*it);
        it = m_inFlight.erase(it);
        changed = true;

        // Maintenance reads timed out during TX re-queue at front without
        // burning timeout/retry budgets (e.g., memory group scans paused by PTT).
        if (m_txActive && expired.request.priority == Priority::Maintenance
            && !isWriteRequest(expired.request)) {
            const auto genIt = m_generations.find(expired.request.key);
            const bool stillCurrent = genIt == m_generations.end()
                || expired.generation >= genIt->second;
            if (stillCurrent) {
                const bool duplicateQueued = expired.request.coalesce
                    && std::any_of(m_queue.cbegin(), m_queue.cend(),
                                   [&](const Queued& queued) {
                                       return queued.request.key == expired.request.key
                                           && sameReplyShape(queued.request, expired.request);
                                   });
                if (!duplicateQueued) {
                    expired.dispatchedAtMs = -1;
                    m_queue.push_front(std::move(expired));
                    m_stats.queueDepth = m_queue.size();
                    ++m_stats.txDeferredRequeues;
                }
                continue;
            }
        }

        const std::int64_t responseMs = std::max<std::int64_t>(0, nowMs - expired.dispatchedAtMs);
        recordTransaction(expired, Completion::Timeout, nowMs, responseMs);
        m_stats.lastCompletedKey = expired.request.key;
        m_stats.lastTimeoutKey = expired.request.key;
        m_expired.push_back(Expired{std::move(expired), nowMs + kLateReplyGraceMs});
        while (m_expired.size() > kMaxExpiredTracked) {
            m_expired.pop_front();
        }
        ++m_stats.timeouts;
    }
    if (changed) {
        syncInFlightStats();
    }
}

std::size_t IcomCivScheduler::cancelQueued(std::string_view key) noexcept
{
    const std::size_t erased = std::erase_if(
        m_queue, [key](const Queued& queued) { return queued.request.key == key; });
    m_stats.queueDepth = m_queue.size();
    return erased;
}

bool IcomCivScheduler::hasQueuedOrInFlight(std::string_view key) const noexcept
{
    return std::any_of(m_inFlight.cbegin(), m_inFlight.cend(),
                       [key](const Queued& queued) { return queued.request.key == key; })
        || std::any_of(m_queue.cbegin(), m_queue.cend(),
                       [key](const Queued& queued) { return queued.request.key == key; });
}

void IcomCivScheduler::invalidateMatching(const std::function<bool(const Request&)>& matches)
{
    std::erase_if(m_queue, [&](const Queued& queued) { return matches(queued.request); });
    m_stats.queueDepth = m_queue.size();
    const auto invalidate = [&](const Queued& queued) {
        if (matches(queued.request)) {
            auto& generation = m_generations.at(queued.request.key);
            generation = std::max(generation, queued.generation + 1);
        }
    };
    for (const Queued& inFlight : m_inFlight) {
        invalidate(inFlight);
    }
    for (const Expired& expired : m_expired) {
        invalidate(expired.request);
    }
}

void IcomCivScheduler::dropStaleExpired(std::int64_t nowMs)
{
    while (!m_expired.empty() && m_expired.front().forgetAtMs <= nowMs) {
        m_expired.pop_front();
    }
}

std::optional<IcomCivScheduler::Dispatch> IcomCivScheduler::takeNext(std::int64_t nowMs)
{
    // Scheduling uses a session-relative clock; authority deadlines use the
    // engine's steady clock. A cancelled command never occupies a reply slot.
    const qint64 authorityNow = TxCoordinator::monotonicMs();
    std::erase_if(m_queue, [authorityNow](const Queued& queued) {
        return queued.request.txCommand
            && !queued.request.txCommand->permitsDispatch(authorityNow);
    });
    m_stats.queueDepth = m_queue.size();
    expireRead(nowMs);
    if (m_queue.empty()) {
        return std::nullopt;
    }

    // meterOverdue: a visible meter has waited past its freshness budget, so
    // background aging stands down.
    // backgroundStarved: the ceiling on that stand-down, measured from the LATER of
    // the request's enqueue and the last background dispatch, so it rate-limits
    // background work instead of latching on under a backlog.
    bool meterOverdue = false;
    bool backgroundStarved = false;
    std::optional<Priority> bestReadyWritePriority;
    for (const Queued& queued : m_queue) {
        if (queued.request.notBeforeMs > nowMs || isPausedBackgroundRead(queued.request, nowMs)) {
            continue;
        }
        if (isWriteRequest(queued.request)) {
            if (!bestReadyWritePriority || queued.request.priority < *bestReadyWritePriority) {
                bestReadyWritePriority = queued.request.priority;
            }
        }
        if (queued.request.priority == Priority::ActiveMeter) {
            if (nowMs - queued.enqueuedAtMs >= kMeterQueueBudgetMs) {
                meterOverdue = true;
            }
        } else if (queued.request.priority > Priority::ActiveMeter) {
            const std::int64_t since = nowMs - std::max(queued.enqueuedAtMs,
                                                        m_lastBackgroundDispatchMs);
            if (since >= kBackgroundStarvationCeilingMs) {
                backgroundStarved = true;
            }
        }
    }
    // One background request is admitted when the ceiling is reached; the
    // dispatch below re-arms both guards, so the admission is single-shot.
    const bool yieldToMeters = (m_backgroundSinceMeter || meterOverdue) && !backgroundStarved;
    const bool writeInFlight = hasWriteInFlight();
    const bool slotClearByReply = m_lastReplyAtMs >= m_lastDispatchMs;

    auto best = m_queue.end();
    for (auto it = m_queue.begin(); it != m_queue.end(); ++it) {
        if (it->request.notBeforeMs > nowMs || isPausedBackgroundRead(it->request, nowMs)) {
            continue;
        }
        const bool emergency = it->request.priority == Priority::Emergency;
        const bool candidateWrite = isWriteRequest(it->request);
        const Priority candidatePriority = effectivePriority(*it, nowMs, yieldToMeters);

        if (!emergency) {
            if (candidateWrite) {
                // Writes serialize strictly and never overlap active reads or writes.
                if (!m_inFlight.empty()) {
                    continue;
                }
            } else {
                // Reads never pipeline alongside an active write or past maxReadInFlight.
                if (writeInFlight || m_inFlight.size() >= m_maxReadInFlight) {
                    continue;
                }
                // Let the read pipeline drain for a waiting higher-or-equal-priority write.
                if (!m_inFlight.empty() && bestReadyWritePriority
                    && *bestReadyWritePriority <= candidatePriority) {
                    continue;
                }
            }

            const bool pipeliningRead = !candidateWrite && !m_inFlight.empty();
            if (pipeliningRead) {
                // Pace pipelined reads so half-duplex radio CI-V buses do not
                // drop frames on 0 ms back-to-back bursts.
                if (m_lastDispatchMs > 0
                    && nowMs - m_lastDispatchMs < pipelinedReadGapMs(it->request.priority)) {
                    continue;
                }
            } else if (!slotClearByReply
                       && m_lastDispatchMs > 0 && nowMs - m_lastDispatchMs < kSlotMs) {
                continue;
            }
        }

        const Priority bestPriority = best == m_queue.end()
            ? Priority::Maintenance : effectivePriority(*best, nowMs, yieldToMeters);
        if (best == m_queue.end()
            || candidatePriority < bestPriority
            || (candidatePriority == bestPriority
                && it->sequence < best->sequence)) {
            best = it;
        }
    }
    if (best == m_queue.end()) {
        return std::nullopt;
    }

    Queued selected = std::move(*best);
    m_queue.erase(best);
    if (selected.request.priority == Priority::ActiveMeter) {
        m_backgroundSinceMeter = false;
    } else if (selected.request.priority > Priority::ActiveMeter) {
        m_backgroundSinceMeter = true;
        m_lastBackgroundDispatchMs = nowMs;
    }
    m_lastDispatchMs = nowMs;
    selected.dispatchedAtMs = nowMs;
    if (selected.request.expectsReply) {
        // A fail-safe unkey is the sole command allowed to interrupt an
        // unanswered transaction.  Displacing that transaction is safe, but it
        // must not be forgotten outright: the radio can still answer it, and
        // the answer predates the unkey.  Park it with the timed-out ones so
        // observe() keeps generation-guarding it instead of treating a late
        // pre-unkey reading as fresh radio truth.
        if (selected.request.priority == Priority::Emergency && !m_inFlight.empty()) {
            for (Queued& displaced : m_inFlight) {
                recordTransaction(displaced, Completion::Displaced, nowMs,
                                  std::max<std::int64_t>(0, nowMs - displaced.dispatchedAtMs));
                m_stats.lastCompletedKey = displaced.request.key;
                m_expired.push_back(Expired{std::move(displaced), nowMs + kLateReplyGraceMs});
                while (m_expired.size() > kMaxExpiredTracked) {
                    m_expired.pop_front();
                }
            }
            m_inFlight.clear();
        }
        m_inFlight.push_back(selected);
    } else {
        recordTransaction(selected, Completion::NoReply, nowMs);
        m_stats.lastCompletedKey = selected.request.key;
    }
    ++m_stats.dispatched;
    m_stats.queueDepth = m_queue.size();
    m_stats.lastDispatchMs = nowMs;
    syncInFlightStats();

    return Dispatch{std::move(selected.request.frame), std::move(selected.request.key),
                    selected.request.priority, selected.generation, selected.sequence,
                    selected.request.supersedes, selected.request.txCommand};
}

IcomCivScheduler::Priority
IcomCivScheduler::effectivePriority(const Queued& request, std::int64_t nowMs,
                                     bool yieldToMeters) const noexcept
{
    // Aging lets background reconciliation progress under meter load, but only one
    // aged background request may win before the next ready meter (PTT/operator/
    // emergency dispatches don't consume the meter turn), and an overdue meter stands
    // aging down. Both are DELAYS, never a hold: takeNext() lifts the floor once
    // kBackgroundStarvationCeilingMs passes with no background dispatch.
    const int base = static_cast<int>(request.request.priority);
    if (base <= static_cast<int>(Priority::ActiveMeter)) {
        return request.request.priority;
    }
    const int floor = static_cast<int>(yieldToMeters
        ? Priority::Control : Priority::ActiveMeter);
    const std::int64_t waitedMs = std::max<std::int64_t>(0, nowMs - request.enqueuedAtMs);
    const int aged = base - static_cast<int>(waitedMs / kPriorityAgingMs);
    return static_cast<Priority>(std::max(floor, aged));
}

bool IcomCivScheduler::matches(const CivFrame& frame, const Queued& request) const noexcept
{
    // FB/FA is the radio's terminal response even when a queried leaf is not
    // implemented.  With exactly one ordinary command outstanding, it is
    // unambiguously the completion for that transaction.  It releases the
    // slot but carries no state; the backend therefore decodes nothing from
    // it and remains radio-authoritative.
    if (frame.isOk() || frame.isNg()) {
        return true;
    }
    if (request.request.acceptsGenericReply) {
        return false;
    }
    if (frame.cmd != request.request.replyCmd
        || frame.hasSub != request.request.replyHasSub) {
        return false;
    }
    if (frame.hasSub && frame.sub != request.request.replySub) {
        return false;
    }
    return frame.data.size() >= request.request.replyDataPrefix.size()
        && std::equal(request.request.replyDataPrefix.begin(),
                      request.request.replyDataPrefix.end(), frame.data.begin());
}

IcomCivScheduler::Observation IcomCivScheduler::observe(const CivFrame& frame,
                                                        std::int64_t nowMs)
{
    expireRead(nowMs);
    dropStaleExpired(nowMs);

    // A generic FB/FA only ever completes the live transaction.  Matching it
    // against a parked one would let one ACK retire two transactions.
    const bool generic = frame.isOk() || frame.isNg();

    auto matchedIt = m_inFlight.end();
    if (!m_inFlight.empty()) {
        if (generic) {
            // FB/FA carries no command header; attribute to the oldest in-flight slot.
            matchedIt = m_inFlight.begin();
        } else {
            for (auto it = m_inFlight.begin(); it != m_inFlight.end(); ++it) {
                if (matches(frame, *it)) {
                    matchedIt = it;
                    break;
                }
            }
        }
    }

    if (matchedIt == m_inFlight.end()) {
        if (generic) {
            ++m_stats.unmatchedFrames;
            return Observation::Unmatched;
        }
        // Late answer to a transaction we stopped waiting for.  It is only
        // reportable when a newer intent has since superseded it; otherwise it
        // is simply a slow reply and the backend should adopt it as usual.
        for (auto it = m_expired.begin(); it != m_expired.end(); ++it) {
            if (!matches(frame, it->request)) {
                continue;
            }
            const auto generation = m_generations.find(it->request.request.key);
            const bool superseded = generation != m_generations.end()
                && it->request.generation < generation->second;
            const Queued completed = it->request;
            m_expired.erase(it);
            ++m_stats.lateReplies;
            noteResponse(completed, nowMs);
            recordTransaction(completed,
                              superseded ? Completion::LateStaleReply
                                         : Completion::LateReply,
                              nowMs,
                              std::max<std::int64_t>(0,
                                  nowMs - completed.dispatchedAtMs));
            if (superseded) {
                ++m_stats.staleReplies;
                return Observation::Stale;
            }
            return Observation::Unmatched;
        }
        ++m_stats.unmatchedFrames;
        return Observation::Unmatched;
    }

    const Queued completed = std::move(*matchedIt);
    m_inFlight.erase(matchedIt);
    m_lastReplyAtMs = nowMs;
    ++m_stats.replies;
    noteResponse(completed, nowMs);
    if (frame.isNg()) {
        ++m_stats.refusals;
        m_stats.lastRefusedKey = completed.request.key;
    }
    syncInFlightStats();

    const auto generation = m_generations.find(completed.request.key);
    if (generation != m_generations.end() && completed.generation < generation->second) {
        ++m_stats.staleReplies;
        recordTransaction(completed, Completion::StaleReply, nowMs,
                          std::max<std::int64_t>(0,
                              nowMs - completed.dispatchedAtMs));
        return Observation::Stale;
    }
    recordTransaction(completed, Completion::Reply, nowMs,
                      std::max<std::int64_t>(0, nowMs - completed.dispatchedAtMs));
    return Observation::Accepted;
}

IcomCivScheduler::ResetResult IcomCivScheduler::reset(TerminalOutcome outcome) noexcept
{
    ResetResult result;
    result.requests.reserve(m_queue.size() + m_inFlight.size());
    for (const Queued& queued : m_queue) {
        result.requests.push_back(
            TerminalRequest{queued.request.key, queued.generation, false, outcome});
    }
    for (const Queued& inFlight : m_inFlight) {
        result.requests.push_back(
            TerminalRequest{inFlight.request.key, inFlight.generation, true, outcome});
    }
    m_queue.clear();
    m_inFlight.clear();
    m_expired.clear();
    m_generations.clear();
    m_lastDispatchMs = 0;
    m_lastReplyAtMs = -1;
    m_interactiveQuietUntilMs = 0;
    m_readTimeoutMs = kReadTimeoutMs;
    m_txActive = false;
    m_backgroundSinceMeter = false;
    m_lastBackgroundDispatchMs = 0;
    m_stats = Stats{};
    m_stats.readTimeoutMs = m_readTimeoutMs;
    return result;
}

IcomCivScheduler::Stats IcomCivScheduler::stats() const
{
    Stats out = m_stats;
    out.queueDepth = m_queue.size();
    out.readInFlight = !m_inFlight.empty();
    out.inFlightCount = m_inFlight.size();
    out.inFlightKey = m_inFlight.empty() ? std::string{} : m_inFlight.front().request.key;
    out.readTimeoutMs = m_readTimeoutMs;
    return out;
}

}  // namespace AetherSDR::icom
