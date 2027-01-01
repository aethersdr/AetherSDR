#pragma once

#include <array>
#include <optional>

namespace AetherSDR {

// Auto AGC of AetherAGC: where the threshold belongs, from the noise in the
// passband (#5704). It listens to the audio ahead of the AGC, takes the level
// between words for the noise, and keeps the threshold a set distance over it.
//
// Levels are peaks in dBFS, as WcpAgc::setThresholdDb() takes them. No locks
// and no allocation: the owner calls everything on, or in step with, the audio
// thread.
class AutoAgcThreshold {
public:
    static constexpr double kDefaultMarginDb = 8.0;

    // How far the threshold stands over the noise. 0..30.
    void setMarginDb(double db);
    [[nodiscard]] double marginDb() const { return m_marginDb; }

    // Interleaved stereo ahead of the AGC. Digital silence is not noise: it is
    // a muted slice or a gap in the stream, and is skipped.
    void feed(const float* stereo, int frames, int sampleRate);
    // While transmitting, and until the receiver has recovered: hears nothing.
    void setHolding(bool holding);
    // Another band or antenna: forget the noise. `startDb`, the threshold
    // remembered for it, stands until the noise is known.
    void restart(std::optional<double> startDb = std::nullopt);
    // All it hears is this much louder from now on, the noise too.
    void shift(double db);

    // Nothing for the first seconds after a restart without a start value.
    [[nodiscard]] std::optional<double> thresholdDb() const { return m_thresholdDb; }
    [[nodiscard]] std::optional<double> noiseDb() const { return m_noiseDb; }

private:
    static constexpr double kPieceSec = 0.1;
    static constexpr int kPieces = 80;      // 8 s: longer than most sentences
    static constexpr int kLeastPieces = 20;

    void endPiece();

    std::array<float, kPieces> m_levels{};  // dBFS, a ring
    int m_count{0};
    int m_next{0};
    int m_rate{0};
    int m_frames{0};
    float m_peak{0.0f};
    double m_silence{1.0e-7};               // -140 dBFS, moved by shift()
    int m_skip{0};                          // pieces to let pass
    bool m_holding{false};
    double m_marginDb{kDefaultMarginDb};
    std::optional<double> m_noiseDb;
    std::optional<double> m_thresholdDb;
};

}  // namespace AetherSDR
