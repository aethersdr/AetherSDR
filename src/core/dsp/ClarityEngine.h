#pragma once

// The signal path of ClientClarity: 48 kHz audio down to 8 kHz, a one-sided
// (complex) band-pass, a short-time spectrum whose band gains a small causal
// recurrent network sets once per hop, a phase rotator, a drive gain, a loop
// of envelope clip and band-pass, back up to 48 kHz, and a look-ahead envelope
// limiter that holds |output| <= 1. docs/architecture/tx-clarity.md has the
// weight file layout and the delay budget.
//
// Every dimension comes from the weight file. ClarityModel is immutable once
// parsed. ClarityEngine allocates and plans its FFTs in the constructor, under
// the FFTW planner lock; tick() and reset() never allocate, lock or throw.

#include "core/dsp/ClarityLive.h"

#include <QByteArray>
#include <QString>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace AetherSDR {

struct ClarityModel {
    static constexpr std::uint32_t kFormatVersion = 2;
    static constexpr std::uint32_t kArchitecture = 1;
    static constexpr int kSampleRate = 8000;

    int window{0};       // samples at 8 kHz
    int hop{0};
    int bands{0};
    int hidden{0};
    int lookahead{0};    // hops the gains see ahead of the audio they shape
    int passes{0};       // clip-and-filter rounds
    int rotatorStages{0};
    double rotatorHz{0.0};
    double driveDb{0.0}; // the drive the weights were trained with
    // The audio band these weights send: where the last band-pass is 6 dB
    // down, to the nearest 10 Hz.
    int passLowHz{0};
    int passHighHz{0};

    // The speech level the gains are relative to, in mean band power. A hop
    // above gate * level moves it; after holdHops below that it leaks down, but
    // never under the floor.
    struct LevelTracker {
        double start{0.0};
        double gate{0.0};
        double attack{0.0};
        double release{0.0};
        int holdHops{0};
        double leakDbPerSecond{0.0};
        double floorDb{0.0};
    };
    LevelTracker level;

    std::vector<double> windowShape;                // window
    std::vector<double> bandSynthesis;              // (window/2+1) x bands
    std::vector<double> bandAnalysis;               // (window/2+1) x bands
    std::vector<float> baseGainDb;                  // bands
    std::vector<double> inputTapsRe, inputTapsIm;   // odd length
    std::vector<double> clipTapsRe, clipTapsIm;     // odd length
    // Weight matrices are column-major, so a product is a sum of columns and
    // vectorizes without reassociating any addition.
    std::vector<float> inputWeights, inputBias;     // hidden x (2*bands+1)
    std::vector<float> gruInput, gruInputBias;      // 3*hidden x hidden
    std::vector<float> gruHidden, gruHiddenBias;    // 3*hidden x hidden
    std::vector<float> outputWeights, outputBias;   // (bands+1) x hidden

    int bins() const noexcept { return window / 2 + 1; }

    // Null, with the reason in *error, unless the bytes are a whole, intact
    // file whose every dimension is in range and every value finite.
    [[nodiscard]] static std::shared_ptr<const ClarityModel> parse(const QByteArray& bytes,
                                                                   QString* error);
};

class ClarityEngine {
public:
    static constexpr int kRatio = 6;  // 48 kHz to 8 kHz
    static constexpr int kResamplerTaps = 2 * 10 * kRatio + 1;
    static constexpr int kLimiterLookahead = 96;  // 2 ms at 48 kHz

    struct Sample {
        double re{0.0};
        double im{0.0};
    };

    // Owner thread. The caller must not hold the FFTW planner lock.
    explicit ClarityEngine(std::shared_ptr<const ClarityModel> model);
    ~ClarityEngine();
    ClarityEngine(const ClarityEngine&) = delete;
    ClarityEngine& operator=(const ClarityEngine&) = delete;

    bool isValid() const noexcept;
    const ClarityModel& model() const noexcept { return *m_model; }

    // Audio thread. `amount` scales the band gains in dB; both take effect at
    // the next hop, the drive over one hop's ramp.
    void setAmount(double amount) noexcept { m_amount = amount; }
    void setDriveDb(double db) noexcept;
    void reset() noexcept;

