// Feed production VITA ingest directly. No init/start, socket, device peer or TX.
#include "core/backends/flex/PanadapterStream.h"
#include "core/OpusCodec.h"
#include "core/SpeakerFrameQueue.h"

#include <memory>
#include "core/PerfTelemetry.h"

#include <QLoggingCategory>
#include <QStringList>

#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>
#include <QtEndian>
#include <QVector>
#include <algorithm>
#include <atomic>
#include <barrier>
#include <cmath>
#include <utility>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace AetherSDR {
class VitaSequenceLossLogTestAccess {
public:
    static void feed(PanadapterStream& stream, const QByteArray& packet, qint64 nowMs)
    {
        stream.m_rxReorderNowForTest = nowMs;
        stream.processDatagram(packet);
    }
    static void flush(PanadapterStream& stream, qint64 nowMs)
    {
        stream.m_rxReorderNowForTest = nowMs;
        stream.flushRxReorder();
    }
    static bool socketFree(const PanadapterStream& stream) { return stream.m_socket == nullptr; }
    static qsizetype queuedBytes(const PanadapterStream& stream) { return stream.m_queuedAudioBytes; }
    static qsizetype pendingStreams(const PanadapterStream& stream)
    {
        return stream.m_pendingRxStreams.size();
    }
    static qsizetype trackedStreams(const PanadapterStream& stream)
    {
        return stream.m_streamStats.size();
    }
    static constexpr int streamCapacity() { return PanadapterStream::kMaxTrackedStreams; }
};
}
using namespace AetherSDR;
namespace {
constexpr quint32 kStream = 0x04000008u;
int failures = 0;
void check(bool condition, const char* label)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", label);
        ++failures;
    }
}
QByteArray packet(int index, quint16 pcc, const QByteArray& payload)
{
    QByteArray out(28, '\0');
    auto* raw = reinterpret_cast<uchar*>(out.data());
    qToBigEndian<quint32>(0x38500000u | (quint32(index & 15) << 16), raw);
    qToBigEndian<quint32>(kStream, raw + 4);
    qToBigEndian<quint32>(pcc, raw + 12);
    if (pcc == 0x8005) {
        qToBigEndian<quint32>(1000 + index / 100, raw + 16);
        qToBigEndian<quint64>((index % 100) * 96, raw + 20);
    }
    out.append(payload);
    return out;
}
QByteArray pcm(int index, bool narrow)
{
    const float value = 0.125f + index / 1024.0f;
    QByteArray out(240 * (narrow ? 8 : 2), Qt::Uninitialized);
    auto* raw = reinterpret_cast<uchar*>(out.data());
    if (narrow) {
        quint32 bits = 0;
        std::memcpy(&bits, &value, 4);
        for (int i = 0; i < 480; ++i) {
            qToBigEndian<quint32>(bits, raw + i * 4);
        }
    } else {
        for (int i = 0; i < 240; ++i) {
            qToBigEndian<qint16>(static_cast<qint16>(value * 32768), raw + i * 2);
        }
    }
    return out;
}
struct Run {
    QVector<float> samples;
    int losses = 0;
    int breaks = 0;
    int reordered = 0;
};
Run runAt(const std::vector<QByteArray>& packets,
          const std::vector<std::pair<int, qint64>>& arrivals, bool plc = true)
{
    PanadapterStream stream;
    stream.setPacketLossConcealment(plc);
    Run result;
    QObject::connect(&stream, &PanadapterStream::pcmFrameReady,
        [&result](const PcmFrame& frame) { result.samples += frame.samples(); });
    for (const auto& [index, nowMs] : arrivals) {
        VitaSequenceLossLogTestAccess::feed(stream, packets[index], nowMs);
    }
    VitaSequenceLossLogTestAccess::flush(stream, 100000);
    result.losses = stream.packetErrorCount();
    result.breaks = stream.packetSequenceBreakCount();
    result.reordered = stream.categoryStats(PanadapterStream::CatAudio).reordered;
    check(VitaSequenceLossLogTestAccess::socketFree(stream), "production ingest never opens a socket");
    check(VitaSequenceLossLogTestAccess::queuedBytes(stream) == 0, "the final deadline releases retained payloads");
    return result;
}
Run run(const std::vector<QByteArray>& packets, const std::vector<int>& order,
        bool plc = true, int lossTiming = 0)
{
    std::vector<std::pair<int, qint64>> arrivals;
    qint64 arrival = 0;
    for (int index : order) {
        arrivals.emplace_back(index, lossTiming ? index * 10 : arrival++ * 10);
    }
    return runAt(packets, arrivals, plc);
}

