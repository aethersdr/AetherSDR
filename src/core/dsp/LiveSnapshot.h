#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace AetherSDR {

// Hands a plain struct from the audio thread to a display. One writer, which
// never waits, locks or allocates; any number of readers, which get a whole
// copy or nothing. T is made of 32-bit members.
template <typename T>
class LiveSnapshot {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) % 4 == 0);

public:
    void publish(const T& value) noexcept
    {
        // Odd while the words change. Every word is stored with release and
        // loaded with acquire, so a reader that saw one new word also sees
        // the count that belongs to it.
        const std::uint32_t sequence = m_sequence.load(std::memory_order_relaxed);
        m_sequence.store(sequence + 1, std::memory_order_relaxed);
        const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
        for (std::size_t i = 0; i < kWords; ++i) {
            std::uint32_t word;
            std::memcpy(&word, bytes + i * 4, 4);
            m_words[i].store(word, std::memory_order_release);
        }
        m_sequence.store(sequence + 2, std::memory_order_release);
    }

    // False, with `value` untouched, before the first publish() or when the
    // writer was in the way every time.
    bool read(T& value) const noexcept
    {
        for (int attempt = 0; attempt < 4; ++attempt) {
            const std::uint32_t before = m_sequence.load(std::memory_order_acquire);
            if (before == 0) {
                return false;
            }
            if (before % 2 != 0) {
                continue;
            }
            std::array<std::uint32_t, kWords> words;
            for (std::size_t i = 0; i < kWords; ++i) {
                words[i] = m_words[i].load(std::memory_order_acquire);
            }
            if (m_sequence.load(std::memory_order_relaxed) == before) {
                std::memcpy(static_cast<void*>(&value), words.data(), sizeof(T));
                return true;
            }
        }
        return false;
    }

private:
    static constexpr std::size_t kWords = sizeof(T) / 4;
    std::atomic<std::uint32_t> m_sequence{0};
    std::array<std::atomic<std::uint32_t>, kWords> m_words{};
};

} // namespace AetherSDR
