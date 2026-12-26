#include "core/backends/icom/IcomCivScheduler.h"
#include "TxTestAuthority.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

using namespace AetherSDR::icom;

namespace {
int g_failures = 0;

void check(bool condition, const char* what)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

IcomCivScheduler::Request read(std::string key, std::uint8_t cmd, std::uint8_t sub,
                               IcomCivScheduler::Priority priority)
{
    IcomCivScheduler::Request request;
    request.frame = buildFrameSub(0xB6, cmd, sub);
    request.key = std::move(key);
    request.priority = priority;
    request.expectsReply = true;
    request.replyCmd = cmd;
    request.replyHasSub = true;
    request.replySub = sub;
    return request;
}

IcomCivScheduler::Request write(std::string key, std::uint8_t cmd, std::uint8_t sub,
                                std::uint8_t value,
                                IcomCivScheduler::Priority priority)
{
    IcomCivScheduler::Request request;
    request.frame = buildFrameSub(0xB6, cmd, sub, std::array{value});
    request.key = std::move(key);
    request.priority = priority;
    request.expectsReply = true;
    request.acceptsGenericReply = true;
    request.supersedes = true;
    return request;
}

CivFrame reply(std::uint8_t cmd, std::uint8_t sub, std::uint8_t value)
{
    return CivFrame{0xE0, 0xB6, cmd, true, sub, {value}};
}

CivFrame ok()
{
    return CivFrame{0xE0, 0xB6, kCivOk, false, 0, {}};
}

CivFrame ng()
{
    return CivFrame{0xE0, 0xB6, kCivNg, false, 0, {}};
}
}  // namespace

