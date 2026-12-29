#pragma once

#include <QHash>
#include <QString>
#include <QtGlobal>

#include <optional>

namespace AetherSDR {

// Holds a typed frequency while the radio recalls another band stack for it.
//
// A typed tune that needs a different band stack first sends
// `display pan set <pan> band=<key>`. A FLEX answers by removing every slice
// on that pan and creating slices again with that band's saved frequency,
// mode and antenna: one, or as many as were on the pan when the band was last
// left. The typed frequency has to go out AFTER that, on a re-created slice:
//   * sent before the rebuild, the radio's saved frequency replaces it;
//   * sent while the slice is gone, there is nothing to tune.
// How long the rebuild takes is the radio's business. On a FLEX-6300 the slice
// was removed between 46 ms and 2.4 s after the band write, and was back
// between 0.37 s (20 m) and 3.1 s (a transverter band) after it (#7664). So
// this waits for the rebuild instead of a fixed delay, with two bounds:
//   * no slice removed within noRebuildGraceMs of the band write: this radio
//     did not rebuild, so tune the slice as it stands. The grace has to
//     outlast the slowest removal: a tune sent before a late rebuild is
//     replaced by the band's saved frequency;
//   * removed and not back within rebuildMaxMs: the tune is lost, and the
//     caller says so;
//   * the band write not sent within rebuildMaxMs of the request, unless it
//     is still queued behind a profile load: lost too, and said.
//
// Known by its pan: after the held slice is removed, the first slice added on
// that pan is the match, under its new number. The tune goes out once the
// band write has settled too, to the slice the radio left active on the
// pan, or to the match when there is none. The caller may refuse a slice that
// is plainly on another band than the one typed.
//
// Another band write on the pan (a band button, a memory recall) is a newer
// choice than the typed tune: the caller drops the held tune with cancelPan()
// before requesting it. A band write only ever arms the tune once.
//
// Pure policy: no timers, no clock and no model. The caller passes nowMs from
// a MONOTONIC clock, and arms a timer for each wait; expire() says how long is
// left when a timer fires early, so the caller can re-arm instead of losing
// the tune to timer jitter.
// band_recall_typed_tune_test.
class BandRecallTypedTune {
public:
    struct Tune {
        QString panId;
        int     sliceId{-1};
        double  mhz{0.0};
        double  oldFreqMhz{0.0};
        QString source;
        quint64 generation{0};
        int     memoryIndex{-1};
    };

    enum class Verdict {
        None,   // not due, or nothing pending for that pan and generation
        Tune,   // the radio did not rebuild the slice: tune it now
        Lost,   // no slice to tune: tell the operator
        NotSent,  // the band write never went out: tell the operator
    };

    struct Expiry {
        Verdict verdict{Verdict::None};
        Tune    tune;
        // With None: how long until this wait is over, 0 when nothing is
        // waiting. The caller re-arms its timer with it.
        qint64  retryInMs{0};
    };

    BandRecallTypedTune(int noRebuildGraceMs, int rebuildMaxMs)
        : m_noRebuildGraceMs(noRebuildGraceMs)
        , m_rebuildMaxMs(rebuildMaxMs)
    {
    }

    // A typed tune is about to ask for a band stack. Call BEFORE the band
    // write is requested: the write's dispatch signal can fire inside that
    // request. One pending tune per pan; a newer one replaces the older.
    quint64 request(const QString& panId, int sliceId, double mhz, double oldFreqMhz,
                    const QString& source, qint64 nowMs, int memoryIndex = -1)
    {
        if (panId.isEmpty() || sliceId < 0) {
            return 0;
        }
        Entry entry;
        entry.tune = Tune{panId, sliceId, mhz, oldFreqMhz, source, ++m_generation, memoryIndex};
        entry.sinceMs = nowMs;
        m_pending.insert(panId, entry);
        return entry.tune.generation;
    }

    // The request did not lead to a band write after all.
    void cancel(const QString& panId, quint64 generation)
    {
        const auto it = m_pending.constFind(panId);
        if (it != m_pending.constEnd() && it->tune.generation == generation) {
            m_pending.remove(panId);
        }
    }

    // Another band write is about to be requested for this pan (a band button,
    // a memory recall): the operator's newer band choice replaces the held
    // typed tune. Without this the other write's dispatch and rebuild would
    // release the typed frequency onto the band chosen after it.
    void cancelPan(const QString& panId) { m_pending.remove(panId); }

    // The operator tuned this slice again: the newer tune is the one that counts.
    // Once the held slice is gone its number may not come back, so a tune of
    // any slice on the held pan also drops the held tune (#7760).
    void cancelSlice(int sliceId, const QString& panId)
    {
        for (auto it = m_pending.begin(); it != m_pending.end();) {
            const bool superseded = it->tune.sliceId == sliceId
                || (it->removed && it.key() == panId);
            it = superseded ? m_pending.erase(it) : ++it;
        }
    }

    // The band write is about to reach the wire. Starts the clock. Returns the
    // generation to pass to expire(), or 0 when this pan has no pending tune
    // or its tune is armed already: a second band write on the pan does not
    // restart the wait or forget that the slice was removed.
    quint64 dispatched(const QString& panId, qint64 nowMs)
    {
        const auto it = m_pending.find(panId);
        if (it == m_pending.end() || it->dispatched) {
            return 0;
        }
        it->dispatched = true;
        it->sinceMs = nowMs;
        return it->tune.generation;
    }

