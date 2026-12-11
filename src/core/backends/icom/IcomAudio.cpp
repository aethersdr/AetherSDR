#include "core/backends/icom/IcomAudio.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR::icom {
namespace {

constexpr float kInt16Scale = 32768.0f;
constexpr int kMaxRxConcealPackets = 64;

std::int16_t toInt16(float v) noexcept
{
    const float clamped = std::clamp(v, -1.0f, 1.0f);
    return static_cast<std::int16_t>(std::lround(clamped * 32767.0f));
}

// ITU-T G.711 μ-law expansion. Present because the codec negotiation is ours to
// make and a constrained WAN uplink is a real reason to halve the bitrate.
float uLawToFloat(std::uint8_t u) noexcept
{
    u = static_cast<std::uint8_t>(~u);
    const int sign     = u & 0x80;
    const int exponent = (u >> 4) & 0x07;
    const int mantissa = u & 0x0f;
    int sample = ((mantissa << 3) + 0x84) << exponent;
    sample -= 0x84;
    return static_cast<float>(sign ? -sample : sample) / kInt16Scale;
}

std::uint8_t floatToULaw(float v) noexcept
{
    constexpr int kBias = 0x84;
    constexpr int kClip = 32635;
    int sample = toInt16(v);
    int sign = (sample >> 8) & 0x80;
    if (sign)
        sample = -sample;
    sample = std::min(sample, kClip);
    sample += kBias;

    int exponent = 7;
    for (int mask = 0x4000; (sample & mask) == 0 && exponent > 0; mask >>= 1)
        --exponent;
    const int mantissa = (sample >> (exponent + 3)) & 0x0f;
    return static_cast<std::uint8_t>(~(sign | (exponent << 4) | mantissa));
}

}  // namespace

// ---------------------------------------------------------------------------
// Codecs
// ---------------------------------------------------------------------------

bool codecSupported(AudioCodec c) noexcept
{
    switch (c) {
    case AudioCodec::ULaw1ch8:
    case AudioCodec::Lpcm1ch8:
    case AudioCodec::Lpcm1ch16:
    case AudioCodec::Lpcm2ch16:
        return true;
    // Opus and ADPCM are deliberately unimplemented. Refusing them at
    // negotiation is the point: requesting a codec we cannot decode and then
    // feeding the bytes through the LPCM path produces full-scale noise into
    // the operator's headphones, which is a genuinely harmful failure.
    case AudioCodec::Opus1ch:
    case AudioCodec::Adpcm1ch:
        return false;
    }
    return false;
}

int codecChannels(AudioCodec c) noexcept
{
    return c == AudioCodec::Lpcm2ch16 ? 2 : 1;
}

std::vector<float> decodeAudio(AudioCodec codec, std::span<const std::uint8_t> payload)
{
    std::vector<float> out;
    switch (codec) {
    case AudioCodec::Lpcm1ch16:
    case AudioCodec::Lpcm2ch16: {
        // Little-endian signed 16-bit. An odd trailing byte means a truncated
        // payload; dropping it is right — synthesising a sample from half a
        // word puts a full-scale click in the audio.
        const std::size_t n = payload.size() / 2;
        out.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            const auto lo = static_cast<std::uint16_t>(payload[i * 2]);
            const auto hi = static_cast<std::uint16_t>(payload[i * 2 + 1]);
            out[i] = static_cast<std::int16_t>(lo | (hi << 8)) / kInt16Scale;
        }
        break;
    }
    case AudioCodec::Lpcm1ch8: {
        // UNSIGNED 8-bit, centred on 128 — not signed. Reading it as signed
        // gives audio that is inverted around the midpoint and sounds like
        // heavy distortion rather than like a decode error.
        out.resize(payload.size());
        for (std::size_t i = 0; i < payload.size(); ++i)
            out[i] = (static_cast<float>(payload[i]) - 128.0f) / 128.0f;
        break;
    }
    case AudioCodec::ULaw1ch8: {
        out.resize(payload.size());
        for (std::size_t i = 0; i < payload.size(); ++i)
            out[i] = uLawToFloat(payload[i]);
        break;
    }
    default:
        break;   // unsupported codec: no samples, never garbage
    }
    return out;
}

