#pragma once

// AetherTX Multiband (RFC #4836): four slow, broad compressors side by side,
// for tone. Linkwitz-Riley crossovers split the voice so that the bands add
// back up to a flat response, with phase shift but no delay; each band then has
// its own threshold, ratio, attack, release and makeup. One Amount scales all
// of it, from nothing at 0 % to the bands' full settings at 100 %.
//
// Mono DSP: the microphone is duplicated mono, so the left channel is processed
// and copied to the right. The UI thread writes atomics and bumps a version;
// the audio thread recaches once per block. process() takes no lock and
// allocates nothing.

#include "core/Biquad.h"
#include "core/dsp/LiveSnapshot.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace AetherSDR {

// What each band did to the last moments of audio, for a display: one entry
// per kHopMs, written by process() from the numbers it applied. The newest
// entry is recent[(hops - 1) % kHops].
struct MultibandLive {
    static constexpr int kBands = 4;
    static constexpr int kHops = 48;
    static constexpr int kHopMs = 5;

    struct Band {
        float inputDb;     // peak of the band as split
        float detectorDb;  // where the band sat on its curve, at the loudest
        float gainDb;      // the compression, 0 or less, Amount included
        float outputDb;    // peak after compression, makeup and solo
    };
    struct Hop {
        std::array<Band, kBands> bands;
        float outputDb;  // peak of the sum after the output gain
    };

    std::uint32_t hops{0};                // counts up while the stage processes audio
    std::uint32_t soloHeard{0};           // 1: only the soloed bands are in the output
    std::array<float, kBands - 1> crossoversHz{};
    std::array<Hop, kHops> recent{};
};

class ClientMultiband {
public:
    static constexpr int kBands = MultibandLive::kBands;
    static constexpr int kCrossovers = kBands - 1;

    // The top crossover stays under 5 kHz, so the highest band has something in
    // it at the widest transmit filter (6 kHz).
    static constexpr std::array<float, kCrossovers> kMinCrossoverHz{80.0f, 400.0f, 1500.0f};
    static constexpr std::array<float, kCrossovers> kMaxCrossoverHz{500.0f, 2000.0f, 5000.0f};
    static constexpr std::array<float, kCrossovers> kDefaultCrossoverHz{250.0f, 900.0f, 2400.0f};
    static constexpr float kMinCrossoverRatio = 1.5f;  // between neighbors

    static constexpr float kMinThresholdDb = -60.0f;
    static constexpr float kMaxThresholdDb = 0.0f;
    static constexpr float kMinRatio = 1.0f;
    static constexpr float kMaxRatio = 10.0f;
    static constexpr float kMinAttackMs = 1.0f;
    static constexpr float kMaxAttackMs = 200.0f;
    static constexpr float kMinReleaseMs = 20.0f;
    static constexpr float kMaxReleaseMs = 2000.0f;
    static constexpr float kMaxMakeupDb = 12.0f;  // and as much down
    static constexpr float kMaxOutputDb = 12.0f;  // and as much down
    static constexpr float kKneeDb = 10.0f;
    static constexpr float kDefaultAmountPercent = 50.0f;

    struct Band {
        float thresholdDb{-30.0f};
        float ratio{2.0f};
        float attackMs{20.0f};
        float releaseMs{250.0f};
        float makeupDb{0.0f};
        bool bypass{false};  // no compression and no makeup
        bool operator==(const Band&) const = default;
    };
    [[nodiscard]] static Band defaultBand(int band) noexcept;

    ClientMultiband();

    // Audio owner, never concurrently with process().
    void prepare(double sampleRate);

    // Any thread.
    void setEnabled(bool on) noexcept;
    bool isEnabled() const noexcept;
    void setAmountPercent(float percent) noexcept;  // 0..100
    float amountPercent() const noexcept;
    void setOutputDb(float db) noexcept;
    float outputDb() const noexcept;

    // Clamped to its range and to kMinCrossoverRatio from its neighbors.
    void setCrossoverHz(int index, float hz) noexcept;
    // All three at once; the middle one wins a conflict.
    void setCrossoversHz(const std::array<float, kCrossovers>& hz) noexcept;
    float crossoverHz(int index) const noexcept;

