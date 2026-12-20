#include "core/tnc/HdlcCodec.h"

#include "bitstream.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace lm = aether_libmodem_core;
using AetherSDR::HdlcCodec;

namespace {

int g_failed = 0;

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok)
        ++g_failed;
}

// ── Helpers ──────────────────────────────────────────────────────────────────

// Feed a vector of NRZI bits into the codec and return the number of
// complete-frame transitions.
struct FeedResult {
    int frames{0};
    int goodFcs{0};
};

FeedResult feedBits(HdlcCodec& codec, const std::vector<uint8_t>& nrzi)
{
    FeedResult r;
    for (uint8_t bit : nrzi) {
        if (codec.processBit(bit)) {
            ++r.frames;
            if (codec.fcsValid())
                ++r.goodFcs;
        }
    }
    return r;
}

// Build a known AX.25 packet using libmodem and NRZI-encode it.
// Returns the NRZI bitstream (one byte per bit, values 0/1).
std::vector<uint8_t> makeNrziBitstream(const lm::packet& pkt,
                                       int preamble = 10,
                                       int postamble = 3)
{
    auto bs = lm::ax25::encode_bitstream(pkt, preamble, postamble);
    return bs;  // encode_bitstream already returns NRZI-encoded bits
}

// ── Tests ─────────────────────────────────────────────────────────────────────

void testSingleFrame()
{
    lm::packet pkt("N0CALL-9", "APRS", {"WIDE1-1", "WIDE2-1"}, ">Test payload 123");
    auto nrzi = makeNrziBitstream(pkt);

    HdlcCodec codec;
    auto r = feedBits(codec, nrzi);

    report("single frame: exactly one complete", r.frames == 1);
    report("single frame: FCS valid", r.goodFcs == 1);
}

void testFrameContents()
{
    lm::packet pkt("W5XD", "APRS", {}, ">Hello world");
    auto nrzi = makeNrziBitstream(pkt);

    HdlcCodec codec;
    bool gotFrame = false;
    for (uint8_t bit : nrzi) {
        if (codec.processBit(bit)) {
            gotFrame = true;
            break;
        }
    }

    report("frame contents: complete flag set", gotFrame && codec.complete());
    report("frame contents: FCS valid", codec.fcsValid());
    report("frame contents: at least 15 bytes", codec.frameSize() >= 15);

    // Verify via libmodem's AX.25 parser (passing frame without last 2 FCS bytes)
    if (codec.fcsValid() && codec.frameSize() >= 2) {
        lm::packet decoded;
        bool ok = lm::ax25::try_decode_frame_no_fcs(
            std::span<const uint8_t>(codec.frameData(), codec.frameSize() - 2),
            decoded);
        report("frame contents: libmodem parses callsigns", ok && decoded.from == "W5XD");
        report("frame contents: libmodem parses data",
               ok && decoded.data == ">Hello world");
    } else {
        report("frame contents: libmodem parses callsigns", false);
        report("frame contents: libmodem parses data", false);
    }
}

void testFcsMatchesLibmodem()
{
    lm::packet pkt("K5PTB", "BEACON", {"WIDE1-1"}, ">CRC cross-check");
    auto nrzi = makeNrziBitstream(pkt);

    // Break immediately when the frame closes so complete()/fcsValid() are
    // still true (they are reset at the start of the *next* processBit call).
    HdlcCodec codec;
    bool gotFrame = false;
    for (uint8_t bit : nrzi) {
        if (codec.processBit(bit)) {
            gotFrame = true;
            break;
        }
    }

    if (!gotFrame || !codec.fcsValid()) {
        report("FCS cross-check: codec decoded frame", false);
        return;
    }
    report("FCS cross-check: codec decoded frame", true);

    // libmodem's compute_crc over the frame body (excluding last 2 FCS bytes)
    auto span = std::span<const uint8_t>(codec.frameData(), codec.frameSize() - 2);
    auto libmodemFcs = lm::ax25::compute_crc(span.begin(), span.end());

    report("FCS cross-check: CRC low byte matches libmodem",
           codec.expectedFcs()[0] == libmodemFcs[0]);
    report("FCS cross-check: CRC high byte matches libmodem",
           codec.expectedFcs()[1] == libmodemFcs[1]);
    report("FCS cross-check: actual FCS == expected FCS",
           codec.actualFcs() == codec.expectedFcs());
}

