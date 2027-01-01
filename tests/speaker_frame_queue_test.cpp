// Deterministic stalls at each speaker handoff. No transport or audio device.
#include "core/SpeakerFrameQueue.h"

#include <QCoreApplication>
#include <QEvent>
#include <QObject>
#include <QVector>

#include <cstdio>
#include <memory>
#include <utility>

using namespace AetherSDR;

namespace {
int failures = 0;
qint64 now = 0;
qint64 clockNs() { return now; }

void check(bool condition, const char* label)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", label);
        ++failures;
    }
}

void drain(QObject& owner)
{
    QCoreApplication::sendPostedEvents(&owner, QEvent::MetaCall);
}

void limits()
{
    QObject owner;
    PcmProducer source;
    source.start();
    QVector<quint64> positions;
    int depth = 0;
    auto queue = std::make_shared<SpeakerFrameQueue>(&owner, [&](const PcmFrame& frame) {
        ++depth;
        positions.append(frame.firstSample());
        drain(owner);
        check(depth == 1, "nested event loops cannot reenter a drain");
        --depth;
    }, clockNs);
    for (int i = 0; i < 64; ++i) {
        queue->push(source.produce(QVector<float>(2)).value());
    }
    check(queue->stats().wakes == 1 && queue->stats().overflow == 32,
          "one wake and a bounded block count during a stall");
    drain(owner);
    check(positions.size() == 8 && queue->stats().wakes == 2, "bounded work per event turn");
    for (int i = 0; i < 3; ++i) {
        drain(owner);
    }
    check(positions.size() == 32 && positions.first() == 32 && positions.last() == 63,
          "oldest blocks discarded first, remaining blocks drain in order");
    positions.clear();
    for (int i = 0; i < 11; ++i) {
        queue->push(source.produce(QVector<float>(480)).value());
    }
    drain(owner);
    drain(owner);
    check(positions.size() == 10 && positions.first() == 304, "duration cap independent of count");
    QVector<float> padded(2);
    padded.reserve(SpeakerFrameQueue::kMaxBytes / sizeof(float) + 1);
    queue->push(source.produce(std::move(padded)).value());
    queue->push(source.produce(QVector<float>(4802)).value());
    check(queue->stats().overflow == 35, "retained storage and oversized durations are bounded");
    queue->push(source.produce(QVector<float>(4320)).value());
    drain(owner);
    check(positions.size() == 11, "a 90 ms concealment block fits");
    queue->close();
}

void modelBudget()
{
    QObject owner;
    PcmProducer source;
    source.start();
    now = 0;
    QVector<quint64> warnings;
    QVector<quint64> positions;
    auto queue = std::make_shared<SpeakerFrameQueue>(&owner, [&](const PcmFrame& frame) {
        positions.append(frame.firstSample());
    }, clockNs, SpeakerFrameQueue::Delivery::Model, [&](quint64 lost) {
        warnings.append(lost);
    });
    auto send = [&] {
        const auto frame = source.produce(QVector<float>(256)).value();
        queue->push(frame);
        return frame.producedNs();
    };
    for (int i = 0; i < 96; ++i) {
        send();
    }
    const qint64 start = PcmFrame::clockNs();
    now = start + 500'000'000;
    for (int i = 0; i < 12; ++i) {
        drain(owner);
    }
    bool contiguous = positions.size() == 96;
    for (qsizetype i = 0; i < positions.size(); ++i) {
        contiguous = contiguous && positions[i] == quint64(i * 128);
    }
    check(contiguous && warnings.isEmpty(), "a 500 ms owner stall preserves the entire recording");
    send();
    source.start();
    drain(owner);
    check(positions.size() == 96 && warnings.isEmpty(), "revocation is silent and immediate");
    for (int i = 0; i < 376; ++i) {
        send();
    }
    drain(owner);
    constexpr int kBatch = SpeakerFrameQueue::kMaxModelBatch;
    check(positions.size() == 96 + kBatch && positions[96] == 128 && warnings == QVector<quint64>{1},
          "two seconds of model audio fits and the first overflow is reported");
    now = PcmFrame::clockNs() + 2'000'000'001;
    for (int i = kBatch; i < 375; i += kBatch) {
        drain(owner);
    }
    check(positions.size() == 96 + kBatch && warnings.size() == 1, "expiration warnings are rate limited");
    now += 5'000'000'000;
    send();
    drain(owner);
    check(warnings == QVector<quint64>{1, 376 - kBatch}, "next warning includes suppressed losses");
    queue->close();
}

void recurringModelStalls()
{
    QObject owner;
    PcmProducer source;
    source.start();
    now = 0;
    quint64 delivered = 0;
    quint64 lost = 0;
    bool contiguous = true;
    auto queue = std::make_shared<SpeakerFrameQueue>(&owner, [&](const PcmFrame& frame) {
        contiguous = contiguous && frame.firstSample() == delivered * 128;
        ++delivered;
    }, clockNs, SpeakerFrameQueue::Delivery::Model, [&](quint64 count) { lost += count; });

    // 20 blocks of 128 stereo samples at 24 kHz span about 107 ms.
    // Service one event per burst, even if the queue posts a continuation.
    for (int turn = 0; turn < 50; ++turn) {
        for (int i = 0; i < 20; ++i) {
            queue->push(source.produce(QVector<float>(256)).value());
        }
        drain(owner);
    }
    const SpeakerFrameQueue::Stats stats = queue->stats();
    check(delivered == 1000 && contiguous && !lost && !stats.overflow && !stats.expired,
          "recurring display stalls cannot outrun a fast recording consumer");
    queue->close();
}

