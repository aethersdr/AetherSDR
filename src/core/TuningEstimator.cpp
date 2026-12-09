#include "core/TuningEstimator.h"

#include "core/CwDecoder.h"
#include "core/Ctr2HidFraming.h"
#include "core/dsp/FftwPlannerLock.h"

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <mutex>
#include <numbers>
#include <vector>

namespace AetherSDR {

namespace {

// The Hann main lobe is +/-2 bins wide: the noise reference leaves out the
// bins nearer the peak than this. In a 50 Hz filter it is half the bins.
constexpr int kMainLobeBins = 3;
// The fewest noise bins a median is taken from.
constexpr int kMinNoiseBins = 3;

double medianOf(std::vector<double>& v)
{
    const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    if (v.size() % 2 != 0) {
        return *mid;
    }
    const double upper = *mid;
    const double lower = *std::max_element(v.begin(), mid);
    return 0.5 * (lower + upper);
}

} // namespace

struct TuningEstimator::Impl {
    fftw_plan plan{nullptr};
    std::vector<double> in;
    std::vector<std::complex<double>> out;
    std::vector<double> window;
    std::vector<double> db;

    ~Impl()
    {
        if (!plan) {
            return;
        }
        // Destroyed on the UI thread. A blocking lock here would freeze the
        // window while another thread plans (#5895), so if the lock is busy
        // the plan -- a few KB -- is leaked instead.
        std::unique_lock<std::mutex> lock(fftwPlannerMutex(), std::try_to_lock);
        if (lock.owns_lock()) {
            fftw_destroy_plan(plan);
        }
    }

    bool ensurePlan(int n)
    {
        if (plan) {
            return true;
        }
        std::unique_lock<std::mutex> lock(fftwPlannerMutex(), std::try_to_lock);
        if (!lock.owns_lock()) {
            return false;
        }
        // FFTW_UNALIGNED + the new-array execute: the buffers are plain
        // vectors, so no fftw_malloc/fftw_free needs the lock either.
        plan = fftw_plan_dft_r2c_1d(n, in.data(), reinterpret_cast<fftw_complex*>(out.data()),
                                    FFTW_ESTIMATE | FFTW_UNALIGNED);
        return plan != nullptr;
    }
};

TuningEstimator::TuningEstimator(int fftSize, double sampleRate)
    : m_impl(std::make_unique<Impl>())
    , m_fftSize(std::max(fftSize, 16))
    , m_sampleRate(sampleRate > 0.0 ? sampleRate : 24000.0)
{
    const auto n = static_cast<std::size_t>(m_fftSize);
    m_impl->in.assign(n, 0.0);
    m_impl->out.assign(n / 2 + 1, {});
    m_impl->db.assign(n / 2 + 1, 0.0);
    m_impl->window.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        m_impl->window[i] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i)
                                                  / static_cast<double>(n));
    }
}

TuningEstimator::~TuningEstimator() = default;

TuningEstimator::Frame TuningEstimator::analyze(std::span<const float> mono, Window search, Window noise,
                                                int competingSkipBins)
{
    Frame f;
    const int n = m_fftSize;
    if (static_cast<int>(mono.size()) < n || !m_impl->ensurePlan(n)) {
        return f;
    }
    const double bin = binHz();
    const int lastBin = n / 2 - 1;
    const int kLo = std::max(1, static_cast<int>(std::ceil(search.lowHz / bin)));
    const int kHi = std::min(lastBin, static_cast<int>(std::floor(search.highHz / bin)));
    if (kHi - kLo < 2) {
        return f;
    }

    const auto newest = mono.subspan(mono.size() - static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        m_impl->in[static_cast<std::size_t>(i)] = static_cast<double>(newest[static_cast<std::size_t>(i)])
                                                  * m_impl->window[static_cast<std::size_t>(i)];
    }
    fftw_execute_dft_r2c(m_impl->plan, m_impl->in.data(),
                         reinterpret_cast<fftw_complex*>(m_impl->out.data()));

    // A full-scale sine centered on a bin reads 0 dB: |X| = A * sum(w) / 2 and
    // sum(Hann) = n / 2.
    const double scale = 4.0 / static_cast<double>(n);
    for (int k = kLo - 1; k <= kHi + 1; ++k) {
        const double mag = std::abs(m_impl->out[static_cast<std::size_t>(k)]) * scale;
        m_impl->db[static_cast<std::size_t>(k)] = 20.0 * std::log10(std::max(mag, 1e-12));
    }
    const auto dbAt = [this](int k) { return m_impl->db[static_cast<std::size_t>(k)]; };

    // The strongest local maximum inside the window. Its strongest bin can be
    // the skirt of a tone outside it, which would read as the window's edge.
    int kPeak = -1;
    for (int k = kLo; k <= kHi; ++k) {
        if (dbAt(k) >= dbAt(k - 1) && dbAt(k) > dbAt(k + 1) && (kPeak < 0 || dbAt(k) > dbAt(kPeak))) {
            kPeak = k;
        }
    }
    if (kPeak < 0) {
        return f; // no peak inside the window: no frame
    }
    const double a = dbAt(kPeak - 1);
    const double b = dbAt(kPeak);
    const double c = dbAt(kPeak + 1);
    const double denom = a - 2.0 * b + c;
    const double delta = denom < 0.0 ? std::clamp(0.5 * (a - c) / denom, -0.5, 0.5) : 0.0;
    f.peakHz = (kPeak + delta) * bin;
    f.peakDb = b - 0.25 * (a - c) * delta;

    int nLo = kLo;
    int nHi = kHi;
    if (noise.highHz > noise.lowHz) {
        nLo = std::max(kLo, static_cast<int>(std::ceil(noise.lowHz / bin)));
        nHi = std::min(kHi, static_cast<int>(std::floor(noise.highHz / bin)));
    }
    std::vector<double> levels;
    for (int k = nLo; k <= nHi; ++k) {
        if (std::abs(k - kPeak) >= kMainLobeBins) {
            levels.push_back(dbAt(k));
        }
    }
    if (static_cast<int>(levels.size()) < kMinNoiseBins) {
        return f; // too narrow a filter to tell a tone from its noise
    }
    f.noiseBins = static_cast<int>(levels.size());
    f.noiseDb = medianOf(levels);
    f.snrDb = f.peakDb - f.noiseDb;

    for (int k = kLo; k <= kHi; ++k) {
        if (std::abs(k - kPeak) < competingSkipBins) {
            continue;
        }
        if (dbAt(k) >= dbAt(k - 1) && dbAt(k) > dbAt(k + 1)
            && (!f.hasCompeting || dbAt(k) > f.competingDb)) {
            f.hasCompeting = true;
            f.competingDb = dbAt(k);
            f.competingHz = k * bin;
        }
    }
    f.valid = true;
    return f;
}