void testBadFcs()
{
    // Corrupt a bit in the middle of the bitstream and verify FCS fails.
    lm::packet pkt("N0CALL", "APRS", {}, ">Corruption test");
    auto nrzi = makeNrziBitstream(pkt);

    // Flip a bit roughly in the middle (well away from preamble/postamble flags).
    size_t mid = nrzi.size() / 2;
    nrzi[mid] ^= 1;

    HdlcCodec codec;
    int frames = 0;
    int badFcs = 0;
    for (uint8_t bit : nrzi) {
        if (codec.processBit(bit)) {
            ++frames;
            if (!codec.fcsValid())
                ++badFcs;
        }
    }

    // We expect at least one complete frame (may not decode as valid AX.25)
    // but the FCS should be wrong.
    report("bad FCS: at least one frame candidate", frames >= 1);
    report("bad FCS: no valid FCS", badFcs == frames);
}

void testTwoConsecutiveFrames()
{
    lm::packet p1("AA1BB", "APRS", {}, ">First");
    lm::packet p2("CC3DD", "APRS", {}, ">Second");

    // Encode p1 normally, then encode p2 starting from the NRZI level where
    // p1 left off.  Without this, bs2 starts at level 0 while the codec's
    // prevNrzi is whatever bs1 ended on, causing mis-decoded first bits.
    auto bs1 = lm::ax25::encode_bitstream(p1, 5, 2);
    const uint8_t finalLevel = bs1.empty() ? 0 : bs1.back();
    auto bs2 = lm::ax25::encode_bitstream(p2, finalLevel, 5, 2);

    HdlcCodec codec;
    FeedResult r1 = feedBits(codec, bs1);
    FeedResult r2 = feedBits(codec, bs2);

    report("two frames: first decoded", r1.goodFcs == 1);
    report("two frames: second decoded", r2.goodFcs == 1);
}

void testPreambleCount()
{
    lm::packet pkt("N0CALL", "APRS", {}, ">preamble count");
    auto nrzi = makeNrziBitstream(pkt, 10, 3);

    HdlcCodec codec;
    for (uint8_t bit : nrzi)
        codec.processBit(bit);

    // Preamble count should be >= 10 (the requested preamble flags).
    report("preamble count >= 10", codec.preambleCount() >= 10);
}

void testReset()
{
    lm::packet pkt("N0CALL", "APRS", {}, ">Reset test");
    auto nrzi = makeNrziBitstream(pkt);

    HdlcCodec codec;
    feedBits(codec, nrzi);

    codec.reset();

    report("reset: searching after reset", codec.searching());
    report("reset: not complete after reset", !codec.complete());
    report("reset: zero frame size after reset", codec.frameSize() == 0);

    // Should decode again after reset.
    auto r = feedBits(codec, nrzi);
    report("reset: decodes again after reset", r.goodFcs == 1);
}

void testStateTransitions()
{
    HdlcCodec codec;
    report("initial state: searching", codec.searching());
    report("initial state: not in preamble", !codec.inPreamble());
    report("initial state: not in frame", !codec.inFrame());
    report("initial state: not complete", !codec.complete());

    // Feed one preamble flag: 0x7E = 0,1,1,1,1,1,1,0 (NRZ LSB-first)
    // NRZI encode it starting from level 0.
    uint8_t level = 0;
    const uint8_t nrzFlag[8] = {0, 1, 1, 1, 1, 1, 1, 0};
    for (int i = 0; i < 8; ++i) {
        if (nrzFlag[i] == 0)
            level ^= 1;
        codec.processBit(level);
    }
    report("after one flag: in preamble", codec.inPreamble());
}

void testLongPayload()
{
    // 256-byte payload — exercises the frame buffer boundary
    std::string data(256, 'X');
    data[0] = '>';
    lm::packet pkt("N0CALL", "APRS", {}, data);
    auto nrzi = makeNrziBitstream(pkt);

    HdlcCodec codec;
    auto r = feedBits(codec, nrzi);
    report("long payload: decoded", r.goodFcs == 1);
}


// ── Back-to-back frame regression helpers  ──────────────────────────────────────────────────────────────────

uint16_t testFcs(const std::vector<uint8_t>& data)
{
    uint16_t crc = 0xFFFF;
    for (uint8_t b : data) {
        crc ^= b;
        for (int i = 0; i < 8; ++i)
            crc = (crc & 1) ? static_cast<uint16_t>((crc >> 1) ^ 0x8408)
                            : static_cast<uint16_t>(crc >> 1);
    }
    return static_cast<uint16_t>(crc ^ 0xFFFF);
}

