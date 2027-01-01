#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <span>
#include <vector>

namespace AetherSDR {

// Turns decoded audio that arrives in bursts into one steady packet per packet
// the radio sends us. A codec decodes a block at a time (40 ms and more), while
// the radio's own sample clock is the rate of rx_stream_in, so that is what
// clocks playout. The vendored D-STAR waveform does the same
// (third_party/smartsdr-dsp, sched_waveform.c).
//
// Playout starts once kPrebufferSamples are waiting. If the queue runs dry it
// stops and fills again, so a gap is one clean gap rather than a run of them.
class FlexWaveformRxPacer {
public:
    // 60 ms at 24 kHz: one 40 ms codec block plus half a block of jitter.
    static constexpr std::size_t kPrebufferSamples = 1440;
    // Audio too short to fill the prebuffer still plays once nothing more has
    // come for this many clock samples (about 160 ms).
    static constexpr std::size_t kStrandedSamples = 3840;
    // 250 ms. Past this the queue is only delay, so the oldest audio goes.
    static constexpr std::size_t kMaxSamples = 6000;

    struct Stats {
        std::size_t underruns = 0;       // ran dry while playing
        std::size_t droppedSamples = 0;  // discarded over kMaxSamples
    };

    void push(std::span<const float> mono)
    {
        m_queue.insert(m_queue.end(), mono.begin(), mono.end());
        m_sinceLastPush = 0;
        if (m_queue.size() > kMaxSamples) {
            const std::size_t excess = m_queue.size() - kPrebufferSamples;
            m_queue.erase(m_queue.begin(), m_queue.begin() + static_cast<std::ptrdiff_t>(excess));
            m_stats.droppedSamples += excess;
        }
    }

    // Exactly n samples, silence where there is no audio to play.
    std::vector<float> pull(std::size_t n)
    {
        std::vector<float> out(n, 0.0f);
        m_sinceLastPush += n;
        if (!m_playing) {
            m_playing = m_queue.size() >= kPrebufferSamples
                || (!m_queue.empty() && m_sinceLastPush >= kStrandedSamples);
        }
        if (!m_playing) { return out; }
        const std::size_t take = std::min(n, m_queue.size());
        const auto end = m_queue.begin() + static_cast<std::ptrdiff_t>(take);
        std::copy(m_queue.begin(), end, out.begin());
        m_queue.erase(m_queue.begin(), end);
        if (take < n) {
            m_playing = false;
            ++m_stats.underruns;
        }
        return out;
    }

    void clear()
    {
        m_queue.clear();
        m_playing = false;
        m_sinceLastPush = 0;
    }

    std::size_t depth() const { return m_queue.size(); }
    Stats stats() const { return m_stats; }

private:
    std::deque<float> m_queue;
    std::size_t m_sinceLastPush = 0;
    bool m_playing = false;
    Stats m_stats;
};

} // namespace AetherSDR
