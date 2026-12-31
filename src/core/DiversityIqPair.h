#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace AetherSDR {

// Puts the IQ streams of two antennas side by side, sample for sample, by the
// radio's own time stamps (#8354). Two streams start whenever they start, and
// lose packets separately; one sample off at 48 kHz already turns the phase by
// 22 degrees across a voice.
//
// The stamps leave a sample or two at 192 kHz, the same for as long as the
// streams run (seven captures on a FLEX-8600). So after each start the first
// samples are compared before anything comes out.
//
// After a gap on either side, or a change of rate, both start over together and
// `restarted` says so: whatever was measured across it is void.
class DiversityIqPair {
public:
    struct Block {
        std::vector<std::complex<float>> a;
        std::vector<std::complex<float>> b;  // as long as a
        bool restarted{false};               // before these samples
    };

    // One packet of one antenna: interleaved I and Q, and the radio's time of
    // its first sample. Without a time (0) there is no telling, and it is
    // dropped.
    void feed(int antenna, std::int64_t timeNs, int sampleRate,
              const float* interleaved, std::size_t frames);

    // What both antennas have by now.
    Block take();
    void reset();

    // Whether the first samples told how the streams stand to each other. They
    // don't while the antennas hear nothing in common; what comes out then is a
    // sample or two apart, good for levels only.
    [[nodiscard]] bool aligned() const { return m_trim.has_value(); }
    // What the stamps left over, in samples of the second antenna.
    [[nodiscard]] int trim() const { return m_trim.value_or(0); }
    [[nodiscard]] int sampleRate() const { return m_rate; }
    // How often it had to start over because of a gap.
    [[nodiscard]] int gaps() const { return m_gaps; }

private:
    struct Side {
        std::vector<std::complex<float>> samples;
        std::int64_t first{0};  // sample number since m_baseNs
        bool started{false};
        [[nodiscard]] std::int64_t next() const
        { return first + static_cast<std::int64_t>(samples.size()); }
    };
    static constexpr double kLongestWaitSec = 0.5;
    static constexpr std::size_t kFft = 1024;
    static constexpr std::size_t kTrimSamples = 32 * kFft;
    static constexpr int kMostTrim = 8;

    static std::optional<int> leftOver(const std::complex<float>* a, const std::complex<float>* b);

    void startOver();

    Side m_sides[2];
    std::optional<int> m_trim;
    std::int64_t m_baseNs{0};
    int m_rate{0};
    int m_gaps{0};
    bool m_restarted{true};
    bool m_unaligned{false};  // some came out without a comparison
};

}  // namespace AetherSDR