void appendFlagBits(std::vector<uint8_t>& out)
{
    static const uint8_t kFlag[8] = {0, 1, 1, 1, 1, 1, 1, 0};
    for (uint8_t b : kFlag)
        out.push_back(b);
}

// Appends body + FCS as bit-stuffed data bits (LSB first), no flags.
void appendStuffedFrameBits(std::vector<uint8_t>& out, std::vector<uint8_t> body)
{
    const uint16_t crc = testFcs(body);
    body.push_back(static_cast<uint8_t>(crc & 0xFF));
    body.push_back(static_cast<uint8_t>((crc >> 8) & 0xFF));

    int ones = 0;
    for (uint8_t byte : body) {
        for (int i = 0; i < 8; ++i) {
            const uint8_t bit = static_cast<uint8_t>((byte >> i) & 1);
            out.push_back(bit);
            if (bit) {
                if (++ones == 5) {
                    out.push_back(0);  // stuffed zero
                    ones = 0;
                }
            } else {
                ones = 0;
            }
        }
    }
}

// NRZI encode: data 1 holds the tone, data 0 toggles it.
std::vector<uint8_t> nrziEncode(const std::vector<uint8_t>& bits)
{
    std::vector<uint8_t> tones;
    tones.reserve(bits.size());
    uint8_t tone = 1;
    for (uint8_t bit : bits) {
        if (!bit)
            tone ^= 1;
        tones.push_back(tone);
    }
    return tones;
}

std::vector<uint8_t> testAddress(const char* call, int ssid, bool last)
{
    std::vector<uint8_t> a;
    for (int i = 0; i < 6; ++i)
        a.push_back(static_cast<uint8_t>((call[i] ? call[i] : ' ') << 1));
    a.push_back(static_cast<uint8_t>(0x60 | (ssid << 1) | (last ? 1 : 0)));
    return a;
}

std::vector<uint8_t> testUiFrame(const char* payload)
{
    std::vector<uint8_t> f;
    const auto dest = testAddress("TEST  ", 0, false);
    const auto src  = testAddress("N0CALL", 1, true);
    f.insert(f.end(), dest.begin(), dest.end());
    f.insert(f.end(), src.begin(), src.end());
    f.push_back(0x03);  // UI
    f.push_back(0xF0);  // no layer 3
    for (const char* p = payload; *p; ++p)
        f.push_back(static_cast<uint8_t>(*p));
    return f;
}

int decodeGoodFrames(const std::vector<uint8_t>& tones)
{
    HdlcCodec codec;
    codec.reset();
    int good = 0;
    for (uint8_t t : tones)
        if (codec.processBit(t) && codec.fcsValid())
            ++good;
    return good;
}

// ── Tests ────────────────────────────────────────────────────────────────────

// Regression: closeFrame() leaves the frame buffer intact so the caller can
// read frameData() after processBit() returns, but nothing cleared it
// afterwards. beginFrame() only ran in InPreamble when a *second* flag
// arrived, so two frames sharing a single separating flag — the ordinary
// back-to-back case, and what a connected-mode session looks like on the air —
// were concatenated. The second frame arrived byte-misaligned and closeFrame()
// rejected it on the m_bitIndex != 7 check.
void testBackToBackFramesSingleSeparatingFlag()
{
    std::vector<uint8_t> bits;
    for (int i = 0; i < 8; ++i)
        appendFlagBits(bits);  // preamble
    appendStuffedFrameBits(bits, testUiFrame("first frame payload"));
    appendFlagBits(bits);      // exactly one separating flag
    appendStuffedFrameBits(bits, testUiFrame("second frame payload"));
    appendFlagBits(bits);

    const int good = decodeGoodFrames(nrziEncode(bits));
    report("back-to-back frames with one separating flag both decode", good == 2);
}

// Control: two separating flags always worked, because the second flag hit the
// InPreamble branch that calls beginFrame(). Guards against a fix that trades
// one case for the other.
void testBackToBackFramesTwoSeparatingFlags()
{
    std::vector<uint8_t> bits;
    for (int i = 0; i < 8; ++i)
        appendFlagBits(bits);
    appendStuffedFrameBits(bits, testUiFrame("alpha"));
    appendFlagBits(bits);
    appendFlagBits(bits);
    appendStuffedFrameBits(bits, testUiFrame("bravo"));
    appendFlagBits(bits);

    const int good = decodeGoodFrames(nrziEncode(bits));
    report("back-to-back frames with two separating flags both decode", good == 2);
}

// ── InPreamble bit-stuffing & FCS repair tests ───────────────────────────────

