#pragma once

#include <memory>

namespace AetherSDR {

// WDSP's wcpAGC on its own, outside any channel (#5704, #4836): the one wrapper
// for a client-side AGC, on receive or transmit audio.
//
// Interleaved stereo float in place, any block length, any rate from 8 to
// 192 kHz. Both channels get the same gain, from the louder one, so the stereo
// image stays. The audio leaves delaySamples() late: the AGC looks ahead by its
// attack, which keeps the output from overshooting.
//
// Not thread-safe, like WDSP itself: the owner calls everything under the lock
// or on the thread that process() runs on.
class WcpAgc {
public:
    struct Speed {
        double decayMs;
        double hangMs;
        double hangThreshold;  // 0..1: hangs above this share of the AGC's range
    };
    // As WdspChannel's receive AGC (applyRxAgc()) runs them.
    static constexpr Speed kSlow{500.0, 1000.0, 0.0};
    static constexpr Speed kMedium{250.0, 0.0, 1.0};
    static constexpr Speed kFast{50.0, 0.0, 1.0};

    // isValid() is false for a rate out of range.
    explicit WcpAgc(int sampleRate, const Speed& speed = kMedium);
    ~WcpAgc();

    WcpAgc(const WcpAgc&) = delete;
    WcpAgc& operator=(const WcpAgc&) = delete;

    [[nodiscard]] bool isValid() const;

    // Peak level (dBFS) up to which everything gets the same, largest gain;
    // from there on the AGC holds the output. -120..-1.
    void setThresholdDb(double dbfs);
    [[nodiscard]] double thresholdDb() const { return m_thresholdDb; }
    // Peak level a full-scale input leaves with. -80..0. An input at the
    // threshold leaves 3.5 dB lower: the AGC's slope.
    void setOutputDb(double dbfs);
    [[nodiscard]] double outputDb() const { return m_outputDb; }
    // Starts over, so that the gain is found again from the next audio.
    void setSpeed(const Speed& speed);

    void process(float* stereo, int frames);
    // Forgets the audio and the gain.
    void reset();

    [[nodiscard]] int delaySamples() const;
    // What the last sample was turned up by, the output level included.
    [[nodiscard]] double gainDb() const;

private:
    void rebuild();
    [[nodiscard]] double maxGain() const;

    struct Block;
    std::unique_ptr<Block> m_block;
    int m_sampleRate;
    Speed m_speed;
    double m_thresholdDb{-60.0};
    double m_outputDb{-12.0};
    float m_outputGain{0.0f};
};

}  // namespace AetherSDR