    // The band write never reached the wire, so no rebuild is coming. Returns
    // the tune that is lost with it.
    std::optional<Tune> dispatchFailed(const QString& panId)
    {
        const auto it = m_pending.constFind(panId);
        if (it == m_pending.constEnd()) {
            return std::nullopt;
        }
        const Tune tune = it->tune;
        m_pending.remove(panId);
        return tune;
    }

    // A slice left the model. Returns the pending tune whose rebuild this
    // starts (for the caller's time-out), which stays held. A removal before
    // the band write was sent is not the rebuild.
    std::optional<Tune> sliceRemoved(int sliceId, qint64 nowMs)
    {
        for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
            if (it->tune.sliceId != sliceId || !it->dispatched || it->removed) {
                continue;
            }
            it->removed = true;
            it->sinceMs = nowMs;
            return it->tune;
        }
        return std::nullopt;
    }

    // A slice joined the model on panId. Matches when this is the slice the
    // pan's pending tune was waiting for, and sets the tune's sliceId to this
    // slice's number: after the held slice was removed, the first slice added
    // on the pan, under any number; otherwise only the held number.
    // Returns the tune to apply when the band write has settled already;
    // otherwise bandSettled() returns it. onTargetBand(tune) lets the caller
    // refuse a slice on another band than tune.mhz; a refused slice leaves the
    // tune held.
    template <typename OnTargetBand>
    std::optional<Tune> sliceAdded(int sliceId, const QString& panId, OnTargetBand&& onTargetBand)
    {
        const auto it = m_pending.find(panId);
        if (it == m_pending.end() || !it->dispatched || it->matched) {
            return std::nullopt;
        }
        if (!it->removed && it->tune.sliceId != sliceId) {
            return std::nullopt;
        }
        if (!onTargetBand(static_cast<const Tune&>(it->tune))) {
            return std::nullopt;
        }
        it->tune.sliceId = sliceId;
        it->matched = true;
        return takeWhenDue(it);
    }

    template <typename ActiveSliceFor>
    std::optional<Tune> bandSettled(const QString& panId, ActiveSliceFor&& activeSliceFor)
    {
        const auto it = m_pending.find(panId);
        if (it == m_pending.end() || !it->dispatched) {
            return std::nullopt;
        }
        it->settled = true;
        if (it->matched) {
            const int activeSliceId = activeSliceFor(static_cast<const Tune&>(it->tune));
            if (activeSliceId >= 0) {
                it->tune.sliceId = activeSliceId;
            }
        }
        return takeWhenDue(it);
    }

    // A time-out the caller armed at request(), dispatched() or sliceRemoved()
    // fired. sliceExists: the slice is in the model now. A timer that fires
    // before its wait is over gets None and the time left.
    Expiry expire(const QString& panId, quint64 generation, qint64 nowMs, bool sliceExists,
                  bool bandWriteQueued = false)
    {
        const auto it = m_pending.find(panId);
        if (it == m_pending.end() || it->tune.generation != generation) {
            return {};
        }
        const qint64 waitMs = !it->dispatched ? m_rebuildMaxMs
                              : it->removed   ? m_rebuildMaxMs
                                              : m_noRebuildGraceMs;
        const qint64 leftMs = waitMs - (nowMs - it->sinceMs);
        if (leftMs > 0) {
            Expiry early;
            early.retryInMs = leftMs;
            return early;
        }
        if (!it->dispatched && bandWriteQueued) {
            it->sinceMs = nowMs;
            Expiry queued;
            queued.retryInMs = m_rebuildMaxMs;
            return queued;
        }
        Expiry expiry;
        expiry.tune = it->tune;
        if (!it->dispatched) {
            expiry.verdict = Verdict::NotSent;
        } else {
            // Removed and never added back means there is no slice, whatever
            // the caller sees under that id now.
            expiry.verdict = (it->matched || (!it->removed && sliceExists)) ? Verdict::Tune
                                                                             : Verdict::Lost;
        }
        m_pending.erase(it);
        return expiry;
    }

    // The session ended.
    void clear() { m_pending.clear(); }

    bool pending(const QString& panId) const { return m_pending.contains(panId); }
    // The slice the pan's pending tune is for, -1 when it has none.
    int pendingSliceId(const QString& panId) const
    {
        const auto it = m_pending.constFind(panId);
        return it == m_pending.constEnd() ? -1 : it->tune.sliceId;
    }
    int noRebuildGraceMs() const { return m_noRebuildGraceMs; }
    int rebuildMaxMs() const { return m_rebuildMaxMs; }

private:
    struct Entry {
        Tune   tune;
        bool   dispatched{false};
        bool   removed{false};
        bool   matched{false};
        bool   settled{false};
        qint64 sinceMs{0};   // the request, then the band write, then the slice removal
    };

    std::optional<Tune> takeWhenDue(QHash<QString, Entry>::iterator it)
    {
        if (!it->matched || !it->settled) {
            return std::nullopt;
        }
        const Tune tune = it->tune;
        m_pending.erase(it);
        return tune;
    }

    QHash<QString, Entry> m_pending;
    quint64               m_generation{0};
    int                   m_noRebuildGraceMs{0};
    int                   m_rebuildMaxMs{0};
};

}  // namespace AetherSDR