std::vector<uint8_t> buildFrameWithFcs(std::vector<uint8_t> body)
{
    const uint16_t crc = testFcs(body);
    body.push_back(static_cast<uint8_t>(crc & 0xFFu));
    body.push_back(static_cast<uint8_t>((crc >> 8) & 0xFFu));
    return body;
}

bool bytesEqual(const uint8_t* actual, size_t actualLen, const std::vector<uint8_t>& expected)
{
    return actualLen == expected.size()
        && std::memcmp(actual, expected.data(), actualLen) == 0;
}

void testInPreambleFiveOnesStuffing()
{
    // Frame 1: first byte is 0xBE (0x5F << 1, bits 0,1,1,1,1,1,[stuffed 0],0,1).
    std::vector<uint8_t> body1 = testUiFrame("InPreamble 0xBE test");
    body1[0] = 0xBEu;
    const std::vector<uint8_t> expected1 = buildFrameWithFcs(body1);

    std::vector<uint8_t> bits1;
    for (int i = 0; i < 6; ++i) {
        appendFlagBits(bits1);
    }
    appendStuffedFrameBits(bits1, body1);
    appendFlagBits(bits1);

    HdlcCodec codec1;
    bool decoded1 = false;
    bool match1 = false;
    for (uint8_t t : nrziEncode(bits1)) {
        if (codec1.processBit(t)) {
            decoded1 = codec1.fcsValid();
            match1 = bytesEqual(codec1.frameData(), codec1.frameSize(), expected1);
            break;
        }
    }
    report("InPreamble 5-ones (0xBE): exact FCS valid", decoded1);
    report("InPreamble 5-ones (0xBE): bytes match", match1);

    // Frame 2: first byte is 0x1F (bits 1,1,1,1,1,[stuffed 0],0,0,0 right after flag).
    std::vector<uint8_t> body2 = testUiFrame("InPreamble 0x1F test");
    body2[0] = 0x1Fu;
    const std::vector<uint8_t> expected2 = buildFrameWithFcs(body2);

    std::vector<uint8_t> bits2;
    for (int i = 0; i < 6; ++i) {
        appendFlagBits(bits2);
    }
    appendStuffedFrameBits(bits2, body2);
    appendFlagBits(bits2);

    HdlcCodec codec2;
    bool decoded2 = false;
    bool match2 = false;
    for (uint8_t t : nrziEncode(bits2)) {
        if (codec2.processBit(t)) {
            decoded2 = codec2.fcsValid();
            match2 = bytesEqual(codec2.frameData(), codec2.frameSize(), expected2);
            break;
        }
    }
    report("InPreamble 5-ones (0x1F): exact FCS valid", decoded2);
    report("InPreamble 5-ones (0x1F): bytes match", match2);
}

void testSingleRawBitFlipRepair()
{
    const std::vector<uint8_t> body = testUiFrame(">Single bit error repair test");
    const std::vector<uint8_t> expected = buildFrameWithFcs(body);

    std::vector<uint8_t> bits;
    for (int i = 0; i < 6; ++i) {
        appendFlagBits(bits);
    }
    const size_t frameStart = bits.size();
    appendStuffedFrameBits(bits, body);
    const size_t frameEnd = bits.size();
    appendFlagBits(bits);
    appendFlagBits(bits);

    std::vector<uint8_t> tones = nrziEncode(bits);
    const size_t errPos = frameStart + (frameEnd - frameStart) / 2;
    tones[errPos] ^= 1u;

    HdlcCodec codec;
    bool gotFrame = false;
    bool exactOk = false;
    HdlcCodec::FcsRepairResult noneRes;
    HdlcCodec::FcsRepairResult singleRes;

    for (size_t i = 0; i < tones.size(); ++i) {
        const float conf = (i == errPos) ? 0.08f : 0.95f;
        if (codec.processBit(tones[i], conf)) {
            gotFrame  = true;
            exactOk   = codec.fcsValid();
            noneRes   = codec.tryRepairLastFrame(HdlcCodec::FcsFixLevel::None);
            singleRes = codec.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Single);
            break;
        }
    }

    report("single-bit repair: frame closed with bad exact FCS", gotFrame && !exactOk);
    report("single-bit repair: FcsFixLevel::None rejects", !noneRes.ok);
    report("single-bit repair: FcsFixLevel::Single recovers",
           singleRes.ok && singleRes.bitsFlipped == 1);
    report("single-bit repair: recovered bytes match",
           singleRes.ok && bytesEqual(singleRes.frameData.data(), singleRes.frameSize, expected));
}

