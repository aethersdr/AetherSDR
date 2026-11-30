#pragma once

#include <QList>
#include <QString>
#include <QtGlobal>

#include <algorithm>
#include <optional>

namespace AetherSDR {

// True when a receiver's status says it is recording cycles on a clock it
// trusts: the only time "no cycle arrived" means anything.
inline bool radioAgentDecoding(const QString& state, bool clockSynced)
{
    return clockSynced
        && (state == QLatin1String("capturing") || state == QLatin1String("decoding"));
}

// Notices that a spot feed's mark is ahead of the receiver, and recovers.
//
// The feed asks the receiver for everything at or after its mark, a time on
// the RADIO's clock, and moves the mark past what it was given. The mark only
// moves forward, and the receiver filters each reply by it, so a mark that is
// ahead of the receiver gets empty replies for ever and nothing in a reply
// says so (#7667). Two ways there:
//   * the feed starts from this computer's clock, and that clock is ahead of
//     the radio's;
//   * the radio's clock ran ahead, a cycle was recorded at that time, and the
//     clock was then stepped back.
//
// What a single reply cannot show, several can: the receiver records a cycle
// every cycleSeconds whether or not it decodes anything, so a receiver that
// says it is decoding while no cycle at or after the mark arrives for
// stalledCycles cycles has a mark ahead of it. The feed then asks once for
// everything (`since` 0) and takes the mark from the receiver's own newest
// cycle, not from this computer's clock. Nothing in that reply is shown: it is
// history, and replaying it as fresh would put stale decodes on the panadapter.
//
// ⚠ What this does not do. After a stepped-back radio clock the cycle recorded
// in the future is still the receiver's newest until its history drops it
// (AetherFT8 keeps 240 cycles, an hour; AetherWSPR 60, two hours) or its clock
// passes that time. Until then a re-seed lands on the same mark. That is no
// worse than before; each such re-seed doubles the wait for the next, up to
// kMaxBackoff, so the full-history request is not repeated every minute.
//
// Pure policy: no timers, no clock (the caller passes a monotonic nowMs) and
// no network. radio_agent_feed_mark_test.
class RadioAgentFeedMark {
public:
    static constexpr int kStalledCycles = 4;
    static constexpr int kMaxBackoff = 16;

    struct Outcome {
        // Take the decodes in this reply. False for the reply to a re-seed.
        bool takeDecodes{true};
        // The mark to continue from, when the reply moved it.
        std::optional<qint64> newMark;
        // The reply answered a re-seed request, whatever came of it.
        bool reseeded{false};
    };

    explicit RadioAgentFeedMark(int cycleSeconds, int stalledCycles = kStalledCycles)
        : m_stalledMs(qint64(cycleSeconds) * 1000 * stalledCycles)
    {
    }

    // The feed started, or was pointed at another radio.
    void start(qint64 nowMs)
    {
        m_lastGoodMs = nowMs;
        m_reseeding = false;
        m_backoff = 1;
    }

    // The `since` to ask the receiver with: the mark, or 0 for a re-seed.
    qint64 requestSince(qint64 mark) const { return m_reseeding ? 0 : mark; }
    bool reseeding() const { return m_reseeding; }

    // A status reply was read. `cycleStarts`: every cycle the reply lists.
    // `mark`: the feed's mark now.
    Outcome onReply(bool decoding, const QList<qint64>& cycleStarts, qint64 mark, qint64 nowMs)
    {
        if (m_reseeding) {
            return reseed(cycleStarts, mark, nowMs);
        }
        const bool cycleAtOrAfterMark = std::any_of(
            cycleStarts.cbegin(), cycleStarts.cend(), [mark](qint64 t) { return t >= mark; });
        // A receiver that is not decoding records no cycles, so it says
        // nothing about the mark either way.
        if (cycleAtOrAfterMark || !decoding) {
            m_lastGoodMs = nowMs;
            if (cycleAtOrAfterMark) {
                m_backoff = 1;
            }
            return {};
        }
        if (nowMs - m_lastGoodMs >= m_stalledMs * m_backoff) {
            m_reseeding = true;   // the next request asks for everything
        }
        return {};
    }

private:
    Outcome reseed(const QList<qint64>& cycleStarts, qint64 mark, qint64 nowMs)
    {
        m_reseeding = false;
        m_lastGoodMs = nowMs;
        Outcome outcome;
        outcome.takeDecodes = false;
        outcome.reseeded = true;
        if (!cycleStarts.isEmpty()) {
            const qint64 newest = *std::max_element(cycleStarts.cbegin(), cycleStarts.cend());
            // Only ever backwards: a mark the receiver has reached needs no
            // help, and moving it forward here would skip decodes unseen.
            if (newest + 1 < mark) {
                outcome.newMark = newest + 1;
                m_backoff = 1;
                return outcome;
            }
        }
        // No history yet, or the receiver's newest cycle is not behind the
        // mark (a cycle stamped in the future is still in its history).
        m_backoff = std::min(m_backoff * 2, kMaxBackoff);
        return outcome;
    }

    qint64 m_stalledMs{0};
    qint64 m_lastGoodMs{0};
    int    m_backoff{1};
    bool   m_reseeding{false};
};

}  // namespace AetherSDR
