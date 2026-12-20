#include "HdlcCodec.h"

#include <algorithm>
#include <limits>

namespace AetherSDR {

namespace {

// CRC-16-CCITT lookup table, polynomial 0x8408 (bit-reversed 0x1021).
// init=0xFFFF, final XOR=0xFFFF — identical to Direwolf fcs_calc.c and
// libmodem compute_crc_using_lut.  Verified against both implementations.
static constexpr uint16_t kCrcTable[256] = {
    0x0000, 0x1189, 0x2312, 0x329B, 0x4624, 0x57AD, 0x6536, 0x74BF,
    0x8C48, 0x9DC1, 0xAF5A, 0xBED3, 0xCA6C, 0xDBE5, 0xE97E, 0xF8F7,
    0x1081, 0x0108, 0x3393, 0x221A, 0x56A5, 0x472C, 0x75B7, 0x643E,
    0x9CC9, 0x8D40, 0xBFDB, 0xAE52, 0xDAED, 0xCB64, 0xF9FF, 0xE876,
    0x2102, 0x308B, 0x0210, 0x1399, 0x6726, 0x76AF, 0x4434, 0x55BD,
    0xAD4A, 0xBCC3, 0x8E58, 0x9FD1, 0xEB6E, 0xFAE7, 0xC87C, 0xD9F5,
    0x3183, 0x200A, 0x1291, 0x0318, 0x77A7, 0x662E, 0x54B5, 0x453C,
    0xBDCB, 0xAC42, 0x9ED9, 0x8F50, 0xFBEF, 0xEA66, 0xD8FD, 0xC974,
    0x4204, 0x538D, 0x6116, 0x709F, 0x0420, 0x15A9, 0x2732, 0x36BB,
    0xCE4C, 0xDFC5, 0xED5E, 0xFCD7, 0x8868, 0x99E1, 0xAB7A, 0xBAF3,
    0x5285, 0x430C, 0x7197, 0x601E, 0x14A1, 0x0528, 0x37B3, 0x263A,
    0xDECD, 0xCF44, 0xFDDF, 0xEC56, 0x98E9, 0x8960, 0xBBFB, 0xAA72,
    0x6306, 0x728F, 0x4014, 0x519D, 0x2522, 0x34AB, 0x0630, 0x17B9,
    0xEF4E, 0xFEC7, 0xCC5C, 0xDDD5, 0xA96A, 0xB8E3, 0x8A78, 0x9BF1,
    0x7387, 0x620E, 0x5095, 0x411C, 0x35A3, 0x242A, 0x16B1, 0x0738,
    0xFFCF, 0xEE46, 0xDCDD, 0xCD54, 0xB9EB, 0xA862, 0x9AF9, 0x8B70,
    0x8408, 0x9581, 0xA71A, 0xB693, 0xC22C, 0xD3A5, 0xE13E, 0xF0B7,
    0x0840, 0x19C9, 0x2B52, 0x3ADB, 0x4E64, 0x5FED, 0x6D76, 0x7CFF,
    0x9489, 0x8500, 0xB79B, 0xA612, 0xD2AD, 0xC324, 0xF1BF, 0xE036,
    0x18C1, 0x0948, 0x3BD3, 0x2A5A, 0x5EE5, 0x4F6C, 0x7DF7, 0x6C7E,
    0xA50A, 0xB483, 0x8618, 0x9791, 0xE32E, 0xF2A7, 0xC03C, 0xD1B5,
    0x2942, 0x38CB, 0x0A50, 0x1BD9, 0x6F66, 0x7EEF, 0x4C74, 0x5DFD,
    0xB58B, 0xA402, 0x9699, 0x8710, 0xF3AF, 0xE226, 0xD0BD, 0xC134,
    0x39C3, 0x284A, 0x1AD1, 0x0B58, 0x7FE7, 0x6E6E, 0x5CF5, 0x4D7C,
    0xC60C, 0xD785, 0xE51E, 0xF497, 0x8028, 0x91A1, 0xA33A, 0xB2B3,
    0x4A44, 0x5BCD, 0x6956, 0x78DF, 0x0C60, 0x1DE9, 0x2F72, 0x3EFB,
    0xD68D, 0xC704, 0xF59F, 0xE416, 0x90A9, 0x8120, 0xB3BB, 0xA232,
    0x5AC5, 0x4B4C, 0x79D7, 0x685E, 0x1CE1, 0x0D68, 0x3FF3, 0x2E7A,
    0xE70E, 0xF687, 0xC41C, 0xD595, 0xA12A, 0xB0A3, 0x8238, 0x93B1,
    0x6B46, 0x7ACF, 0x4854, 0x59DD, 0x2D62, 0x3CEB, 0x0E70, 0x1FF9,
    0xF78F, 0xE606, 0xD49D, 0xC514, 0xB1AB, 0xA022, 0x92B9, 0x8330,
    0x7BC7, 0x6A4E, 0x58D5, 0x495C, 0x3DE3, 0x2C6A, 0x1EF1, 0x0F78,
};

constexpr size_t   kMinFrameBytes         = 17; // 14 address + 1 control + 2 FCS
constexpr size_t   kMinRawBits            = kMinFrameBytes * 8;
constexpr uint16_t kCrcValidResidue       = 0xF0B8u;
constexpr size_t   kMaxLowConfCandidates  = 14;
constexpr float    kLowConfThreshold      = 0.70f;
constexpr size_t   kNoFlip                = std::numeric_limits<size_t>::max();
constexpr size_t   kMaxRepairedInfoBytes  = 256;

bool isValidRepairedPid(uint8_t pid)
{
    switch (pid) {
    case 0xF0u: // No layer 3
    case 0xCFu: // NET/ROM
    case 0xCCu: // ARPA IP
    case 0xCDu: // ARPA ARP
    case 0x01u: // ISO 8208
    case 0x06u: // Compressed TCP/IP
    case 0x07u: // Uncompressed TCP/IP
    case 0x08u: // Segmentation fragment
    case 0xCEu: // FlexNet
        return true;
    default:
        return false;
    }
}

bool isValidCallChar(uint8_t ch)
{
    return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

// Re-decode a raw NRZI stream with up to two bit flips, unstuff HDLC bits,
// reject embedded flags/aborts/misalignment, and check CRC-16/X.25 residue.
bool decodeAndCheckRawNrzi(const uint8_t* rawBits,
                           size_t count,
                           uint8_t startPrevNrzi,
                           size_t flip1,
                           size_t flip2,
                           std::array<uint8_t, HdlcCodec::kMaxFrameBytes>& outBytes,
                           size_t& outSize)
{
    uint8_t prevNrzi    = startPrevNrzi ? 1u : 0u;
    int     ones        = 0;
    uint8_t currentByte = 0;
    int     bitIndex    = 0;
    size_t  byteCount   = 0;
    uint16_t crc        = 0xFFFFu;

    for (size_t i = 0; i < count; ++i) {
        uint8_t tone = rawBits[i] ? 1u : 0u;
        if (i == flip1 || i == flip2) {
            tone ^= 1u;
        }

        const uint8_t decoded = (tone == prevNrzi) ? 1u : 0u;
        prevNrzi = tone;

        if (decoded != 0u) {
            ++ones;
            // Inside a stuffed HDLC frame body, 6 consecutive ones can never
            // occur (signals either an embedded 0x7E flag or an abort).
            if (ones >= 6) {
                return false;
            }
            currentByte |= static_cast<uint8_t>(1u << bitIndex);
        } else {
            if (ones == 5) {
                ones = 0;
                continue; // discard stuffed zero
            }
            ones = 0;
        }

        ++bitIndex;
        if (bitIndex == 8) {
            if (byteCount >= HdlcCodec::kMaxFrameBytes) {
                return false;
            }
            outBytes[byteCount++] = currentByte;
            crc = static_cast<uint16_t>((crc >> 8) ^ kCrcTable[(crc ^ currentByte) & 0xFFu]);
            currentByte = 0;
            bitIndex    = 0;
        }
    }

    // The closing flag is outside this buffer. Five trailing ones still
    // require their own stuffed zero, even when the CRC is already valid.
    if (ones == 5 || bitIndex != 0 || byteCount < kMinFrameBytes || crc != kCrcValidResidue) {
        return false;
    }

    outSize = byteCount;
    return true;
}

// Strict AX.25 structural sanity check applied to repaired frames (bitsFlipped >= 1)
// to prevent CRC-16 false positives on noise or heavily corrupted frames.
bool passesSanityCheck(const uint8_t* frame, size_t size, int bitsFlipped)
{
    if (size < kMinFrameBytes) {
        return false;
    }

    const size_t bodyLen = size - 2; // exclude 2-byte FCS
    size_t offset    = 0;
    size_t addrCount = 0;
    bool   foundLast = false;

    for (size_t addrIdx = 0; addrIdx < 10 && offset + 7 <= bodyLen; ++addrIdx) {
        bool seenSpace = false;
        for (size_t j = 0; j < 6; ++j) {
            const uint8_t raw = frame[offset + j];
            if ((raw & 0x01u) != 0u) {
                return false;
            }
            const uint8_t ch = static_cast<uint8_t>(raw >> 1);
            if (ch == ' ') {
                if (j == 0) {
                    return false; // callsign cannot start with space
                }
                seenSpace = true;
            } else {
                if (seenSpace || !isValidCallChar(ch)) {
                    return false;
                }
            }
        }

        const uint8_t ssidByte = frame[offset + 6];
        const bool    isLast   = (ssidByte & 0x01u) != 0u;
        if (addrIdx == 0 && isLast) {
            return false; // destination cannot terminate the address block
        }
        if (bitsFlipped >= 2 && (ssidByte & 0x60u) != 0x60u) {
            return false; // require standard AX.25 v2.x SSID reserved bits
        }

        offset += 7;
        ++addrCount;
        if (isLast) {
            foundLast = true;
            break;
        }
    }

    if (!foundLast || addrCount < 2 || addrCount > 10 || offset >= bodyLen) {
        return false;
    }

    const uint8_t ctrl   = frame[offset++];
    bool          hasPid = false;
    bool          isUi   = false;

    if ((ctrl & 0x01u) == 0x00u) {
        // I-frame
        hasPid = true;
    } else if ((ctrl & 0x03u) == 0x01u) {
        // S-frame: RR (0x01), RNR (0x05), REJ (0x09), SREJ (0x0D)
        const uint8_t sup = ctrl & 0x0Fu;
        if (sup != 0x01u && sup != 0x05u && sup != 0x09u && sup != 0x0Du) {
            return false;
        }
        const size_t rem = bodyLen - offset;
        if (bitsFlipped >= 2) {
            if (rem != 0) {
                return false;
            }
        } else if (rem > 1) {
            return false;
        }
    } else {
        // U-frame (mask P/F bit 0x10)
        const uint8_t u = ctrl & 0xEFu;
        switch (u) {
        case 0x03u: // UI
            hasPid = true;
            isUi   = true;
            break;
        case 0x2Fu: // SABM
        case 0x6Fu: // SABME
        case 0x43u: // DISC
        case 0x0Fu: // DM
        case 0x63u: // UA
            if (offset != bodyLen) {
                return false;
            }
            break;
        case 0x87u: { // FRMR
            const size_t rem = bodyLen - offset;
            if (rem != 3 && rem != 5) {
                return false;
            }
            break;
        }
        case 0xAFu: // XID
        case 0xE3u: // TEST
            if (bodyLen - offset > kMaxRepairedInfoBytes) {
                return false;
            }
            break;
        default:
            return false;
        }
    }

    if (hasPid) {
        if (offset >= bodyLen) {
            return false;
        }
        const uint8_t pid = frame[offset++];
        if (!isValidRepairedPid(pid)) {
            return false;
        }

        const size_t infoLen = bodyLen - offset;
        if (infoLen > kMaxRepairedInfoBytes) {
            return false;
        }

        if (bitsFlipped >= 2 && pid == 0xF0u) {
            if (isUi && infoLen == 0) {
                return false;
            }
            const bool isMicE = (infoLen >= 9
                && (frame[offset] == '`' || frame[offset] == '\''));
            for (size_t k = 0; k < infoLen; ++k) {
                const uint8_t c = frame[offset + k];
                if (isMicE && k >= 1 && k <= 8) {
                    if (c < 0x1Cu || c > 0x7Fu) {
                        return false;
                    }
                } else {
                    const bool printable = (c >= 0x20u && c <= 0x7Eu)
                        || c == '\r' || c == '\n' || c == '\t';
                    if (!printable) {
                        return false;
                    }
                }
            }
        }
    }

    return true;
}

} // namespace

void HdlcCodec::reset()
{
    m_state = State::Searching;
    m_complete = false;
    m_aborted  = false;
    m_fcsValid = false;
    m_prevNrzi = 0;
    m_patDet   = 0;
    m_currentByte = 0;
    m_bitIndex    = 0;
    m_frameByteCount     = 0;
    m_rawNrziCount       = 0;
    m_frameStartPrevNrzi = 0;
    m_rawOverflow        = false;
    m_frameSizeBits  = 0;
    m_preambleCount  = 0;
    m_rawBitsInFrame = 0;
    m_bitsAfterFlag  = 0;
    m_actualFcs   = {};
    m_expectedFcs = {};
}

int HdlcCodec::bitstreamSize() const
{
    if (m_state != State::InFrame) {
        return 0;
    }
    return static_cast<int>(m_frameByteCount) * 8 + m_bitIndex;
}

void HdlcCodec::beginFrame()
{
    m_currentByte        = 0;
    m_bitIndex           = 0;
    m_frameByteCount     = 0;
    m_rawNrziCount       = 0;
    m_frameStartPrevNrzi = m_prevNrzi;
    m_rawOverflow        = false;
    m_rawBitsInFrame     = 0;
    m_bitsAfterFlag      = 0;
    m_fcsValid           = false;
    m_aborted            = false;
}

void HdlcCodec::appendRawBit(uint8_t nrziTone, float confidence)
{
    if (m_rawNrziCount < kMaxRawBits) {
        m_rawNrziBits[m_rawNrziCount] = nrziTone;
        m_rawBitConf[m_rawNrziCount]  = confidence;
        ++m_rawNrziCount;
    } else {
        m_rawOverflow = true;
    }
}

void HdlcCodec::accumulateBit(uint8_t bit)
{
    if (bit) {
        m_currentByte |= static_cast<uint8_t>(1u << m_bitIndex);
    }
    ++m_bitIndex;

    if (m_bitIndex == 8) {
        if (m_frameByteCount < kMaxFrameBytes) {
            m_frameBuffer[m_frameByteCount++] = m_currentByte;
        } else {
            // Buffer overflow — abandon frame, return to searching
            m_state  = State::Searching;
            m_patDet = 0;
            beginFrame();
        }
        m_currentByte = 0;
        m_bitIndex    = 0;
    }
}

bool HdlcCodec::closeFrame()
{
    m_complete = true;
    m_state    = State::InPreamble;  // ready for next frame (shared flag)

    // Strip the first 7 bits of the closing 0x7E flag that were recorded
    // before the 8th (closing zero) bit triggered closeFrame().
    if (m_rawOverflow || m_rawNrziCount < 7) {
        m_rawNrziCount = 0;
    } else {
        m_rawNrziCount -= 7;
    }

    m_frameSizeBits = m_rawBitsInFrame;
    m_bitsAfterFlag = 0;  // ready for postamble flag detection in InPreamble

    // A valid AX.25 frame body is always a whole number of bytes.  After the
    // last complete data byte (m_bitIndex==0), the 7 flag bits that precede
    // the closing flag zero accumulate in m_currentByte; m_bitIndex reaches 7.
    // Any other value means the frame wasn't byte-aligned -> reject exact FCS
    // (raw NRZI bits remain intact for tryRepairLastFrame()).
    if (m_bitIndex != 7 || m_frameByteCount < 2) {
        m_fcsValid = false;
        return true;
    }

    // Compute expected FCS over frame[0..N-3] (all bytes except the 2 FCS bytes).
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i + 2 < m_frameByteCount; ++i) {
        crc = static_cast<uint16_t>((crc >> 8) ^ kCrcTable[(crc ^ m_frameBuffer[i]) & 0xFFu]);
    }
    crc ^= 0xFFFFu;