TuningEstimator::Window TuningEstimator::cwSearchWindow(int filterLo, int filterHi, int pitchHz,
                                                        double sampleRate)
{
    const ctr2hid::spectrum::Window w = ctr2hid::spectrum::cwWindow(filterLo, filterHi, pitchHz, sampleRate);
    return {std::max(w.lowHz, pitchHz - CwDecoder::kPitchHalfWidthHz),
            std::min(w.highHz, pitchHz + CwDecoder::kPitchHalfWidthHz)};
}

TuningEstimator::Window TuningEstimator::cwNoiseBand(int filterLo, int filterHi, int pitchHz)
{
    const int half = std::min(-filterLo, filterHi);
    if (half <= 0) {
        return {0, 0};
    }
    return {pitchHz - half, pitchHz + half};
}

TuningEstimator::Window TuningEstimator::rttySearchWindow(int toneHz, int shiftHz)
{
    const int half = std::min(kRttyHalfWidthHz, shiftHz / 2 - kRttyLobeMarginHz);
    return {toneHz - half, toneHz + half};
}

TuningSteadiness::Reading TuningSteadiness::push(const TuningEstimator::Frame& frame)
{
    m_frames.push_back(frame);
    while (static_cast<int>(m_frames.size()) > std::max(m_params.holdFrames, 1)) {
        m_frames.pop_front();
    }

    // The noise reference is the median over the hold, not each frame's own:
    // in a narrow filter a frame has only a few noise bins, its median swings
    // by 10 dB or more, and a frame whose noise dips low reads its noise peak
    // as a tone.
    std::vector<double> noiseLevels;
    int noiseBins = 0;
    for (const auto& f : m_frames) {
        if (f.valid) {
            noiseLevels.push_back(f.noiseDb);
            noiseBins += f.noiseBins;
        }
    }
    const double noiseDb = noiseLevels.empty() ? 0.0 : medianOf(noiseLevels);
    // Just after a reset the reference rests on a few bins (3 a frame in a
    // 50 Hz filter) and can sit low, so a frame must clear it by more; the
    // extra falls as 1/sqrt(bins) and is 0 once the hold has holdFrames valid
    // frames.
    double minSnrDb = m_params.minSnrDb;
    if (noiseBins > 0) {
        const double fullBins = std::max(m_params.holdFrames, 1) * static_cast<double>(noiseBins)
                                / static_cast<double>(noiseLevels.size());
        minSnrDb += m_params.thinNoiseDb
                    * std::max(0.0, 1.0 / std::sqrt(static_cast<double>(noiseBins)) - 1.0 / std::sqrt(fullBins));
    }
    const auto isKeyed = [minSnrDb, noiseDb](const TuningEstimator::Frame& f) {
        return f.valid && f.peakDb - noiseDb >= minSnrDb;
    };
    Reading r;
    std::vector<double> keyed;
    int competing = 0;
    for (const auto& f : m_frames) {
        if (!isKeyed(f)) {
            continue;
        }
        keyed.push_back(f.peakHz);
        if (f.hasCompeting && f.peakDb - f.competingDb < m_params.competingMarginDb) {
            ++competing;
        }
    }
    r.keyedFrames = static_cast<int>(keyed.size());
    if (r.keyedFrames < m_params.minFrames) {
        return r;
    }
    std::vector<double> sorted = keyed;
    const double median = medianOf(sorted);
    std::vector<double> steady;
    for (double hz : keyed) {
        if (std::abs(hz - median) <= m_params.toleranceHz) {
            steady.push_back(hz);
        }
    }
    r.steadyFrames = static_cast<int>(steady.size());
    r.competing = 2 * competing > r.keyedFrames;
    const bool steadyEnough = r.steadyFrames >= m_params.minFrames
                              && r.steadyFrames >= m_params.minFraction * r.keyedFrames;
    if (steadyEnough && !r.competing) {
        r.confident = true;
        r.toneHz = medianOf(steady);
    }
    return r;
}

} // namespace AetherSDR