int main()
{
    using Priority = IcomCivScheduler::Priority;

    {
        IcomCivScheduler scheduler;
        check(scheduler.nextDispatchDelayMs(0) == -1, "empty queue has no dispatch timer");
        auto future = read("later", 0x15, 0x12, Priority::ActiveMeter);
        future.notBeforeMs = 100;
        scheduler.enqueue(std::move(future), 0);
        scheduler.enqueue(read("now", 0x15, 0x11, Priority::ActiveMeter), 0);
        check(scheduler.nextDispatchDelayMs(0) == 0,
              "a ready request wins over another request's future deadline");
    }

    {
        IcomCivScheduler scheduler;
        const auto antenna = write("receiver.0.antenna", 0x29, 0, 1, Priority::Operator);
        scheduler.enqueue(antenna, 0);
        const auto first = scheduler.takeNext(0);
        check(first.has_value(), "antenna write enters the reply slot");
        if (first) {
            check(scheduler.replayableWrite(first->sequence, IcomCivScheduler::kReadTimeoutMs) == nullptr,
                  "retry expires at the deadline even before the next pump");
            scheduler.enqueue(antenna, 1);
            check(scheduler.replayableWrite(first->sequence, 1) == nullptr,
                  "a newer intent immediately withdraws the old write's retry");
            (void)scheduler.reset();
            scheduler.enqueue(antenna, 2);
            const auto next = scheduler.takeNext(2);
            check(next && scheduler.replayableWrite(next->sequence, 2)
                  && !scheduler.replayableWrite(first->sequence, 2),
                  "a scheduler reset cannot revive a retained write from the previous session");
        }
    }

    {
        TxTestAuthority authority;
        IcomCivScheduler scheduler;
        int consumed = 0;
        auto pending = write("ptt", 0x1c, 0x00, 1, Priority::Operator);
        pending.txCommand = AetherSDR::TxCoordinator::Command{
            authority.operation, true,
            AetherSDR::TxCoordinator::Completion([&] { ++consumed; })};
        scheduler.enqueue(std::move(pending), 0);
        (void)authority.coordinator.finishLocalIntent(authority.operation);
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), 0);
        const auto next = scheduler.takeNext(0);
        check(next && next->key == "meter.s" && !next->txCommand,
              "cancelled key-on is dropped before taking a reply slot; observation continues");
        check(consumed == 1, "dropping a cancelled queued command retires its local completion once");
    }
    {
        TxTestAuthority authority;
        IcomCivScheduler scheduler;
        auto cleanup = write("ptt", 0x1c, 0x00, 0, Priority::Emergency);
        cleanup.txCommand = AetherSDR::TxCoordinator::Command{authority.operation, false};
        scheduler.enqueue(std::move(cleanup), 0);
        (void)authority.coordinator.finishLocalIntent(authority.operation);
        const auto fresh = authority.coordinator.acquire(
            authority.actor, AetherSDR::TxCoordinator::monotonicMs()).operation;
        auto key = write("fresh-ptt", 0x1c, 0x00, 1, Priority::Operator);
        key.txCommand = AetherSDR::TxCoordinator::Command{fresh, true};
        scheduler.enqueue(std::move(key), 0);
        const auto next = scheduler.takeNext(0);
        check(next && next->key == "fresh-ptt" && next->txCommand
                  && next->txCommand->operation.sameOperation(fresh),
              "stale emergency-priority key-up cannot overtake a new operation");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("memory.1.1", 0x1A, 0x00, Priority::Maintenance), 0);
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), 0);
        check(scheduler.hasPendingKeyPrefix("memory.", 0),
              "memory drain detection sees queued snapshot work");
        check(!scheduler.hasPendingKeyPrefix("scope.", 0),
              "memory drain detection does not match unrelated work");
    }

    {
        IcomCivScheduler scheduler;
        auto first = read("memory.1.1", 0x1A, 0x00, Priority::Maintenance);
        first.replyDataPrefix = {0x01, 0x00, 0x01};
        auto second = read("memory.1.2", 0x1A, 0x00, Priority::Maintenance);
        second.replyDataPrefix = {0x01, 0x00, 0x02};
        scheduler.enqueue(std::move(first), 0);
        scheduler.enqueue(std::move(second), 0);
        check(scheduler.takeNext(0).has_value(), "first memory read dispatches");
        check(scheduler.observe(CivFrame{0xE0, 0xA2, 0x1A, true, 0x00,
                                         {0x01, 0x00, 0x02, 0xFF}}, 10)
                  == IcomCivScheduler::Observation::Unmatched,
              "a different memory slot cannot retire the in-flight read");
        check(scheduler.observe(CivFrame{0xE0, 0xA2, 0x1A, true, 0x00,
                                         {0x01, 0x00, 0x01, 0xFF}}, 20)
                  == IcomCivScheduler::Observation::Accepted,
              "the addressed memory reply completes its own read");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), 1000);
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), 1000);
        check(scheduler.stats().queueDepth == 1, "duplicate reads coalesce");
        const auto first = scheduler.takeNext(1000);
        check(first && first->key == "meter.s", "first read dispatches");
        check(!scheduler.takeNext(1100), "only one reply-bearing read is outstanding");
        check(scheduler.observe(reply(0x15, 0x02, 0), 1110)
                  == IcomCivScheduler::Observation::Accepted,
              "matching reply completes the outstanding read");
        const auto& history = scheduler.recentTransactions();
        check(history.size() == 1 && history.back().key == "meter.s"
                  && history.back().completion == IcomCivScheduler::Completion::Reply
                  && history.back().queueWaitMs == 0
                  && history.back().responseMs == 110,
              "completed reads retain payload-free queue and response timing");
        check(scheduler.stats().responseSamples == 1
                  && scheduler.stats().lastResponseMs == 110
                  && scheduler.stats().maxResponseMs == 110,
              "reply timing contributes to bounded scheduler aggregates");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("ptt", 0x1C, 0x00, Priority::Ptt), 2000);
        check(scheduler.takeNext(2000).has_value(), "PTT fallback poll dispatches");

        scheduler.enqueue(write("ptt", 0x1C, 0x00, 1, Priority::Operator), 2005);
        const auto operatorWrite = scheduler.takeNext(2030);
        check(!operatorWrite, "operator write waits for the outstanding reply slot");

        scheduler.enqueue(read("ptt", 0x1C, 0x00, Priority::Operator), 2005);
        check(scheduler.observe(reply(0x1C, 0x00, 0), 2040)
                  == IcomCivScheduler::Observation::Stale,
              "old PTT OFF completion is rejected after newer PTT ON intent");
        const auto writeDispatch = scheduler.takeNext(2065);
        check(writeDispatch && writeDispatch->priority == Priority::Operator,
              "operator write runs as soon as the old reply is consumed");
        check(scheduler.observe(ok(), 2070) == IcomCivScheduler::Observation::Accepted,
              "generic write ACK releases the serial reply slot");
        const auto confirmation = scheduler.takeNext(2090);
        check(confirmation && confirmation->key == "ptt",
              "fresh PTT confirmation follows the stale completion");
        check(scheduler.observe(reply(0x1C, 0x00, 1), 2100)
                  == IcomCivScheduler::Observation::Accepted,
              "fresh PTT ON confirmation is accepted");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("control.nr", 0x16, 0x40, Priority::Control), 3000);
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), 3000);
        scheduler.enqueue(write("ptt", 0x1C, 0x00, 0, Priority::Emergency), 3000);
        const auto emergency = scheduler.takeNext(3000);
        check(emergency && emergency->priority == Priority::Emergency,
              "fail-safe unkey wins over every meter/control request");
        check(scheduler.observe(ok(), 3010) == IcomCivScheduler::Observation::Accepted,
              "fail-safe unkey ACK releases the reply slot");
        const auto meter = scheduler.takeNext(3030);
        check(meter && meter->key == "meter.s", "active meter precedes background control");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("control.nr", 0x16, 0x40, Priority::Control), 4000);
        check(scheduler.takeNext(4000).has_value(), "lost-reply fixture dispatches");
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), 4010);
        check(!scheduler.takeNext(4349), "read remains bounded until timeout");
        const auto recovered = scheduler.takeNext(4350);
        check(recovered && recovered->key == "meter.s", "scheduler recovers after lost reply");
        check(scheduler.stats().timeouts == 1, "lost reply is counted");
        const auto& history = scheduler.recentTransactions();
        check(!history.empty() && history.front().key == "control.nr"
                  && history.front().completion == IcomCivScheduler::Completion::Timeout
                  && history.front().responseMs == IcomCivScheduler::kReadTimeoutMs,
              "a lost reply leaves a timed transaction lifecycle record");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("control.nr", 0x16, 0x40, Priority::Control), 5000);
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), 5000);
        const auto meter = scheduler.takeNext(5000);
        check(meter && meter->key == "meter.s", "fresh active meter wins initially");
        check(scheduler.observe(reply(0x15, 0x02, 0), 5010)
                  == IcomCivScheduler::Observation::Accepted,
              "meter completion precedes the aging fixture");
        scheduler.enqueue(read("meter.power", 0x15, 0x11, Priority::ActiveMeter), 7050);
        const auto agedControl = scheduler.takeNext(7050);
        check(agedControl && agedControl->key == "control.nr",
              "aged control reconciliation cannot be starved by fresh meters");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(write("level.rf", 0x14, 0x02, 10, Priority::Operator), 7000);
        scheduler.enqueue(write("level.rf", 0x14, 0x02, 20, Priority::Operator), 7001);
        check(scheduler.stats().queueDepth == 1, "rapid writes coalesce to one transaction");
        const auto latest = scheduler.takeNext(7001);
        const auto parsed = latest ? parseFrame(latest->frame) : std::nullopt;
        check(parsed && !parsed->data.empty() && parsed->data.front() == 20,
              "rapid writes preserve the newest value");
    }

    // Aging must survive the RE-QUEUE, not just the wait. onLinkTick re-asks
    // for NR/NB/notch every 1000 ms — the same period as kPriorityAgingMs — so
    // a collapse that rebuilds the entry restarts its clock and the group can
    // never age at all. The single-enqueue fixture above cannot see that.
    {
        IcomCivScheduler scheduler;
        const std::int64_t t0 = 1755300000000LL;   // a real epoch-ms, as the backend passes
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), t0);
        check(scheduler.takeNext(t0).has_value(), "aging fixture occupies the reply slot");
        scheduler.enqueue(read("control.nr", 0x16, 0x40, Priority::Control), t0);
        for (int tick = 1; tick <= 6; ++tick)
            scheduler.enqueue(read("control.nr", 0x16, 0x40, Priority::Control),
                              t0 + tick * 1000);
        check(scheduler.stats().queueDepth == 1,
              "a re-queued read collapses instead of accumulating");
        scheduler.enqueue(read("meter.power", 0x15, 0x11, Priority::ActiveMeter),
                          t0 + 6001);
        const auto aged = scheduler.takeNext(t0 + 6001);
        check(aged && aged->key == "control.nr",
              "a control re-queued every second still ages past fresh meter work");
    }

    // Aging tops out BELOW the PTT fallback poll. takeNext breaks an equal
    // priority tie on sequence and an aged entry always has the lower one, so
    // aging as far as Priority::Ptt would dispatch ahead of the keyed-state
    // poll rather than merely tying with it.
    {
        IcomCivScheduler scheduler;
        const std::int64_t t0 = 1755300000000LL;
        for (int i = 0; i < 10; ++i)
            scheduler.enqueue(read("c" + std::to_string(i), 0x16,
                                   static_cast<std::uint8_t>(0x40 + i),
                                   Priority::Control), t0);
        scheduler.enqueue(read("ptt", 0x1C, 0x00, Priority::Ptt), t0 + 5000);
        const auto next = scheduler.takeNext(t0 + 5000);
        check(next && next->key == "ptt",
              "a fresh PTT poll outranks background work aged for five seconds");
    }

    // A whole aged reconciliation burst must not drain ahead of TX meters.
    // Keep anti-starvation for controls, but interleave the two bands even
    // when PTT polls arrive between them.
    {
        IcomCivScheduler scheduler;
        for (int i = 0; i < 24; ++i) {
            scheduler.enqueue(read("background." + std::to_string(i), 0x16,
                                   static_cast<std::uint8_t>(i), Priority::Control), 0);
        }
        for (int i = 0; i < 6; ++i) {
            scheduler.enqueue(read("meter." + std::to_string(i), 0x15,
                                   static_cast<std::uint8_t>(i), Priority::ActiveMeter), 2000);
        }
        int meters = 0;
        int controls = 0;
        int consecutiveControls = 0;
        for (int i = 0; i < 15 && meters < 6; ++i) {
            const int now = 2000 + i * IcomCivScheduler::kSlotMs;
            if (i % 5 == 1) {
                scheduler.enqueue(read("ptt", 0x1C, 0, Priority::Ptt), now);
            }
            const auto next = scheduler.takeNext(now);
            check(next.has_value(), "meter burst fixture makes progress");
            if (!next) {
                break;
            }
            if (next->priority == Priority::Control) {
                ++controls;
                ++consecutiveControls;
                check(consecutiveControls <= 1,
                      "at most one aged background request runs between ready meters");
            } else if (next->priority == Priority::ActiveMeter) {
                ++meters;
                consecutiveControls = 0;
            } else {
                check(next->priority == Priority::Ptt, "PTT remains ahead of both bands");
            }
            check(scheduler.observe(ok(), now + 5) == IcomCivScheduler::Observation::Accepted,
                  "injected reply frees each burst slot");
        }
        check(meters == 6, "six TX meters drain within 375 ms despite 24 aged controls");
        check(controls > 0 && controls <= 6, "background reconciliation still progresses under meter load");
        const auto remainingControl = scheduler.takeNext(2400);
        check(remainingControl && remainingControl->priority == Priority::Control,
              "background work continues when no meter is ready");
        (void)scheduler.reset();
        scheduler.enqueue(read("background", 0x16, 0, Priority::Control), 0);
        scheduler.enqueue(read("meter", 0x15, 0, Priority::ActiveMeter), 2000);
        const auto afterReset = scheduler.takeNext(2000);
        check(afterReset && afterReset->priority == Priority::Control,
              "reset clears the interleave state for a new session");
    }

    // At a slower (50 ms) dispatch cadence, simple alternation still leaves
    // tail meters behind an excessive number of background transactions.
    {
        IcomCivScheduler scheduler;
        for (int i = 0; i < 20; ++i) {
            scheduler.enqueue(read("background." + std::to_string(i), 0x16,
                                   static_cast<std::uint8_t>(i), Priority::Control), 0);
        }
        for (int i = 0; i < 6; ++i) {
            scheduler.enqueue(read("meter." + std::to_string(i), 0x15,
                                   static_cast<std::uint8_t>(i), Priority::ActiveMeter), 2000);
        }
        int meters = 0;
        for (int i = 0; i < 7; ++i) {
            const int now = 2000 + i * 50;
            const auto next = scheduler.takeNext(now);
            check(next.has_value(), "slow cadence fixture dispatches");
            if (!next) {
                break;
            }
            if (now >= 2100) {
                check(next->priority == Priority::ActiveMeter,
                      "overdue meters suppress further background aging");
            }
            if (next->priority == Priority::ActiveMeter) {
                ++meters;
            }
            check(scheduler.observe(ok(), now + 15) == IcomCivScheduler::Observation::Accepted,
                  "injected reply frees each slow-cadence slot");
        }
        check(meters == 6, "slow cadence drains six meters by 300 ms");
    }

    // Yielding to overdue meters is a DELAY, NOT A HOLD.
    //
    // The two fixtures above enqueue a finite meter set, so the overdue
    // condition necessarily clears once those meters drain and background work
    // necessarily resumes. Production does not stop: MeterPoller re-arms each
    // meter from the ANSWER, so on a link slower than the meter demand there is
    // always a ready meter past its budget, the overdue condition never clears
    // on its own, and a floor conditioned on it alone starves control
    // reconciliation and the startup snapshot for the whole session rather than
    // deferring them. Hold the meters permanently overdue and assert that
    // background work still reaches the radio at the ceiling's rate.
    {
        IcomCivScheduler scheduler;
        for (int i = 0; i < 40; ++i) {
            scheduler.enqueue(read("background." + std::to_string(i), 0x16,
                                   static_cast<std::uint8_t>(i), Priority::Control), 0);
        }
        int meters = 0;
        int controls = 0;
        long lastControlMs = -1;
        long maxControlGapMs = 0;
        // A meter is always queued and always past kMeterQueueBudgetMs: each
        // one is enqueued a full budget in the past, exactly as a replenishing
        // poller presents them.
        for (int now = 2000; now <= 12000; now += 50) {
            scheduler.enqueue(read("meter." + std::to_string(now), 0x15,
                                   static_cast<std::uint8_t>(now % 8), Priority::ActiveMeter),
                              now - IcomCivScheduler::kMeterQueueBudgetMs);
            const auto next = scheduler.takeNext(now);
            if (!next) {
                continue;
            }
            if (next->priority == Priority::ActiveMeter) {
                ++meters;
            } else if (next->priority == Priority::Control) {
                ++controls;
                if (lastControlMs >= 0) {
                    maxControlGapMs = std::max(maxControlGapMs,
                                               static_cast<long>(now) - lastControlMs);
                }
                lastControlMs = now;
            }
            check(scheduler.observe(ok(), now + 5) == IcomCivScheduler::Observation::Accepted,
                  "injected reply frees each sustained-load slot");
        }
        check(meters > 0, "meters still dominate the sustained-load stream");
        check(controls > 0,
              "background work is not held off indefinitely by permanently overdue meters");
        // The ceiling is the contract: background work waits for it, and no
        // longer. Allow one dispatch slot of slack on either side.
        check(maxControlGapMs > 0
                  && maxControlGapMs <= IcomCivScheduler::kBackgroundStarvationCeilingMs
                         + IcomCivScheduler::kSlotMs * 2,
              "each background dispatch lands within the starvation ceiling");
        check(controls * 4 < meters,
              "the admitted background rate stays well below the meter rate");
    }

    // Two DIFFERENT registers share the coarse "mode" semantic key on purpose,
    // so a mode write supersedes an in-flight read of either. Coalescing must
    // not inherit that: sendConnectReadBurst queues 04 and 26 together because
    // 26 corrects 04 when they disagree.
    {
        IcomCivScheduler scheduler;
        const std::int64_t t0 = 1755300000000LL;
        scheduler.enqueue(read("mode", 0x04, 0x00, Priority::Maintenance), t0);
        scheduler.enqueue(read("mode", 0x26, 0x00, Priority::Maintenance), t0);
        check(scheduler.stats().queueDepth == 2,
              "reads of different registers are not coalesced by a shared key");
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), t0);
        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), t0);
        check(scheduler.stats().queueDepth == 3,
              "while a true duplicate read still coalesces");
    }

    // A reply later than kReadTimeoutMs is still generation-checked. Without
    // this the identical frame is Stale at 349 ms and authoritative at 351 ms.
    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("level.rf", 0x14, 0x02, Priority::Control), 0);
        check(scheduler.takeNext(0).has_value(), "late-reply fixture dispatches");
        scheduler.enqueue(write("level.rf", 0x14, 0x02, 99, Priority::Operator), 100);
        check(scheduler.observe(reply(0x14, 0x02, 0x50), 360)
                  == IcomCivScheduler::Observation::Stale,
              "a reply that misses the timeout is still rejected against a "
              "newer write generation");
        check(scheduler.recentTransactions().size() == 2
                  && scheduler.recentTransactions().back().completion
                      == IcomCivScheduler::Completion::LateStaleReply
                  && scheduler.stats().lateReplies == 1,
              "a superseded late reply is distinguished from its timeout");
    }
    {
        // ...but a merely slow reply with nothing newer behind it is not
        // reportable as stale; the backend should still adopt it.
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("level.rf", 0x14, 0x02, Priority::Control), 0);
        check(scheduler.takeNext(0).has_value(), "slow-reply fixture dispatches");
        check(scheduler.observe(reply(0x14, 0x02, 0x50), 360)
                  == IcomCivScheduler::Observation::Unmatched,
              "a late reply with no newer intent behind it is not marked stale");
        check(scheduler.recentTransactions().size() == 2
                  && scheduler.recentTransactions().back().completion
                      == IcomCivScheduler::Completion::LateReply,
              "an authoritative slow reply remains visible as late, not stale");
    }

    {
        IcomCivScheduler scheduler;
        IcomCivScheduler::Request noReply;
        noReply.frame = buildFrameSub(0xB6, 0x1C, 0x00, std::array<std::uint8_t, 1>{0});
        noReply.key = "ptt";
        noReply.priority = Priority::Emergency;
        noReply.expectsReply = false;
        scheduler.enqueue(std::move(noReply), 8000);
        check(scheduler.takeNext(8000).has_value(),
              "response-free fail-safe command dispatches");
        check(scheduler.recentTransactions().size() == 1
                  && scheduler.recentTransactions().back().completion
                      == IcomCivScheduler::Completion::NoReply
                  && scheduler.recentTransactions().back().responseMs == -1,
              "response-free commands have an explicit terminal outcome");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("queued", 0x16, 0x40, Priority::Control), 0);
        scheduler.enqueue(read("in-flight", 0x15, 0x02, Priority::ActiveMeter), 0);
        check(scheduler.takeNext(0).has_value(), "reset fixture dispatches one request");
        const IcomCivScheduler::ResetResult reset = scheduler.reset();
        check(reset.requests.size() == 2,
              "reset explicitly reports every queued and in-flight cancellation");
        check(std::count_if(reset.requests.begin(), reset.requests.end(),
                            [](const IcomCivScheduler::TerminalRequest& request) {
                                return request.outcome
                                        == IcomCivScheduler::TerminalOutcome::Cancelled
                                    && request.wasInFlight;
                            }) == 1,
              "reset identifies the cancelled in-flight request");
        check(std::count_if(reset.requests.begin(), reset.requests.end(),
                            [](const IcomCivScheduler::TerminalRequest& request) {
                                return request.outcome
                                        == IcomCivScheduler::TerminalOutcome::Cancelled
                                    && !request.wasInFlight;
                            }) == 1,
              "reset identifies the cancelled queued request");
        check(scheduler.idle(), "reset leaves the scheduler idle");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.enqueue(read("failed-in-flight", 0x15, 0x02,
                               Priority::ActiveMeter), 0);
        scheduler.enqueue(read("failed-queued", 0x16, 0x40,
                               Priority::Control), 0);
        check(scheduler.takeNext(0).has_value(), "failure fixture dispatches");
        const IcomCivScheduler::ResetResult reset =
            scheduler.reset(IcomCivScheduler::TerminalOutcome::Failed);
        check(reset.requests.size() == 2
                  && std::ranges::all_of(
                      reset.requests,
                      [](const IcomCivScheduler::TerminalRequest& request) {
                          return request.outcome
                              == IcomCivScheduler::TerminalOutcome::Failed;
                      }),
              "a command-plane failure terminates every queued and in-flight "
              "request distinctly from operator cancellation");
        check(std::ranges::any_of(
                  reset.requests,
                  [](const IcomCivScheduler::TerminalRequest& request) {
                      return request.key == "failed-in-flight" && request.wasInFlight;
                  })
                  && std::ranges::any_of(
                      reset.requests,
                      [](const IcomCivScheduler::TerminalRequest& request) {
                          return request.key == "failed-queued" && !request.wasInFlight;
                      }),
              "failure accounting preserves each request identity and lifecycle state");
    }

    {
        IcomCivScheduler scheduler;
        for (int i = 0; i < 140; ++i) {
            scheduler.enqueue(read("same", 0x15, 0x02, Priority::ActiveMeter), i * 30);
            (void)scheduler.takeNext(i * 30);
            (void)scheduler.observe(reply(0x15, 0x02, 0), i * 30 + 1);
        }
        const auto& events = scheduler.recentTransactions();
        check(events.size() == 128 && events.front().eventId == 13
                  && events.back().eventId == 140,
              "repeated same-generation polls have unique IDs across ring eviction");
        check(events.front().generation == events.back().generation,
              "event identity is independent of semantic generation");
        scheduler.clearTransactionHistory();
        (void)scheduler.reset();
        scheduler.enqueue(read("same", 0x15, 0x02, Priority::ActiveMeter), 5000);
        (void)scheduler.takeNext(5000);
        (void)scheduler.observe(reply(0x15, 0x02, 0), 5001);
        check(scheduler.recentTransactions().back().eventId == 141,
              "history clear and scheduler reset never reuse event IDs");
    }

    // RTT/jitter-adaptive read timeout.
    {
        IcomCivScheduler scheduler;
        check(scheduler.readTimeoutMs() == IcomCivScheduler::kReadTimeoutMs,
              "default read timeout stays 350 ms when link metrics are unset");
        scheduler.setLinkMetrics(6, 3);
        check(scheduler.readTimeoutMs() == 350,
              "fast LAN metrics stay clamped at the 350 ms floor");
        scheduler.setLinkMetrics(150, 31);
        check(scheduler.readTimeoutMs() == 824,
              "high-RTT WAN link metrics adapt timeout to 3*rtt + 4*jitter + 250");
        scheduler.enqueue(read("control.agc", 0x16, 0x12, Priority::Control), 0);
        check(scheduler.takeNext(0).has_value(), "adaptive timeout fixture dispatches");
        check(scheduler.observe(reply(0x16, 0x12, 0x02), 392)
                  == IcomCivScheduler::Observation::Accepted,
              "a 392 ms WAN reply completes cleanly instead of timing out at 350 ms");
        check(scheduler.stats().timeouts == 0,
              "adaptive timeout eliminates false WAN timeout incidents");
        scheduler.setLinkMetrics(1000, 500);
        check(scheduler.readTimeoutMs() == IcomCivScheduler::kMaxReadTimeoutMs,
              "extreme RTT/jitter clamps at the 2500 ms ceiling");
        scheduler.setLinkMetrics(-1, -1);
        check(scheduler.readTimeoutMs() == IcomCivScheduler::kReadTimeoutMs,
              "negative RTT resets adaptive timeout to default");
    }

    // Pipelined read-only slots (maxReadInFlight = 3) with prefix matching,
    // FA refusal attribution, independent expiration, and strict write serialization.
    {
        IcomCivScheduler scheduler;
        scheduler.setMaxReadInFlight(3);
        check(scheduler.maxReadInFlight() == 3, "read pipeline accepts up to 3 concurrent slots");
        scheduler.setMaxReadInFlight(99);
        check(scheduler.maxReadInFlight() == IcomCivScheduler::kMaxReadInFlightLimit,
              "read pipeline clamps at kMaxReadInFlightLimit");

        for (std::uint8_t ch = 1; ch <= 4; ++ch) {
            auto req = read("memory." + std::to_string(ch), 0x1A, 0x00, Priority::Maintenance);
            req.replyDataPrefix = {0x00, ch};
            scheduler.enqueue(std::move(req), 1000);
        }
        check(scheduler.nextDispatchDelayMs(1000) == 0,
              "a ready read reports zero delay");
        const auto d1 = scheduler.takeNext(1000);
        check(d1 && d1->key == "memory.1", "first pipelined read dispatches immediately");
        check(!scheduler.takeNext(1000),
              "second pipelined read is paced and never fires at 0 ms spacing");
        check(scheduler.nextDispatchDelayMs(1000) == IcomCivScheduler::kMinPipelinedReadGapLanMs,
              "nextDispatchDelayMs reports exact LAN read pacing delay (15 ms)");
        const auto d2 = scheduler.takeNext(1015);
        check(!scheduler.takeNext(1029),
              "third pipelined read waits the full 15 ms LAN spacing");
        const auto d3 = scheduler.takeNext(1030);
        const auto d4 = scheduler.takeNext(1050);
        check(d2 && d2->key == "memory.2"
                  && d3 && d3->key == "memory.3" && !d4,
              "paced read pipeline fills 3 read slots at 15 ms intervals and holds the 4th");
        check(scheduler.stats().inFlightCount == 3, "stats track active in-flight read count");

        // Reply for slot 2 matches slot 2 without disturbing slots 1 and 3.
        check(scheduler.observe(CivFrame{0xE0, 0xB6, 0x1A, true, 0x00, {0x00, 0x02, 0xFF}}, 1040)
                  == IcomCivScheduler::Observation::Accepted,
              "prefix-matched reply retires its own pipelined slot");
        check(scheduler.stats().inFlightCount == 2,
              "sibling slots remain active after middle slot completes");

        check(scheduler.observe(CivFrame{0xE0, 0xB6, kCivNg, false, 0, {}}, 1045)
                  == IcomCivScheduler::Observation::Unmatched
                  && scheduler.observe(ok(), 1046) == IcomCivScheduler::Observation::Unmatched,
              "headerless FA and FB cannot select between two reads");
        check(scheduler.stats().refusals == 0 && scheduler.stats().inFlightCount == 2
                  && !scheduler.awaitingRead("memory.1"),
              "ambiguous refusals leave both reads outstanding");
        check(scheduler.observe(CivFrame{0xE0, 0xB6, 0x1A, true, 0x00, {0x00, 0x01, 0xFF}}, 1047)
                  == IcomCivScheduler::Observation::Accepted
                  && scheduler.awaitingRead("memory.3"),
              "a delayed addressed reply resolves the matching read");

        // Enqueue an Operator write while memory.3 is in flight: write waits, and
        // memory.4 does NOT fill behind the waiting Operator write.
        scheduler.enqueue(write("level.rf", 0x14, 0x02, 120, Priority::Operator), 1050);
        check(scheduler.nextDispatchDelayMs(1050) == -1 && !scheduler.takeNext(1050),
              "write waits for in-flight reads and blocks lower-priority reads from refilling");

        // Finish memory.3 -> Operator write dispatches immediately.
        check(scheduler.observe(CivFrame{0xE0, 0xB6, 0x1A, true, 0x00, {0x00, 0x03, 0xFF}}, 1055)
                  == IcomCivScheduler::Observation::Accepted,
              "final in-flight read completes");
        const auto w = scheduler.takeNext(1055);
        check(w && w->key == "level.rf",
              "waiting Operator write dispatches as soon as in-flight reads drain");
        // While write is in flight, neither memory.4 nor a second write may pipeline.
        scheduler.enqueue(write("level.af", 0x14, 0x01, 90, Priority::Operator), 1056);
        check(!scheduler.takeNext(1085),
              "reads and sibling writes never pipeline alongside an active write");
        check(scheduler.observe(ok(), 1060) == IcomCivScheduler::Observation::Accepted,
              "write ACK clears the serialized write slot");
        const auto w2 = scheduler.takeNext(1060);
        check(w2 && w2->key == "level.af",
              "next serialized write dispatches once the first write completes");
        check(scheduler.observe(ok(), 1065) == IcomCivScheduler::Observation::Accepted,
              "second write completes");
        const auto m4 = scheduler.takeNext(1065);
        check(m4 && m4->key == "memory.4", "queued maintenance read resumes after writes");
        check(scheduler.observe(CivFrame{0xE0, 0xB6, 0x1A, true, 0x00, {0x00, 0x04, 0xFF}}, 1070)
                  == IcomCivScheduler::Observation::Accepted,
              "fourth memory read completes");
    }

    {
        IcomCivScheduler scheduler;
        scheduler.setMaxReadInFlight(3);
        scheduler.enqueue(read("first", 0x16, 0x40, Priority::Control), 0);
        scheduler.enqueue(read("second", 0x16, 0x41, Priority::Control), 0);
        check(scheduler.takeNext(0).has_value() && !scheduler.takeNext(0)
                  && scheduler.nextDispatchDelayMs(0) == 15 && !scheduler.takeNext(14)
                  && scheduler.takeNext(15).has_value(),
              "a dispatch at the session clock origin starts a full pipeline gap");
        scheduler.setLinkMetrics(200, 5);
        (void)scheduler.reset();
        check(scheduler.maxReadInFlight() == 1 && scheduler.pipelinedReadGapMs() == 15
                  && scheduler.readTimeoutMs() == 350,
              "reconnecting starts with one slot and no previous link metrics");
    }
    {
        IcomCivScheduler scheduler;
        scheduler.setMaxReadInFlight(2);
        scheduler.setLinkMetrics(100, 5);
        check(scheduler.pipelinedReadGapMs() == IcomCivScheduler::kMinPipelinedReadGapWanMs,
              "WAN link (>60 ms RTT) increases pipelined read gap to 20 ms");
        scheduler.enqueue(read("w1", 0x16, 0x40, Priority::Maintenance), 2000);
        scheduler.enqueue(read("w2", 0x16, 0x41, Priority::Maintenance), 2000);
        check(scheduler.takeNext(2000).has_value(), "first WAN read dispatches");
        check(!scheduler.takeNext(2019), "second WAN read waits 20 ms");
        check(scheduler.nextDispatchDelayMs(2010) == 10,
              "nextDispatchDelayMs tracks remaining WAN pacing window");
        check(scheduler.takeNext(2020).has_value(), "second WAN read dispatches at +20 ms");

        (void)scheduler.reset();
        scheduler.setMaxReadInFlight(1);
        scheduler.setLinkMetrics(6, 1);
        scheduler.enqueue(write("freq", 0x05, 0x00, 1, Priority::Operator), 3000);
        scheduler.enqueue(read("freq", 0x03, 0x00, Priority::Operator), 3000);
        check(scheduler.takeNext(3000).has_value(), "steady-state write dispatches");
        check(scheduler.observe(ok(), 3006) == IcomCivScheduler::Observation::Accepted,
              "LAN write ACK arrives in 6 ms");
        check(scheduler.nextDispatchDelayMs(3006) == 19 && !scheduler.takeNext(3006)
                  && !scheduler.takeNext(3024),
              "one-slot links preserve the full 25 ms gap after an early ACK");
        const auto confirm = scheduler.takeNext(3025);
        check(confirm && confirm->key == "freq", "confirmation is eligible at the slot boundary");
    }

    // Independent per-slot timeout expiration and Emergency displacement of multiple reads.
    {
        IcomCivScheduler scheduler;
        scheduler.setMaxReadInFlight(3);
        scheduler.enqueue(read("r1", 0x16, 0x40, Priority::Control), 0);
        check(scheduler.takeNext(0).has_value(), "r1 dispatches at t=0");
        scheduler.enqueue(read("r2", 0x16, 0x41, Priority::Control), 100);
        check(scheduler.takeNext(100).has_value(), "r2 dispatches at t=100");
        scheduler.enqueue(read("r3", 0x16, 0x48, Priority::Control), 200);
        check(scheduler.takeNext(200).has_value(), "r3 dispatches at t=200");

        // At t=350, only r1 has reached 350 ms; r2 and r3 remain healthy.
        check(scheduler.observe(reply(0x16, 0x41, 1), 350)
                  == IcomCivScheduler::Observation::Accepted,
              "r2 reply still matches after r1 independently expires at t=350");
        check(scheduler.stats().timeouts == 1 && scheduler.stats().lastTimeoutKey == "r1"
                  && scheduler.stats().inFlightCount == 1
                  && scheduler.stats().inFlightKey == "r3",
              "expiring r1 does not clobber healthy sibling r3");

        // Emergency preempts active read slots.
        scheduler.enqueue(write("ptt", 0x1C, 0x00, 0, Priority::Emergency), 360);
        const auto em = scheduler.takeNext(360);
        check(em && em->priority == Priority::Emergency && scheduler.stats().inFlightCount == 1,
              "Emergency preempts active pipelined read slots");
        check(scheduler.observe(ok(), 365) == IcomCivScheduler::Observation::Accepted,
              "Emergency completes cleanly");
    }

    // Interactive quiet window and TX pause + TX Maintenance re-queue without burning timeouts.
    {
        IcomCivScheduler scheduler;
        scheduler.setMaxReadInFlight(3);
        scheduler.setInteractiveQuietUntil(1000, 350);
        check(scheduler.isInteractiveQuiet(1000) && scheduler.isInteractiveQuiet(1349)
                  && !scheduler.isInteractiveQuiet(1350),
              "interactive quiet window bounds [now, now + duration)");

        scheduler.enqueue(read("control.nr", 0x16, 0x40, Priority::Control), 1000);
        scheduler.enqueue(read("memory.1", 0x1A, 0x00, Priority::Maintenance), 1000);
        check(!scheduler.takeNext(1100),
              "Control and Maintenance reads pause during the interactive quiet window");

        scheduler.enqueue(read("meter.s", 0x15, 0x02, Priority::ActiveMeter), 1100);
        const auto meter = scheduler.takeNext(1100);
        check(meter && meter->key == "meter.s",
              "ActiveMeter continues during interactive quiet window");
        check(scheduler.observe(reply(0x15, 0x02, 0), 1110)
                  == IcomCivScheduler::Observation::Accepted,
              "meter completes");

        const auto resumed = scheduler.takeNext(1350);
        check(resumed && resumed->key == "control.nr",
              "Control reads resume once interactive quiet window expires");
        check(scheduler.observe(reply(0x16, 0x40, 0), 1355)
                  == IcomCivScheduler::Observation::Accepted,
              "control read completes");

        // Dispatch memory.1 then enter TX before reply arrives; timeout during TX
        // re-queues memory.1 at front without incrementing timeouts.
        const auto mem = scheduler.takeNext(1360);
        check(mem && mem->key == "memory.1", "maintenance memory read dispatches before TX");
        scheduler.setTxActive(true);
        check(scheduler.isTxActive(), "TX state is tracked");

        auto txFreq = read("tx.freq", 0x1C, 0x03, Priority::Control);
        txFreq.allowDuringTx = true;
        scheduler.enqueue(std::move(txFreq), 1375);
        scheduler.enqueue(read("control.nb", 0x16, 0x22, Priority::Control), 1375);
        const auto allowed = scheduler.takeNext(1375);
        check(allowed && allowed->key == "tx.freq",
              "allowDuringTx Control read still dispatches while transmitting");
        check(!scheduler.takeNext(1390),
              "ordinary RX Control read stays paused during TX");

        // Advance past memory.1's readTimeoutMs (1360 + 350 = 1710) while tx.freq
        // (1375 + 350 = 1725) is still healthy.
        check(scheduler.observe(reply(0x1C, 0x03, 0), 1715)
                  == IcomCivScheduler::Observation::Accepted,
              "tx.freq reply accepted while memory.1 times out under TX");
        check(scheduler.stats().timeouts == 0
                  && scheduler.stats().txDeferredRequeues == 1
                  && scheduler.hasQueuedOrInFlight("memory.1"),
              "Maintenance read timed out during TX re-queues without burning timeout count");

        // Release TX -> memory.1 resumes cleanly (paced at 15 ms).
        scheduler.setTxActive(false);
        const auto afterTx = scheduler.takeNext(1730);
        check(afterTx && (afterTx->key == "control.nb" || afterTx->key == "memory.1"),
              "paused background reads resume after TX ends");
        const auto afterTx2 = scheduler.takeNext(1745);
        check(afterTx2 && afterTx2->key != afterTx->key,
              "re-queued maintenance read dispatches cleanly after TX ends");
    }

    // Paced TX read pipelining (3 on LAN/Wi-Fi at 12 ms gap, 2 on WAN at 18 ms gap)
    // plus immediate 0 ms Emergency 1C 00 00 unkey preemption with 3 TX meter reads in flight.
    {
        IcomCivScheduler scheduler;
        scheduler.setTxActive(true);
        scheduler.setMaxReadInFlight(3);
        scheduler.setLinkMetrics(25, 4);  // LAN / local Wi-Fi (<= 50 ms)
        check(scheduler.pipelinedReadGapMs(Priority::ActiveMeter)
                  == IcomCivScheduler::kMinTxMeterPipelinedGapMs,
              "active TX uses 12 ms pipelined meter gap on LAN/Wi-Fi (rtt <= 50 ms)");
        check(scheduler.pipelinedReadGapMs(Priority::Control)
                  == IcomCivScheduler::kMinPipelinedReadGapLanMs,
              "non-meter reads keep standard 15 ms LAN pipelined gap");

        scheduler.enqueue(read("meter.po", 0x15, 0x11, Priority::ActiveMeter), 1000);
        scheduler.enqueue(read("meter.swr", 0x15, 0x12, Priority::ActiveMeter), 1000);
        scheduler.enqueue(read("meter.alc", 0x15, 0x13, Priority::ActiveMeter), 1000);

        const auto po = scheduler.takeNext(1000);
        check(po && po->key == "meter.po", "TX Po dispatches at t=0");
        check(scheduler.nextDispatchDelayMs(1000) == 12,
              "nextDispatchDelayMs reports 12 ms TX meter gap on LAN/Wi-Fi");
        check(!scheduler.takeNext(1011), "SWR holds until +12 ms");
        const auto swr = scheduler.takeNext(1012);
        check(swr && swr->key == "meter.swr", "TX SWR dispatches at +12 ms");
        check(!scheduler.takeNext(1023), "ALC holds until +24 ms");
        const auto alc = scheduler.takeNext(1024);
        check(alc && alc->key == "meter.alc", "TX ALC dispatches at +24 ms");
        check(scheduler.stats().inFlightCount == 3,
              "all 3 TX triplet meter reads are concurrently in flight on LAN/Wi-Fi");

        // Emergency unkey preempts immediately at 0 ms even when all 3 TX meter slots are in flight.
        scheduler.enqueue(write("ptt", 0x1C, 0x00, 0, Priority::Emergency), 1024);
        check(scheduler.nextDispatchDelayMs(1024) == 0,
              "Emergency unkey needs no wait timer (ready immediately) with 3 TX meter reads in flight");
        const auto unkey = scheduler.takeNext(1024);
        check(unkey && unkey->key == "ptt" && unkey->priority == Priority::Emergency
                  && scheduler.stats().inFlightCount == 1,
              "Emergency unkey immediately displaces all 3 in-flight TX meter reads");
        check(scheduler.observe(ok(), 1030) == IcomCivScheduler::Observation::Accepted,
              "Emergency unkey ACK completes cleanly");

        // WAN TX pipelining (rtt > 50 ms): 2 in flight at 18 ms spacing.
        (void)scheduler.reset();
        scheduler.setTxActive(true);
        scheduler.setMaxReadInFlight(2);
        scheduler.setLinkMetrics(80, 10);
        check(scheduler.pipelinedReadGapMs(Priority::ActiveMeter)
                  == IcomCivScheduler::kMinTxMeterPipelinedGapWanMs,
              "active TX uses 18 ms pipelined meter gap on WAN (rtt > 50 ms)");
        scheduler.enqueue(read("meter.po", 0x15, 0x11, Priority::ActiveMeter), 2000);
        scheduler.enqueue(read("meter.swr", 0x15, 0x12, Priority::ActiveMeter), 2000);
        scheduler.enqueue(read("meter.alc", 0x15, 0x13, Priority::ActiveMeter), 2000);
        check(scheduler.takeNext(2000).has_value(), "WAN TX Po dispatches at t=0");
        check(scheduler.nextDispatchDelayMs(2000) == 18,
              "nextDispatchDelayMs reports 18 ms TX meter gap on WAN");
        check(!scheduler.takeNext(2017), "WAN TX SWR holds until +18 ms");
        check(scheduler.takeNext(2018).has_value(), "WAN TX SWR dispatches at +18 ms");
        check(!scheduler.takeNext(2040), "WAN TX holds 3rd meter at maxReadInFlight=2");
        check(scheduler.observe(reply(0x15, 0x11, 0), 2050)
                  == IcomCivScheduler::Observation::Accepted,
              "WAN Po reply frees a pipeline slot");
        const auto wanAlc = scheduler.takeNext(2050);
        check(wanAlc && wanAlc->key == "meter.alc",
              "WAN TX ALC dispatches once a slot frees");

        // hasPendingConfirmations tracks queued, in-flight, and unexpired read
        // confirmations, while ignoring expired generic-reply writes.
        (void)scheduler.reset();
        check(!scheduler.hasPendingConfirmations(3000),
              "idle scheduler has no pending confirmations");
        scheduler.enqueue(write("scope.edge", 0x27, 0x1C, 1, Priority::Operator), 3000);
        scheduler.enqueue(read("scope.edge", 0x27, 0x1C, Priority::Operator), 3000);
        check(scheduler.hasPendingConfirmations(3000),
              "queued write and read report pending confirmations");
        check(scheduler.takeNext(3000).has_value(), "write dispatches");
        check(scheduler.hasPendingConfirmations(3010),
              "in-flight write reports pending confirmations");
        check(scheduler.observe(ng(), 3015) == IcomCivScheduler::Observation::Accepted,
              "NAK completes in-flight write");
        check(scheduler.hasPendingConfirmations(3015),
              "queued confirmation read stays pending after write NAK");
        check(scheduler.takeNext(3040).has_value(), "confirmation read dispatches");
        check(scheduler.observe(ng(), 3050) == IcomCivScheduler::Observation::Accepted,
              "NAK completes confirmation read");
        check(!scheduler.hasPendingConfirmations(3050),
              "all NAKed requests leave no pending confirmations");

        (void)scheduler.reset();
        scheduler.enqueue(write("scope.edge", 0x27, 0x1C, 1, Priority::Operator), 4000);
        check(scheduler.takeNext(4000).has_value(), "unanswered write dispatches");
        check(!scheduler.takeNext(4350), "unanswered write expires at kReadTimeoutMs");
        check(!scheduler.hasPendingConfirmations(4350),
              "expired generic-reply write alone does not hold confirmation wait");

        scheduler.enqueue(read("scope.edge", 0x27, 0x1C, Priority::Operator), 4400);
        check(scheduler.takeNext(4400).has_value(), "unanswered read dispatches");
        check(!scheduler.takeNext(4750), "unanswered read expires into late-reply grace");
        check(scheduler.hasPendingConfirmations(4750),
              "expired confirmation read stays pending during late-reply grace");
        check(scheduler.hasPendingConfirmations(6749),
              "expired confirmation read stays pending until forgetAtMs");
        check(!scheduler.hasPendingConfirmations(6750),
              "expired confirmation read clears once late-reply grace elapses");
    }
    if (g_failures == 0) {
        std::printf("icom_civ_scheduler_test: all checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "icom_civ_scheduler_test: %d failure(s)\n", g_failures);
    return 1;
}
