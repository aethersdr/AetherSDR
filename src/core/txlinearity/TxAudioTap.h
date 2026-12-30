#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

// A lock-free copy of the audio leaving the app, for a listener on another
// thread. One producer (the audio thread), one consumer. While nobody listens
// the producer does one relaxed load. When the consumer falls behind, new
// blocks are dropped and counted; the audio thread never waits.
namespace AetherSDR::txlin {

class TxAudioTap {
public:
    TxAudioTap() : m_samples(kCapacity) {}

    void setEnabled(bool on) { m_enabled.store(on, std::memory_order_release); }
    [[nodiscard]] bool enabled() const { return m_enabled.load(std::memory_order_relaxed); }

    // Stereo in, mean of both channels stored.
    void pushStereo(const std::int16_t* interleaved, std::size_t frames)
    {
        write(frames, [interleaved](std::size_t i) {
            return (float(interleaved[2 * i]) + float(interleaved[2 * i + 1])) / 65536.0f;
        });
    }
    void pushStereo(const float* interleaved, std::size_t frames)
    {
        write(frames, [interleaved](std::size_t i) {
            return 0.5f * (interleaved[2 * i] + interleaved[2 * i + 1]);
        });
    }

    std::size_t pop(float* out, std::size_t max)
    {
        const std::size_t tail = m_tail.load(std::memory_order_relaxed);
        const std::size_t count = std::min(max, m_head.load(std::memory_order_acquire) - tail);
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = m_samples[(tail + i) % kCapacity];
        }
        m_tail.store(tail + count, std::memory_order_release);
        return count;
    }
    [[nodiscard]] std::uint64_t dropped() const { return m_dropped.load(std::memory_order_relaxed); }

private:
    static constexpr std::size_t kCapacity = 32768;   // 1.4 s at 24 kHz

    template <typename Sample>
    void write(std::size_t frames, Sample sample)
    {
        if (!m_enabled.load(std::memory_order_acquire)) {
            return;
        }
        const std::size_t head = m_head.load(std::memory_order_relaxed);
        if (frames > kCapacity - (head - m_tail.load(std::memory_order_acquire))) {
            m_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        for (std::size_t i = 0; i < frames; ++i) {
            m_samples[(head + i) % kCapacity] = sample(i);
        }
        m_head.store(head + frames, std::memory_order_release);
    }

    std::vector<float> m_samples;
    std::atomic<bool> m_enabled{false};
    alignas(64) std::atomic<std::size_t> m_head{0};
    alignas(64) std::atomic<std::size_t> m_tail{0};
    std::atomic<std::uint64_t> m_dropped{0};
};

}  // namespace AetherSDR::txlin
