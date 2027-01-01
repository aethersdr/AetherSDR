#pragma once

#include "LiveSnapshot.h"
#include "TxLinearityTypes.h"
#include "TxSpectrumAnalyzer.h"

#include <complex>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <vector>

// Continuous measurement of the operator's own signal. No Qt, no radio, and by
// construction no way to key anything: it only receives samples.
//
// Voice (SSB): everything. AM: speech is recognized by the sidebands, because
// the carrier never stops. FM: no peak or average power, the envelope is
// constant by design. CW: measured while the key is down, spill counted from
// 300 Hz either side. Digital: no speech gate beyond "signal present" and no
// power figures. Nothing here is IMD: a voice has no known stimulus.
namespace AetherSDR::txlin {

struct LiveConfig {
    LiveSource source = LiveSource::None;
    double sampleRateHz = 0.0;
    LivePassband passband;
    // Anything else that makes earlier figures incomparable (band, antenna,
    // power). A change starts a new measurement.
    std::string conditions;
    // What the samples between transmissions come from. While it stays, their
    // noise also serves a new measurement.
    std::string input;

    bool operator==(const LiveConfig&) const = default;
};

class LiveAnalyzer {
public:
    static constexpr double kNeededSpeechSec = 1.5;
    static constexpr double kAverageSec = 3.0;
    static constexpr double kSettleSec = 0.1;
    static constexpr double kOverloadDbfs = kFeedbackOverloadDbfs;
    static constexpr double kCautionDbfs = kFeedbackProvenDbfs;
    // Passband over floor below which spill cannot be judged.
    static constexpr double kMinRangeDb = 30.0;

    LiveAnalyzer();
    ~LiveAnalyzer();

    // Starts over when anything in the config differs.
    void configure(const LiveConfig& config);
    [[nodiscard]] const LiveConfig& config() const { return m_config; }

    void setKeyed(bool keyed);
    // Samples were lost: never analyze across the hole.
    void discontinuity();
    void push(std::span<const std::complex<float>> samples, std::int64_t nowMs);

    // Advances the picture's ballistics by `elapsedSec` and fills `out`.
    void snapshot(std::int64_t nowMs, double elapsedSec, LiveSnapshot& out);

    [[nodiscard]] std::uint64_t transforms() const { return m_transforms; }

private:
    struct Baseline {
        std::vector<double> mean;
        std::vector<double> peak;
        int frames = 0;
    };

    void resetMeasurement();
    void allocate();
    void buildBaselineFromHistory();
    void addToBaseline(Baseline& baseline, const std::vector<double>& power);
    [[nodiscard]] const Baseline* activeBaseline() const;
    void processHop(std::int64_t nowMs);
    void processFrame(std::int64_t nowMs);
    const std::vector<double>& transform(std::span<const std::complex<float>> frame);
    [[nodiscard]] int bin(double hz) const;
    [[nodiscard]] double bandPower(const std::vector<double>& p, double lowHz, double highHz) const;
    [[nodiscard]] double medianInRegion(const std::vector<double>& p) const;
    void noteSplatter(bool upper, double spill, double reference, const Baseline* base,
                      double lowHz, double highHz, double averageSpill, std::int64_t nowMs);
    void fillFigures(LiveSnapshot& out, const Baseline& base) const;
    [[nodiscard]] SpillSide measureSide(bool upper, const Baseline& base, double reference100,
                                        double inBand) const;
    void adjacentBand(bool upper, double& lowHz, double& highHz) const;
    [[nodiscard]] double hopSeconds() const;

    LiveConfig m_config;
    std::unique_ptr<TxSpectrumAnalyzer> m_fft;
    int m_fftSize = 0;
    int m_hop = 0;
    double m_binHz = 0.0;
    int m_regionLow = 0;   // first and last bin ever looked at
    int m_regionHigh = 0;

    bool m_keyed = false;
    double m_sinceEdgeSec = 0.0;

    std::vector<std::complex<float>> m_frame;  // sliding window of m_fftSize
    int m_fill = 0;

    // Raw samples from before key-down, so a baseline costs nothing until used.
    std::deque<std::vector<std::complex<float>>> m_history;
    std::size_t m_historySamples = 0;

    std::vector<std::complex<float>> m_noise;   // what m_unkeyed is made from
    Baseline m_unkeyed;
    Baseline m_pauses;
    std::deque<std::vector<double>> m_pausePending;

    // Passband envelope: mixed to zero, low-passed, decimated.
    std::vector<float> m_channelTaps;
    std::vector<std::complex<float>> m_channelDelay;
    std::size_t m_channelPos = 0;
    int m_channelDecim = 1;
    int m_channelPhase = 0;
    std::complex<double> m_mixer{1.0, 0.0};
    std::complex<double> m_mixerStep{1.0, 0.0};
    double m_hopPeak = 0.0;
    double m_hopSum = 0.0;
    int m_hopCount = 0;

    double m_gateLevel = 0.0;
    int m_speechFrames = 0;
    std::vector<double> m_average;
    std::vector<double> m_latest;
    std::vector<double> m_held;
    std::vector<float> m_shown;
    double m_pep = 0.0;
    double m_meanPower = 0.0;
    double m_averageSpill[2] = {0.0, 0.0};
    std::int64_t m_measuredAtMs = 0;
    std::vector<SplatterEvent> m_events;

    double m_peak = 0.0;
    double m_hopRawPeak = 0.0;
    std::int64_t m_overloadUntilMs = 0;
    double m_loudest = 0.0;   // peak power of this transmission
    double m_zeroSec = 0.0;
    double m_silentSec = 0.0;   // keyed, and no samples arrived at all
    std::uint64_t m_sequence = 0;
    std::uint64_t m_transforms = 0;
};

}  // namespace AetherSDR::txlin