void testStuffedBitGlitchRepair()
{
    // Payload containing 0x7C ('|') and 0x7E ('~') guarantees stuffed zeros in the body.
    const std::vector<uint8_t> body = testUiFrame(">Stuffing glitch ~~~ ||| 77777");
    const std::vector<uint8_t> expected = buildFrameWithFcs(body);

    std::vector<uint8_t> bits;
    for (int i = 0; i < 6; ++i) {
        appendFlagBits(bits);
    }
    const size_t frameStart = bits.size();
    appendStuffedFrameBits(bits, body);
    const size_t frameEnd = bits.size();
    appendFlagBits(bits);
    appendFlagBits(bits);

    const std::vector<uint8_t> cleanTones = nrziEncode(bits);

    // Locate a raw NRZI bit whose flip causes byte misalignment (a stuffed-bit
    // add/drop so m_bitIndex != 7 at the real closing flag, NOT a false mid-frame
    // 0x7E flag or abort).
    const size_t expectedRawBits = frameEnd - frameStart;
    size_t glitchPos = 0;
    for (size_t pos = frameStart + 16; pos + 16 < frameEnd; ++pos) {
        std::vector<uint8_t> badTones = cleanTones;
        badTones[pos] ^= 1u;

        HdlcCodec probe;
        for (uint8_t t : badTones) {
            if (probe.processBit(t)) {
                // Must have reached the real closing flag (same raw bit count),
                // failed exact FCS, AND produced a misaligned/different byte count
                // (or zeroed expectedFcs because closeFrame hit m_bitIndex != 7).
                const bool misaligned = (probe.actualFcs()[0] == 0 && probe.actualFcs()[1] == 0
                                         && probe.expectedFcs()[0] == 0 && probe.expectedFcs()[1] == 0);
                if (!probe.fcsValid() && probe.rawNrziBitCount() == expectedRawBits && misaligned) {
                    glitchPos = pos;
                }
                break;
            }
        }
        if (glitchPos != 0) {
            break;
        }
    }

    report("stuffed-bit glitch: found misalignment-inducing flip position", glitchPos != 0);
    if (glitchPos == 0) {
        return;
    }

    std::vector<uint8_t> tones = cleanTones;
    tones[glitchPos] ^= 1u;

    HdlcCodec codec;
    bool gotFrame = false;
    bool exactOk = true;
    HdlcCodec::FcsRepairResult repaired;
    for (size_t i = 0; i < tones.size(); ++i) {
        const float conf = (i == glitchPos) ? 0.05f : 0.92f;
        if (codec.processBit(tones[i], conf)) {
            gotFrame = true;
            exactOk  = codec.fcsValid();
            repaired = codec.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Single);
            break;
        }
    }

    report("stuffed-bit glitch: exact FCS fails on misaligned frame", gotFrame && !exactOk);
    report("stuffed-bit glitch: single-bit raw NRZI repair recovers frame",
           repaired.ok && repaired.bitsFlipped == 1
           && bytesEqual(repaired.frameData.data(), repaired.frameSize, expected));
}

void testAdjacentTwoBitFlipRepair()
{
    const std::vector<uint8_t> body = testUiFrame(">Adjacent two-bit burst test");
    const std::vector<uint8_t> expected = buildFrameWithFcs(body);

    std::vector<uint8_t> bits;
    for (int i = 0; i < 6; ++i) {
        appendFlagBits(bits);
    }
    const size_t frameStart = bits.size();
    appendStuffedFrameBits(bits, body);
    const size_t frameEnd = bits.size();
    appendFlagBits(bits);
    appendFlagBits(bits);

    std::vector<uint8_t> tones = nrziEncode(bits);
    const size_t errPos = frameStart + (frameEnd - frameStart) / 2;
    tones[errPos]     ^= 1u;
    tones[errPos + 1] ^= 1u;

    HdlcCodec codec;
    bool gotFrame = false;
    HdlcCodec::FcsRepairResult singleRes;
    HdlcCodec::FcsRepairResult doubleRes;
    for (size_t i = 0; i < tones.size(); ++i) {
        const float conf = (i == errPos || i == errPos + 1) ? 0.15f : 0.95f;
        if (codec.processBit(tones[i], conf)) {
            gotFrame  = true;
            singleRes = codec.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Single);
            doubleRes = codec.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Double);
            break;
        }
    }

    report("adjacent 2-bit repair: frame closed", gotFrame && !codec.fcsValid());
    report("adjacent 2-bit repair: Single cannot fix", !singleRes.ok);
    report("adjacent 2-bit repair: Double recovers with 2 flips",
           doubleRes.ok && doubleRes.bitsFlipped == 2
           && bytesEqual(doubleRes.frameData.data(), doubleRes.frameSize, expected));
}

