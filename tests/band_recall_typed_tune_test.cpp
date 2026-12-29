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
using Tune = BandRecallTypedTune::Tune;

const QString kOtherPan = QStringLiteral("0x40000001");

// The caller's band check, for the cases where the band is not the point.
const auto anyBand = [](const Tune&) { return true; };

const auto noActiveSlice = [](const Tune&) { return -1; };

auto activeSlice(int sliceId)
{
    return [sliceId](const Tune&) { return sliceId; };
}

// The caller's band check for a slice the radio put on sliceMhz: HF and VHF
// are enough to tell a 20 m receiver slice from a 2 m one here.
auto sliceOn(double sliceMhz)
{
    return [sliceMhz](const Tune& held) { return (sliceMhz > 54.0) == (held.mhz > 54.0); };
}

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
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(0, kPan, anyBand);
        check(tune && tune->mhz == 14.200 && tune->sliceId == 0 && tune->panId == kPan
                  && tune->oldFreqMhz == 144.200 && tune->source == QStringLiteral("typed"),
              "the re-created slice releases the typed frequency, with what it was asked");
        check(!policy.pending(kPan) && !policy.sliceAdded(0, kPan, anyBand), "and it is released once");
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
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(0, kPan, anyBand);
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
        check(!policy.sliceRemoved(0, 500) && !policy.sliceAdded(0, kPan, anyBand) && policy.pending(kPan),
              "a slice removed and added before the band write is not the rebuild");
        policy.dispatched(kPan, 5000);
        policy.sliceRemoved(0, 5100);
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(0, kPan, anyBand);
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
        check(!policy.sliceRemoved(1, 50) && !policy.sliceAdded(1, kPan, anyBand),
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
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(0, kPan, anyBand);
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
        policy.cancelSlice(1, kPan);
        check(policy.pending(kPan), "a tune of another slice does not cancel it");
        policy.cancelSlice(0, kPan);
        check(!policy.pending(kPan) && !policy.sliceAdded(0, kPan, anyBand),
              "a later tune of the same slice supersedes the held one");

        // Once the held slice is gone, a tune of the slice re-created on the
        // pan under another number supersedes the held tune (#7760).
        policy.request(kPan, 1, 144.260, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(1, 75);
        const auto refused = policy.sliceAdded(0, kPan, [](const auto&) { return false; });
        policy.cancelSlice(0, kOtherPan);
        check(!refused && policy.pending(kPan),
              "a tune of a slice on another pan leaves the held tune after its slice is gone");
        policy.cancelSlice(0, kPan);
        check(!policy.pending(kPan) && !policy.sliceAdded(2, kPan, anyBand),
              "a tune of the re-created slice drops the held tune, so a later slice does not get it");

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
        check(!policy.sliceAdded(0, kPan, anyBand), "and the slice it re-creates gets no typed frequency");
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

    // #7760, from a FLEX-6700's log: the operator's slice 1 and a receiver
    // program's slice 0 share the pan. The band write removes both; the
    // operator's slice comes back as slice 0 on the pan, and the program makes
    // a new slice that takes number 1 on a pan of its own.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 1, 144.260, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        check(!policy.sliceRemoved(0, 70), "the receiver's slice going is not the held slice going");
        check(policy.sliceRemoved(1, 75).has_value(), "the held slice going is the rebuild starting");
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(0, kPan, sliceOn(144.200));
        check(tune && tune->sliceId == 0 && tune->mhz == 144.260 && tune->panId == kPan,
              "numbers swapped: the slice re-created on the pan gets the typed frequency under its new number");
        check(!policy.pending(kPan) && !policy.sliceAdded(1, kOtherPan, sliceOn(14.0956)),
              "and the receiver's new slice, now under the old number, gets nothing");
        check(policy.expire(kPan, gen, 75 + kRebuildMaxMs, true).verdict == Verdict::None,
              "nor is the tune reported lost afterwards");
    }

    // #7760: the receiver's slice lands under the held number BEFORE the pan's
    // own slice is back. It is on another pan, so it is not the one.
    {
        auto policy = makePolicy();
        policy.request(kPan, 1, 144.260, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 70);
        policy.sliceRemoved(1, 75);
        check(!policy.sliceAdded(1, kOtherPan, sliceOn(14.0956)) && policy.pending(kPan),
              "a slice under the held number on another pan does not take the typed frequency");
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(0, kPan, sliceOn(144.200));
        check(tune && tune->sliceId == 0 && tune->mhz == 144.260,
              "the pan's own slice still gets it when it arrives second");
    }

    // #7760: the slice comes back under a new number and nothing takes the old one.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 2, 144.260, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 70);
        policy.sliceRemoved(2, 75);
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(0, kPan, sliceOn(144.200));
        check(tune && tune->sliceId == 0 && tune->mhz == 144.260,
              "a new number with no swap: the pan's slice gets the typed frequency");
        check(policy.expire(kPan, gen, 75 + kRebuildMaxMs, false).verdict == Verdict::None,
              "and the old number staying empty is not a lost tune");
    }

    // #7760: a receiver's slice is put back on the SAME pan first, still on
    // its own band. The band check refuses it and the tune stays held.
    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 144.260, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(1, 70);
        policy.sliceRemoved(0, 75);
        check(!policy.sliceAdded(1, kPan, sliceOn(14.0956)) && policy.pending(kPan),
              "a slice back on the pan but on another band is refused, and the tune stays held");
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(0, kPan, sliceOn(144.200));
        check(tune && tune->sliceId == 0 && tune->mhz == 144.260,
              "the slice on the typed band gets it");
        auto never = makePolicy();
        const quint64 gen2 = never.request(kPan, 0, 144.260, 14.100, QStringLiteral("typed"), 0);
        never.dispatched(kPan, 0);
        never.sliceRemoved(0, 75);
        never.sliceAdded(1, kPan, sliceOn(14.0956));
        check(never.expire(kPan, gen2, 75 + kRebuildMaxMs, true).verdict == Verdict::Lost,
              "if only the refused slice ever comes back, the tune is reported lost, not sent to it");
        (void)gen;
    }

    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 14.230, 144.250, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 113);
        check(!policy.sliceAdded(0, kPan, anyBand) && !policy.sliceAdded(1, kPan, anyBand)
                  && !policy.sliceAdded(2, kPan, anyBand) && policy.pending(kPan),
              "three slices back from one: nothing is sent before the band write settles");
        const auto tune = policy.bandSettled(kPan, activeSlice(2));
        check(tune && tune->sliceId == 2 && tune->mhz == 14.230,
              "the slice the radio leaves active gets the typed frequency");
        check(!policy.pending(kPan) && !policy.bandSettled(kPan, activeSlice(2))
                  && policy.expire(kPan, gen, 113 + kRebuildMaxMs, true).verdict == Verdict::None,
              "and it gets it once");
    }

    {
        auto policy = makePolicy();
        policy.request(kPan, 1, 14.240, 144.300, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 90);
        policy.sliceRemoved(1, 122);
        policy.sliceAdded(0, kPan, anyBand);
        policy.sliceAdded(1, kPan, anyBand);
        policy.sliceAdded(2, kPan, anyBand);
        const auto tune = policy.bandSettled(kPan, activeSlice(2));
        check(tune && tune->sliceId == 2 && tune->mhz == 14.240,
              "three slices back from two: neither the held number nor the first one gets it");
    }

    {
        auto policy = makePolicy();
        policy.request(kPan, 1, 144.260, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(1, 75);
        policy.sliceAdded(0, kPan, anyBand);
        const auto tune = policy.bandSettled(kPan, noActiveSlice);
        check(tune && tune->sliceId == 0 && tune->mhz == 144.260,
              "with no active slice to use on the pan, the re-created slice gets it");
    }

    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 14.230, 144.250, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 100);
        policy.sliceAdded(0, kPan, anyBand);
        const auto expiry = policy.expire(kPan, gen, 100 + kRebuildMaxMs, true);
        check(expiry.verdict == Verdict::Tune && expiry.tune.sliceId == 0,
              "a band write that never settles does not lose the tune once the slice is back");
    }

    {
        auto policy = makePolicy();
        policy.request(kPan, 0, 14.230, 144.250, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(0, 100);
        policy.sliceAdded(0, kPan, anyBand);
        policy.sliceAdded(1, kPan, anyBand);
        policy.cancelSlice(1, kPan);
        check(!policy.bandSettled(kPan, activeSlice(1)),
              "the operator's own tune before the band write settles is the one that counts");
    }

    // Before the held slice is removed, only its own number counts: a slice a
    // program adds to the pan in that gap is not the rebuild.
    {
        auto policy = makePolicy();
        policy.request(kPan, 0, 144.260, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        check(!policy.sliceAdded(1, kPan, anyBand) && policy.pending(kPan),
              "a new slice on the pan before the held slice has gone is not the re-created one");
    }

    // Once the held slice has gone, a slice on another pan does not take the
    // tune, even on the typed band (or GEN, which the band check lets through).
    {
        auto policy = makePolicy();
        policy.request(kPan, 1, 144.260, 14.100, QStringLiteral("typed"), 0);
        policy.dispatched(kPan, 0);
        policy.sliceRemoved(1, 75);
        check(!policy.sliceAdded(0, kOtherPan, anyBand) && policy.pending(kPan),
              "a slice on another pan does not take the typed frequency, whatever its band");
        policy.bandSettled(kPan, noActiveSlice);
        const auto tune = policy.sliceAdded(2, kPan, anyBand);
        check(tune && tune->sliceId == 2 && tune->mhz == 144.260,
              "the held pan's own slice still gets it");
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

    {
        auto policy = makePolicy();
        const quint64 gen = policy.request(kPan, 0, 7.100, 14.100, QStringLiteral("memory-recall"), 0, 3);
        const auto queued = policy.expire(kPan, gen, kRebuildMaxMs, true, true);
        check(queued.verdict == Verdict::None && queued.retryInMs == kRebuildMaxMs && policy.pending(kPan),
              "a band write still queued behind a profile load keeps the recall held");
        policy.dispatched(kPan, kRebuildMaxMs + 2000);
        policy.sliceRemoved(0, kRebuildMaxMs + 2080);
        policy.bandSettled(kPan, noActiveSlice);
        const auto recall = policy.sliceAdded(0, kPan, anyBand);
        check(recall && recall->memoryIndex == 3, "the re-created slice gets the held memory recall");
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
