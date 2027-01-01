#pragma once

#include "core/SpectrumDecodeScale.h"
#include <QDateTime>
#include <QMetaType>
#include <QSet>
#include <QVector>
#include <QString>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>

namespace AetherSDR {

inline qint64 receiveMonotonicNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct ReceiveReceipt {
    qint64 monotonicNs = 0;
    qint64 utcMs = 0;
    static ReceiveReceipt now() { return {receiveMonotonicNs(), QDateTime::currentMSecsSinceEpoch()}; }
};

// A lease owns no worker or radio. Revocation also reaches frames already
// detached from the buffer and consumers retaining a frame across callbacks.
struct ReceiveDataEpoch {
    std::atomic<bool> active{true};
    std::shared_ptr<const ReceiveDataEpoch> session;
    bool current() const
    {
        return active.load(std::memory_order_acquire) && (!session || session->current());
    }
};
using ReceiveDataLease = std::shared_ptr<const ReceiveDataEpoch>;

struct ReceivePanMapping {
    QString id;
    qint64 centerHz = 0;
    qint64 bandwidthHz = 0;
    int height = 0;
    bool coherent = false;
    bool hasBlack = false;
    quint64 ordinal = 0;
    std::shared_ptr<quint64> presented{};
};

struct ReceiveSpectrumFrame {
    quint32 streamId = 0;
    QVector<float> binsDbm;
    SpectrumDecodeScale decodeScale;
    qint64 emittedNs = 0;
    ReceiveReceipt receipt;
    ReceiveDataLease lease;
    ReceivePanMapping mapping{};
    bool current() const { return lease && lease->current(); }
};

struct ReceiveWaterfallRow {
    quint32 streamId = 0;
    QVector<float> intensity;
    double lowMhz = 0;
    double highMhz = 0;
    quint32 timecode = 0;
    quint32 autoBlack = 0;
    qint64 emittedNs = 0;
    ReceiveReceipt receipt;
    ReceiveDataLease lease;
    ReceivePanMapping mapping{};
    bool current() const { return lease && lease->current(); }
};

struct ReceiveMeterSample {
    quint16 id = 0;
    float value = 0;
    ReceiveDataLease definition;
};
struct ReceiveMeterBatch {
    QVector<ReceiveMeterSample> samples;
    ReceiveReceipt receipt;
    ReceiveDataLease lease;
    bool current() const { return lease && lease->current(); }
};

// These categories describe received traffic, not application delivery loss.
struct ReceiveStreamStats {
    enum Category { Audio, Spectrum, Waterfall, Meter, Dax, Count };
    struct Counters {
        qint64 bytes = 0;
        int packets = 0;
        int errors = 0; // Missing packets; DAX retains sequence-break events.
        int late = 0;
        int reordered = 0;
        int breaks = 0; // Resolved gaps, independent of their missing-packet counts.

        qint64 expectedPackets(Category category) const
        {
            return qint64(packets) + (category == Dax ? 0 : errors);
        }
        double lossPercent(Category category) const
        {
            const qint64 expected = expectedPackets(category);
            return expected > 0 ? errors * 100.0 / expected : 0.0;
        }
    };
};

struct ReceiveDeliveryStats {
    quint64 spectrumReplaced = 0;
    quint64 waterfallDropped = 0;
    quint64 meterBatchesDropped = 0;
    quint64 rejected = 0;
    qsizetype queuedBytes = 0;
    qsizetype peakQueuedBytes = 0;
};

// A pan and its waterfall have independent ownership and lifetimes.
struct ReceiveDisplays {
    QSet<quint32> pans;
    QSet<quint32> waterfalls;
};

struct ReceiveStreamDiagnostics {
    struct Orphan {
        quint32 streamId;
        bool waterfall;
        quint64 packets;
        qint64 ageMs;
    };
    ReceiveDisplays registered;
    QVector<Orphan> orphans;
    int kernelReceiveBufferBytes = 0; // Raw kernel value, before platform normalization.
};

struct AudioStreamDiagnostics {
    quint32 streamId{0};
    quint16 packetClassCode{0};
    qint64 packets{0};
    qint64 frames{0};
    int sequenceErrors{0};
    int latePackets{0};
    int lastGapMs{0};
    int maxGapMs{0};
    double expectedPacketMs{0.0};
    double feedRateHz{0.0};
    double deficitMs{0.0};
    qint64 lastPacketAgeMs{0};
};

struct ReceiveTelemetry {
    ReceiveDataLease lease;
    ReceiveReceipt receipt;
    qint64 rxBytes = 0;
    qint64 txBytes = 0;
    int packets = 0;
    int errors = 0;
    int breaks = 0; // Gap events, independent of the number of missing packets.
    int gapMs = 0;
    int gapMaxMs = 0;
    int jitterMs = 0;
    bool firstPacketSeen = false;
    QString localEndpoint;
    std::array<ReceiveStreamStats::Counters, ReceiveStreamStats::Count> categories{};
    ReceiveDeliveryStats delivery;
    bool current() const { return lease && lease->current(); }
};

} // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::ReceiveSpectrumFrame)
Q_DECLARE_METATYPE(AetherSDR::ReceiveWaterfallRow)
Q_DECLARE_METATYPE(AetherSDR::ReceiveMeterBatch)
Q_DECLARE_METATYPE(AetherSDR::ReceiveTelemetry)
Q_DECLARE_METATYPE(AetherSDR::ReceiveDisplays)
Q_DECLARE_METATYPE(AetherSDR::ReceiveStreamDiagnostics)
