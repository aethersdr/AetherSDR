#include "core/control/SpectrumFrameTap.h"

#include <QtEndian>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

using AetherSDR::SpectrumDecodeScale;
using AetherSDR::control::DataPlaneSpectrumFrame;
using AetherSDR::control::SpectrumFrameCodec;
using AetherSDR::control::SpectrumFrameTap;

namespace {

bool check(bool condition, const char* message)
{
    if (condition) {
        return true;
    }
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

QVector<float> bins(int count, float base)
{
    QVector<float> v(count);
    for (int i = 0; i < count; ++i) {
        v[i] = base - static_cast<float>(i);
    }
    return v;
}

bool sameBits(const QVector<float>& a, const QVector<float>& b)
{
    return a.size() == b.size()
        && std::memcmp(a.constData(), b.constData(), static_cast<size_t>(a.size()) * sizeof(float)) == 0;
}

bool testLatestFrameWins()
{
    SpectrumFrameTap tap;
    bool ok = check(tap.offer(7, bins(1024, -100), 1), "first frame admitted")
        && check(tap.offer(7, bins(1024, -90), 2), "second frame admitted")
        && check(tap.offer(7, bins(1024, -80), 3), "third frame admitted");
    const auto frame = tap.take(7);
    return ok && check(frame.has_value(), "a frame is pending")
        && check(frame->sequence == 3, "the newest frame is the one taken")
        && check(frame->emittedNs == 3, "emittedNs is carried unchanged")
        && check(sameBits(frame->binsDbm, bins(1024, -80)), "bins are the newest frame's")
        && check(tap.overwritten(7) == 2, "two frames were replaced unread")
        && check(!tap.take(7).has_value(), "take consumes the frame");
}

bool testSequenceShowsDrops()
{
    SpectrumFrameTap tap;
    tap.offer(1, bins(8, 0), 10);
    const auto first = tap.take(1);
    tap.offer(1, bins(8, 0), 11);
    tap.offer(1, bins(8, 0), 12);
    const auto second = tap.take(1);
    return check(first && first->sequence == 1, "sequence starts at 1")
        && check(second && second->sequence == 3, "a reader sees the gap the dropped frame left")
        && check(tap.overwritten(1) == 1, "one frame was replaced");
}

bool testStreamsAreIndependent()
{
    SpectrumFrameTap tap;
    tap.offer(1, bins(4, -1), 1);
    tap.offer(2, bins(4, -2), 2);
    const auto two = tap.take(2);
    return check(two && two->streamId == 2 && two->binsDbm[0] == -2.0f, "stream 2 holds its own frame")
        && check(tap.pending(1), "taking stream 2 leaves stream 1 pending")
        && check(tap.overwritten(1) == 0 && tap.overwritten(2) == 0, "no cross-stream overwrite");
}

bool testDecodeScaleIsCarried()
{
    SpectrumFrameTap tap;
    tap.offer(3, bins(4, -60), 1, SpectrumDecodeScale{-130.0f, -40.0f, 7});
    tap.offer(3, bins(4, -50), 2, SpectrumDecodeScale{-120.0f, -30.0f, 8});
    const auto frame = tap.take(3);
    tap.offer(3, bins(4, -50), 3);
    const auto absolute = tap.take(3);
    return check(frame && frame->decodeScale.minDbm == -120.0f && frame->decodeScale.maxDbm == -30.0f
                     && frame->decodeScale.generation == 8,
                 "the newest frame's decode scale is the one taken")
        && check(absolute && absolute->decodeScale.generation == 0,
                 "a frame offered without a scale carries none");
}

bool testRemovedStreamFreesItsSlot()
{
    SpectrumFrameTap tap;
    // 65 distinct streams in one session, never more than kMaxStreams open.
    bool ok = true;
    for (quint32 id = 1; id <= SpectrumFrameTap::kMaxStreams; ++id) {
        ok = ok && tap.offer(id, bins(2, 0), 1);
    }
    ok = check(ok, "streams fill to the cap")
        && check(tap.streamCapRefusals() == 0, "no refusal while under the cap")
        && check(!tap.offer(65, bins(2, 0), 1), "a 65th open stream is refused")
        && check(tap.streamCapRefusals() == 1, "the 65th stream's refusal is counted");
    tap.offer(1, bins(2, 0), 2);
    tap.offer(1, bins(2, 0), 3);
    tap.remove(1);
    ok = ok && check(tap.streamCount() == SpectrumFrameTap::kMaxStreams - 1, "remove frees a slot")
        && check(!tap.pending(1) && tap.overwritten(1) == 0, "remove drops the stream's frame and counter")
        && check(tap.offer(65, bins(2, 0), 4), "a 65th distinct stream is admitted after a removal")
        && check(tap.streamCapRefusals() == 1, "an admitted frame adds no refusal")
        && check(tap.pending(2), "remove leaves the other streams pending");
    tap.remove(65);
    ok = ok && check(tap.offer(1, bins(2, 0), 5), "a removed stream id can come back");
    const auto back = tap.take(1);
    return ok && check(back && back->sequence == 1, "a stream that comes back starts its sequence again");
}

bool testRefusalsChangeNothing()
{
    SpectrumFrameTap tap;
    bool ok = check(!tap.offer(1, {}, 1), "an empty frame is refused")
        && check(tap.streamCount() == 0, "a refused frame creates no stream")
        && check(!tap.offer(1, QVector<float>(static_cast<int>(SpectrumFrameCodec::kMaxBins) + 1), 1),
                 "a frame above the bin cap is refused")
        && check(tap.streamCapRefusals() == 0, "a bin-count refusal is not a stream-cap refusal")
        && check(tap.offer(1, QVector<float>(static_cast<int>(SpectrumFrameCodec::kMaxBins)), 1),
                 "a frame at the bin cap is admitted");
    for (quint32 id = 2; id <= SpectrumFrameTap::kMaxStreams; ++id) {
        tap.offer(id, bins(2, 0), 1);
    }
    ok = ok && check(tap.streamCount() == SpectrumFrameTap::kMaxStreams, "streams fill to the cap")
        && check(!tap.offer(1000, bins(2, 0), 1), "a new stream beyond the cap is refused")
        && check(tap.offer(1, bins(2, 0), 2), "an existing stream is still admitted at the cap");
    ok = ok && check(tap.streamCapRefusals() == 1, "the refused new stream is counted");
    tap.clear();
    return ok && check(tap.streamCount() == 0 && !tap.pending(1), "clear drops every stream")
        && check(tap.streamCapRefusals() == 0, "clear resets the refusal count");
}

bool testCodecRoundTripIsBitExact()
{
    DataPlaneSpectrumFrame frame;
    frame.streamId = 0x40000001u;
    frame.sequence = 0x0102030405060708ull;
    frame.emittedNs = -5;
    frame.decodeScale = {-150.25f, 10.5f, 0xfedcba9876543210ull};
    frame.binsDbm = {-120.5f, 0.0f, -0.0f, std::numeric_limits<float>::infinity() * -1.0f,
                     std::numeric_limits<float>::denorm_min(), 3.0e38f};
    const QByteArray wire = SpectrumFrameCodec::encode(frame);
    const auto back = SpectrumFrameCodec::decode(wire);
    return check(wire.size() == SpectrumFrameCodec::kHeaderBytes + 6 * 4, "size is header plus 4 bytes per bin")
        && check(back.has_value(), "the encoded frame decodes")
        && check(back->streamId == frame.streamId && back->sequence == frame.sequence
                     && back->emittedNs == frame.emittedNs, "header fields round-trip")
        && check(back->decodeScale.minDbm == frame.decodeScale.minDbm
                     && back->decodeScale.maxDbm == frame.decodeScale.maxDbm
                     && back->decodeScale.generation == frame.decodeScale.generation,
                 "the decode scale round-trips")
        && check(sameBits(back->binsDbm, frame.binsDbm), "bins round-trip bit for bit");
}

bool testCodecWireIsLittleEndian()
{
    DataPlaneSpectrumFrame frame;
    frame.streamId = 0x11223344u;
    frame.sequence = 1;
    frame.emittedNs = 2;
    frame.decodeScale = {-130.0f, -40.0f, 0x0102030405060708ull};   // 0xc3020000, 0xc2200000
    frame.binsDbm = {1.0f};   // 0x3f800000
    const QByteArray w = SpectrumFrameCodec::encode(frame);
    const unsigned char expected[] = {
        'A', 'E', 'S', 'P', 1, 1, 0, 0,   //  0 magic, version, kind, reserved
        0x44, 0x33, 0x22, 0x11,           //  8 streamId
        1, 0, 0, 0,                       // 12 binCount
        1, 0, 0, 0, 0, 0, 0, 0,           // 16 sequence
        2, 0, 0, 0, 0, 0, 0, 0,           // 24 emittedNs
        8, 7, 6, 5, 4, 3, 2, 1,           // 32 decode generation
        0x00, 0x00, 0x02, 0xc3,           // 40 decode minDbm
        0x00, 0x00, 0x20, 0xc2,           // 44 decode maxDbm
        0x00, 0x00, 0x80, 0x3f};          // 48 bins
    return check(w.size() == static_cast<qsizetype>(sizeof(expected))
                     && std::memcmp(w.constData(), expected, sizeof(expected)) == 0,
                 "the wire bytes are the documented little-endian layout");
}

bool testCodecFieldsAreNaturallyAligned()
{
    using C = SpectrumFrameCodec;
    return check(C::kOffsetSequence % 8 == 0 && C::kOffsetEmittedNs % 8 == 0
                     && C::kOffsetGeneration % 8 == 0,
                 "the 64-bit fields sit at 8-byte-aligned offsets")
        && check(C::kOffsetStreamId % 4 == 0 && C::kOffsetBinCount % 4 == 0
                     && C::kOffsetMinDbm % 4 == 0 && C::kOffsetMaxDbm % 4 == 0
                     && C::kHeaderBytes % 8 == 0 && C::kOffsetReserved % 2 == 0,
                 "the 32-bit fields, the bins and the reserved u16 are aligned");
}

bool testCodecRejectsMalformed()
{
    DataPlaneSpectrumFrame frame;
    frame.binsDbm = bins(16, -50);
    const QByteArray good = SpectrumFrameCodec::encode(frame);
    QByteArray badMagic = good;  badMagic[0] = 'X';
    QByteArray badVersion = good; badVersion[4] = 2;
    QByteArray badKind = good;   badKind[5] = 2;
    QByteArray badReserved = good; badReserved[6] = 1;
    QByteArray zeroBins = good;  std::memset(zeroBins.data() + SpectrumFrameCodec::kOffsetBinCount, 0, 4);
    QByteArray huge = good;      std::memset(huge.data() + SpectrumFrameCodec::kOffsetBinCount, 0xff, 4);
    // One bin past the cap with a payload that matches it: only the cap refuses these.
    DataPlaneSpectrumFrame atCap;
    atCap.binsDbm = QVector<float>(static_cast<int>(SpectrumFrameCodec::kMaxBins));
    const QByteArray atCapWire = SpectrumFrameCodec::encode(atCap);
    // Built from good's header, not from encode(): a broken encoder must not
    // shrink the buffer the bin count is written into.
    QByteArray overCap = good.left(SpectrumFrameCodec::kHeaderBytes)
        + QByteArray((SpectrumFrameCodec::kMaxBins + 1) * 4, '\0');
    qToLittleEndian<quint32>(static_cast<quint32>(SpectrumFrameCodec::kMaxBins) + 1,
                             overCap.data() + SpectrumFrameCodec::kOffsetBinCount);
    DataPlaneSpectrumFrame overCapFrame;
    overCapFrame.binsDbm = QVector<float>(static_cast<int>(SpectrumFrameCodec::kMaxBins) + 1);
    // A zero-bin claim whose length matches it: only the zero guard refuses this.
    QByteArray zeroConsistent = good.left(SpectrumFrameCodec::kHeaderBytes);
    std::memset(zeroConsistent.data() + SpectrumFrameCodec::kOffsetBinCount, 0, 4);
    return check(SpectrumFrameCodec::decode(good).has_value(), "the control frame decodes")
        && check(!SpectrumFrameCodec::decode(good.left(SpectrumFrameCodec::kHeaderBytes - 1)), "short header refused")
        && check(!SpectrumFrameCodec::decode(good.left(good.size() - 1)), "truncated bins refused")
        && check(!SpectrumFrameCodec::decode(good + QByteArray(4, '\0')), "trailing bytes refused")
        && check(!SpectrumFrameCodec::decode(badMagic), "wrong magic refused")
        && check(!SpectrumFrameCodec::decode(badVersion), "unknown version refused")
        && check(!SpectrumFrameCodec::decode(badKind), "unknown kind refused")
        && check(!SpectrumFrameCodec::decode(badReserved), "non-zero reserved refused")
        && check(!SpectrumFrameCodec::decode(zeroBins), "zero bins under a 16-bin payload refused")
        && check(!SpectrumFrameCodec::decode(huge), "bin count above the cap refused")
        && check(SpectrumFrameCodec::encode(DataPlaneSpectrumFrame{}).isEmpty(), "an empty frame does not encode")
        && check(!SpectrumFrameCodec::decode(overCap), "a consistent frame one bin over the cap is refused")
        && check(SpectrumFrameCodec::encode(overCapFrame).isEmpty(), "a frame one bin over the cap does not encode")
        && check(SpectrumFrameCodec::decode(atCapWire).has_value(), "a frame at the bin cap encodes and decodes")
        && check(!SpectrumFrameCodec::decode(zeroConsistent), "a consistent zero-bin frame is refused")
        && check(!SpectrumFrameCodec::decode(good.left(8)), "a header cut before its bin count is refused")
        && check(SpectrumFrameCodec::kHeaderBytes + SpectrumFrameCodec::kMaxBins * 4
                     <= AetherSDR::control::ProtocolLimits::kMaxMessageBytes,
                 "the largest frame fits the control message cap");
}

} // namespace

int main()
{
    const bool ok = testLatestFrameWins()
        & testSequenceShowsDrops()
        & testStreamsAreIndependent()
        & testDecodeScaleIsCarried()
        & testRemovedStreamFreesItsSlot()
        & testRefusalsChangeNothing()
        & testCodecRoundTripIsBitExact()
        & testCodecWireIsLittleEndian()
        & testCodecFieldsAreNaturallyAligned()
        & testCodecRejectsMalformed();
    std::printf(ok ? "control_spectrum_frame_tap_test: PASS\n" : "control_spectrum_frame_tap_test: FAIL\n");
    return ok ? 0 : 1;
}
