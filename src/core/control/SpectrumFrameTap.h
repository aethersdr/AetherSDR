#pragma once

// aetherd data plane, first slice (RFC #3849 step 5, #7276 step 1): one
// subscriber's spectrum frames, latest-frame-wins, and their binary encoding.
// QtCore only: no socket, no model, no backend. The feed is RadioModel's
// family-neutral panFeedSpectrumReady (streamId, dBm bins, emittedNs, decode
// scale); the transport and the subscribe verb are not part of this slice.

#include "core/SpectrumDecodeScale.h"
#include "core/control/ControlProtocolCodec.h"

#include <QByteArray>
#include <QHash>
#include <QVector>

#include <optional>

namespace AetherSDR::control {

struct DataPlaneSpectrumFrame {
    quint32 streamId = 0;
    quint64 sequence = 0;   // per stream, starts at 1, counts offered frames
    qint64 emittedNs = 0;   // producer's monotonic stamp, carried unchanged
    // The range the bins were encoded with, carried unchanged: a renderer
    // rebases frames still in the old range after a dBm-range change.
    // Empty (generation 0) for absolute-level bins.
    SpectrumDecodeScale decodeScale;
    QVector<float> binsDbm;
};

// One subscriber's pending spectrum: at most one frame per stream. A slow
// reader loses frames, never stalls the producer (design §4.2 backpressure).
// Owner thread only; it takes no lock.
class SpectrumFrameTap final {
public:
    static constexpr int kMaxStreams = 64;

    // False when refused: no bins, more than SpectrumFrameCodec::kMaxBins, or a
    // new stream beyond kMaxStreams. A refused frame changes nothing.
    bool offer(quint32 streamId, const QVector<float>& binsDbm, qint64 emittedNs,
               const SpectrumDecodeScale& decodeScale = {});

    // The pending frame for the stream, consumed. Empty when none is pending.
    [[nodiscard]] std::optional<DataPlaneSpectrumFrame> take(quint32 streamId);

    // Frames replaced before they were taken, per stream.
    [[nodiscard]] quint64 overwritten(quint32 streamId) const;
    [[nodiscard]] bool pending(quint32 streamId) const;
    [[nodiscard]] int streamCount() const { return static_cast<int>(m_streams.size()); }

    // Stream closed (its pan is gone): its pending frame, counter and sequence
    // are dropped, and its slot under kMaxStreams is free again.
    void remove(quint32 streamId) { m_streams.remove(streamId); }

    // Session end: pending frames, counters and sequences are dropped.
    void clear() { m_streams.clear(); }

private:
    struct Stream {
        std::optional<DataPlaneSpectrumFrame> frame;
        quint64 nextSequence = 1;
        quint64 overwritten = 0;
    };
    QHash<quint32, Stream> m_streams;
};

// Proposed binary frame, version 1, little-endian:
//   0  char[4] magic "AESP"     4  u8 version (1)    5  u8 kind (1 = spectrum)
//   6  u16 reserved (0)         8  u32 streamId     12  u64 sequence
//  20  i64 emittedNs           28  u32 binCount     32  f32 decode minDbm
//  36  f32 decode maxDbm       40  u64 decode generation (0 = no scale)
//  48  f32 bins[binCount]
// One frame is at most the control codec's message cap.
class SpectrumFrameCodec final {
public:
    static constexpr int kHeaderBytes = 48;
    static constexpr quint8 kVersion = 1;
    static constexpr quint8 kKindSpectrum = 1;
    static constexpr qsizetype kMaxBins =
        (ProtocolLimits::kMaxMessageBytes - kHeaderBytes) / static_cast<qsizetype>(sizeof(float));

    [[nodiscard]] static QByteArray encode(const DataPlaneSpectrumFrame& frame);
    [[nodiscard]] static std::optional<DataPlaneSpectrumFrame> decode(const QByteArray& bytes);
};

} // namespace AetherSDR::control