void testLowConfNonAdjacentTwoBitFlipRepair()
{
    const std::vector<uint8_t> body = testUiFrame(">Non-adjacent low-conf 2-bit test");
    const std::vector<uint8_t> expected = buildFrameWithFcs(body);

    std::vector<uint8_t> bits;
    for (int i = 0; i < 6; ++i) {
        appendFlagBits(bits);
    }
    const size_t frameStart = bits.size();
    appendStuffedFrameBits(bits, body);
    const size_t frameEnd = bits.size();
    appendFlagBits(bits);
    appendFlagBits(bits);

    std::vector<uint8_t> tones = nrziEncode(bits);
    const size_t err1 = frameStart + 40;
    const size_t err2 = frameStart + 140;
    if (err2 >= frameEnd) {
        report("non-adjacent 2-bit repair: valid test indices", false);
        return;
    }
    tones[err1] ^= 1u;
    tones[err2] ^= 1u;

    // Case A: corrupted bits have low confidence (< 0.70) -> Double recovers.
    HdlcCodec codecLow;
    HdlcCodec::FcsRepairResult singleRes;
    HdlcCodec::FcsRepairResult doubleLowRes;
    for (size_t i = 0; i < tones.size(); ++i) {
        const float conf = (i == err1 || i == err2) ? 0.12f : 0.95f;
        if (codecLow.processBit(tones[i], conf)) {
            singleRes    = codecLow.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Single);
            doubleLowRes = codecLow.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Double);
            break;
        }
    }

    const auto defaultResult = codecLow.tryRepairLastFrame();
    report("default repair recovers both weak symbols",
           defaultResult.ok && defaultResult.bitsFlipped == 2
           && bytesEqual(defaultResult.frameData.data(), defaultResult.frameSize, expected));
    report("non-adjacent 2-bit repair: Single cannot fix", !singleRes.ok);
    report("non-adjacent 2-bit repair: Double recovers low-conf pair",
           doubleLowRes.ok && doubleLowRes.bitsFlipped == 2
           && bytesEqual(doubleLowRes.frameData.data(), doubleLowRes.frameSize, expected));

    // Case B: all bits have high confidence (>= 0.70) -> Stage 2b is gated off.
    HdlcCodec codecHigh;
    HdlcCodec::FcsRepairResult doubleHighRes;
    for (size_t i = 0; i < tones.size(); ++i) {
        const float confidence = (i == err1 || i == err2) ? 0.70f : 0.95f;
        if (codecHigh.processBit(tones[i], confidence)) {
            doubleHighRes = codecHigh.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Double);
            break;
        }
    }
    report("non-adjacent 2-bit repair: high-conf gate blocks blind pair search",
           !doubleHighRes.ok);
}

void testMicETwoBitRepair()
{
    // Mic-E frame: info starts with '`' followed by 8 bytes in [0x1C..0x7F] (including 0x1C/0x7F).
    std::vector<uint8_t> body;
    const auto dest = testAddress("S32T4U", 0, false);
    const auto src  = testAddress("W6TEST", 9, true);
    body.insert(body.end(), dest.begin(), dest.end());
    body.insert(body.end(), src.begin(), src.end());
    body.push_back(0x03u); // UI
    body.push_back(0xF0u); // PID
    const uint8_t micE[] = {'`', 0x1Cu, 0x20u, 0x7Fu, 0x35u, 0x42u, 0x50u, '>', 'v', ' ', 'H', 'i'};
    body.insert(body.end(), std::begin(micE), std::end(micE));
    const std::vector<uint8_t> expected = buildFrameWithFcs(body);

    std::vector<uint8_t> bits;
    for (int i = 0; i < 6; ++i) {
        appendFlagBits(bits);
    }
    const size_t frameStart = bits.size();
    appendStuffedFrameBits(bits, body);
    const size_t frameEnd = bits.size();
    appendFlagBits(bits);
    appendFlagBits(bits);

    std::vector<uint8_t> tones = nrziEncode(bits);
    const size_t errPos = frameStart + (frameEnd - frameStart) / 2;
    tones[errPos]     ^= 1u;
    tones[errPos + 1] ^= 1u;

    HdlcCodec codec;
    bool gotFrame = false;
    HdlcCodec::FcsRepairResult repaired;
    for (size_t i = 0; i < tones.size(); ++i) {
        const float conf = (i == errPos || i == errPos + 1) ? 0.10f : 0.90f;
        if (codec.processBit(tones[i], conf)) {
            gotFrame = true;
            repaired = codec.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Double);
            break;
        }
    }
    report("Mic-E 2-bit repair: frame closed at full length",
           gotFrame && codec.rawNrziBitCount() == (frameEnd - frameStart));
    report("Mic-E 2-bit repair: passes strict sanity and matches bytes",
           repaired.ok && repaired.bitsFlipped == 2
           && bytesEqual(repaired.frameData.data(), repaired.frameSize, expected));
}

