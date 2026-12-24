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
    lifetime();
    return failures ? 1 : 0;
}
