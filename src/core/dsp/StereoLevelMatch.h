#pragma once

#include <atomic>

namespace AetherSDR {

// Makes both ears equally loud: one antenna of a diversity pair plays in each.
// It measures them over a second or two and moves each by half the difference.
//
// Slow on purpose, so a word is as loud as it was spoken. While one side is
// silent it learns nothing and keeps what it has. While the radio transmits it
// steps aside, as the monitor is no antenna, and then goes on from there.
//
// Not thread-safe: the owner calls everything but leftDb() under its DSP lock.
class StereoLevelMatch {
public:
    static constexpr double kMostDb = 6.0;      // for each side
    static constexpr double kAverageS = 1.5;
    static constexpr double kMoveDbPerS = 12.0;
    // A block counts as much as it stands out from the last moments, so pauses
    // count little, but a strong station that stopped is soon forgotten.
    static constexpr double kForgetDbPerS = 20.0;
    static constexpr double kSilentDb = -90.0;  // dBFS rms of one block

    // Off: back to the audio as it came, without a jump.
    void setEnabled(bool on);
    [[nodiscard]] bool isNeeded() const { return m_enabled || m_nowDb != 0.0; }
    // Other antennas or another frequency: what it heard no longer counts.
    void restart() { m_heardS = m_loudest = 0.0; }
    // Interleaved stereo, in place. False if it left the audio alone.
    bool process(float* stereo, int frames, int sampleRate, bool transmitting);

    // What the left side gets; the right one gets the opposite. Any thread.
    [[nodiscard]] float leftDb() const noexcept { return m_shownDb.load(std::memory_order_relaxed); }

private:
    bool m_enabled{false};
    double m_heardS{0.0};
    double m_loudest{0.0};  // mean square of both, lately
    double m_left{0.0};     // mean square, over m_loudest
    double m_right{0.0};
    double m_wantedDb{0.0};
    double m_nowDb{0.0};
    std::atomic<float> m_shownDb{0.0f};
};

}  // namespace AetherSDR
