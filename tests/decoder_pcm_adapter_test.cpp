// Socket-free fixed24 decoder ingress: real PcmProducer and Resampler, no
// firmware peers, devices, clocks or settings.
#include "core/DecoderPcmAdapter.h"

#include <QCoreApplication>
#include <QEvent>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numbers>
#include <vector>

using namespace AetherSDR;

namespace {
int failures = 0;
int checks = 0;
using Lane = DecoderPcmAdapter::RouteLane;

void check(bool passed, const char* name)
{
    ++checks;
    if (!passed) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", name);
    }
}

void passthroughAndAdmission(QObject& receiver)
{
    PcmProducer mono;
    mono.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 8, 11);
    const auto first = mono.produce({0.0f, -0.0f, 1.25f, -2.0f});
    DecoderPcmAdapter adapter;
    check(!adapter.accept(PcmFrame{}), "invalid frame refused");
    check(!adapter.accept(*first), "route selection is explicit");
    check(!adapter.selectRoute(Lane::NativeSlice, -1), "negative selection refused");
    check(adapter.selectRoute(Lane::NativeSlice, 4), "native selection accepted");
    const auto block = adapter.accept(*first);
    check(block.has_value(), "selected mono24 accepted");
    if (!block) {
        return;
    }
    check(block->samples.size() == 4
          && std::memcmp(block->samples.constData(), first->samples().constData(), 16) == 0,
          "mono24 preserves exact finite sample bits including negative zero and peaks");
    check(block->segmentFirstInputSample == 0 && block->inputEndSample == 4
          && block->firstOutputSample == 0 && block->inputSampleRateHz == 24000
          && block->groupDelayInputFrames == 0 && block->discontinuity,
          "passthrough positions count source frames with zero delay");
    check(block->source.stream() == first->stream() && block->current(),
          "output retains original live descriptor");
    check(!adapter.accept(*first), "duplicate rejected");
    adapter.reset();
    check(!adapter.accept(*first), "reset preserves replay refusal");
    const auto next = mono.produce({0.25f});
    const auto afterReset = adapter.accept(*next);
    check(afterReset && afterReset->discontinuity
          && afterReset->segmentFirstInputSample == 4 && afterReset->firstOutputSample == 0,
          "reset begins new segment at next accepted input");

    bool revokedAtDelivery = false;
    QMetaObject::invokeMethod(&receiver, [block, &revokedAtDelivery] {
        revokedAtDelivery = !block->current();
    }, Qt::QueuedConnection);
    mono.invalidate();
    QCoreApplication::sendPostedEvents(&receiver, QEvent::MetaCall);
    check(revokedAtDelivery, "converted queued output observes source revocation");
    check(!adapter.accept(*next), "revoked input refused");

    PcmProducer stereo;
    stereo.start(PcmPurpose::Slice, 4);
    const float peak = std::numeric_limits<float>::max();
    const auto stereoFrame = stereo.produce({0.75f, -0.25f, peak, peak, -peak, peak});
    const auto average = adapter.accept(*stereoFrame);
    check(average && average->samples == QVector<float>({0.25f, peak, 0.0f})
          && average->inputEndSample == 3,
          "stereo arithmetic mean uses halves to avoid finite input overflow");

    PcmProducer other;
    other.start(PcmPurpose::Slice, 4);
    const auto competing = other.produce({0.1f, 0.1f});
    check(!adapter.accept(*competing), "another live source cannot replace selected route pin");
    adapter.clearRoute();
    adapter.selectRoute(Lane::NativeSlice, 4);
    check(!adapter.accept(*competing), "selection toggles preserve live source pin");
    adapter.retireRoute(Lane::NativeSlice, 4);
    const auto retired = stereo.produce({0.25f, 0.25f});
    check(!adapter.accept(*retired), "retirement clears selection");
    adapter.selectRoute(Lane::NativeSlice, 4);
    check(!adapter.accept(*retired), "reselection cannot resurrect retired live source");
    check(adapter.accept(*competing).has_value(), "explicitly reselected route admits new receiver source");

    PcmProducer wrongSlot;
    wrongSlot.start(PcmPurpose::Slice, 5);
    check(!adapter.accept(*wrongSlot.produce({0.1f, 0.1f})), "native metadata must match selected slice");
    PcmProducer dax;
    dax.start(PcmPurpose::Auxiliary);
    const auto daxFrame = dax.produce({0.1f, 0.1f});
    check(!adapter.accept(*daxFrame), "auxiliary DAX cannot enter native lane");
    adapter.selectRoute(Lane::Dax, 4);
    check(adapter.accept(*daxFrame).has_value(), "same-number DAX selection has a distinct lane");
    check(!adapter.accept(*competing), "native PCM cannot enter DAX lane");
    adapter.selectRoute(Lane::NativeSlice, 4);
    check(!adapter.accept(*competing), "route changes preserve earlier replay cursor");
}