void modelTurnBudget()
{
    QObject owner;
    PcmProducer source;
    source.start();
    now = PcmFrame::clockNs();
    int delivered = 0;
    auto queue = std::make_shared<SpeakerFrameQueue>(&owner, [&](const PcmFrame&) {
        ++delivered;
        now += 200'000;
        drain(owner);
    }, clockNs, SpeakerFrameQueue::Delivery::Model);
    for (int i = 0; i < 20; ++i) {
        queue->push(source.produce(QVector<float>(256)).value());
    }
    drain(owner);
    check(delivered == 10 && queue->stats().wakes == 2,
          "model catch-up yields after two milliseconds and posts one continuation");
    drain(owner);
    check(delivered == 20 && queue->stats().wakes == 2, "the continuation finishes the remaining audio");
    queue->close();

    // A long presentation delay must not enable model catch-up on the device.
    delivered = 0;
    auto playback = std::make_shared<SpeakerFrameQueue>(&owner, [&](const PcmFrame&) {
        ++delivered;
    }, clockNs);
    playback->setPlaybackBudgetMs(SpeakerFrameQueue::kModelBudgetMs);
    for (int i = 0; i < 20; ++i) {
        playback->push(source.produce(QVector<float>(256)).value());
    }
    drain(owner);
    check(delivered == 8 && playback->stats().wakes == 2, "buffer size does not change playback work");
    playback->close();
}

void slowConsumer()
{
    QObject owner;
    PcmProducer source;
    source.start();
    now = 0;
    QVector<quint64> delivered;
    std::shared_ptr<SpeakerFrameQueue> queue;
    queue = std::make_shared<SpeakerFrameQueue>(&owner, [&](const PcmFrame& frame) {
        delivered.append(frame.firstSample());
        if (delivered.size() == 1) {
            // While the sink is busy the producer fills the queue. Re-enter
            // push during consumption to also check that it holds no lock.
            for (int i = 0; i < 40; ++i) {
                queue->push(source.produce(QVector<float>(2)).value());
            }
            check(queue->stats().wakes == 1, "producer shares the current wake");
        }
    }, clockNs);
    queue->push(source.produce(QVector<float>(2)).value());
    drain(owner);
    check(queue->stats().wakes == 2 && queue->stats().overflow == 8 && delivered.size() == 8,
          "the slow sink keeps a single bounded continuation");
    for (int i = 0; i < 4; ++i) {
        drain(owner);
    }
    check(delivered.size() == 33 && delivered[0] == 0 && delivered[1] == 9 && delivered.last() == 40,
          "arrivals during a callback cannot strand the newest block");
    queue->close();
}

void lifetime()
{
    QObject owner;
    QObject sink;
    PcmProducer source;
    source.start();
    int taps = 0;
    int played = 0;
    auto speaker = std::make_shared<SpeakerFrameQueue>(&sink, [&](const PcmFrame&) {
        ++played;
        source.invalidate();
    }, clockNs);
    auto ingress = std::make_shared<SpeakerFrameQueue>(&owner, [&](const PcmFrame& frame) {
        ++taps;
        speaker->push(frame);
    }, clockNs);
    auto send = [&] {
        const auto frame = source.produce(QVector<float>(256)).value();
        ingress->push(frame);
        return frame.producedNs();
    };
    const qint64 first = send();
    now = first + SpeakerFrameQueue::kMaxAgeNs - 1;
    drain(owner);
    now += 2;
    drain(sink);
    check(taps == 1 && played == 0 && speaker->stats().expired == 1,
          "the second hop cannot renew the first timestamp");
    now = 0;
    now = send() + SpeakerFrameQueue::kMaxAgeNs + 1;
    drain(owner);
    check(taps == 1 && ingress->stats().expired == 1, "a stalled last frame expires without a successor");
    now = 0;
    send();
    drain(owner);
    now = send() + 1;
    speaker->mute(true);
    speaker->mute(false);
    drain(owner);
    drain(sink);
    check(taps == 3 && played == 0, "mute clears both hops without muting demodulation");
    source.start();
    now = PcmFrame::clockNs();
    send();
    send();
    drain(owner);
    drain(sink);
    check(played == 1 && speaker->stats().expired == 2, "reentrant retirement stops the batch");
    source.start();
    send();
    ingress->close();
    drain(owner);
    check(taps == 5, "close cancels a posted wake");
    speaker->close();
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    limits();
    modelBudget();
    recurringModelStalls();
    modelTurnBudget();
    slowConsumer();
    lifetime();
    return failures ? 1 : 0;
}