    m_expectedFcs[0] = static_cast<uint8_t>(crc & 0xFFu);
    m_expectedFcs[1] = static_cast<uint8_t>((crc >> 8) & 0xFFu);

    m_actualFcs[0] = m_frameBuffer[m_frameByteCount - 2];
    m_actualFcs[1] = m_frameBuffer[m_frameByteCount - 1];

    m_fcsValid = (m_actualFcs == m_expectedFcs);
    return true;
}

bool HdlcCodec::processBit(uint8_t nrziTone)
{
    return processBit(nrziTone, 1.0f);
}

bool HdlcCodec::processBit(uint8_t nrziTone, float confidence)
{
    const uint8_t tone = nrziTone ? 1u : 0u;

    // Deferred reset: clear complete/aborted flags at the start of the next call
    // so callers can read frameData()/rawNrziBits() after closeFrame() returns.
    if (m_complete) {
        m_complete = false;
        m_aborted  = false;
        beginFrame();
    }

    // NRZI decode: no transition = 1 (mark held), transition = 0 (space).
    const uint8_t decoded = (tone == m_prevNrzi) ? 1u : 0u;
    m_prevNrzi = tone;

    // Shift new decoded bit into the rolling pattern register, newest at MSB.
    m_patDet = static_cast<uint8_t>((m_patDet >> 1) | (decoded << 7));

    switch (m_state) {

    case State::Searching:
        if (m_patDet == 0x7E) {
            m_state = State::InPreamble;
            m_preambleCount = 1;
            beginFrame();
        }
        break;

    // InPreamble: require 8 consecutive non-flag raw bits before InFrame so
    // consecutive preamble flags reset cleanly without entering InFrame.
    // Bit-unstuffing stays active so a frame whose first byte contains five
    // consecutive ones never absorbs its stuffed zero.
    // Abort on eight ones, not seven: a tone error between the last two flags
    // leaves fourteen, and the six after the abort still complete the last flag.
    case State::InPreamble:
        if (m_patDet == 0x7E) {
            ++m_preambleCount;
            beginFrame();
        } else if (m_patDet == 0xFF) {
            m_state  = State::Searching;
            m_patDet = 0;
            beginFrame();
        } else {
            appendRawBit(tone, confidence);
            ++m_rawBitsInFrame;
            ++m_bitsAfterFlag;
            if ((m_patDet >> 2) != 0x1F) {
                accumulateBit(decoded);
            }
            if (m_state == State::InPreamble && m_bitsAfterFlag >= 8) {
                m_state = State::InFrame;
            }
        }
        break;

    case State::InFrame:
        ++m_rawBitsInFrame;

        // Priority 1 — Flag (checked before stuffing; 0x7E matches both).
        if (m_patDet == 0x7E) {
            return closeFrame();
        }

        // Priority 2 — Abort: 7 or 8 consecutive ones.
        if (m_patDet == 0xFE || m_patDet == 0xFF) {
            m_aborted = true;
            m_state   = State::Searching;
            m_patDet  = 0;
            beginFrame();
            break;
        }

        appendRawBit(tone, confidence);

        // Priority 3 — Bit stuffing: discard stuffed zero after 5 ones.
        if ((m_patDet >> 2) == 0x1F) {
            break;
        }

        accumulateBit(decoded);
        break;
    }

    return false;
}

HdlcCodec::FcsRepairResult HdlcCodec::tryRepairLastFrame(FcsFixLevel level) const
{
    if (!m_complete) {
        return {};
    }

    if (m_fcsValid && m_frameByteCount >= kMinFrameBytes) {
        FcsRepairResult exact;
        exact.ok          = true;
        exact.bitsFlipped = 0;
        exact.frameSize   = m_frameByteCount;
        std::copy_n(m_frameBuffer.data(), m_frameByteCount, exact.frameData.data());
        return exact;
    }

    if (m_rawOverflow || m_rawNrziCount < kMinRawBits) {
        return {};
    }

    return tryRepairRawNrzi(m_rawNrziBits.data(),
                            m_rawBitConf.data(),
                            m_rawNrziCount,
                            m_frameStartPrevNrzi,
                            level);
}

HdlcCodec::FcsRepairResult HdlcCodec::tryRepairRawNrzi(const uint8_t* rawBits,
                                                       const float* rawConf,
                                                       size_t count,
                                                       uint8_t prevNrzi,
                                                       FcsFixLevel level)
{
    FcsRepairResult result;
    if (!rawBits || count < kMinRawBits || count > kMaxRawBits) {
        return result;
    }

    // Stage 0: exact 0-error decode (supports cross-lane soft combining).
    if (decodeAndCheckRawNrzi(rawBits, count, prevNrzi, kNoFlip, kNoFlip,
                              result.frameData, result.frameSize)) {
        result.ok          = true;
        result.bitsFlipped = 0;
        return result;
    }

    if (level == FcsFixLevel::None) {
        return result;
    }

    // Order raw bit indices by ascending confidence (least-confident first).
    std::array<uint16_t, kMaxRawBits> order{};
    for (size_t i = 0; i < count; ++i) {
        order[i] = static_cast<uint16_t>(i);
    }
    if (rawConf != nullptr) {
        std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(count),
                  [rawConf](uint16_t a, uint16_t b) {
                      if (rawConf[a] != rawConf[b]) {
                          return rawConf[a] < rawConf[b];
                      }
                      return a < b;
                  });
    }