QVector<float> tone(int rate, double hz, int count)
{
    QVector<float> samples(count);
    for (int index = 0; index < count; ++index) {
        samples[index] = static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * index / rate));
    }
    return samples;
}

QVector<float> convert(const QVector<float>& mono, int rate, PcmLayout layout,
                       const std::vector<int>& chunks, int* delay = nullptr)
{
    PcmProducer producer;
    producer.start(PcmPurpose::Slice, 0, {rate, layout});
    DecoderPcmAdapter adapter;
    adapter.selectRoute(Lane::NativeSlice, 0);
    QVector<float> output;
    int offset = 0;
    std::size_t chunkIndex = 0;
    while (offset < mono.size()) {
        const int count = std::min(chunks[chunkIndex++ % chunks.size()],
                                   static_cast<int>(mono.size()) - offset);
        QVector<float> input;
        input.reserve(count * (layout == PcmLayout::Mono ? 1 : 2));
        for (int index = 0; index < count; ++index) {
            // One-channel stereo signal exercises a real average, not merely
            // duplicate channels that also pass a "use left" mutation.
            input.append(layout == PcmLayout::Mono ? mono[offset + index] : 2 * mono[offset + index]);
            if (layout == PcmLayout::Stereo) {
                input.append(0.0f);
            }
        }
        const auto block = adapter.accept(*producer.produce(std::move(input)));
        check(block && block->inputSampleRateHz == rate
              && block->inputEndSample == static_cast<quint64>(offset + count)
              && block->segmentFirstInputSample == 0
              && block->firstOutputSample == static_cast<quint64>(output.size())
              && block->discontinuity == (offset == 0),
              "arbitrary chunks retain exact producer end and decoder sample positions");
        if (!block) {
            return {};
        }
        if (delay) {
            *delay = block->groupDelayInputFrames;
        }
        output += block->samples;
        offset += count;
    }
    return output;
}

double rms(const QVector<float>& samples, int first)
{
    double sum = 0;
    for (qsizetype index = first; index < samples.size(); ++index) {
        sum += static_cast<double>(samples[index]) * samples[index];
    }
    return std::sqrt(sum / (samples.size() - first));
}

