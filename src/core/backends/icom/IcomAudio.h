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

    static constexpr std::size_t kMaxPendingBytes = 24000;

private:
    AudioCodec m_codec;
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
