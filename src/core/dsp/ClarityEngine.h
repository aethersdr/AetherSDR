#pragma once

// The signal path of ClientClarity: 48 kHz audio down to 8 or 16 kHz, a one-sided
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

// What a passband changes in the engine: the two band-passes, the bands the
// network works on and what it is told about the edges.
struct ClarityPassband {
    std::uint64_t serial{0};  // for whoever hands them over; newer is greater
    int lowHz{0};
    int highHz{0};
    int firstBand{0};
    int lastBand{0};
    float lowFeature{0.0f};
    float highFeature{0.0f};
    std::vector<double> inputTapsRe, inputTapsIm;   // odd length
    std::vector<double> clipTapsRe, clipTapsIm;     // odd length
};

struct ClarityModel {
    static constexpr std::uint32_t kFormatVersion = 2;
    // Narrow: 8 kHz inside, one passband, in the file as filter taps. Wide:
    // 16 kHz inside, any passband up to maxHighHz, designed by passbandFor().
    static constexpr std::uint32_t kNarrow = 1;
    static constexpr std::uint32_t kWide = 2;

    std::uint32_t architecture{kNarrow};
    int sampleRate{8000};  // inside
    int window{0};       // samples at that rate
    int hop{0};
    int bands{0};
    int hidden{0};
    int lookahead{0};    // hops the gains see ahead of the audio they shape
    int passes{0};       // clip-and-filter rounds
    int rotatorStages{0};
    double rotatorHz{0.0};
    double driveDb{0.0}; // the drive the weights were trained with
    // The narrow network's only passband; the wide one's reference, at which
    // the edge features are 0. Edges are where the last band-pass is 6 dB down.
    ClarityPassband reference;

    // Wide only: the constants it was trained with.
    struct Wide {
        double lowScaleHz{0.0};      // edge features: (edge - reference) / scale
        double highScaleHz{0.0};
        double maxHighHz{0.0};
        double topBandDb{0.0};       // the topmost active band counts this much less
        double bandBelowHz{0.0};     // bands this far outside an edge are active
        double bandAboveHz{0.0};
        int minBands{0};             // this many below the top one always are
        double inputMarginHz{0.0};   // the input band-pass is this much wider
        double inputFloorHz{0.0};
        double kaiserBeta{0.0};
        int inputTaps{0};
        int clipTaps{0};
        std::vector<float> bandHz;   // band centers
    };
    Wide wide;
    double powerDivisor{1.0};        // of a band's power, on top of the window
    double maxHighHz() const noexcept
    {
        return architecture == kWide ? wide.maxHighHz : reference.highHz;
    }
    // The filters and bands for a passband; the reference one when narrow.
    // Allocates.
    [[nodiscard]] ClarityPassband passbandFor(int lowHz, int highHz) const;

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
    // Weight matrices are column-major, so a product is a sum of columns and
    // vectorizes without reassociating any addition.
    std::vector<float> inputWeights, inputBias;     // hidden x features()
    std::vector<float> gruInput, gruInputBias;      // 3*hidden x hidden
    std::vector<float> gruHidden, gruHiddenBias;    // 3*hidden x hidden
    std::vector<float> outputWeights, outputBias;   // (bands+1) x hidden

    int bins() const noexcept { return window / 2 + 1; }
    int features() const noexcept { return 2 * bands + (architecture == kWide ? 3 : 1); }

    // Null, with the reason in *error, unless the bytes are a whole, intact
    // file whose every dimension is in range and every value finite.
    [[nodiscard]] static std::shared_ptr<const ClarityModel> parse(const QByteArray& bytes,
                                                                   QString* error);
};

class ClarityEngine {
public:
    static constexpr int kMaxRatio = 6;  // 48 kHz to 8 kHz
    // Down, the prototype's: ten samples of the lower rate each way. Up, the
    // same length at either rate, so the wide one's is the steeper.
    static constexpr int kResamplerTaps = 2 * 10 * kMaxRatio + 1;
    static constexpr int kLimiterLookahead = 96;  // 2 ms at 48 kHz

    struct Sample {
        double re{0.0};
        double im{0.0};
    };

    // Owner thread. The caller must not hold the FFTW planner lock.
    explicit ClarityEngine(std::shared_ptr<const ClarityModel> model);
    ClarityEngine(std::shared_ptr<const ClarityModel> model, const ClarityPassband& passband);
    ~ClarityEngine();
    ClarityEngine(const ClarityEngine&) = delete;
    ClarityEngine& operator=(const ClarityEngine&) = delete;

    bool isValid() const noexcept;
    const ClarityModel& model() const noexcept { return *m_model; }

    // Audio thread. `amount` scales the band gains in dB; both take effect at
    // the next hop, the drive over one hop's ramp.
    void setAmount(double amount) noexcept { m_amount = amount; }
    void setDriveDb(double db) noexcept;
    // A passband of this model's passbandFor(), copied. The next hop fades from
    // the old filters to it; the network and all history carry on.
    void setPassband(const ClarityPassband& passband) noexcept;
    std::uint64_t passbandSerial() const noexcept
    {
        return m_passChanges ? m_passNext.serial : m_pass.serial;
    }
    void reset() noexcept;

    // One 48 kHz sample in, one out, latencyFrames() later: the one-sided
    // signal, whose real part is the audio and whose magnitude is its envelope.
    Sample tick(double x) noexcept;

    int latencyFrames() const noexcept;
    int ratio() const noexcept { return m_ratio; }  // 48 kHz to the inside rate
    // The inside sample ahead of the up-sampler and the limiter, new on every
    // ratio()-th tick from the first.
    Sample baseband() const noexcept { return m_baseband; }

    // Fills `live` from the newest hop. Audio thread.
    void readLive(ClarityLive& live) const noexcept;

private:
    static constexpr int kPolyphaseTaps = (kResamplerTaps + 2) / 3;  // at the lowest ratio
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
        void advance(int block) noexcept;  // the block becomes history
    };
    // One FIR over a hop; while the passband changes, a fade between two.
    void filter(BlockFir& fir, std::vector<double> ClarityPassband::*re,
                std::vector<double> ClarityPassband::*im, const double* inRe, const double* inIm,
                double* outRe, double* outIm) noexcept;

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

    ClarityPassband m_pass;
    ClarityPassband m_passNext;     // same sizes
    bool m_passChanges{false};      // m_passNext takes over in the next hop

    // 48 kHz <-> inside
    int m_ratio{kMaxRatio};
    int m_downCount{kResamplerTaps};
    std::array<double, kResamplerTaps> m_downTaps{};
    std::array<double, kResamplerTaps> m_upTaps{};
    std::array<double, 2 * kResamplerTaps> m_downHistory{};
    int m_downPos{0};
    std::array<double, 2 * kPolyphaseTaps> m_upRe{};
    std::array<double, 2 * kPolyphaseTaps> m_upIm{};
    int m_upPos{0};
    int m_phase{0};
    Sample m_baseband;

    // Hops
    int m_hopPos{0};
    std::vector<double> m_hopIn, m_zero, m_hopRe, m_hopIm, m_outRe, m_outIm;
    std::vector<double> m_fadeRe, m_fadeIm;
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
    double m_topBandWeight{1.0};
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