void continuousConversion()
{
    PcmProducer tiny;
    tiny.start(PcmPurpose::Slice, 1, {48000, PcmLayout::Mono});
    DecoderPcmAdapter adapter;
    adapter.selectRoute(Lane::NativeSlice, 1);
    const auto first = adapter.accept(*tiny.produce({1.0f}, 1000, true));
    check(first && first->samples.isEmpty() && first->discontinuity
          && first->segmentFirstInputSample == 1000 && first->inputEndSample == 1001
          && first->firstOutputSample == 0 && first->groupDelayInputFrames > 0,
          "single 48k frame accepts empty output with immediate reset and timing anchor");
    const auto almost = adapter.accept(*tiny.produce(QVector<float>(254, 0.0f)));
    check(almost && almost->samples.isEmpty() && !almost->discontinuity
          && almost->inputEndSample == 1255,
          "partial 48k batch stays staged without padding");
    const auto complete = adapter.accept(*tiny.produce({0.0f}));
    check(complete && complete->samples.size() == 128 && complete->firstOutputSample == 0
          && complete->inputEndSample == 1256,
          "256 accumulated source frames emit 128 decoder frames");

    constexpr int count = 32768;
    const QVector<float> input = tone(48000, 1100, count);
    int delay = 0;
    const QVector<float> steady = convert(input, 48000, PcmLayout::Mono, {256}, &delay);
    const QVector<float> varied = convert(input, 48000, PcmLayout::Mono, {1, 3, 255, 257, 4095, 9});
    const QVector<float> stereo = convert(input, 48000, PcmLayout::Stereo, {1, 511, 19, 4096});
    check(steady.size() == count / 2, "continuous48 output duration is exactly half the input frame count");
    check(varied == steady && stereo == steady, "odd chunks and stereo layouts preserve continuous filter history");
    if (steady.size() > 2048) {
        check(std::abs(rms(steady, 2048) - std::sqrt(0.5)) < 0.002,
              "48k passband tone keeps gain in fixed24 domain");
        double error = 0;
        for (int index = 2048; index < steady.size(); ++index) {
            const double expected = std::sin(2.0 * std::numbers::pi * 1100
                * (2.0 * index - delay) / 48000.0);
            error += std::pow(steady[index] - expected, 2);
        }
        check(std::sqrt(error / (steady.size() - 2048)) < 0.002,
              "reported source-frame group delay maps output tone phase precisely");
    }
    QVector<float> impulse(count, 0.0f);
    impulse[4096] = 1.0f;
    const QVector<float> response = convert(impulse, 48000, PcmLayout::Mono, {17, 31, 1023}, &delay);
    if (!response.isEmpty()) {
        const auto peak = std::max_element(response.cbegin(), response.cend(),
            [](float left, float right) { return std::abs(left) < std::abs(right); });
        const double peakIndex = std::distance(response.cbegin(), peak);
        check(std::abs(2 * peakIndex - 4096 - delay) <= 1,
              "continuous impulse locates documented acoustic group delay");
    }
    const QVector<float> rejected = convert(tone(48000, 16000, count), 48000,
                                           PcmLayout::Mono, {257, 4095});
    check(rejected.size() > 2048 && rms(rejected, 2048) < 0.0001,
          "48-to24 filter rejects out-of-band tone before it aliases");
    const QVector<float> native = tone(24000, 1100, 8192);
    check(convert(native, 24000, PcmLayout::Mono, {1, 257, 77}) == native
          && convert(native, 24000, PcmLayout::Stereo, {511, 9}) == native,
          "24k mono and one-sided stereo preserve tone samples and duration");
}

bool zeroOutput(const std::optional<DecoderPcmBlock>& block)
{
    return block && !block->samples.isEmpty()
        && std::all_of(block->samples.cbegin(), block->samples.cend(),
                       [](float sample) { return sample == 0.0f; });
}