void testTryRepairRawNrziStage0()
{
    const std::vector<uint8_t> body = testUiFrame(">Direct raw NRZI Stage 0");
    const std::vector<uint8_t> expected = buildFrameWithFcs(body);

    std::vector<uint8_t> bits;
    for (int i = 0; i < 4; ++i) {
        appendFlagBits(bits);
    }
    appendStuffedFrameBits(bits, body);
    appendFlagBits(bits);

    HdlcCodec codec;
    HdlcCodec::FcsRepairResult direct;
    for (uint8_t t : nrziEncode(bits)) {
        if (codec.processBit(t, 0.9f)) {
            direct = HdlcCodec::tryRepairRawNrzi(codec.rawNrziBits(),
                                                 codec.rawBitConfidences(),
                                                 codec.rawNrziBitCount(),
                                                 codec.frameStartPrevNrzi(),
                                                 HdlcCodec::FcsFixLevel::None);
            break;
        }
    }
    report("tryRepairRawNrzi Stage 0: exact decode without flips",
           direct.ok && direct.bitsFlipped == 0
           && bytesEqual(direct.frameData.data(), direct.frameSize, expected));
}

// One tone error across the last two preamble flags merges them into fourteen
// ones. The frame that follows must still decode.
void testToneErrorBetweenLastPreambleFlags()
{
    const std::vector<uint8_t> body = testUiFrame(">last flag hit");
    std::vector<uint8_t> bits;
    for (int i = 0; i < 4; ++i) {
        appendFlagBits(bits);
    }
    appendStuffedFrameBits(bits, body);
    appendFlagBits(bits);
    std::vector<uint8_t> tones = nrziEncode(bits);
    tones[3 * 8 - 1] ^= 1u;

    HdlcCodec codec;
    bool valid = false;
    for (uint8_t tone : tones) {
        valid = (codec.processBit(tone) && codec.fcsValid()) || valid;
    }
    report("frame decodes after a tone error between the last two flags", valid);
}

void testMalformedBodies()
{
    std::vector<uint8_t> bits;
    appendFlagBits(bits);
    appendFlagBits(bits);
    bits.insert(bits.end(), 8, 1);
    HdlcCodec codec;
    feedBits(codec, nrziEncode(bits));
    report("eight ones abort a preamble", codec.searching());

    // Each bad buffer still has the original FCS so CRC alone cannot catch it.
    const auto accepts = [](const std::vector<uint8_t>& bodyBits) {
        const auto tones = nrziEncode(bodyBits);
        return HdlcCodec::tryRepairRawNrzi(tones.data(), nullptr, tones.size(), 1).ok;
    };
    bits.clear();
    auto body = testUiFrame(">six ones  ");
    body[body.size() - 2] = 0xFF;
    appendStuffedFrameBits(bits, body);
    report("valid stuffing in binary payload", accepts(bits));
    bits.insert(bits.end(), 3, 0);
    report("refuse partial byte following valid FCS", !accepts(bits));
    bits.resize(bits.size() - 3);
    const std::array<uint8_t, 9> stuffed{1,1,1,1,1,0,1,1,1};
    const auto run = std::search(bits.begin(), bits.end(), stuffed.begin(), stuffed.end());
    if (run == bits.end()) {
        report("located stuffed octet", false);
        return;
    }
    bits.erase(run + 5);
    report("refuse unstuffed run even with matching CRC", !accepts(bits));

    // FCS 0xF942 ends in five consecutive ones in transmission order.
    // Its stuffed zero is part of the body, separate from the closing flag.
    const auto tail = testUiFrame(">tail84");
    const auto expected = buildFrameWithFcs(tail);
    bits.clear();
    appendStuffedFrameBits(bits, tail);
    for (bool stuffed : {true, false}) {
        if (!stuffed) {
            bits.pop_back();
        }
        const auto raw = nrziEncode(bits);
        std::vector<uint8_t> framed;
        appendFlagBits(framed);
        appendFlagBits(framed);
        framed.insert(framed.end(), bits.begin(), bits.end());
        appendFlagBits(framed);
        HdlcCodec reader;
        bool closed = false;
        for (auto tone : nrziEncode(framed)) {
            if (reader.processBit(tone)) {
                closed = true;
                break;
            }
        }
        bool agrees = closed && reader.fcsValid() == stuffed;
        const auto matches = [&](const HdlcCodec::FcsRepairResult& result) {
            return stuffed ? result.ok && result.bitsFlipped == 0
                && bytesEqual(result.frameData.data(), result.frameSize, expected)
                : !result.ok;
        };
        using Level = HdlcCodec::FcsFixLevel;
        for (auto level : {Level::None, Level::Single, Level::Double}) {
            agrees &= matches(HdlcCodec::tryRepairRawNrzi(raw.data(), nullptr, raw.size(), 1, level));
            agrees &= matches(reader.tryRepairLastFrame(level));
        }
        report(stuffed ? "accept correctly stuffed FCS at every repair level"
                       : "reject missing final stuffed zero at every repair level", agrees);
    }
}

