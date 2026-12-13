#pragma once

#include <deque>
#include <memory>
#include <span>

namespace AetherSDR {

// Tuning indicator estimator (#1494): where a received tone sits against its
// target, the CW pitch or an RTTY tone, from the slice's receive audio. Pure
// core code: audio in, readings out, no Qt.
//
// Two stages:
//  - analyze(): one FFT of the newest `fftSize` samples (Hann window), the
//    strongest bin inside a search window, refined by parabolic
//    interpolation of the dB spectrum; the noise reference is the median bin
//    of the noise band (the receive filter) outside the peak's main lobe; the
//    strongest other peak outside that lobe (for RTTY, outside the tone's
//    keying sidebands) gives the competing-signal margin.
//    The search window reaches past a narrow filter, and the bins out there
//    hold no noise: counted in the median, they would make the filter's own
//    noise read as a centered signal.
//  - TuningSteadiness: a reading is trusted only when it holds still. Over the
//    last `holdFrames` frames, the frames whose peak stands `minSnrDb` above
//    the noise (the median noise level of those frames; more while the hold
//    fills, see `thinNoiseDb`) are kept; their median frequency is the answer
//    when enough of them (`minFrames`, `minFraction`) lie within `toleranceHz`
//    of it and no competing peak came within `competingMarginDb`. Otherwise:
//    no signal.
//    A keyed CW signal is silent between elements, so the rule counts the
//    keyed frames, not every frame.
//
// The FFT is FFTW's. A plan needs FFTW's process-global planner lock, which
// other threads hold for seconds (core/dsp/FftwPlannerLock.h); this runs on
// the UI thread, so analyze() only TRIES the lock and returns an invalid
// frame while the plan cannot be made yet. Executing a plan takes no lock.
class TuningEstimator {
public:
    struct Window {
        int lowHz;
        int highHz;
    };

    struct Frame {
        bool valid = false;      // false: no plan yet, too few samples, no peak, or too few noise bins
        double peakHz = 0.0;     // interpolated frequency of the strongest bin in the window
        double peakDb = 0.0;     // its level, dB re a full-scale sine
        double noiseDb = 0.0;    // median bin level of the noise band, outside the peak's main lobe
        int noiseBins = 0;       // bins that median was taken from
        double snrDb = 0.0;      // peakDb - noiseDb
        double competingDb = 0.0; // strongest other peak (outside the main lobe), dB
        double competingHz = 0.0;
        bool hasCompeting = false;
    };

    explicit TuningEstimator(int fftSize = 4096, double sampleRate = 24000.0);
    ~TuningEstimator();
    TuningEstimator(const TuningEstimator&) = delete;
    TuningEstimator& operator=(const TuningEstimator&) = delete;

    int fftSize() const { return m_fftSize; }
    double sampleRate() const { return m_sampleRate; }
    double binHz() const { return m_sampleRate / m_fftSize; }

    // A competing peak lies at least this many bins from the main peak. The
    // default clears the Hann main lobe (+/-2 bins). An RTTY tone's own keying
    // sidebands sit about half the baud rate from it (23 Hz at 45.45 Bd, 4 bins
    // at 4096 / 24 kHz) and are not a second station, so RTTY skips +/-5 bins
    // (29 Hz).
    static constexpr int kCompetingSkipBins = 3;
    static constexpr int kRttyCompetingSkipBins = 6;

    // Analyze the newest fftSize() samples of `mono` (older ones ignored). The
    // peak is searched in `search`; the noise reference comes from the part of
    // `noise` inside `search` (an empty `noise`: all of `search`).
    Frame analyze(std::span<const float> mono, Window search, Window noise = {0, 0},
                  int competingSkipBins = kCompetingSkipBins);

    // CW search window: the slice passband around the pitch as the CTR2
    // spectrum's cwWindow() gives it (#6431), capped at the pitch +/- the
    // CW decoder's pitch half-width (#6921). Filter edges are the slice's
    // audio offsets around the pitch, as the CTR2 feeder passes them.
    static Window cwSearchWindow(int filterLo, int filterHi, int pitchHz, double sampleRate);

    // CW noise band: the pitch +/- the nearer filter edge, the part of the
    // filter that passes on both sides of the pitch. Empty ({0, 0}) when the
    // pitch is not inside the filter.
    static Window cwNoiseBand(int filterLo, int filterHi, int pitchHz);

    // RTTY search window: one per tone, kRttyHalfWidthHz each side of the
    // tone's audio target. At a narrow Shift it ends kRttyLobeMarginHz short
    // of half the Shift, so the other tone's main lobe stays out of it while
    // this tone is inside. A Shift under twice the margin leaves no window.
    static constexpr int kRttyHalfWidthHz = 60;
    static constexpr int kRttyLobeMarginHz = 12; // the Hann main lobe: 2 bins at 4096 / 24 kHz
    static Window rttySearchWindow(int toneHz, int shiftHz);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    int m_fftSize;
    double m_sampleRate;
};

class TuningSteadiness {
public:
    struct Params {
        int holdFrames = 20;          // frames looked back over (20 = 1 s at 20 Hz)
        double minSnrDb = 14.0;       // a frame counts as keyed above this
        int minFrames = 3;            // keyed frames needed
        double minFraction = 0.6;     // share of keyed frames within tolerance of the median
        double toleranceHz = 20.0;    // keyed frames this close to the median agree (the bar's centered band is also 20 Hz)
        double competingMarginDb = 6.0; // a competing peak within this of the main peak -> not confident
        // Until the hold has holdFrames valid frames, its noise reference is a
        // median of fewer bins and less certain: a frame must clear minSnrDb by
        // this times (1/sqrt(bins) - 1/sqrt(bins of a full hold)) more. 0 turns
        // it off.
        double thinNoiseDb = 40.0;
    };

    struct Reading {
        bool confident = false;
        double toneHz = 0.0;   // median keyed frequency when confident
        int keyedFrames = 0;   // frames in the hold that clear the keyed threshold
        int steadyFrames = 0;  // of those, within tolerance of the median
        bool competing = false;
    };

    TuningSteadiness() = default;
    explicit TuningSteadiness(Params params) : m_params(params) {}

    void setParams(Params params) { m_params = params; }
    const Params& params() const { return m_params; }

    Reading push(const TuningEstimator::Frame& frame);
    void reset() { m_frames.clear(); }

private:
    Params m_params;
    std::deque<TuningEstimator::Frame> m_frames;
};

} // namespace AetherSDR