void transitionHistoryAndBounds()
{
    PcmProducer producer;
    producer.start(PcmPurpose::Slice, 0, {48000, PcmLayout::Mono});
    DecoderPcmAdapter adapter;
    adapter.selectRoute(Lane::NativeSlice, 0);
    adapter.accept(*producer.produce(QVector<float>(255, 1.0f)));
    adapter.reset();
    const auto afterReset = adapter.accept(*producer.produce(QVector<float>(4096, 0.0f)));
    check(zeroOutput(afterReset) && afterReset->discontinuity
          && afterReset->segmentFirstInputSample == 255 && afterReset->firstOutputSample == 0,
          "reset discards partial staging and acoustic history without flushing a tail");
    adapter.accept(*producer.produce(QVector<float>(4096, 1.0f)));
    producer.produce(QVector<float>(33, 1.0f)); // consumer misses an unmarked live block
    const auto afterGap = adapter.accept(*producer.produce(QVector<float>(4096, 0.0f)));
    check(zeroOutput(afterGap) && afterGap->discontinuity && afterGap->firstOutputSample == 0
          && afterGap->segmentFirstInputSample == 8480,
          "unmarked forward gap resets both filter history and output position");
    adapter.accept(*producer.produce(QVector<float>(512, 1.0f)));
    const auto marked = adapter.accept(*producer.produce(QVector<float>(4096, 0.0f),
                                                         std::nullopt, true));
    check(zeroOutput(marked) && marked->discontinuity,
          "explicit discontinuity at contiguous position resets filter history");
    producer.setFormat({24000, PcmLayout::Mono});
    const auto narrowFrame = producer.produce({0.25f});
    const auto narrow = adapter.accept(*narrowFrame);
    check(narrow && narrow->samples == QVector<float>({0.25f}) && narrow->discontinuity
          && narrow->firstOutputSample == 0 && narrow->groupDelayInputFrames == 0,
          "48-to24 epoch transition removes converter history and delay");
    producer.setFormat({48000, PcmLayout::Stereo});
    const auto wide = adapter.accept(*producer.produce(QVector<float>(8192, 0.0f)));
    check(zeroOutput(wide) && wide->discontinuity && wide->source.stream().formatGeneration == 3
          && wide->segmentFirstInputSample == 0 && wide->firstOutputSample == 0,
          "rate and layout ABA creates a fresh converter epoch");
    check(!adapter.accept(*narrowFrame), "revoked format cannot enter a new epoch");

    PcmProducer other;
    other.start(PcmPurpose::Slice, 1, {48000, PcmLayout::Mono});
    adapter.accept(*producer.produce(QVector<float>(510, 1.0f)));
    adapter.selectRoute(Lane::NativeSlice, 1);
    const auto switched = adapter.accept(*other.produce(QVector<float>(4096, 0.0f)));
    check(zeroOutput(switched) && switched->discontinuity,
          "slice selection cannot mix the previous slice tail or partial staging");
    adapter.selectRoute(Lane::NativeSlice, 0);
    const auto returned = adapter.accept(*producer.produce(QVector<float>(8192, 0.0f)));
    check(zeroOutput(returned) && returned->discontinuity,
          "switching back also starts an independent history");
    producer.start(PcmPurpose::Slice, 0, {48000, PcmLayout::Stereo});
    const auto reconnected = adapter.accept(*producer.produce(QVector<float>(8192, 0.0f)));
    check(zeroOutput(reconnected) && reconnected->discontinuity
          && reconnected->source.stream().session == 2,
          "reconnect reuses slot with a fresh session");

    DecoderPcmAdapter bounded;
    std::vector<std::unique_ptr<PcmProducer>> live;
    for (int slot = 0; slot < 32; ++slot) {
        auto source = std::make_unique<PcmProducer>();
        source->start(PcmPurpose::Slice, slot, {24000, PcmLayout::Mono});
        bounded.selectRoute(Lane::NativeSlice, slot);
        check(bounded.accept(*source->produce({0.25f})).has_value(),
              "bounded pin table admits each of 32 live routes");
        live.push_back(std::move(source));
    }
    PcmProducer extra;
    extra.start(PcmPurpose::Slice, 32, {24000, PcmLayout::Mono});
    const auto extraFrame = extra.produce({0.25f});
    bounded.selectRoute(Lane::NativeSlice, 32);
    check(!bounded.accept(*extraFrame), "33rd live route is refused without evicting active pins");
    bounded.reset();
    check(!bounded.accept(*extraFrame), "reset cannot bypass live route bound");
    live[0]->invalidate();
    check(bounded.accept(*extraFrame).has_value(), "inactive route slot is reclaimed without consuming refused input");
    for (int cycle = 0; cycle < 64; ++cycle) {
        extra.start(PcmPurpose::Slice, 32, {24000, PcmLayout::Mono});
        check(bounded.accept(*extra.produce({0.5f})).has_value(),
              "revoked epochs do not exhaust persistent replay or source pins");
    }
}