void selectedSpeaker(const std::vector<QByteArray>& packets, const std::vector<int>& order,
                     const QVector<float>& expected)
{
    QObject owner;
    QVector<float> samples;
    int duplicates = 0;
    auto queue = std::make_shared<SpeakerFrameQueue>(&owner, [&](const PcmFrame& frame) {
        check(frame.stream().format == PcmFormat{} && frame.firstSample() == quint64(samples.size() / 2),
              "the selected mix retains its decoder sample clock and format");
        check(frame.discontinuity() == samples.isEmpty(), "only the initial block starts a new mix");
        samples += frame.samples();
    });
    PanadapterStream stream(nullptr, {}, queue);
    QObject::connect(&stream, &PanadapterStream::pcmFrameReady, [&] { ++duplicates; });
    using Access = VitaSequenceLossLogTestAccess;
    Access::feed(stream, packets.front(), 0);
    stream.selectSpeakerStream(kStream + 1);
    Access::feed(stream, packets.front(), 1);
    stream.selectSpeakerStream(kStream);
    Access::feed(stream, packets.front(), 2);
    Access::feed(stream, packets[2], 3);  // held for reorder
    check(queue->stats().accepted == 1, "unowned audio cannot queue or establish sequence history");
    stream.selectSpeakerStream(0);
    stream.selectSpeakerStream(kStream);
    Access::flush(stream, 100);
    QCoreApplication::sendPostedEvents(&owner);
    check(samples.isEmpty(), "same-ID replacement revokes pending and reordered audio");
    qint64 now = 101;
    for (int index : order) {
        stream.selectSpeakerStream(kStream);
        Access::feed(stream, packets[index], now);
        now += 10;
        QCoreApplication::sendPostedEvents(&owner);
    }
    Access::flush(stream, 100000);
    QCoreApplication::sendPostedEvents(&owner);
    check(duplicates == 0 && samples == expected, "selected speaker matches decoder exactly, with no direct feed");
    samples.clear();
    stream.selectSpeakerStream(0);
    stream.selectSpeakerStream(kStream);
    const quint64 before = queue->stats().accepted;
    Access::feed(stream, packets.front(), 100001);
    check(queue->stats().accepted == before + 1, "old encoding queued before switching");
    const quint32 previous = qFromBigEndian<quint32>(packets.front().constData() + 12);
    const bool stereo = previous != 0x03e3;
    Access::feed(stream, packet(0, stereo ? 0x03e3 : 0x0123, pcm(0, stereo)), 100002);
    QCoreApplication::sendPostedEvents(&owner);
    check(samples.size() == 480, "an encoding change discards the previous queued block");
    check(Access::socketFree(stream), "speaker selection needs no socket");
}