    // Stage 1 uses the single-bit search of Dire Wolf -F 1. Candidate
    // acceptance follows our own AX.25 sanity checks below.
    for (size_t k = 0; k < count; ++k) {
        const size_t idx = order[k];
        if (decodeAndCheckRawNrzi(rawBits, count, prevNrzi, idx, kNoFlip,
                                  result.frameData, result.frameSize)
            && passesSanityCheck(result.frameData.data(), result.frameSize, 1)) {
            result.ok          = true;
            result.bitsFlipped = 1;
            return result;
        }
    }

    if (level == FcsFixLevel::Single) {
        return result;
    }

    // Stage 2a: adjacent 2-raw-bit flips (i, i+1), ordered by combined confidence.
    const size_t adjCount = count - 1;
    std::array<uint16_t, kMaxRawBits> adjOrder{};
    for (size_t i = 0; i < adjCount; ++i) {
        adjOrder[i] = static_cast<uint16_t>(i);
    }
    if (rawConf != nullptr) {
        std::sort(adjOrder.begin(), adjOrder.begin() + static_cast<std::ptrdiff_t>(adjCount),
                  [rawConf](uint16_t a, uint16_t b) {
                      const float ca = rawConf[a] + rawConf[a + 1];
                      const float cb = rawConf[b] + rawConf[b + 1];
                      if (ca != cb) {
                          return ca < cb;
                      }
                      return a < b;
                  });
    }