void independentConsumers()
{
    PcmProducer source;
    source.start(PcmPurpose::Slice, 0, {48000, PcmLayout::Mono});
    DecoderPcmAdapter cw;
    DecoderPcmAdapter rtty;
    DecoderPcmAdapter clock;
    cw.selectRoute(Lane::NativeSlice, 0);
    rtty.selectRoute(Lane::NativeSlice, 0);
    clock.selectRoute(Lane::NativeSlice, 0);
    const auto input = source.produce(tone(48000, 750, 8192));
    const auto a = cw.accept(*input);
    const auto b = rtty.accept(*input);
    const auto c = clock.accept(*input);
    check(a && b && c && a->samples == b->samples && b->samples == c->samples,
          "CW RTTY and Clock may consume the same source independently");
    cw.reset();
    const auto next = source.produce(QVector<float>(4096, 0.0f));
    const auto resetCw = cw.accept(*next);
    const auto continuingRtty = rtty.accept(*next);
    const auto continuingClock = clock.accept(*next);
    check(zeroOutput(resetCw) && continuingRtty && continuingClock
          && continuingRtty->samples == continuingClock->samples
          && !zeroOutput(continuingClock) && resetCw->discontinuity
          && !continuingClock->discontinuity,
          "resetting one decoder does not reset another consumer's acoustic or timeline history");
}

void extremeInputAndOrdering()
{
    PcmProducer producer;
    producer.start(PcmPurpose::Slice, 2, {48000, PcmLayout::Mono});
    DecoderPcmAdapter adapter;
    adapter.selectRoute(Lane::NativeSlice, 2);
    adapter.accept(*producer.produce(QVector<float>(4096, 0.0f)));
    QVector<float> edge(8192, std::numeric_limits<float>::max());
    std::fill(edge.begin(), edge.begin() + 4096, 0.0f);
    const auto overflow = adapter.accept(*producer.produce(std::move(edge)));
    check(overflow && overflow->samples.isEmpty() && overflow->discontinuity
          && overflow->firstOutputSample == 0 && overflow->segmentFirstInputSample == 4096
          && overflow->inputEndSample == 12288 && overflow->current(),
          "filter overflow publishes immediate empty reset event with original live input anchor");
    const auto clean = adapter.accept(*producer.produce(QVector<float>(4096, 0.0f)));
    check(zeroOutput(clean) && clean->discontinuity && clean->firstOutputSample == 0
          && clean->segmentFirstInputSample == 12288,
          "numerical refusal retires contaminated converter history before subsequent delivery");
    producer.setFormat({24000, PcmLayout::Mono});
    const auto early = producer.produce({0.25f});
    const auto late = producer.produce({0.5f});
    check(adapter.accept(*late).has_value() && !adapter.accept(*early),
          "later admission permanently rejects older queued input");
    const auto nearEnd = producer.produce({0.75f}, std::numeric_limits<quint64>::max() - 1, true);
    const auto end = adapter.accept(*nearEnd);
    check(end && end->segmentFirstInputSample == std::numeric_limits<quint64>::max() - 1
          && end->inputEndSample == std::numeric_limits<quint64>::max()
          && end->firstOutputSample == 0,
          "large exact source positions preserve integer end arithmetic");
}
} // namespace