void daxSubscriberLifetime()
{
    PanadapterStream stream;
    DaxReceive& source = stream;
    QObject first;
    QObject second;
    int creates = 0;
    int removes = 0;
    quint64 ticket = 0;
    int retirements = 0;
    int detachedCalls = 0;
    auto active = source.bindControl(&first, [&](int, quint64 command) { ++creates; ticket = command; },
                                     [&](quint32, int, quint64) { ++removes; },
                                     [&](int, quint32) { ++retirements; });
    auto detached = source.bindControl(&first, [&](int, quint64) { ++detachedCalls; },
                                       [&](quint32, int, quint64) { ++detachedCalls; },
                                       [&](int, quint32) { ++detachedCalls; });
    int pcmCount = 0;
    int iqCount = 0;
    source.subscribePcm(&first, [&](int, const PcmFrame&) { ++pcmCount; });
    source.subscribeIq(&first, [&](const DaxIqFrame&) { ++iqCount; });
    source.acquireDaxChannel(8, DaxConsumer::CwDecoder, &first);
    source.acquireDaxChannel(8, DaxConsumer::CwDecoder, &first);
    source.acquireDaxChannel(8, DaxConsumer::CwDecoder, &second);
    check(detachedCalls == 1, "both control groups receive the initial create");
    detached.disconnect();
    detached.disconnect();
    source.releaseDaxChannel(8, DaxConsumer::CwDecoder, &first);
    check(creates == 1 && source.daxChannelHeldBy(8, DaxConsumer::CwDecoder),
          "one subscriber leaving cannot release its peer or duplicate the stream");
    const quint64 oldTicket = ticket;
    stream.resetDaxChannelsForDisconnect();
    source.acquireDaxChannel(8, DaxConsumer::CwDecoder, &second);
    source.notifyDaxCreateFailed(8, oldTicket);
    check(!source.currentDaxCommand(8, oldTicket) && source.currentDaxCommand(8, ticket),
          "a previous session cannot fail the new pending allocation");
    check(source.registerDaxStream(kStream + 8, 8), "the pending allocation is managed");
    source.releaseDaxChannel(8, DaxConsumer::CwDecoder, &second);
    check(!source.daxChannelHeldBy(8, DaxConsumer::CwDecoder), "idempotent subscription releases once");
    stream.resetDaxChannelsForDisconnect();
    stream.clearRegisteredStreams();
    source.registerDaxStream(kStream + 8, 8);
    check(!source.registerDaxStream(kStream, 1), "passive RX never acquires cleanup authority");
    source.acquireDaxChannel(1, DaxConsumer::Bridge);
    source.releaseDaxChannel(1, DaxConsumer::Bridge);
    check(creates == 2 && removes == 0, "passive stream is shared without another create");

    QEventLoop grace;
    quint64 session = 0;
    QObject::connect(&stream, &PanadapterStream::daxStreamRemoveNeeded, &grace,
        [&](quint32, int channel, quint64 token) {
            session = token;
            source.acquireDaxChannel(channel, DaxConsumer::Bridge);
            grace.quit();
        });
    source.acquireDaxChannel(3, DaxConsumer::Bridge);
    source.registerDaxStream(kStream + 3, 3);
    source.releaseDaxChannel(3, DaxConsumer::Bridge);
    QTimer::singleShot(3000, &grace, &QEventLoop::quit);
    grace.exec();
    check(stream.daxStreamIdForChannel(8) == kStream + 8,
          "a previous session's grace timer cannot remove a reused channel and ID");
    check(session && source.currentDaxRemoval(kStream + 3, session),
          "reacquire does not suppress removal of the retired stream");
    stream.resetDaxChannelsForDisconnect();
    check(!source.currentDaxRemoval(kStream + 3, session), "disconnect invalidates queued removal");

    check(creates == 4 && removes == 1 && retirements == 1 && detachedCalls == 1,
          "only the active group receives create, grace removal and retirement");
    active.disconnect();
    VitaSequenceLossLogTestAccess::feed(stream, packet(0, 0x03e3, pcm(0, true)), 0);
    source.unregisterDaxStream(kStream);
    source.registerDaxStream(kStream, 1);
    VitaSequenceLossLogTestAccess::feed(stream, packet(1, 0x03e3, pcm(1, true)), 1);
    QCoreApplication::processEvents();
    check(pcmCount == 1, "retired PCM cannot cross same-ID replacement");
    source.unregisterDaxStream(kStream);
    source.registerIqStream(kStream, 4, "0x40000000", 96000);
    VitaSequenceLossLogTestAccess::feed(stream,
        packet(2, 0x02e5, QByteArray::fromHex("0000803e000000bf")), 2);
    QCoreApplication::processEvents();
    check(iqCount == 1 && retirements == 1 && detachedCalls == 1,
          "control disconnect preserves PCM and IQ on the same context");
}

void daxIqDelivery()
{
    PanadapterStream stream;
    DaxReceive& source = stream;
    QObject consumer;
    QVector<DaxIqFrame> received;
    source.subscribeIq(&consumer, [&](const DaxIqFrame& frame) { received.append(frame); });
    const QByteArray pair = QByteArray::fromHex("0000803e000000bf");
    auto feed = [&](int index, quint16 code, const QByteArray& bytes) {
        VitaSequenceLossLogTestAccess::feed(stream, packet(index, code, bytes), index);
    };
    source.registerIqStream(kStream, 4, "0x40000000", 96000);
    feed(0, 0x02e5, pair);
    source.registerIqStream(kStream, 4, "0x40000001", 96000);
    feed(1, 0x02e4, pair);
    feed(2, 0x02e5, pair);
    source.registerIqStream(kStream, 4, "0x40000001", 96000);
    feed(3, 0x02e5, pair + QByteArray(4, 'x'));
    feed(4, 0x02e5, QByteArray::fromHex("0000807f00000000"));
    feed(5, 0x02e5, pair);
    QCoreApplication::processEvents();
    check(received.size() == 2 && received.first().sampleRate == 96000 && received.first().channel == 4
          && received.first().samples == QVector<float>{0.25f, -0.5f} && received.last().discontinuity,
          "IQ retains native values, actual packet rate and gaps while dropping bad and retired blocks");
    feed(6, 0x02e5, pair);
    source.unregisterIqStream(kStream);
    source.registerIqStream(kStream, 4, "0x40000001", 96000);
    QCoreApplication::processEvents();
    check(received.size() == 2 && !received.first().current(), "reused ID cannot revive an IQ lease");
    QMetaObject::Connection once;
    int delivered = 0;
    once = source.subscribeIq(&consumer, [&](const DaxIqFrame&) {
        ++delivered;
        QObject::disconnect(once);
    });
    feed(7, 0x02e6, pair);
    feed(8, 0x02e6, pair);
    QCoreApplication::processEvents();
    check(delivered == 1 && received.size() == 4 && received.back().sampleRate == 192000,
          "disconnect inside a drain suppresses only that subscriber's queued tail");
    for (int i = 0; i < 4200; ++i) { feed(i, 0x02e6, pair); }
    check(source.deliveryDrops() >= 104, "stalled IQ subscriber has a finite pending block budget");
    stream.stop();
    QCoreApplication::processEvents();
    check(received.size() == 4 && VitaSequenceLossLogTestAccess::socketFree(stream),
          "UDP retirement drops queued samples without requiring a real socket");
}

