// Icom audio payload test. Pins the codec round trips, the refusal
// of codecs we cannot decode, and the unequal 1364 + 556 transmit split.
//
// Pure protocol: no sockets, no Qt, no hardware.

#include "core/backends/icom/IcomAudio.h"

#include <cmath>
#include <algorithm>
#include <limits>
#include <cstdio>
#include <vector>

using namespace AetherSDR::icom;

static int g_failures = 0;
static void check(bool cond, const char* what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

static void testCodecSupport()
{
    check(codecSupported(AudioCodec::Lpcm1ch16), "LPCM 1ch 16-bit is what we negotiate");
    check(codecSupported(AudioCodec::ULaw1ch8), "uLaw is available for constrained links");
    // Requesting a codec we cannot decode and then feeding the bytes through
    // the LPCM path produces FULL-SCALE NOISE into the operator's headphones.
    // Refusing at negotiation is the only safe behaviour.
    check(!codecSupported(AudioCodec::Opus1ch), "Opus is refused, not mis-decoded");
    check(!codecSupported(AudioCodec::Adpcm1ch), "ADPCM is refused, not mis-decoded");

    // And an unsupported codec yields NO samples rather than garbage.
    const std::vector<std::uint8_t> bytes(64, 0x7F);
    check(decodeAudio(AudioCodec::Opus1ch, bytes).empty(),
          "decoding an unsupported codec produces nothing, never noise");
}

static void testLpcm16RoundTrip()
{
    std::vector<float> in{0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 0.25f};
    auto bytes = encodeAudio(AudioCodec::Lpcm1ch16, in);
    check(bytes.size() == in.size() * 2, "16-bit is two bytes per sample");
    // Little-endian on the wire.
    check(bytes[0] == 0x00 && bytes[1] == 0x00, "silence encodes to zero");

    auto out = decodeAudio(AudioCodec::Lpcm1ch16, bytes);
    check(out.size() == in.size(), "sample count survives");
    for (std::size_t i = 0; i < in.size(); ++i)
        check(std::fabs(out[i] - in[i]) < 1e-4f, "LPCM16 round-trips within a quantum");

    // A truncated payload must drop the half sample, not synthesise one from
    // half a word — that would be a full-scale click.
    bytes.pop_back();
    auto truncated = decodeAudio(AudioCodec::Lpcm1ch16, bytes);
    check(truncated.size() == in.size() - 1, "an odd trailing byte is dropped");
}

static void testEightBitAndULaw()
{
    // 8-bit LPCM is UNSIGNED, centred on 128. Reading it as signed gives audio
    // inverted around the midpoint, which sounds like heavy distortion rather
    // than like a decode error — so it would get blamed on the radio.
    const std::vector<std::uint8_t> mid{128};
    check(std::fabs(decodeAudio(AudioCodec::Lpcm1ch8, mid)[0]) < 1e-6f,
          "8-bit LPCM is unsigned, centred on 128");
    const std::vector<std::uint8_t> top{255};
    check(decodeAudio(AudioCodec::Lpcm1ch8, top)[0] > 0.9f, "and 255 is full positive");

    std::vector<float> in{0.0f, 0.5f, -0.5f, 0.9f};
    auto encoded = encodeAudio(AudioCodec::ULaw1ch8, in);
    check(encoded.size() == in.size(), "uLaw is one byte per sample");
    auto out = decodeAudio(AudioCodec::ULaw1ch8, encoded);
    for (std::size_t i = 0; i < in.size(); ++i)
        check(std::fabs(out[i] - in[i]) < 0.05f, "uLaw round-trips within its own precision");
}

static void testTxSplit()
{
    TxPacketizer tx;
    check(tx.takeFrame().empty(), "nothing to send before any audio arrives");

    // A short submission must NOT produce a short frame — the radio's jitter
    // buffer reads one as a discontinuity.
    tx.submit(std::vector<float>(100, 0.1f));
    check(tx.takeFrame().empty(), "a partial frame is held, not sent short");

    // 960 samples == 1920 bytes == exactly one 20 ms frame at 48 kHz mono s16.
    TxPacketizer full;
    full.submit(std::vector<float>(960, 0.25f));
    auto chunks = full.takeFrame();
    check(chunks.size() == 2, "a 20 ms frame is split across TWO packets");
    check(chunks[0].bytes.size() == kAudioSplitLarge, "the first is 1364 bytes");
    check(chunks[1].bytes.size() == kAudioSplitSmall, "the second is 556 bytes");
    check(chunks[0].bytes.size() + chunks[1].bytes.size() == kAudioFrameBytes,
          "and together they are exactly 1920 bytes");
    check(full.pendingBytes() == 0, "the frame is consumed");
    check(full.takeFrame().empty(), "and not re-emitted");

    // The split is UNEQUAL, so the two packets do not represent 10 ms each —
    // they carry 14.2 ms and 5.8 ms. Anything deriving timing from packet size
    // will drift, which is why nothing here timestamps.
    check(kAudioSplitLarge != kAudioSplitSmall, "the split is deliberately unequal");
}

static void testTxOverflowAndFlush()
{
    TxPacketizer tx;
    // Far more than the cap. Overflow must drop the OLDEST: on transmit the
    // freshest audio is the one that matters, and keeping a backlog just means
    // the operator's voice arrives late and keeps getting later.
    tx.submit(std::vector<float>(40000, 0.5f));
    check(tx.pendingBytes() <= TxPacketizer::kMaxPendingBytes, "the queue is capped");

    // Flush on unkey: whatever is queued belongs to the transmission that ended.
    tx.flush();
    check(tx.pendingBytes() == 0, "flush discards everything pending");
    check(tx.takeFrame().empty(), "and nothing is emitted afterwards");

    // Overflow with an odd sample count must still drop whole frame/sample
    // boundaries so 16-bit PCM samples are never byte-shifted.
    TxPacketizer aligned;
    std::vector<float> wave(12001, 0.5f);  // 24002 bytes > 24000 cap
    std::fill_n(wave.begin(), kAudioFrameBytes / sizeof(std::int16_t), -0.25f);
    aligned.submit(wave);
    check(aligned.droppedBytes() == kAudioFrameBytes && aligned.pendingBytes() == 24002 - kAudioFrameBytes,
          "two bytes of overflow evict exactly the oldest complete frame");
    check(aligned.pendingBytes() <= TxPacketizer::kMaxPendingBytes
              && (aligned.pendingBytes() % 2) == 0,
          "overflow preserves 16-bit sample alignment");
    const auto alignedChunks = aligned.takeFrame();
    check(alignedChunks.size() == 2, "post-overflow frame is complete");
    if (alignedChunks.size() == 2) {
        const auto decoded = decodeAudio(AudioCodec::Lpcm1ch16, alignedChunks[0].bytes);
        check(!decoded.empty() && std::fabs(decoded.front() - 0.5f) < 1e-3f
                  && std::fabs(decoded.back() - 0.5f) < 1e-3f,
              "overflow trimming does not corrupt 16-bit sample byte alignment");
    }
}

static void testTxTailPadding()
{
    TxPacketizer tx;
    tx.submit(std::vector<float>(100, 0.25f));
    const std::size_t padded = tx.padToFrame();
    check(padded == kAudioFrameBytes - 200,
          "tail padding fills the partial LPCM16 frame");
    check(tx.pendingBytes() == kAudioFrameBytes,
          "tail padding leaves exactly one complete frame");

    const auto chunks = tx.takeFrame();
    check(chunks.size() == 2, "the padded tail is transportable");
    check(tx.padToFrame() == 0, "an aligned empty queue needs no padding");

    TxPacketizer pcm8(AudioCodec::Lpcm1ch8);
    pcm8.submit(std::vector<float>(1, 0.0f));
    check(pcm8.padToFrame() == kAudioFrameBytes - 1,
          "8-bit tail padding uses byte-sized samples");
    const auto pcm8Chunks = pcm8.takeFrame();
    check(!pcm8Chunks.empty()
              && pcm8Chunks.front().bytes.front() == 0x80
              && pcm8Chunks.back().bytes.back() == 0x80,
          "8-bit tail padding is midpoint silence");

    // Near the cap, padding must NOT evict: the oldest frame is unsent audio
    // of the same packet, and a 20 ms hole there is an FCS failure by another
    // route. The cap bounds a continuous producer's latency; a finite stream's
    // final partial frame may exceed it by less than one frame.
    TxPacketizer nearCap;
    const std::size_t capSamples = TxPacketizer::kMaxPendingBytes / sizeof(std::int16_t);
    nearCap.submit(std::vector<float>(capSamples - 50, 0.25f));
    const std::size_t pendingBefore = nearCap.pendingBytes();
    const std::size_t padAtCap = nearCap.padToFrame();
    check(padAtCap > 0, "a near-cap partial frame is still padded");
    check(nearCap.pendingBytes() == pendingBefore + padAtCap,
          "padding at the cap appends without evicting any pending frame");
    check(nearCap.pendingBytes() % kAudioFrameBytes == 0,
          "and leaves the queue frame-aligned");
    check(nearCap.pendingBytes() < TxPacketizer::kMaxPendingBytes + kAudioFrameBytes,
          "overshooting the cap is bounded by one frame");
}

static void testTxLowLatencyCapAndTrim()
{
    check(TxPacketizer::kMaxPendingBytes == 24000, "default modem TX cap remains 250 ms (24000 B)");
    check(TxPacketizer::kLiveVoiceMaxPendingBytes == 4 * kAudioFrameBytes,
          "live-voice TX cap is 80 ms (4 x 20 ms frames = 7680 B)");
    check(TxPacketizer::kLiveVoiceTrimTargetBytes == 2 * kAudioFrameBytes,
          "live-voice trim target is 40 ms (2 x 20 ms frames = 3840 B)");

    const auto makeFrame = [](float amplitude) {
        return std::vector<float>(kAudioFrameBytes / sizeof(std::int16_t), amplitude);
    };
    const auto firstSampleOf = [](const std::vector<TxPacketizer::Chunk>& chunks) -> float {
        if (chunks.empty()) {
            return -99.0f;
        }
        const auto decoded = decodeAudio(AudioCodec::Lpcm1ch16, chunks.front().bytes);
        return decoded.empty() ? -99.0f : decoded.front();
    };

    // 1. Default 250 ms modem mode retains a 10-frame (200 ms) burst with 0 drops.
    {
        TxPacketizer modem;
        for (int i = 1; i <= 10; ++i) {
            modem.submit(makeFrame(static_cast<float>(i) * 0.08f));
        }
        check(modem.pendingBytes() == 10 * kAudioFrameBytes
                  && modem.droppedFrames() == 0 && modem.droppedBytes() == 0,
              "default 250 ms modem mode retains a full 200 ms burst without dropping");
        for (int i = 1; i <= 10; ++i) {
            const auto chunks = modem.takeFrame();
            check(std::fabs(firstSampleOf(chunks) - static_cast<float>(i) * 0.08f) < 1e-3f,
                  "modem burst frames drain in original FIFO order");
        }
    }

    // 2. Live-voice 80 ms cap trims oldest whole frames while preserving newest audio.
    {
        TxPacketizer voice;
        voice.setMaxPendingBytes(TxPacketizer::kLiveVoiceMaxPendingBytes);
        check(voice.maxPendingBytes() == TxPacketizer::kLiveVoiceMaxPendingBytes,
              "setMaxPendingBytes updates cap");
        for (int i = 1; i <= 4; ++i) {
            voice.submit(makeFrame(static_cast<float>(i) * 0.1f));
        }
        check(voice.pendingBytes() == 4 * kAudioFrameBytes && voice.droppedFrames() == 0,
              "4 frames (80 ms) fit within live-voice cap with 0 drops");
        voice.submit(makeFrame(0.5f));
        voice.submit(makeFrame(0.6f));
        check(voice.pendingBytes() == 4 * kAudioFrameBytes
                  && voice.droppedFrames() == 2
                  && voice.droppedBytes() == 2 * kAudioFrameBytes,
              "exceeding 80 ms cap trims oldest whole frames and counts drops");
        check(std::fabs(firstSampleOf(voice.takeFrame()) - 0.3f) < 1e-3f,
              "first surviving frame after 80 ms cap trim is the 3rd (newest 4 kept)");
    }

    // 3. Live-voice cap + 40 ms trim target clears backlog latch while keeping newest 40 ms.
    {
        TxPacketizer lowLat;
        lowLat.setMaxPendingBytes(TxPacketizer::kLiveVoiceMaxPendingBytes);
        lowLat.setTrimTargetBytes(TxPacketizer::kLiveVoiceTrimTargetBytes);
        for (int i = 1; i <= 5; ++i) {
            lowLat.submit(makeFrame(static_cast<float>(i) * 0.1f));
        }
        check(lowLat.pendingBytes() == TxPacketizer::kLiveVoiceTrimTargetBytes
                  && lowLat.droppedFrames() == 3
                  && lowLat.droppedBytes() == 3 * kAudioFrameBytes,
              "overflowing low-latency cap trims oldest frames down to 40 ms target");
        check(std::fabs(firstSampleOf(lowLat.takeFrame()) - 0.4f) < 1e-3f
                  && std::fabs(firstSampleOf(lowLat.takeFrame()) - 0.5f) < 1e-3f,
              "40 ms trim preserves the newest two frames cleanly");

        // Odd-sample-count burst exceeding 80 ms still preserves 16-bit alignment and >= 1 frame.
        std::vector<float> burst(4 * 960 + 5, 0.25f);
        std::fill_n(burst.begin(), 3 * 960, -0.5f);
        lowLat.submit(burst);
        check(lowLat.pendingBytes() == kAudioFrameBytes + 10
                  && lowLat.droppedBytes() == 6 * kAudioFrameBytes,
              "partial frame at trim target rounds up to three complete frame drops");
        check(lowLat.pendingBytes() >= kAudioFrameBytes
                  && lowLat.pendingBytes() <= TxPacketizer::kLiveVoiceTrimTargetBytes
                  && (lowLat.pendingBytes() % 2) == 0,
              "unaligned low-latency overflow preserves 16-bit sample alignment and >= 1 full frame");
        check(std::fabs(firstSampleOf(lowLat.takeFrame()) - 0.25f) < 1e-3f,
              "post-trim samples remain uncorrupted");
    }

    // 4. Explicit trimOldestFramesTo() trims oldest whole frames down to 40 ms and is idempotent.
    {
        TxPacketizer tx;
        for (int i = 1; i <= 4; ++i) {
            tx.submit(makeFrame(static_cast<float>(i) * 0.1f));
        }
        const std::size_t dropped = tx.trimOldestFramesTo(TxPacketizer::kLiveVoiceTrimTargetBytes);
        check(dropped == 2 * kAudioFrameBytes
                  && tx.pendingBytes() == TxPacketizer::kLiveVoiceTrimTargetBytes
                  && tx.droppedFrames() == 2,
              "trimOldestFramesTo trims 80 ms backlog down to 40 ms");
        check(tx.trimOldestFramesTo(TxPacketizer::kLiveVoiceTrimTargetBytes) == 0,
              "trimOldestFramesTo is a no-op once at or below target");
        check(std::fabs(firstSampleOf(tx.takeFrame()) - 0.3f) < 1e-3f
                  && std::fabs(firstSampleOf(tx.takeFrame()) - 0.4f) < 1e-3f,
              "trimOldestFramesTo keeps newest audio frames");
    }

    // 5. Lowering cap dynamically trims existing excess immediately.
    {
        TxPacketizer tx;
        for (int i = 1; i <= 6; ++i) {
            tx.submit(makeFrame(static_cast<float>(i) * 0.1f));
        }
        tx.setMaxPendingBytes(TxPacketizer::kLiveVoiceMaxPendingBytes);
        check(tx.pendingBytes() == TxPacketizer::kLiveVoiceMaxPendingBytes
                  && tx.droppedFrames() == 2,
              "dynamically shrinking maxPendingBytes trims oldest excess immediately");
        check(std::fabs(firstSampleOf(tx.takeFrame()) - 0.3f) < 1e-3f,
              "dynamic cap shrink preserves newest frames");
    }
}

static void testLossConcealment()
{
    RxAssembler rx;
    // 10 ms per packet is the AVERAGE across the unequal pair, and averaging is
    // the right use of it here — we are filling a hole whose true length we
    // cannot know.
    auto fill = rx.concealLoss(3, 48000);
    check(fill.size() == 3 * 480, "three lost packets become ~30 ms of silence");
    check(fill[0] == 0.0f, "and it is silence, not a repeat");
    check(rx.concealLoss(0, 48000).empty(), "no loss, no fill");
    check(rx.concealLoss(-1, 48000).empty(), "a negative count is not a giant allocation");
    check(rx.concealLoss(32767,48000).size() <= 48000,
          "a discontinuous outer sequence cannot allocate minutes of mono silence");
    check(rx.concealLoss(1,std::numeric_limits<int>::max()).empty(),
          "invalid receive sample rates cannot allocate unbounded concealment");
}

static void testStereoPacketBoundaries()
{
    const std::array<std::uint8_t, 8> bytes{0x00,0x20,0x00,0xe0,0x00,0x40,0x00,0xc0};
    for (std::size_t boundary = 1; boundary < bytes.size(); ++boundary) {
        RxAssembler rx(AudioCodec::Lpcm2ch16);
        const auto first = rx.accept(std::span<const std::uint8_t>(bytes).first(boundary));
        const auto second = rx.accept(std::span<const std::uint8_t>(bytes).subspan(boundary));
        std::vector<float> samples(first);
        samples.insert(samples.end(), second.begin(), second.end());
        check(samples == std::vector<float>{0.25f,-0.25f,0.5f,-0.5f},
              "fragmented stereo payload retains channel and byte alignment");
        check(rx.concealLoss(3,48000).empty(),
              "outer transport gaps cannot invent stereo media duration");
    }
    RxAssembler rx(AudioCodec::Lpcm2ch16);
    check(rx.accept(std::span<const std::uint8_t>(bytes).first(3)).empty(),
          "incomplete stereo frame is withheld");
    (void)rx.concealLoss(1,48000);
    check(rx.accept(bytes) == std::vector<float>{0.25f,-0.25f,0.5f,-0.5f},
          "loss clears a partial stereo frame before the next packet");
}

static void testStereoMediaContinuity()
{
    for (const std::uint16_t start : {std::uint16_t{10}, std::uint16_t{65530}}) {
        RxAssembler rx(AudioCodec::Lpcm2ch16);
        const std::array<std::size_t,3> sizes{1364,1364,1112};
        for (int i = 0; i < 6; ++i) {
            check(rx.concealBefore(std::vector<std::uint8_t>(sizes[i%3]), start+i).empty(),
                  "two observed cycles establish stereo phase without creating samples");
        }
        auto fill = rx.concealBefore(std::vector<std::uint8_t>(sizes[1]), start+7);
        check(fill.size() == 1 && fill[0].size() == 682
              && std::ranges::all_of(fill[0], [](float v) { return v == 0; }),
              "missing long fragment is exactly 341 silent frames on both channels, across wrap");
        fill = rx.concealBefore(std::vector<std::uint8_t>(sizes[0]), start+9);
        check(fill.size() == 1 && fill[0].size() == 556,
              "missing short fragment is exactly 278 silent frames on both channels");
        check(rx.concealBefore(std::vector<std::uint8_t>(sizes[1]), start+10).empty(),
              "contiguous media after an outer idle gap creates no silence");
        check(rx.concealBefore(std::vector<std::uint8_t>(sizes[2]), start+100).empty(),
              "large discontinuity resets learning without an unbounded silence allocation");
    }
    RxAssembler unknown(AudioCodec::Lpcm2ch16);
    (void)unknown.concealBefore(std::vector<std::uint8_t>(1364), 1);
    check(unknown.concealBefore(std::vector<std::uint8_t>(1112), 3).empty(),
          "unqualified fragment geometry cannot manufacture lost audio");
}

int main()
{
    testStereoPacketBoundaries();
    testStereoMediaContinuity();
    testCodecSupport();
    testLpcm16RoundTrip();
    testEightBitAndULaw();
    testTxSplit();
    testTxOverflowAndFlush();
    testTxTailPadding();
    testTxLowLatencyCapAndTrim();
    testLossConcealment();

    if (g_failures == 0)
        std::printf("icom_audio_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