    for (size_t k = 0; k < adjCount; ++k) {
        const size_t idx = adjOrder[k];
        if (decodeAndCheckRawNrzi(rawBits, count, prevNrzi, idx, idx + 1,
                                  result.frameData, result.frameSize)
            && passesSanityCheck(result.frameData.data(), result.frameSize, 2)) {
            result.ok          = true;
            result.bitsFlipped = 2;
            return result;
        }
    }

    // Stage 2b: non-adjacent pairs among top-K lowest-confidence bits,
    // strictly gated on soft confidence < kLowConfThreshold.
    if (rawConf != nullptr) {
        std::array<uint16_t, kMaxLowConfCandidates> lowConf{};
        size_t lowCount = 0;
        for (size_t k = 0; k < count && lowCount < kMaxLowConfCandidates; ++k) {
            const uint16_t idx = order[k];
            if (rawConf[idx] < kLowConfThreshold) {
                lowConf[lowCount++] = idx;
            } else {
                break; // order[] is sorted ascending by confidence
            }
        }

        if (lowCount >= 2) {
            struct PairCandidate {
                uint16_t a;
                uint16_t b;
                float    score;
            };
            constexpr size_t kMaxPairs = kMaxLowConfCandidates * (kMaxLowConfCandidates - 1) / 2;
            std::array<PairCandidate, kMaxPairs> pairs{};
            size_t pairCount = 0;

            for (size_t i = 0; i < lowCount; ++i) {
                for (size_t j = i + 1; j < lowCount; ++j) {
                    const uint16_t a = lowConf[i];
                    const uint16_t b = lowConf[j];
                    const uint16_t diff = (a > b) ? static_cast<uint16_t>(a - b)
                                                  : static_cast<uint16_t>(b - a);
                    if (diff == 1u) {
                        continue; // already checked in Stage 2a
                    }
                    pairs[pairCount++] = {a, b, rawConf[a] + rawConf[b]};
                }
            }

            std::sort(pairs.begin(), pairs.begin() + static_cast<std::ptrdiff_t>(pairCount),
                      [](const PairCandidate& x, const PairCandidate& y) {
                          if (x.score != y.score) {
                              return x.score < y.score;
                          }
                          if (x.a != y.a) {
                              return x.a < y.a;
                          }
                          return x.b < y.b;
                      });

            for (size_t k = 0; k < pairCount; ++k) {
                if (decodeAndCheckRawNrzi(rawBits, count, prevNrzi, pairs[k].a, pairs[k].b,
                                          result.frameData, result.frameSize)
                    && passesSanityCheck(result.frameData.data(), result.frameSize, 2)) {
                    result.ok          = true;
                    result.bitsFlipped = 2;
                    return result;
                }
            }
        }
    }

    return result;
}

} // namespace AetherSDR