void testRepairSanity()
{
    using Level = HdlcCodec::FcsFixLevel;
    const auto candidate = [](const std::vector<uint8_t>& body, bool pair) {
        std::vector<uint8_t> bits;
        appendStuffedFrameBits(bits, body);
        auto tones = nrziEncode(bits);
        std::vector<float> conf(tones.size(), 0.95f);
        tones[40] ^= 1u;
        conf[40] = 0.1f;
        if (pair) {
            tones[41] ^= 1u;
            conf[41] = 0.1f;
        }
        return HdlcCodec::tryRepairRawNrzi(tones.data(), conf.data(), tones.size(), 1,
                                            pair ? Level::Double : Level::Single).ok;
    };
    for (bool pair : {false, true}) {
        auto body = testUiFrame(">repair sanity");
        report("valid candidate reaches sanity check", candidate(body, pair));
        body[0] |= 1u;
        report("reject invalid address even with repaired CRC", !candidate(body, pair));
        if (pair) {
            body[0] &= 0xFEu;
            body.back() = 0x01;
            report("reject non-text byte after two flips", !candidate(body, pair));
        }
    }
}

void testRandomNoiseSample()
{
    constexpr size_t kNoiseBits = 600000;
    std::mt19937 rng(0xA37E5D12u);
    std::uniform_int_distribution<int> bitDist(0, 1);
    std::uniform_real_distribution<float> confDist(0.05f, 1.0f);

    HdlcCodec codec;
    size_t candidates = 0;
    size_t falseExact = 0;
    size_t falseRepaired = 0;

    for (size_t i = 0; i < kNoiseBits; ++i) {
        const uint8_t bit = static_cast<uint8_t>(bitDist(rng));
        const float conf  = confDist(rng);
        if (codec.processBit(bit, conf)) {
            ++candidates;
            if (codec.fcsValid() && codec.frameSize() >= 17) {
                ++falseExact;
            } else {
                const auto res = codec.tryRepairLastFrame(HdlcCodec::FcsFixLevel::Double);
                if (res.ok) {
                    ++falseRepaired;
                }
            }
        }
    }

    std::printf("       (noise stress: %zu bits, %zu candidates, %zu falseExact, %zu falseRepaired)\n",
                kNoiseBits, candidates, falseExact, falseRepaired);
    report("noise stress (600k bits): zero false repaired frames with FcsFixLevel::Double",
           falseRepaired == 0);
}

} // namespace

int main()
{
    testStateTransitions();
    testSingleFrame();
    testFrameContents();
    testFcsMatchesLibmodem();
    testBadFcs();
    testTwoConsecutiveFrames();
    testPreambleCount();
    testReset();
    testLongPayload();
    testBackToBackFramesSingleSeparatingFlag();
    testBackToBackFramesTwoSeparatingFlags();
    testInPreambleFiveOnesStuffing();
    testSingleRawBitFlipRepair();
    testStuffedBitGlitchRepair();
    testAdjacentTwoBitFlipRepair();
    testLowConfNonAdjacentTwoBitFlipRepair();
    testMicETwoBitRepair();
    testTryRepairRawNrziStage0();
    testToneErrorBetweenLastPreambleFlags();
    testMalformedBodies();
    testRepairSanity();
    testRandomNoiseSample();

    if (g_failed == 0) {
        std::printf("All tests passed.\n");
    } else {
        std::printf("%d test(s) FAILED.\n", g_failed);
    }

    return g_failed ? 1 : 0;
}
