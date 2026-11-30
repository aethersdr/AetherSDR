// #7667: a spot feed whose mark is ahead of the receiver gets empty replies
// for ever. RadioAgentFeedMark sees it across replies and takes the mark from
// the receiver's own newest cycle. Times are seconds on the radio's clock for
// cycles and marks, and monotonic milliseconds for `now`.

#include "core/RadioAgentFeedMark.h"

#include <cstdio>

using namespace AetherSDR;

namespace {

constexpr int kFt8CycleS = 15;
constexpr qint64 kStalledMs = qint64(kFt8CycleS) * 1000 * RadioAgentFeedMark::kStalledCycles;

int failures = 0;

void check(bool condition, const char* name)
{
    if (condition) {
        std::printf("[PASS] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++failures;
    }
}

// Replies every 5 s from `fromMs` for `forMs`, all the same, stopping at the
// reply that makes the feed decide to re-seed (the next reply would be the
// answer to that request, which each test supplies itself).
void feed(RadioAgentFeedMark& mark, bool decoding, const QList<qint64>& cycles,
          qint64 at, qint64 fromMs, qint64 forMs)
{
    for (qint64 t = fromMs; t <= fromMs + forMs && !mark.reseeding(); t += 5000) {
        mark.onReply(decoding, cycles, at, t);
    }
}

}  // namespace

int main()
{
    check(radioAgentDecoding(QStringLiteral("capturing"), true)
              && radioAgentDecoding(QStringLiteral("decoding"), true),
          "capturing and decoding on a synced clock count as a running receiver");
    check(radioAgentDecoding(QStringLiteral("waiting_cycle"), true),
          "so does waiting_cycle: the receiver between one decode and the next capture");
    check(!radioAgentDecoding(QStringLiteral("starting"), true)
              && !radioAgentDecoding(QStringLiteral("connecting"), true)
              && !radioAgentDecoding(QStringLiteral("waiting_clock"), true)
              && !radioAgentDecoding(QStringLiteral("starting_audio"), true)
              && !radioAgentDecoding(QString(), true),
          "a receiver that is still starting does not");
    check(!radioAgentDecoding(QStringLiteral("decoding"), false)
              && !radioAgentDecoding(QStringLiteral("waiting_cycle"), false),
          "nor does any state on an unsynced clock");

    // The everyday case: a quiet band. Cycles keep arriving, with no decodes.
    {
        RadioAgentFeedMark mark(kFt8CycleS);
        mark.start(0);
        qint64 at = 1000;
        bool everReseeding = false;
        for (qint64 now = 0; now <= 20 * 60 * 1000; now += 5000) {
            const qint64 cycle = 1000 + (now / 15000) * 15;     // one every 15 s
            const QList<qint64> listed = cycle >= at ? QList<qint64>{cycle} : QList<qint64>{};
            const auto outcome = mark.onReply(true, listed, at, now);
            if (!listed.isEmpty()) {
                at = cycle + 1;                                  // as spotsSince moves it
            }
            everReseeding = everReseeding || mark.reseeding() || outcome.reseeded;
        }
        check(!everReseeding, "twenty minutes of cycles with no decodes never re-seeds");
        check(mark.requestSince(at) == at, "and every request asks from the mark");
    }

    // A receiver that is not decoding says nothing about the mark.
    {
        RadioAgentFeedMark mark(kFt8CycleS);
        mark.start(0);
        feed(mark, false, {}, 5000, 0, 10 * kStalledMs);
        check(!mark.reseeding(), "a receiver waiting for its clock is not a stalled feed, however long");
        feed(mark, true, {}, 5000, 10 * kStalledMs + 5000, kStalledMs - 10000);
        check(!mark.reseeding(), "and the wait starts when it begins decoding, not before");
    }

    // The mark is ahead: decoding, and no cycle at or after it.
    {
        RadioAgentFeedMark mark(kFt8CycleS);
        mark.start(0);
        const qint64 at = 5000;                 // the receiver's cycles are near 1000
        feed(mark, true, {}, at, 5000, kStalledMs - 10000);
        check(!mark.reseeding(), "three cycles without one at the mark is not yet a stall");
        const auto before = mark.onReply(true, {}, at, kStalledMs);
        check(mark.reseeding() && before.takeDecodes && !before.reseeded && !before.newMark,
              "four cycles without one is: the next request re-seeds, and this reply is read as usual");
        check(mark.requestSince(at) == 0, "the re-seed asks the receiver for everything");

        const auto outcome = mark.onReply(true, {970, 985, 1000}, at, kStalledMs + 5000);
        check(outcome.reseeded && outcome.newMark && *outcome.newMark == 1001,
              "the mark comes from the receiver's newest cycle, plus one");
        check(!outcome.takeDecodes, "nothing in the re-seed reply is shown: it is history");
        check(!mark.reseeding() && mark.requestSince(1001) == 1001, "and the feed asks from the new mark");

        const auto next = mark.onReply(true, {1015}, 1001, kStalledMs + 10000);
        check(next.takeDecodes && !next.reseeded && !next.newMark, "the next cycle's decodes are taken as usual");
    }

    // #7668 review: the FT8 feed polls once a cycle, so its polls can sit in
    // the slot where a healthy receiver reports waiting_cycle. As the status
    // handlers call it: radioAgentDecoding(state, synced) decides `decoding`.
    {
        const auto reply = [](RadioAgentFeedMark& mark, const char* state, qint64 at, qint64 now) {
            return mark.onReply(radioAgentDecoding(QLatin1String(state), true), {}, at, now);
        };
        RadioAgentFeedMark everyPoll(kFt8CycleS);
        everyPoll.start(0);
        for (qint64 now = 15000; now < kStalledMs; now += 15000) {
            reply(everyPoll, "waiting_cycle", 5000, now);
        }
        check(!everyPoll.reseeding(), "(three polls, all in the waiting_cycle slot: not yet)");
        reply(everyPoll, "waiting_cycle", 5000, kStalledMs);
        check(everyPoll.reseeding(),
              "a feed whose every poll lands in the waiting_cycle slot is still judged after four cycles");

        RadioAgentFeedMark mixed(kFt8CycleS);
        mixed.start(0);
        const char* states[] = {"capturing", "waiting_cycle", "decoding", "waiting_cycle"};
        int i = 0;
        for (qint64 now = 5000; now < kStalledMs; now += 5000) {
            reply(mixed, states[i++ % 4], 5000, now);
        }
        check(!mixed.reseeding(), "(capturing, waiting_cycle and decoding mixed: not before four cycles)");
        reply(mixed, "waiting_cycle", 5000, kStalledMs);
        check(mixed.reseeding(), "waiting_cycle replies among the others do not restart the wait");

        RadioAgentFeedMark starting(kFt8CycleS);
        starting.start(0);
        for (qint64 now = 5000; now <= 3 * kStalledMs; now += 5000) {
            reply(starting, (now / 5000) % 2 ? "decoding" : "starting_audio", 5000, now);
        }
        check(!starting.reseeding(),
              "a receiver that keeps dropping back to starting_audio does restart it: it is not running");
    }

    // Cycles older than the mark are not evidence the mark is reachable.
    {
        RadioAgentFeedMark mark(kFt8CycleS);
        mark.start(0);
        feed(mark, true, {900, 915}, 5000, 5000, kStalledMs);
        check(mark.reseeding(), "cycles listed only before the mark still count as a stall");
    }

    // A re-seed never moves the mark forward, and backs off when it does not help.
    {
        RadioAgentFeedMark mark(kFt8CycleS);
        mark.start(0);
        const qint64 at = 5000;
        feed(mark, true, {}, at, 5000, kStalledMs);
        // The receiver's newest cycle is the one stamped in the future.
        const auto stuck = mark.onReply(true, {985, 1000, 6000}, at, kStalledMs + 10000);
        check(stuck.reseeded && !stuck.newMark && !stuck.takeDecodes,
              "a newest cycle at or past the mark leaves the mark where it is");

        qint64 now = kStalledMs + 15000;
        feed(mark, true, {}, at, now, kStalledMs);
        check(!mark.reseeding(), "the next try waits twice as long");
        feed(mark, true, {}, at, now + kStalledMs + 5000, kStalledMs);
        check(mark.reseeding(), "and then comes");

        const auto empty = mark.onReply(true, {}, at, now + 3 * kStalledMs);
        check(empty.reseeded && !empty.newMark, "a receiver with no history yet leaves the mark too");

        // Once the receiver's history has dropped the future cycle, it recovers.
        now += 3 * kStalledMs + 5000;
        feed(mark, true, {}, at, now, 4 * kStalledMs);
        check(mark.reseeding(), "the wait has doubled again");
        const auto healed = mark.onReply(true, {1985, 2000}, at, now + 4 * kStalledMs + 5000);
        check(healed.newMark && *healed.newMark == 2001, "and a re-seed that finds only honest cycles moves the mark");
        feed(mark, true, {}, 2001, now + 4 * kStalledMs + 10000, kStalledMs);
        check(mark.reseeding(), "after which the wait is back to four cycles");
    }

    // The back-off has a ceiling.
    {
        RadioAgentFeedMark mark(kFt8CycleS);
        mark.start(0);
        qint64 now = 0;
        int reseeds = 0;
        qint64 longestWait = 0;
        qint64 lastReseedAt = 0;
        for (; now <= 200 * kStalledMs; now += 5000) {
            const auto outcome = mark.onReply(true, mark.reseeding() ? QList<qint64>{6000} : QList<qint64>{},
                                              5000, now);
            if (outcome.reseeded) {
                ++reseeds;
                longestWait = std::max(longestWait, now - lastReseedAt);
                lastReseedAt = now;
            }
        }
        check(reseeds >= 8, "a feed that stays stalled keeps trying");
        check(longestWait <= RadioAgentFeedMark::kMaxBackoff * kStalledMs + 10000,
              "but never waits longer than the back-off ceiling between tries");
    }

    // start() forgets a re-seed in progress and the back-off.
    {
        RadioAgentFeedMark mark(kFt8CycleS);
        mark.start(0);
        feed(mark, true, {}, 5000, 5000, kStalledMs);
        check(mark.reseeding(), "(a stalled feed)");
        mark.start(kStalledMs + 5000);
        check(!mark.reseeding() && mark.requestSince(700) == 700, "a restart asks from its own mark again");
        feed(mark, true, {}, 700, kStalledMs + 10000, kStalledMs - 10000);
        check(!mark.reseeding(), "and waits the full four cycles before judging the new mark");
    }

    // WSPR's two-minute cycle scales the wait.
    {
        RadioAgentFeedMark mark(120);
        mark.start(0);
        feed(mark, true, {}, 5000, 5000, 7 * 60 * 1000);
        check(!mark.reseeding(), "a WSPR feed is not judged stalled inside seven minutes");
        feed(mark, true, {}, 5000, 7 * 60 * 1000 + 5000, 60 * 1000);
        check(mark.reseeding(), "and is after eight");
    }

    if (failures == 0) {
        std::printf("\nAll radio-agent feed-mark tests passed.\n");
        return 0;
    }
    std::printf("\n%d radio-agent feed-mark test(s) failed.\n", failures);
    return 1;
}