    void setBand(int band, const Band& settings) noexcept;
    Band band(int band) const noexcept;

    // Solo is for listening with AetherTX's REC and PLAY. It is never stored,
    // and while on the air it does nothing, so no one transmits one band by
    // mistake.
    void setSolo(int band, bool on) noexcept;
    bool solo(int band) const noexcept;
    void clearSolo() noexcept;
    // This station is transmitting.
    void setOnAir(bool onAir) noexcept;

    // Audio thread, in place; channels 1 or 2.
    void process(float* interleaved, int frames, int channels) noexcept;
    // Any thread: the next process() starts from silence.
    void reset() noexcept;
    // Crossovers without look-ahead: nothing.
    static constexpr int latencyFrames() noexcept { return 0; }

    // Any thread: the last hops. False before the first.
    bool readLive(MultibandLive& live) const noexcept { return m_live.read(live); }

    // A band's gain in dB at detector level `levelDb` (a sine's peak), 0 or
    // less, before Amount. process() applies this function.
    [[nodiscard]] static float curveGainDb(float levelDb, float thresholdDb, float ratio) noexcept;

private:
    static constexpr int kHopFrames = 32;  // how often the gains are computed
    static constexpr double kGlideStep = 1.02;  // a crossover's most, per hop

    struct BandAtomics {
        std::atomic<float> thresholdDb;
        std::atomic<float> ratio;
        std::atomic<float> attackMs;
        std::atomic<float> releaseMs;
        std::atomic<float> makeupDb;
        std::atomic<bool> bypass;
    };
    struct BandState {
        // Settings, recached.
        float thresholdDb{0.0f};
        float ratio{1.0f};
        float attack{1.0f};   // per hop
        float release{1.0f};
        float makeupDb{0.0f};
        bool bypass{false};
        // Running.
        double sumSquares{0.0};
        double power{0.0};
        float reductionDb{0.0f};
        float trimDb{0.0f};
        float heard{1.0f};    // 0 while another band is soloed
        float gain{1.0f};     // linear, at the start of the hop
        float gainStep{0.0f};
        // For the display, since the last live hop.
        float inputPeak{0.0f};
        float outputPeak{0.0f};
        float detectorDb{-120.0f};
        float shownGainDb{0.0f};
    };

    static float clampCrossover(int index, float hz, float below, float above) noexcept;
    void applyParameters() noexcept;
    void updateFilters() noexcept;
    void clearState() noexcept;
    void nextHop() noexcept;
    void publishLiveHop() noexcept;

    double m_sampleRate{48000.0};

    std::atomic<bool> m_enabled{false};
    std::atomic<float> m_amountPercent{kDefaultAmountPercent};
    std::atomic<float> m_outputDb{0.0f};
    std::array<std::atomic<float>, kCrossovers> m_crossoverHz;
    std::array<BandAtomics, kBands> m_bandParams;
    std::atomic<std::uint32_t> m_solo{0};  // bit per band
    std::atomic<bool> m_onAir{false};
    std::atomic<std::uint64_t> m_version{1};
    std::atomic<bool> m_flushRequested{true};

    // Audio thread.
    std::uint64_t m_appliedVersion{0};
    std::array<double, kCrossovers> m_crossoverTarget{};
    std::array<double, kCrossovers> m_crossoverLive{};
    std::array<Biquad, 2> m_lp1, m_hp1, m_lp2, m_hp2, m_lp3, m_hp3;
    Biquad m_ap3Low, m_ap1High;
    std::array<BandState, kBands> m_bands;
    float m_amountTarget{0.0f};
    float m_amount{0.0f};
    float m_outputTargetDb{0.0f};
    float m_outputNowDb{0.0f};
    float m_outputGain{1.0f};
    float m_outputStep{0.0f};
    float m_detectorCoeff{1.0f};  // per hop
    float m_settingCoeff{1.0f};
    float m_soloCoeff{1.0f};
    int m_hopPos{0};
    int m_liveFrames{0};
    int m_liveHopFrames{240};
    float m_outputPeak{0.0f};
    MultibandLive m_liveNow;
    LiveSnapshot<MultibandLive> m_live;
};

}  // namespace AetherSDR