// ThreadSanitizer catches a GUI-thread PLC map access here; a plain run checks delivery.
void daxRetirementDuringSpeakerDecode()
{
    constexpr int kIterations = 256;
    constexpr quint32 kDaxStream = 0x81000000u;
    PanadapterStream stream;
    int decoded = 0;
    QObject::connect(&stream, &PanadapterStream::pcmFrameReady,
        [&decoded](const PcmFrame&) { ++decoded; });

    std::atomic<bool> fed{false};
    std::barrier start(2);
    std::thread worker([&] {
        start.arrive_and_wait();
        const QByteArray payload = pcm(0, true);
        for (int i = 0; i < kIterations; ++i) {
            QByteArray datagram = packet(0, 0x03e3, payload);
            qToBigEndian<quint32>(kStream + i, reinterpret_cast<uchar*>(datagram.data()) + 4);
            VitaSequenceLossLogTestAccess::feed(stream, datagram, i);
        }
        fed.store(true);
    });
    start.arrive_and_wait();
    // Churn until the worker finishes, so the two threads always overlap.
    for (int i = 0; i < kIterations || !fed.load(); ++i) {
        stream.registerDaxStream(kDaxStream, 1);
        stream.unregisterDaxStream(kDaxStream);
    }
    worker.join();

    check(decoded == kIterations, "DAX retirement leaves concurrent speaker decoding intact");
    check(VitaSequenceLossLogTestAccess::socketFree(stream), "DAX retirement churn uses no socket");
}
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    daxSubscriberLifetime();
    daxIqDelivery();
    daxRetirementDuringSpeakerDecode();
    std::vector<int> ordered;
    for (int i = 0; i < 120; ++i) {
        ordered.push_back(i);
    }
    std::vector<int> swapped = ordered;
    for (int i : {15, 40, 61, 88}) {
        std::swap(swapped[i], swapped[i + 1]);
    }
    for (quint16 pcc : {quint16{0x03e3}, quint16{0x0123}, quint16{0x8005}}) {
        std::vector<QByteArray> input;
        OpusCodec encoder;
        if (pcc == 0x8005) {
#ifndef HAVE_OPUS
            std::printf("Opus cases skipped: optional codec support is not compiled in\n");
            continue;
#endif
            check(encoder.isValid(), "real Opus encoder/decoder support is enabled");
            if (!encoder.isValid()) {
                continue;
            }
        }
        for (int i = 0; i < 120; ++i) {
            QByteArray payload;
            if (pcc == 0x8005) {
                QByteArray tone(240 * 2 * sizeof(qint16), Qt::Uninitialized);
                auto* dst = reinterpret_cast<qint16*>(tone.data());
                for (int n = 0; n < 240; ++n) {
                    const qint16 sample = static_cast<qint16>(7000 * std::sin((i * 240 + n) * 0.13));
                    dst[2 * n] = dst[2 * n + 1] = sample;
                }
                payload = encoder.encode(tone);
                check(!payload.isEmpty(), "Opus source packet encodes");
            } else {
                payload = pcm(i, pcc == 0x03e3);
            }
            input.push_back(packet(i, pcc, payload));
        }
        const Run clean = run(input, ordered);
        const Run reordered = run(input, swapped);
        selectedSpeaker(input, swapped, clean.samples);
        std::vector<int> gap = ordered;
        gap.erase(gap.begin() + 4);
        selectedSpeaker(input, gap, run(input, gap).samples);
        check(clean.samples.size() == 120 * 240 * 2, "ordered audio emits exactly the supplied frames");
        check(reordered.samples == clean.samples, "reordered audio is bit-identical to ordered decode, including Opus");
        check(reordered.losses == 0 && reordered.breaks == 0 && reordered.reordered == 4,
              "reorders do not create diagnostic loss or throttle gaps");
        std::vector<std::pair<int, qint64>> dense{{0, 0}};
        for (int i = 2; i <= 9; ++i) {
            dense.emplace_back(i, i - 1);
        }
        dense.emplace_back(1, 9);
        const Run recoveredBurst = runAt(input, dense);
        const Run cleanBurst = run(input, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9});
        check(recoveredBurst.losses == 0 && recoveredBurst.breaks == 0
                  && recoveredBurst.samples == cleanBurst.samples,
              "a dense reorder burst preserves all PCM without premature concealment");
        std::vector<int> duplicate = ordered;
        duplicate.insert(duplicate.begin() + 42, 41);
        const Run repeated = run(input, duplicate);
        check(repeated.samples == clean.samples && repeated.losses == 0,
              "duplicate packets do not replay audio or request PLC");
        for (bool genuineLoss : {false, true}) {
            const std::vector<std::pair<int, qint64>> arrivals = genuineLoss
                ? std::vector<std::pair<int, qint64>>{{0, 0}, {2, 20}, {4, 45}, {3, 59}}
                : std::vector<std::pair<int, qint64>>{{0, 0}, {2, 20}, {4, 40}, {1, 49}, {3, 59}};
            const Run overlap = runAt(input, arrivals);
            const Run expected = run(input, genuineLoss ? std::vector<int>{0, 2, 3, 4}
                                                       : std::vector<int>{0, 1, 2, 3, 4}, true, 1);
            check(overlap.losses == (genuineLoss ? 1 : 0)
                  && overlap.breaks == (genuineLoss ? 1 : 0)
                  && overlap.samples == expected.samples,
                  "overlapping gaps preserve actual audio and conceal only genuinely absent packets");
        }
        for (int missing : {1, 3, 6, 10, 15}) {
            std::vector<int> dropped;
            for (int i : ordered) {
                if (i < 40 || i >= 40 + missing) {
                    dropped.push_back(i);
                }
            }
            const Run loss = run(input, dropped, true, 1);
            const Run off = run(input, dropped, false, 1);
            const qsizetype expected = (120 - missing + std::min(missing, 8)) * 240 * 2;
            check(loss.losses == missing && loss.breaks == 1,
                  "real burst loss retains packet count and a single scorer gap");
            check(loss.samples.size() == expected, "real loss still invokes bounded PLC exactly once");
            check(off.samples.size() == (120 - missing) * 240 * 2 && off.losses == missing,
                  "PLC toggle preserves loss accounting and surviving audio");
        }
        for (int missing = 1; missing <= 15; ++missing) {
            std::vector<std::pair<int, qint64>> compressed;
            std::vector<int> expectedOrder;
            for (int i = 0; i < 30 + missing; ++i) {
                if (i >= 10 && i < 10 + missing) {
                    continue;
                }
                expectedOrder.push_back(i);
                // Keyless counts reused within 30 ms cannot be distinguished
                // from late copies of recently resolved packets.
                const qint64 recovery = pcc != 0x8005 && missing >= 13 ? 120 : 91;
                compressed.emplace_back(i, i < 10 ? i * 10 : recovery + i - 10 - missing);
            }
            const Run burst = runAt(input, compressed);
            const Run paced = run(input, expectedOrder, true, 1);
            const Run withoutPlc = runAt(input, compressed, false);
            check(burst.losses == missing && burst.breaks == 1
                  && burst.samples == paced.samples,
                  "compressed loss recovery keeps every survivor and the same capped concealment");
            check(withoutPlc.losses == missing && withoutPlc.samples.size() == 30 * 240 * 2,
                  "compressed loss recovery with PLC disabled delivers every survivor");
        }
        if (pcc == 0x8005) {
            std::vector<QByteArray> stepped = input;
            for (int i = 40; i < 120; ++i) {
                auto* raw = reinterpret_cast<uchar*>(stepped[i].data());
                qToBigEndian<quint32>(qFromBigEndian<quint32>(raw + 16) - 61, raw + 16);
            }
            const Run clockReset = run(stepped, ordered);
            check(clockReset.samples == clean.samples && clockReset.losses == 0
                  && clockReset.reordered == 0,
                  "real Opus decoding resumes immediately after a large backward clock adjustment");
        }
        if (pcc == 0x8005) {
            for (quint16 otherPcc : {quint16{0x03e3}, quint16{0x0123}}) {
                PanadapterStream stream;
                QVector<float> opusSamples;
                bool otherStream = false;
                QObject::connect(&stream, &PanadapterStream::pcmFrameReady,
                    [&](const PcmFrame& frame) {
                        if (!otherStream) {
                            opusSamples += frame.samples();
                        }
                    });
                for (int i = 0; i < 120; ++i) {
                    if (i == 40) {
                        QByteArray other = packet(0, otherPcc, pcm(0, otherPcc == 0x03e3));
                        qToBigEndian<quint32>(kStream + 1,
                            reinterpret_cast<uchar*>(other.data()) + 4);
                        otherStream = true;
                        VitaSequenceLossLogTestAccess::feed(stream, other, 399);
                        otherStream = false;
                        stream.registerDaxStream(kStream + 1, 1);
                    }
                    VitaSequenceLossLogTestAccess::feed(stream, input[i], i * 10);
                }
                check(opusSamples == clean.samples && stream.packetErrorCount() == 0,
                      "late PCM/DAX adoption on another stream preserves the active Opus decoder");
            }
            PanadapterStream stream;
            QVector<float> samples;
            QObject::connect(&stream, &PanadapterStream::pcmFrameReady,
                [&samples](const PcmFrame& frame) { samples += frame.samples(); });
            for (int i = 0; i < 40; ++i) {
                VitaSequenceLossLogTestAccess::feed(stream, input[i], i * 10);
            }
            stream.restartStreamSequence(kStream);
            samples.clear();
            for (int i = 0; i < 40; ++i) {
                VitaSequenceLossLogTestAccess::feed(stream, input[i], 1000 + i * 10);
            }
            check(samples == clean.samples.mid(0, 40 * 240 * 2)
                  && stream.packetErrorCount() == 0,
                  "restarting the owning Opus stream retires its decoder history");
        }
        std::printf("pcc=0x%04x ordered_frames=%lld reordered_frames=%lld reorder_losses=%d\n",
                    pcc, static_cast<long long>(clean.samples.size() / 2),
                    static_cast<long long>(reordered.samples.size() / 2), reordered.losses);
    }
    {
        PanadapterStream stream;
        int frames = 0;
        QObject::connect(&stream, &PanadapterStream::pcmFrameReady,
            [&frames](const PcmFrame& frame) { frames += frame.frameCount(); });
        VitaSequenceLossLogTestAccess::feed(stream, packet(0, 0x0123, pcm(0, false)), 0);
        VitaSequenceLossLogTestAccess::feed(stream, packet(2, 0x0123, pcm(2, false)), 1);
        check(frames == 240 && VitaSequenceLossLogTestAccess::queuedBytes(stream) > 0,
              "a gap retains its successor before the deadline");
        stream.restartStreamSequence(kStream);
        check(stream.audioStreamDiagnostics().isEmpty(),
              "retired RX streams do not remain as ever-slower delivery rows");
        VitaSequenceLossLogTestAccess::flush(stream, 100);
        check(frames == 240 && stream.packetErrorCount() == 0,
              "retired queued audio is neither delivered nor charged to a reused stream");
        VitaSequenceLossLogTestAccess::feed(stream, packet(9, 0x0123, pcm(9, false)), 101);
        check(frames == 480 && stream.packetErrorCount() == 0,
              "reused stream starts without concealment from its old instance");
    }
    {
        PanadapterStream stream;
        int speakerFrames = 0;
        int daxFrames = 0;
        QObject::connect(&stream, &PanadapterStream::pcmFrameReady,
            [&speakerFrames](const PcmFrame& frame) { speakerFrames += frame.frameCount(); });
        QObject::connect(&stream, &PanadapterStream::daxPcmReady,
            [&daxFrames](int, const PcmFrame& frame) { daxFrames += frame.frameCount(); });
        VitaSequenceLossLogTestAccess::feed(stream, packet(0, 0x03e3, pcm(0, true)), 0);
        VitaSequenceLossLogTestAccess::feed(stream, packet(2, 0x03e3, pcm(2, true)), 1);
        check(stream.audioStreamDiagnostics().size() == 1,
              "unclassified PCM initially contributes a speaker-audio timing row");
        stream.registerDaxStream(kStream, 1);
        check(stream.audioStreamDiagnostics().isEmpty()
              && VitaSequenceLossLogTestAccess::queuedBytes(stream) == 0,
              "DAX adoption immediately retires stale speaker timing and queued packets");
        VitaSequenceLossLogTestAccess::feed(stream, packet(3, 0x03e3, pcm(3, true)), 2);
        VitaSequenceLossLogTestAccess::flush(stream, 100);
        check(speakerFrames == 240 && daxFrames == 240
              && VitaSequenceLossLogTestAccess::queuedBytes(stream) == 0
              && stream.packetErrorCount() == 0,
              "late DAX registration retires queued speaker audio before changing its route");
    }
    {
        PanadapterStream stream;
        const QByteArray payload(65472, '\0');
        int frames = 0;
        QObject::connect(&stream, &PanadapterStream::pcmFrameReady,
            [&frames](const PcmFrame& frame) { frames += frame.frameCount(); });
        VitaSequenceLossLogTestAccess::feed(stream, packet(0, 0x03e3, payload), 0);
        const QByteArray retained(60000, '\0');
        for (quint32 id = 0; id < 6; ++id) {
            for (int index = 0; index <= 16; ++index) {
                if (index == 1) {
                    continue;
                }
                QByteArray incoming = packet(index, 0x8005, retained);
                qToBigEndian<quint32>(0x08000000u + id,
                    reinterpret_cast<uchar*>(incoming.data()) + 4);
                VitaSequenceLossLogTestAccess::feed(stream, incoming, 1);
            }
        }
        constexpr qsizetype kBudget = 4 * 1024 * 1024;
        check(VitaSequenceLossLogTestAccess::queuedBytes(stream) <= kBudget
                  && VitaSequenceLossLogTestAccess::queuedBytes(stream) > kBudget - 60028,
              "unrelated gapped payloads reach but never exceed the global queue budget");
        const int before = frames;
        VitaSequenceLossLogTestAccess::feed(stream, packet(1, 0x03e3, payload), 2);
        check(frames == before + payload.size() / 8,
              "a full reorder budget cannot reject in-order speaker audio");
        stream.clearRegisteredStreams();
        check(VitaSequenceLossLogTestAccess::queuedBytes(stream) == 0,
              "retirement releases all globally budgeted payloads");
    }
    {
        PanadapterStream stream;
        constexpr int capacity = VitaSequenceLossLogTestAccess::streamCapacity();
        for (quint32 id = 0; id < static_cast<quint32>(capacity + 2); ++id) {
            QByteArray incoming = packet(0, 0x8002, QByteArray(4, '\0'));
            qToBigEndian<quint32>(id, reinterpret_cast<uchar*>(incoming.data()) + 4);
            VitaSequenceLossLogTestAccess::feed(stream, incoming, 0);
        }
        check(VitaSequenceLossLogTestAccess::trackedStreams(stream) == capacity
                  && VitaSequenceLossLogTestAccess::pendingStreams(stream) == 0,
              "bounded in-order streams never enter the reorder timer work set");
        VitaSequenceLossLogTestAccess::feed(stream, packet(0, 0x0123, pcm(0, false)), 0);
        VitaSequenceLossLogTestAccess::feed(stream, packet(2, 0x0123, pcm(2, false)), 1);
        check(VitaSequenceLossLogTestAccess::pendingStreams(stream) == 1,
              "only the one unresolved window needs timer work");
        VitaSequenceLossLogTestAccess::flush(stream, 31);
        check(VitaSequenceLossLogTestAccess::pendingStreams(stream) == 0
                  && stream.categoryStats(PanadapterStream::CatAudio).errors == 1,
              "expiry removes pending membership while resolving the real gap");
        VitaSequenceLossLogTestAccess::feed(stream, packet(4, 0x0123, pcm(4, false)), 32);
        stream.restartStreamSequence(kStream);
        check(VitaSequenceLossLogTestAccess::pendingStreams(stream) == 0,
              "stream restart removes pending timer membership");
    }
    for (quint16 pcc : {quint16{0x8003}, quint16{0x8004}}) {
        for (int scenario = 0; scenario < 3; ++scenario) {
            QStringList summaries;
            static QStringList* capture = nullptr;
            capture = &summaries;
            const QtMessageHandler previous = qInstallMessageHandler(
                [](QtMsgType, const QMessageLogContext&, const QString& text) {
                    if (text.startsWith(QStringLiteral("PerfSummary"))) {
                        capture->append(text);
                    }
                });
            QLoggingCategory::setFilterRules(QStringLiteral("aether.perf.debug=true"));
            PerfTelemetry::setClockOverrideForTest(5'000'000'000LL);
            PerfTelemetry::instance().resetForTest();
            PanadapterStream stream;
            const auto display = [&](int index, qint64 now) {
                QByteArray payload(pcc == 0x8003 ? 12 : 36, '\0');
                qToBigEndian<quint32>(index,
                    reinterpret_cast<uchar*>(payload.data()) + (pcc == 0x8003 ? 8 : 24));
                VitaSequenceLossLogTestAccess::feed(stream, packet(index, pcc, payload), now);
            };
            display(0, 0);
            if (scenario == 2) {
                display(2, 1);
                display(1, 2);
            } else {
                display(3, 1);
                if (scenario == 0) {
                    VitaSequenceLossLogTestAccess::flush(stream, 31);
                }
                display(4, 31);
            }
            PerfTelemetry::setClockOverrideForTest(6'100'000'000LL);
            PerfTelemetry::instance().recordPanFrame();
            const QString field = pcc == 0x8003 ? QStringLiteral("fftLossPct=")
                                               : QStringLiteral("wfLossPct=");
            check(summaries.size() == 1 && summaries[0].contains(
                      field + (scenario == 2 ? QStringLiteral("0.00") : QStringLiteral("40.00"))),
                  "resolved display loss reaches telemetry once without inventing arrivals");
            qInstallMessageHandler(previous);
            capture = nullptr;
            QLoggingCategory::setFilterRules(QStringLiteral("aether.perf.debug=false"));
            PerfTelemetry::setClockOverrideForTest(0);
            PerfTelemetry::instance().resetForTest();
        }
    }
    std::printf("vita_rx_reorder_audio: %d failures\n", failures);
#ifdef HAVE_OPUS
    {
        // Two live Opus streams keep separate decoder history: interleaving
        // them decodes each exactly as it decodes alone.
        OpusCodec encoderA;
        OpusCodec encoderB;
        std::vector<QByteArray> streamA;
        std::vector<QByteArray> streamB;
        for (int i = 0; i < 40; ++i) {
            for (int which = 0; which < 2; ++which) {
                QByteArray tone(240 * 2 * sizeof(qint16), Qt::Uninitialized);
                auto* dst = reinterpret_cast<qint16*>(tone.data());
                for (int n = 0; n < 240; ++n) {
                    const double rate = which ? 0.071 : 0.13;
                    dst[2 * n] = dst[2 * n + 1] =
                        static_cast<qint16>(7000 * std::sin((i * 240 + n) * rate));
                }
                QByteArray datagram = packet(i, 0x8005,
                    (which ? encoderB : encoderA).encode(tone));
                qToBigEndian<quint32>(kStream + which, reinterpret_cast<uchar*>(datagram.data()) + 4);
                (which ? streamB : streamA).push_back(datagram);
            }
        }
        const auto decode = [](const std::vector<const QByteArray*>& order) {
            PanadapterStream stream;
            std::vector<QVector<float>> frames;
            QObject::connect(&stream, &PanadapterStream::pcmFrameReady,
                [&frames](const PcmFrame& frame) { frames.push_back(frame.samples()); });
            qint64 nowMs = 0;
            for (const QByteArray* datagram : order) {
                VitaSequenceLossLogTestAccess::feed(stream, *datagram, nowMs++);
            }
            VitaSequenceLossLogTestAccess::flush(stream, 100000);
            return frames;
        };
        std::vector<const QByteArray*> onlyA, onlyB, interleaved;
        for (int i = 0; i < 40; ++i) {
            onlyA.push_back(&streamA[i]);
            onlyB.push_back(&streamB[i]);
            interleaved.push_back(&streamA[i]);
            interleaved.push_back(&streamB[i]);
        }
        const auto aloneA = decode(onlyA);
        const auto aloneB = decode(onlyB);
        const auto mixed = decode(interleaved);
        bool same = aloneA.size() == 40 && aloneB.size() == 40 && mixed.size() == 80;
        for (int i = 0; same && i < 40; ++i) {
            same = mixed[2 * i] == aloneA[i] && mixed[2 * i + 1] == aloneB[i];
        }
        check(same, "interleaved Opus streams decode exactly as each stream alone");
    }
#endif
    return failures == 0 ? 0 : 1;
}
