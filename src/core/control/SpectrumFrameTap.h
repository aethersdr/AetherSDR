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
    // new stream beyond kMaxStreams. A refused frame changes no stream; a
    // refusal for the stream cap is counted in streamCapRefusals().
    bool offer(quint32 streamId, const QVector<float>& binsDbm, qint64 emittedNs,
               const SpectrumDecodeScale& decodeScale = {});

    // Frames refused because they would have opened a stream beyond
    // kMaxStreams, since construction or the last clear(). Tells a capped
    // stream from an idle one, which overwritten() and pending() cannot.
    [[nodiscard]] quint64 streamCapRefusals() const { return m_streamCapRefusals; }

    // The pending frame for the stream, consumed. Empty when none is pending.
    [[nodiscard]] std::optional<DataPlaneSpectrumFrame> take(quint32 streamId);

    // Frames replaced before they were taken, per stream.
    [[nodiscard]] quint64 overwritten(quint32 streamId) const;
    [[nodiscard]] bool pending(quint32 streamId) const;
    [[nodiscard]] int streamCount() const { return static_cast<int>(m_streams.size()); }

    // Stream closed (its pan is gone): its pending frame, counter and sequence
    // are dropped, and its slot under kMaxStreams is free again. An id that
    // comes back restarts at sequence 1 (Flex reuses pan stream ids), so the
    // frame alone cannot tell a reopened stream from a reset or a reorder; the
    // transport must carry that (a stream-closed event, or a per-id epoch).
    void remove(quint32 streamId) { m_streams.remove(streamId); }

    // Session end: pending frames, counters and sequences are dropped.
    void clear()
    {
        m_streams.clear();
        m_streamCapRefusals = 0;
    }

private:
    struct Stream {
        std::optional<DataPlaneSpectrumFrame> frame;
        quint64 nextSequence = 1;
        quint64 overwritten = 0;
    };
    QHash<quint32, Stream> m_streams;
    quint64 m_streamCapRefusals = 0;
};

// Proposed binary frame, version 1, little-endian, every field naturally
// aligned (a zero-copy or BigInt64Array reader needs it):
//   0  char[4] magic "AESP"     4  u8 version (1)    5  u8 kind (1 = spectrum)
//   6  u16 reserved (0)         8  u32 streamId     12  u32 binCount
//  16  u64 sequence            24  i64 emittedNs    32  u64 decode generation (0 = no scale)
//  40  f32 decode minDbm       44  f32 decode maxDbm
//  48  f32 bins[binCount]
// A decoder refuses any other magic, version or kind, a non-zero reserved, a
// binCount of 0 or above kMaxBins, and a length other than 48 + 4 * binCount.
//
// Bins: IEEE 754 binary32, carried bit for bit. NaN and +/-inf are legal and
// are not normalised; a reader that draws them treats a NaN bin as "no data"
// and an infinite one as clipped to its display range.
//
// Decode scale: it means something only when SpectrumDecodeScale::valid()
// holds (generation non-zero and a plausible finite range). Otherwise the bins
// are absolute dBm and min and max are ignored. "No scale" is generation 0;
// encode() writes min and max as given, so a reader keys on generation alone.
//
// emittedNs: PerfTelemetry::nowNs() of the producing engine, a steady clock
// counted from that process's start. Only differences between frames of one
// engine session mean anything; it is not comparable across hosts or restarts.
//
// Transport: the header carries no length, so a frame delimits itself only as
// v1 kind 1, and needs a message-framed transport (one frame per WebSocket
// binary message). A byte stream cannot skip an unknown kind, and the
// newline-delimited local control socket cannot carry it, since bin bytes
// include 0x0A.
//
// Size: one frame is at most ProtocolLimits::kMaxMessageBytes (256 KiB), the
// control codec's message cap that the welcome advertises as maxMessageBytes,
// so kMaxBins is 65,524. That bound is part of v1: changing the constant
// changes it, and needs a version bump. FlexReceiveData::kMaxBins is 65,535, so
// a producer may emit up to 11 bins more than v1 carries; offer() refuses such
// a frame and returns false, and the caller decimates it or drops it.
class SpectrumFrameCodec final {
public:
    static constexpr int kOffsetReserved = 6;
    static constexpr int kOffsetStreamId = 8;
    static constexpr int kOffsetBinCount = 12;
    static constexpr int kOffsetSequence = 16;
    static constexpr int kOffsetEmittedNs = 24;
    static constexpr int kOffsetGeneration = 32;
    static constexpr int kOffsetMinDbm = 40;
    static constexpr int kOffsetMaxDbm = 44;
    static constexpr int kHeaderBytes = 48;
    static constexpr quint8 kVersion = 1;
    static constexpr quint8 kKindSpectrum = 1;
    static constexpr qsizetype kMaxBins =
        (ProtocolLimits::kMaxMessageBytes - kHeaderBytes) / static_cast<qsizetype>(sizeof(float));

    [[nodiscard]] static QByteArray encode(const DataPlaneSpectrumFrame& frame);
    [[nodiscard]] static std::optional<DataPlaneSpectrumFrame> decode(const QByteArray& bytes);
};

} // namespace AetherSDR::control