// The shared receive stream carries every audible slice already mixed, so its
// lane keys on purpose alone and must refuse both isolated lanes' frames.
void sharedRxDemodLane()
{
    PcmProducer speaker;
    PcmProducer slice;
    PcmProducer dax;
    speaker.start(PcmPurpose::Speaker, -1, {24000, PcmLayout::Stereo});
    slice.start(PcmPurpose::Slice, 3, {24000, PcmLayout::Mono});
    dax.start(PcmPurpose::Auxiliary, -1, {24000, PcmLayout::Mono});

    DecoderPcmAdapter adapter;
    check(adapter.selectRoute(Lane::RxDemod, 0), "shared receive lane selectable");
    check(!adapter.accept(*slice.produce({0.5f})),
          "shared lane refuses per-slice frames");
    check(!adapter.accept(*dax.produce({0.5f})),
          "shared lane refuses DAX auxiliary frames");
    const auto mixed = adapter.accept(*speaker.produce({0.5f, 0.25f}));
    check(mixed.has_value() && mixed->samples.size() == 1
          && std::fabs(mixed->samples[0] - 0.375f) < 1e-6f,
          "shared lane downmixes the stereo receive stream to mono24");

    // Selecting an isolated lane must not keep admitting the shared stream.
    check(adapter.selectRoute(Lane::Dax, 1), "isolated DAX selection accepted");
    check(!adapter.accept(*speaker.produce({0.5f, 0.25f})),
          "an isolated lane refuses the shared receive stream");
    check(adapter.accept(*dax.produce({0.5f})).has_value(),
          "isolated DAX lane still admits its own producer");
}