std::vector<std::uint8_t> encodeAudio(AudioCodec codec, std::span<const float> mono)
{
    std::vector<std::uint8_t> out;
    switch (codec) {
    case AudioCodec::Lpcm1ch16:
    case AudioCodec::Lpcm2ch16: {
        out.resize(mono.size() * 2);
        for (std::size_t i = 0; i < mono.size(); ++i) {
            const auto s = static_cast<std::uint16_t>(toInt16(mono[i]));
            out[i * 2]     = static_cast<std::uint8_t>(s & 0xff);
            out[i * 2 + 1] = static_cast<std::uint8_t>((s >> 8) & 0xff);
        }
        break;
    }
    case AudioCodec::Lpcm1ch8: {
        out.resize(mono.size());
        for (std::size_t i = 0; i < mono.size(); ++i)
            out[i] = static_cast<std::uint8_t>(
                std::clamp(std::lround(mono[i] * 127.0f) + 128L, 0L, 255L));
        break;
    }
    case AudioCodec::ULaw1ch8: {
        out.resize(mono.size());
        for (std::size_t i = 0; i < mono.size(); ++i)
            out[i] = floatToULaw(mono[i]);
        break;
    }
    default:
        break;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Transmit packetisation
// ---------------------------------------------------------------------------

std::size_t TxPacketizer::sampleBytes() const noexcept
{
    if (m_codec == AudioCodec::Lpcm2ch16) {
        return 4;
    }
    if (m_codec == AudioCodec::Lpcm1ch16) {
        return 2;
    }
    return 1;
}

std::size_t TxPacketizer::dropOldestBytes(std::size_t minBytesToDrop) noexcept
{
    if (minBytesToDrop == 0 || m_pending.empty()) {
        return 0;
    }
    const std::size_t stepBytes = sampleBytes();
    std::size_t drop = ((minBytesToDrop + kAudioFrameBytes - 1) / kAudioFrameBytes)
        * kAudioFrameBytes;
    if (drop > m_pending.size()) {
        drop = ((minBytesToDrop + stepBytes - 1) / stepBytes) * stepBytes;
        drop = std::min(drop, m_pending.size() - (m_pending.size() % stepBytes));
    }
    if (drop == 0) {
        return 0;
    }
    m_pending.erase(m_pending.begin(),
                    m_pending.begin() + static_cast<std::ptrdiff_t>(drop));
    m_droppedBytes += drop;
    m_droppedFrames += (drop + kAudioFrameBytes - 1) / kAudioFrameBytes;
    return drop;
}

void TxPacketizer::setMaxPendingBytes(std::size_t maxBytes) noexcept
{
    m_maxPendingBytes = std::max(maxBytes, kAudioFrameBytes);
    m_trimTargetBytes = m_maxPendingBytes;
    if (m_pending.size() > m_maxPendingBytes) {
        (void)dropOldestBytes(m_pending.size() - m_maxPendingBytes);
    }
}

void TxPacketizer::setTrimTargetBytes(std::size_t targetBytes) noexcept
{
    m_trimTargetBytes = std::clamp(targetBytes, kAudioFrameBytes, m_maxPendingBytes);
}

std::size_t TxPacketizer::trimOldestFramesTo(std::size_t targetBytes) noexcept
{
    if (m_pending.size() <= targetBytes) {
        return 0;
    }
    return dropOldestBytes(m_pending.size() - targetBytes);
}

void TxPacketizer::submit(std::span<const float> mono)
{
    const auto bytes = encodeAudio(m_codec, mono);
    m_pending.insert(m_pending.end(), bytes.begin(), bytes.end());

    // Drop the OLDEST on overflow. On transmit the freshest audio is what
    // matters; keeping a backlog just means the operator's voice arrives late
    // and keeps getting later.
    if (m_pending.size() > m_maxPendingBytes) {
        const std::size_t target = std::min(m_trimTargetBytes, m_maxPendingBytes);
        (void)dropOldestBytes(m_pending.size() - target);
    }
}

std::vector<TxPacketizer::Chunk> TxPacketizer::takeFrame()
{
    if (m_pending.size() < kAudioFrameBytes)
        return {};   // short frames read as a discontinuity to the radio's jitter buffer

    std::vector<std::uint8_t> frame;
    frame.reserve(kAudioFrameBytes);
    for (std::size_t i = 0; i < kAudioFrameBytes; ++i) {
        frame.push_back(m_pending.front());
        m_pending.pop_front();
    }

    std::vector<Chunk> chunks;
    chunks.reserve(2);
    chunks.push_back({std::vector<std::uint8_t>(frame.begin(),
                                                frame.begin() + kAudioSplitLarge)});
    chunks.push_back({std::vector<std::uint8_t>(frame.begin() + kAudioSplitLarge, frame.end())});
    return chunks;
}

void TxPacketizer::flush() noexcept { m_pending.clear(); }

std::size_t TxPacketizer::padToFrame()
{
    const std::size_t remainder = m_pending.size() % kAudioFrameBytes;
    if (remainder == 0) {
        return 0;
    }

    // Never evict to make room. The cap in submit() bounds LATENCY for a
    // continuous producer; padding is the end of a finite stream, adds less
    // than one frame, and nothing follows it. Dropping the oldest frame here
    // would punch a 20 ms hole into unsent audio of the very packet the
    // padding exists to complete — an FCS failure by another route.
    const std::size_t missing = kAudioFrameBytes - remainder;
    std::uint8_t silenceByte = 0x00;
    if (m_codec == AudioCodec::Lpcm1ch8) {
        silenceByte = 0x80;
    } else if (m_codec == AudioCodec::ULaw1ch8) {
        silenceByte = 0xFF;
    }
    m_pending.insert(m_pending.end(), missing, silenceByte);
    return missing;
}

// ---------------------------------------------------------------------------
// Receive reassembly
// ---------------------------------------------------------------------------

std::vector<float> RxAssembler::accept(std::span<const std::uint8_t> payload)
{
    if (m_codec != AudioCodec::Lpcm2ch16) { return decodeAudio(m_codec, payload); }
    // A UDP payload boundary need not be a stereo-frame boundary. Retain
    // incomplete frames so one packet cannot swap MAIN and SUB thereafter.
    std::vector<std::uint8_t> bytes = std::move(m_partialFrame);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    const std::size_t complete = bytes.size() - bytes.size() % 4;
    m_partialFrame.assign(bytes.begin() + complete, bytes.end());
    return decodeAudio(m_codec, std::span<const std::uint8_t>(bytes).first(complete));
}

std::vector<float> RxAssembler::concealLoss(int packets, int sampleRateHz)
{
    m_partialFrame.clear();
    if (packets <= 0 || sampleRateHz <= 0 || sampleRateHz > static_cast<int>(kAudioRateHz)
        || m_codec == AudioCodec::Lpcm2ch16)
        return {};
    // 10 ms per packet is the AVERAGE across the unequal pair, and averaging is
    // exactly the right use of it here: we are filling a hole whose true length
    // we cannot know, and silence of approximately the right duration keeps the
    // stream's timing from walking.
    const std::size_t perPacket = static_cast<std::size_t>(sampleRateHz) / 100;
    return std::vector<float>(perPacket * static_cast<std::size_t>(std::min(packets, kMaxRxConcealPackets))
        * codecChannels(m_codec), 0.0f);
}

std::vector<std::vector<float>> RxAssembler::concealBefore(
    std::span<const std::uint8_t> payload, std::uint16_t mediaSequence)
{
    if (m_codec != AudioCodec::Lpcm2ch16) { return {}; }
    std::vector<std::vector<float>> silence;
    const bool ready = m_consecutiveFragments >= 6
        && std::ranges::count(m_fragmentBytes, 1364) == 2
        && std::ranges::count(m_fragmentBytes, 1112) == 1;
    if (m_mediaSequence) {
        const auto distance = static_cast<std::uint16_t>(mediaSequence - *m_mediaSequence);
        if (distance == 0 || distance > kMaxRxConcealPackets) {
            // A restart/unknown discontinuity withdraws the learned geometry.
            m_fragmentBytes = {};
            m_consecutiveFragments = 0;
            m_fragmentPhase = 0;
            m_partialFrame.clear();
        } else {
            const int target = (m_fragmentPhase + distance) % 3;
            if (ready && m_fragmentBytes[target] == payload.size()) {
                for (int offset = 1; offset < distance; ++offset) {
                    const auto bytes = m_fragmentBytes[(m_fragmentPhase + offset) % 3];
                    silence.emplace_back(bytes / sizeof(std::int16_t), 0.0f);
                }
            } else if (distance != 1) {
                m_fragmentBytes = {};
                m_consecutiveFragments = 0;
            }
            if (distance != 1) { m_partialFrame.clear(); }
            m_fragmentPhase = target;
        }
    }
    m_mediaSequence = mediaSequence;
    if (payload.size() != 1364 && payload.size() != 1112) {
        m_fragmentBytes = {};
        m_consecutiveFragments = 0;
    } else {
        auto& size = m_fragmentBytes[m_fragmentPhase];
        if (size && size != payload.size()) {
            m_fragmentBytes = {};
            m_consecutiveFragments = 0;
        }
        m_fragmentBytes[m_fragmentPhase] = payload.size();
        m_consecutiveFragments = std::min(m_consecutiveFragments + 1, 6);
    }
    return silence;
}

}  // namespace AetherSDR::icom
