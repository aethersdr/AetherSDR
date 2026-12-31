#pragma once

#include "LiveSnapshot.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace AetherSDR {

// The noise reduction methods, in the order AetherRX lists them.
enum class NrMethod : std::uint32_t { None, Nr2, Nr4, Mnr, Dfnr, Rn2, Bnr, Nnr };

// The received audio around the noise reduction, mono, oldest sample first.
// Both sides are the same moment: the method's delay is taken out.
struct NrLive {
    static constexpr int kSamples = 2048;
    std::uint32_t blocks{0};  // counts up while audio flows
    std::uint32_t rate{24000};
    NrMethod method{NrMethod::None};
    std::array<float, kSamples> before{};
    std::array<float, kSamples> after{};
};

// Keeps the audio before and after the noise reduction for AetherRX's picture.
// The audio thread feeds it; it costs one atomic load while nobody watches.
class NrTap {
public:
    // Any thread, in pairs.
    void watch() noexcept { m_watchers.fetch_add(1, std::memory_order_relaxed); }
    void unwatch() noexcept { m_watchers.fetch_sub(1, std::memory_order_relaxed); }

    [[nodiscard]] bool isWatched() const noexcept
    { return m_watchers.load(std::memory_order_relaxed) > 0; }

    // Audio thread. Interleaved stereo; the two sides may differ in length,
    // because a method that works in blocks holds audio back. `source` tells
    // streams apart: a second one waits until the first has been quiet.
    // `delayFrames` is how far `after` runs behind `before`.
    void feed(const void* source, NrMethod method, int rate, int delayFrames,
              const float* before, int beforeFrames,
              const float* after, int afterFrames, std::int64_t nowMs) noexcept;

    bool read(NrLive& live) const noexcept { return m_live.read(live); }

private:
    static constexpr int kBefore = 1 << 14;  // 2048 and the longest delay at 48 kHz
    static constexpr std::int64_t kQuietMs = 300;

    std::atomic<int> m_watchers{0};
    LiveSnapshot<NrLive> m_live;

    // Audio thread only.
    std::array<float, kBefore> m_before{};
    std::array<float, NrLive::kSamples> m_after{};
    std::uint32_t m_beforeCount{0};  // ever written since the last restart
    std::uint32_t m_afterCount{0};
    int m_sincePublish{0};
    const void* m_source{nullptr};
    std::int64_t m_fedMs{0};
    NrLive m_next;
};

// How far a method's output runs behind its input, in frames at `rate` (24000
// or 48000). NR2 and NNR depend on their setup and say it themselves.
[[nodiscard]] int nrDelayFrames(NrMethod method, int rate) noexcept;

}  // namespace AetherSDR