    // One 48 kHz sample in, one out, latencyFrames() later: the one-sided
    // signal, whose real part is the audio and whose magnitude is its envelope.
    Sample tick(double x) noexcept;

    int latencyFrames() const noexcept;
    // The 8 kHz sample ahead of the up-sampler and the limiter, new on every
    // kRatio-th tick from the first.
    Sample baseband() const noexcept { return m_baseband; }

    // Fills `live` from the newest hop. Audio thread.
    void readLive(ClarityLive& live) const noexcept;

private:
    static constexpr int kPolyphaseTaps = (kResamplerTaps + kRatio - 1) / kRatio;
    static constexpr int kLimiterWindow = kLimiterLookahead + 1;
    static constexpr int kLimiterBox = kLimiterLookahead / 2 + 1;

    struct Fft;

    // Complex FIR over whole hops; the taps - 1 newest inputs carry over.
    struct BlockFir {
        std::vector<double> re, im;
        void configure(int taps, int block);
        void clear() noexcept;
        void run(const std::vector<double>& tapsRe, const std::vector<double>& tapsIm,
                 const double* inRe, const double* inIm, double* outRe, double* outIm,
                 int block) noexcept;
    };

    void runHop() noexcept;
    void analyze() noexcept;
    void trackLevel(double power) noexcept;
    void updateGains() noexcept;
    void networkStep() noexcept;
    void synthesize() noexcept;
    void shapeEnvelope() noexcept;
    Sample limit(Sample z) noexcept;

    std::shared_ptr<const ClarityModel> m_model;
    std::unique_ptr<Fft> m_fft;
    double m_amount{1.0};
    double m_driveTarget{1.0};
    double m_drive{1.0};
    bool m_snapDrive{true};

    // 48 kHz <-> 8 kHz
    std::array<double, kResamplerTaps> m_downTaps{};
    std::array<double, kResamplerTaps> m_upTaps{};
    std::array<double, 2 * kResamplerTaps> m_downHistory{};
    int m_downPos{0};
    std::array<double, 2 * kPolyphaseTaps> m_upRe{};
    std::array<double, 2 * kPolyphaseTaps> m_upIm{};
    int m_upPos{0};
    int m_phase{0};
    Sample m_baseband;

    // 8 kHz hops
    int m_hopPos{0};
    std::vector<double> m_hopIn, m_zero, m_hopRe, m_hopIm, m_outRe, m_outIm;
    BlockFir m_inputFir;
    std::vector<BlockFir> m_clipFir;
    std::vector<double> m_frameRe, m_frameIm;      // the newest window
    std::vector<double> m_spectra;                 // lookahead+1 one-sided spectra
    int m_spectrumPos{0};
    std::int64_t m_frames{0};
    std::vector<double> m_overlapRe, m_overlapIm;

    // Network
    double m_level{0.0};
    double m_levelLeak{1.0};
    double m_levelFloor{0.0};
    int m_closedHops{0};
    bool m_speech{false};
    double m_levelDb{0.0};         // the level the newest gains are relative to
    std::vector<float> m_bandHz;
    std::vector<float> m_bandPower, m_bandDb, m_lastBandDb, m_features, m_projected;
    std::vector<float> m_state, m_gateInput, m_gateHidden, m_networkOut, m_gainDb;

    // Rotator
    double m_rotatorCoefficient{0.0};
    std::vector<double> m_rotatorState;            // stages x (x1 re, im, y1 re, im)

    // Limiter
    std::array<Sample, kLimiterWindow> m_limitDelay{};
    int m_limitPos{0};
    std::array<std::int64_t, kLimiterWindow> m_minValue{};
    std::array<std::int64_t, kLimiterWindow> m_minAt{};
    int m_minHead{0};
    int m_minCount{0};
    std::int64_t m_limitTime{0};
    std::array<std::int64_t, kLimiterBox> m_boxA{};
    std::array<std::int64_t, kLimiterBox> m_boxB{};
    int m_boxPos{0};
    std::int64_t m_sumA{0};
    std::int64_t m_sumB{0};
};

}  // namespace AetherSDR