// The capture time (DecoderPcmBlock::captureMs) comes from the producers' hand-over stamps and the
// sample count, never from when the block is processed: a delayed delivery, a burst or jitter leaves
// it alone, and a discontinuity re-anchors it.
void captureTime()
{
    constexpr qint64 kT0 = 1'800'000'000'000;   // an arbitrary wall clock
    // 24 kHz mono, 240-frame (10 ms) frames handed over exactly when their last sample was in.
    PcmProducer producer;
    producer.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 8, 11);
    DecoderPcmAdapter adapter;
    adapter.selectRoute(Lane::NativeSlice, 4);
    const QVector<float> tenMs(240, 0.1f);
    std::vector<DecoderPcmBlock> blocks;
    for (int i = 0; i < 100; ++i) {
        const auto frame = producer.produce(tenMs, std::nullopt, false, kT0 + 10 * (i + 1));
        const auto block = adapter.accept(*frame);
        if (block) blocks.push_back(*block);
    }
    check(blocks.size() == 100, "capture: every frame yields a block");
    if (blocks.size() != 100) return;
    check(blocks[0].captureMs == kT0, "capture: the first sample was heard one frame before its hand-over");
    check(blocks[50].captureMs == kT0 + 500 && blocks[99].captureMs == kT0 + 990,
          "capture: later blocks advance by the sample count");

    // The producers in the app give no time of their own: the steady stamp is then producedNs().
    PcmProducer live;
    live.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 18, 21);
    const auto stamped = live.produce(tenMs);
    check(stamped && stamped->producedSteadyMs() == stamped->producedNs() / 1'000'000,
          "capture: without a given time, the steady stamp is producedNs() in ms");

    // A burst: 20 frames handed over late and together (a stalled network thread), then on time.
    // Processing is not involved at all; only the stamps are. The least delayed frame wins.
    PcmProducer burst;
    burst.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 9, 12);
    DecoderPcmAdapter second;
    second.selectRoute(Lane::NativeSlice, 4);
    std::vector<DecoderPcmBlock> late;
    for (int i = 0; i < 40; ++i) {
        // frames 0..19 arrive together 2 s late, 20..39 on time
        const qint64 handedOver = i < 20 ? kT0 + 2000 : kT0 + 10 * (i + 1);
        const auto frame = burst.produce(tenMs, std::nullopt, false, handedOver);
        late.push_back(*second.accept(*frame));
    }
    // The first block was anchored on the delayed stamp (nothing better was known yet): 2 s late.
    check(late[0].captureMs == kT0 + 2000 - 10, "capture: a first frame delivered late is dated by its stamp");
    // The on-time frames pull the anchor back to the truth, and every block after that is exact.
    check(late[39].captureMs == kT0 + 390, "capture: on-time frames after a burst restore the exact time");
    check(late[30].captureMs == kT0 + 300, "capture: a block mid-way is exact once re-anchored");

    // The reverse: on time first, then a stall delivers frames 1 s late. The least delayed frame
    // seen so far still sets the time, so the late frames are dated by the samples, not the stamps.
    PcmProducer stall;
    stall.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 13, 16);
    DecoderPcmAdapter stalled;
    stalled.selectRoute(Lane::NativeSlice, 4);
    std::vector<DecoderPcmBlock> afterStall;
    for (int i = 0; i < 30; ++i) {
        const qint64 handedOver = kT0 + 10 * (i + 1) + (i >= 10 && i < 20 ? 1000 : 0);
        afterStall.push_back(*stalled.accept(*stall.produce(tenMs, std::nullopt, false, handedOver)));
    }
    check(afterStall[15].captureMs == kT0 + 150 && afterStall[25].captureMs == kT0 + 250,
          "capture: frames handed over 1 s late are still dated by their sample count");

    // The wall clock is set while audio flows, 1 s forward and later 3 s back (a time-sync tool).
    // Each block follows at once, while frames that are merely late still keep their time.
    PcmProducer steps;
    steps.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 14, 17);
    DecoderPcmAdapter stepped;
    stepped.selectRoute(Lane::NativeSlice, 4);
    bool followed = true;
    for (int i = 0; i < 60; ++i) {
        const qint64 wallShift = i < 20 ? 0 : i < 40 ? 1000 : -2000;
        const qint64 steady = 5000 + 10 * (i + 1) + (i % 20 >= 10 && i % 20 < 15 ? 700 : 0);
        const auto block = stepped.accept(*steps.produce(tenMs, std::nullopt, false,
                                                         kT0 - 5000 + steady + wallShift, steady));
        followed = followed && block && block->captureMs == kT0 + 10 * i + wallShift;
    }
    check(followed, "capture: a clock set forward or back is followed at once, late frames included");

    // Jitter: handed over 0..7 ms late, never early: the estimate stays within the jitter.
    PcmProducer jitter;
    jitter.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 10, 13);
    DecoderPcmAdapter third;
    third.selectRoute(Lane::NativeSlice, 4);
    qint64 worst = 0;
    for (int i = 0; i < 300; ++i) {
        const auto frame = jitter.produce(tenMs, std::nullopt, false, kT0 + 10 * (i + 1) + (i * 37) % 8);
        const auto block = third.accept(*frame);
        worst = std::max<qint64>(worst, std::llabs(block->captureMs - (kT0 + 10 * i)));
    }
    check(worst <= 7, "capture: within the delivery jitter");

    // 1 s of audio lost without a discontinuity, as Flex DAX packets are: the positions run on, the
    // stamps move 1 s and stay there. Taken over once 5 s of audio have passed, and not before:
    // until then it could be a stall.
    PcmProducer loss;
    loss.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 15, 18);
    DecoderPcmAdapter lossy;
    lossy.selectRoute(Lane::NativeSlice, 4);
    std::vector<qint64> error;
    for (int i = 0; i < 1200; ++i) {
        const qint64 heard = kT0 + 10 * i + (i >= 100 ? 1000 : 0);
        error.push_back(lossy.accept(*loss.produce(tenMs, std::nullopt, false, heard + 10))->captureMs - heard);
    }
    check(error[99] == 0 && error[100] == -1000 && error[590] == -1000,
          "capture: a shift is not taken over while it could be a stall");
    check(std::all_of(error.begin() + 610, error.end(), [](qint64 e) { return e == 0; }),
          "capture: lost audio is made up for after 5 s of audio");

    // Steady loss: one 10 ms frame in 100. It must not add up.
    PcmProducer drip;
    drip.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 16, 19);
    DecoderPcmAdapter dripping;
    dripping.selectRoute(Lane::NativeSlice, 4);
    qint64 worstDrip = 0;
    for (int i = 0; i < 12000; ++i) {
        if (i % 100 == 99) continue;
        const auto block = dripping.accept(*drip.produce(tenMs, std::nullopt, false, kT0 + 10 * (i + 1)));
        worstDrip = std::max<qint64>(worstDrip, std::llabs(block->captureMs - (kT0 + 10 * i)));
    }
    check(worstDrip <= 60, "capture: steady loss does not add up");

    // A sample clock 500 ppm slow, for 10 minutes: 300 ms if it were not followed.
    PcmProducer slow;
    slow.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 17, 20);
    DecoderPcmAdapter slowly;
    slowly.selectRoute(Lane::NativeSlice, 4);
    qint64 worstSlow = 0;
    for (int i = 0; i < 60000; ++i) {
        const auto end = [](int frames) { return kT0 + qint64(std::llround(frames * 10.005)); };
        const auto block = slowly.accept(*slow.produce(tenMs, std::nullopt, false, end(i + 1)));
        worstSlow = std::max<qint64>(worstSlow, std::llabs(block->captureMs - end(i)));
    }
    check(worstSlow <= 5, "capture: a slow sample clock is followed");

    // A discontinuity (a gap of 1 s of audio) re-anchors on the next stamp instead of extrapolating.
    PcmProducer gap;
    gap.start(PcmPurpose::Slice, 4, {24000, PcmLayout::Mono}, 11, 14);
    DecoderPcmAdapter fourth;
    fourth.selectRoute(Lane::NativeSlice, 4);
    fourth.accept(*gap.produce(tenMs, std::nullopt, false, kT0 + 10));
    const auto before = fourth.accept(*gap.produce(tenMs, std::nullopt, false, kT0 + 20));
    // The next frame starts 24000 frames on and was handed over 5 s later: the radio was down.
    const auto after = fourth.accept(*gap.produce(tenMs, 480 + 24000, true, kT0 + 5000));
    check(before && !before->discontinuity && before->captureMs == kT0 + 10, "capture: continuous before the gap");
    check(after && after->discontinuity && after->captureMs == kT0 + 4990,
          "capture: a discontinuity re-anchors on its own stamp");

    // 48 kHz input: the output sample carries the audio of 48 kHz frame (2k - delay), so the stamp of
    // a block is the time of that frame, group delay included.
    PcmProducer wide;
    wide.start(PcmPurpose::Slice, 4, {48000, PcmLayout::Mono}, 12, 15);
    DecoderPcmAdapter fifth;
    fifth.selectRoute(Lane::NativeSlice, 4);
    const QVector<float> twentyMs(960, 0.1f);
    std::vector<DecoderPcmBlock> wideBlocks;
    for (int i = 0; i < 20; ++i)
        wideBlocks.push_back(*fifth.accept(*wide.produce(twentyMs, std::nullopt, false, kT0 + 20 * (i + 1))));
    const DecoderPcmBlock& w = wideBlocks[10];
    const double expected = double(kT0) + (double(w.firstOutputSample) * 2 - w.groupDelayInputFrames) / 48.0;
    check(w.groupDelayInputFrames > 0 && std::llabs(w.captureMs - qint64(std::llround(expected))) <= 1,
          "capture: 48 kHz output index and group delay are carried into the stamp");
}

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    QObject receiver;
    passthroughAndAdmission(receiver);
    sharedRxDemodLane();
    continuousConversion();
    transitionHistoryAndBounds();
    independentConsumers();
    extremeInputAndOrdering();
    captureTime();
    std::printf("decoder_pcm_adapter_test: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
