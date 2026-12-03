// #7664: a typed tune that needs another band stack must be sent after the
// radio has re-created the slice, not a fixed 250 ms after the band write.
// The two orderings below are from a FLEX-6300's log: the rebuild 0.37 s after
// the band write (20 m), and the slice gone at 79 ms and back at 3.1 s (a
// transverter band). BandRecallTypedTune decides when; MainWindow sends.

#include "gui/BandRecallTypedTune.h"

#include <cstdio>

using namespace AetherSDR;

namespace {

constexpr int kNoRebuildGraceMs = 1500;
constexpr int kRebuildMaxMs = 8000;
const QString kPan = QStringLiteral("0x40000000");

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

BandRecallTypedTune makePolicy()
{
    return BandRecallTypedTune(kNoRebuildGraceMs, kRebuildMaxMs);
}

using Verdict = BandRecallTypedTune::Verdict;

}  // namespace

int main()
{
    // The 20 m case: band write at 0, slice removed at 369 ms, back at 374 ms.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 14.200, 144.200, QStringLiteral("typed"), 0);
        check(gen != 0 && policy.pending(kPan), "a typed tune that needs a band stack is held");
        check(policy.pendingSliceId(kPan) == 0
                  && policy.pendingSliceId(QStringLiteral("0x40000001")) == -1,
              "and says which slice it is for");
        check(policy.dispatched(kPan, 0) == gen, "the band write starts the clock for that tune");
        check(policy.expire(kPan, gen, 250, true).verdict == Verdict::None,
              "250 ms after the band write nothing is sent: the rebuild has not happened yet");
        const auto rebuilding = policy.sliceRemoved(0, 369);
        check(rebuilding && rebuilding->generation == gen && rebuilding->panId == kPan && policy.pending(kPan),
              "the slice's removal is the rebuild starting, and the tune stays held");
        check(!policy.sliceRemoved(0, 370), "a second removal report is not a second rebuild");
        const auto tune = policy.sliceAdded(0);
        check(tune && tune->mhz == 14.200 && tune->sliceId == 0 && tune->panId == kPan
                  && tune->oldFreqMhz == 144.200 && tune->source == QStringLiteral("typed"),
              "the re-created slice releases the typed frequency, with what it was asked");
        check(!policy.pending(kPan) && !policy.sliceAdded(0), "and it is released once");
        check(policy.expire(kPan, gen, 9000, true).verdict == Verdict::None,
              "a time-out that fires afterwards does nothing");
    }

    // The transverter case: removed at 79 ms, back at 3138 ms.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 79);
        check(policy.expire(kPan, gen, 250, false).verdict == Verdict::None,
              "the slice gone at 250 ms is not a reason to give up");
        check(policy.expire(kPan, gen, kNoRebuildGraceMs + 1, false).verdict == Verdict::None,
              "nor is the no-rebuild grace, once a rebuild has started");
        check(policy.pending(kPan), "the tune is still held 1.5 s in");
        const auto tune = policy.sliceAdded(0);
        check(tune && tune->mhz == 144.200, "a slice back after 3.1 s still gets the typed frequency");
    }

    // A radio that does not rebuild the slice.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 7.150, 144.200, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 1000);
        check(policy.expire(kPan, gen, 1000 + kNoRebuildGraceMs - 1, true).verdict == Verdict::None,
              "no rebuild yet: wait out the grace");
        const auto expiry = policy.expire(kPan, gen, 1000 + kNoRebuildGraceMs, true);
        check(expiry.verdict == Verdict::Tune && expiry.tune.mhz == 7.150,
              "no slice was removed within the grace: tune the slice as it stands");
        check(!policy.pending(kPan), "and the tune is no longer held");
    }

    // No slice to tune: the caller has to say so, never stay silent.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 100);
        check(policy.expire(kPan, gen, 100 + kRebuildMaxMs - 1, false).verdict == Verdict::None,
              "a slow rebuild is waited for up to the limit");
        const auto expiry = policy.expire(kPan, gen, 100 + kRebuildMaxMs, false);
        check(expiry.verdict == Verdict::Lost && expiry.tune.mhz == 144.200,
              "a slice that never comes back loses the tune, and the verdict says so");

        auto other = makePolicy();
        const quint64 gen2 = other.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        other.dispatched(kPan, 0);
        other.sliceRemoved(0, 100);
        check(other.expire(kPan, gen2, 100 + kRebuildMaxMs, true).verdict == Verdict::Lost,
              "removed and never added back is lost, whatever is under that id now");

        auto gone = makePolicy();
        const quint64 gen3 = gone.request(kPan, 0, 7.150, 144.200, QStringLiteral("typed"), 0);
        gone.dispatched(kPan, 0);
        check(gone.expire(kPan, gen3, kNoRebuildGraceMs, false).verdict == Verdict::Lost,
              "no rebuild and no slice is lost too");
    }

    // The band write can be held back (a profile load) and sent later.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        check(policy.expire(kPan, gen, 3000, true).verdict == Verdict::None,
              "while the band write is held back the tune waits");
        check(!policy.sliceRemoved(0, 500) && !policy.sliceAdded(0) && policy.pending(kPan),
              "a slice removed and added before the band write is not the rebuild");
        policy.dispatched(kPan, 5000);
        policy.sliceRemoved(0, 5100);
        const auto tune = policy.sliceAdded(0);
        check(tune && tune->mhz == 144.200, "the rebuild after the late band write releases it");
    }

    // The band write never reached the wire.
    {
        auto policy = makePolicy();
        policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        const auto lost = policy.dispatchFailed(kPan);
        check(lost && lost->mhz == 144.200 && !policy.pending(kPan),
              "a band write that failed gives the tune back as lost");
        check(!policy.dispatchFailed(kPan), "and only once");
        check(!policy.dispatchFailed(QStringLiteral("0x40000001")),
              "a failed band write on a pan with nothing held is nothing");
    }

    // Only the tune's own slice and pan count.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        check(policy.dispatched(QStringLiteral("0x40000001"), 0) == 0,
              "a band write on another pan does not start this tune's clock");
        const auto waiting = policy.expire(kPan, gen, 1000, true);
        check(waiting.verdict == Verdict::None && waiting.retryInMs == kRebuildMaxMs - 1000,
              "so it is still waiting for its own");
        policy.dispatched(kPan, 0);
        check(!policy.sliceRemoved(1, 50) && !policy.sliceAdded(1),
              "another slice's removal and return are not this tune's rebuild");
        check(policy.pending(kPan), "and the tune is still held");
    }

    // A newer typed tune replaces the older one.
    {
        auto policy = makePolicy();
        const quint64 first = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        const quint64 second = policy.request(kPan, 0, 432.100, 14.100, QStringLiteral("typed"), 0);
        check(second != first, "each request has its own generation");
        policy.dispatched(kPan, 100);
        check(policy.expire(kPan, first, 100 + kNoRebuildGraceMs, true).verdict == Verdict::None,
              "the older tune's time-out does not fire the newer tune");
        policy.sliceRemoved(0, 200);
        const auto tune = policy.sliceAdded(0);
        check(tune && tune->mhz == 432.100, "the newer frequency is the one applied");
    }

    // Cancelling.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        policy.cancel(kPan, gen + 1);
        check(policy.pending(kPan), "cancelling another generation leaves this one");
        policy.cancel(kPan, gen);
        check(!policy.pending(kPan) && policy.dispatched(kPan, 0) == 0,
              "a request that led to no band write is dropped");

        policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.cancelSlice(1);
        check(policy.pending(kPan), "a tune of another slice does not cancel it");
        policy.cancelSlice(0);
        check(!policy.pending(kPan) && !policy.sliceAdded(0),
              "a later tune of the same slice supersedes the held one");

        policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        policy.clear();
        check(!policy.pending(kPan), "the end of the session drops what is held");
    }

    // #7666 review: another band write on the pan is a newer choice.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 80);
        // The operator presses a band button before the slice is back.
        policy.cancelPan(kPan);
        check(!policy.pending(kPan), "a band button on the pan drops the held typed tune");
        check(policy.dispatched(kPan, 900) == 0, "its band write arms nothing");
        check(!policy.sliceAdded(0), "and the slice it re-creates gets no typed frequency");
        check(policy.expire(kPan, gen, 60000, true).verdict == Verdict::None,
              "nor does the dropped tune's time-out do anything");
    }
    {
        auto policy = makePolicy();
        policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        policy.request(QStringLiteral("0x40000001"), 1, 7.150, 3.700, QStringLiteral("typed"), 0);
        policy.cancelPan(kPan);
        check(!policy.pending(kPan) && policy.pending(QStringLiteral("0x40000001")),
              "a band choice on one pan leaves another pan's typed tune alone");
    }

    // A band write arms the tune once: a second one does not restart the wait
    // or forget that the slice was removed.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        check(policy.dispatched(kPan, 0) == gen, "(armed)");
        policy.sliceRemoved(0, 80);
        check(policy.dispatched(kPan, 1000) == 0, "a second band write with no new request does not re-arm");
        const auto expiry = policy.expire(kPan, gen, 80 + kRebuildMaxMs, true);
        check(expiry.verdict == Verdict::Lost,
              "the removal is still remembered, and still counted from when it happened");
    }

    // A timer that fires early is told how long is left, and loses nothing.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 7.150, 144.200, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 1000);
        const auto early = policy.expire(kPan, gen, 1000 + kNoRebuildGraceMs - 75, true);
        check(early.verdict == Verdict::None && early.retryInMs == 75 && policy.pending(kPan),
              "a timer 75 ms early is told to come back in 75 ms, and the tune is still held");
        check(policy.expire(kPan, gen, 1000 + kNoRebuildGraceMs, true).verdict == Verdict::Tune,
              "and the re-armed timer gets the verdict");

        auto rebuilding = makePolicy();
        const quint64 gen2 = rebuilding.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 0);
        rebuilding.dispatched(kPan, 0);
        rebuilding.sliceRemoved(0, 500);
        // The no-rebuild timer fires at its own time, during the rebuild wait.
        const auto during = rebuilding.expire(kPan, gen2, kNoRebuildGraceMs, false);
        check(during.verdict == Verdict::None && during.retryInMs == 500 + kRebuildMaxMs - kNoRebuildGraceMs,
              "the first wait's timer firing during the second is told when the second ends");
        check(rebuilding.expire(kPan, gen2, 500 + kRebuildMaxMs, false).verdict == Verdict::Lost,
              "and that is when the lost tune is reported");
        check(rebuilding.expire(kPan, gen2, 500 + kRebuildMaxMs + 1, false).retryInMs == 0,
              "with nothing held there is nothing to come back for");
    }

    // The band write never goes out and never fails: held back, then voided.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.200, 14.100, QStringLiteral("typed"), 2000);
        const auto waiting = policy.expire(kPan, gen, 2000 + kRebuildMaxMs - 1, true);
        check(waiting.verdict == Verdict::None && waiting.retryInMs == 1, "a held-back band write is waited for");
        const auto expiry = policy.expire(kPan, gen, 2000 + kRebuildMaxMs, true);
        check(expiry.verdict == Verdict::NotSent && expiry.tune.mhz == 144.200 && !policy.pending(kPan),
              "one that is never sent ends as not sent, and the caller is told which tune");
        check(policy.dispatched(kPan, 2000 + kRebuildMaxMs + 500) == 0,
              "a band write that goes out after that arms nothing");
    }

    // Nothing to hold.
    {
        auto policy = makePolicy();
        check(policy.request(QString(), 0, 144.200, 14.100, QStringLiteral("typed"), 0) == 0
                  && policy.request(kPan, -1, 144.200, 14.100, QStringLiteral("typed"), 0) == 0,
              "a tune with no pan or no slice is not held");
    }

    if (failures == 0) {
        std::printf("\nAll band-recall typed-tune tests passed.\n");
        return 0;
    }
    std::printf("\n%d band-recall typed-tune test(s) failed.\n", failures);
    return 1;
}
