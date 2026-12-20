#pragma once

#include <cstddef>
#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <vector>

#include "core/backends/icom/IcomProtocol.h"

namespace AetherSDR::icom {

[[nodiscard]] bool codecSupported(AudioCodec c) noexcept;
[[nodiscard]] int  codecChannels(AudioCodec c) noexcept;

[[nodiscard]] std::vector<float> decodeAudio(AudioCodec codec,
                                              std::span<const std::uint8_t> payload);

[[nodiscard]] std::vector<std::uint8_t> encodeAudio(AudioCodec codec,
                                                     std::span<const float> mono);

class TxPacketizer {
public:
    struct Chunk {
        std::vector<std::uint8_t> bytes;
    };

    explicit TxPacketizer(AudioCodec codec = AudioCodec::Lpcm1ch16) : m_codec(codec) {}

    void submit(std::span<const float> mono);

    [[nodiscard]] std::vector<Chunk> takeFrame();

    void flush() noexcept;

    [[nodiscard]] std::size_t padToFrame();

    [[nodiscard]] std::size_t pendingBytes() const noexcept { return m_pending.size(); }

    void setMaxPendingBytes(std::size_t maxBytes) noexcept;
    [[nodiscard]] std::size_t maxPendingBytes() const noexcept { return m_maxPendingBytes; }

    void setTrimTargetBytes(std::size_t targetBytes) noexcept;
    [[nodiscard]] std::size_t trimTargetBytes() const noexcept { return m_trimTargetBytes; }

    std::size_t trimOldestFramesTo(std::size_t targetBytes) noexcept;

    [[nodiscard]] std::uint64_t droppedFrames() const noexcept { return m_droppedFrames; }
    [[nodiscard]] std::uint64_t droppedBytes() const noexcept { return m_droppedBytes; }

    static constexpr std::size_t kMaxPendingBytes = 24000;
    static constexpr std::size_t kLiveVoiceMaxPendingBytes = 4 * kAudioFrameBytes;
    static constexpr std::size_t kLiveVoiceTrimTargetBytes = 2 * kAudioFrameBytes;

private:
    [[nodiscard]] std::size_t sampleBytes() const noexcept;
    std::size_t dropOldestBytes(std::size_t minBytesToDrop) noexcept;

    AudioCodec m_codec;
    std::size_t m_maxPendingBytes = kMaxPendingBytes;
    std::size_t m_trimTargetBytes = kMaxPendingBytes;
    std::uint64_t m_droppedFrames = 0;
    std::uint64_t m_droppedBytes = 0;
    std::deque<std::uint8_t> m_pending;
};

class RxAssembler {
public:
    explicit RxAssembler(AudioCodec codec = AudioCodec::Lpcm1ch16) : m_codec(codec) {}

    [[nodiscard]] std::vector<float> accept(std::span<const std::uint8_t> payload);

    [[nodiscard]] std::vector<float> concealLoss(int packets, int sampleRateHz);

    [[nodiscard]] std::vector<std::vector<float>> concealBefore(
        std::span<const std::uint8_t> payload, std::uint16_t mediaSequence);

private:
    AudioCodec m_codec;
    std::vector<std::uint8_t> m_partialFrame;
    std::optional<std::uint16_t> m_mediaSequence;
    std::array<std::size_t,3> m_fragmentBytes{};
    int m_fragmentPhase = 0;
    int m_consecutiveFragments = 0;
};

}
