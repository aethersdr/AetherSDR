// Provenance: ported from examples/python/rtty_stream.py in e04/DeepRTTY (MIT, Copyright (c) 2026
// e04). See the header and THIRD_PARTY_LICENSES for the attribution.
#include "DeepRttyEngine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numbers>
#ifdef _WIN32
#include <filesystem>
#endif

namespace AetherSDR {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr int kNul = 0;

// rtty_stream.py LETTERS / FIGURES / BOTH, indexed by the 5-bit code (0 = nothing).
constexpr char kLetters[32] = {
    0, 'E', '\n', 'A', ' ', 'S', 'I', 'U', '\r', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
    'T', 'Z', 'L', 'W', 'H', 'Y', 'P', 'Q', 'O', 'B', 'G', 0, 'M', 'X', 'V', 0};
constexpr char kFigures[32] = {
    0, '3', '\n', '-', ' ', '\a', '8', '7', '\r', '$', '4', '\'', ',', '!', ':', '(',
    '5', '"', ')', '2', '#', '6', '0', '1', '9', '?', '&', 0, '.', '/', ';', 0};

// Python round(): halves go to the even neighbour (the default rounding mode of nearbyint).
int64_t pyRound(double v) { return static_cast<int64_t>(std::nearbyint(v)); }

// Iterative radix-2 FFT, in place, n a power of two. Not FFTW: its planner is not thread-safe
// and this runs on a decoder worker next to the app's other FFTW users (as DeepCwEngine).
void fftRadix2(float* re, float* im, int n)
{
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * kPi / len;
        const float wr = static_cast<float>(std::cos(ang));
        const float wi = static_cast<float>(std::sin(ang));
        for (int i = 0; i < n; i += len) {
            float cur = 1.0f, cui = 0.0f;
            for (int k = 0; k < len / 2; ++k) {
                const int a = i + k, b = i + k + len / 2;
                const float xr = re[b] * cur - im[b] * cui;
                const float xi = re[b] * cui + im[b] * cur;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr;        im[a] += xi;
                const float ncur = cur * wr - cui * wi;
                cui = cur * wi + cui * wr;
                cur = ncur;
            }
        }
    }
}

// k-th smallest of v (np.partition(v, k)[k]); v is reordered.
float kthSmallest(std::vector<float>& v, size_t k)
{
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return v[k];
}

// rtty_stream.py _align: time-constrained alignment of two short token sequences. Pairs only
// within `tolerance` samples; equal codes cost less than substitutions, both less than leaving
// two tokens unpaired. Returns (index into a or -1, index into b or -1) in order.
std::vector<std::pair<int, int>> align(const std::vector<DeepRttyToken>& a,
                                       const std::vector<DeepRttyToken>& b, double tolerance)
{
    const int n = static_cast<int>(a.size()), m = static_cast<int>(b.size());
    constexpr double gap = 1.0;
    const auto at = [m](int i, int j) { return static_cast<size_t>(i) * static_cast<size_t>(m + 1) + static_cast<size_t>(j); };
    std::vector<double> cost(static_cast<size_t>(n + 1) * static_cast<size_t>(m + 1), std::numeric_limits<double>::infinity());
    std::vector<int8_t> move(cost.size(), 0);   // 0 pair, 1 a only, 2 b only
    for (int i = 0; i <= n; ++i) { cost[at(i, 0)] = i * gap; if (i) move[at(i, 0)] = 1; }
    for (int j = 0; j <= m; ++j) { cost[at(0, j)] = j * gap; if (j) move[at(0, j)] = 2; }
    for (int i = 1; i <= n; ++i) {
        const int64_t ta = a[i - 1].sample;
        const int ca = a[i - 1].code;
        for (int j = 1; j <= m; ++j) {
            double best = cost[at(i - 1, j)] + gap;
            int8_t step = 1;
            if (cost[at(i, j - 1)] + gap < best) { best = cost[at(i, j - 1)] + gap; step = 2; }
            const double dt = std::fabs(static_cast<double>(ta - b[j - 1].sample));
            if (dt <= tolerance) {
                const double pair = cost[at(i - 1, j - 1)] + 0.5 * dt / tolerance + (ca == b[j - 1].code ? 0.0 : 0.9);
                if (pair <= best) { best = pair; step = 0; }
            }
            cost[at(i, j)] = best;
            move[at(i, j)] = step;
        }
    }
    std::vector<std::pair<int, int>> pairs;
    int i = n, j = m;
    while (i || j) {
        const int8_t step = move[at(i, j)];
        if (step == 0) { pairs.emplace_back(i - 1, j - 1); --i; --j; }
        else if (step == 1) { pairs.emplace_back(i - 1, -1); --i; }
        else { pairs.emplace_back(-1, j - 1); --j; }
    }
    std::reverse(pairs.begin(), pairs.end());
    return pairs;
}

#ifdef HAVE_ONNX
// The contract's output: float32 [1, frames > 0, kNumClasses], fully populated. Returns frames,
// or 0 after one stderr line for anything else, before an element is read.
int checkedOutputFrames(const Ort::Value& out)
{
    if (out.IsTensor()) {
        const auto info = out.GetTensorTypeAndShapeInfo();
        const auto shape = info.GetShape();
        if (info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
            && shape.size() == 3 && shape[0] == 1 && shape[2] == DeepRttyEngine::kNumClasses
            && shape[1] > 0 && shape[1] <= std::numeric_limits<int>::max() / DeepRttyEngine::kNumClasses
            && info.GetElementCount() == static_cast<size_t>(shape[1]) * DeepRttyEngine::kNumClasses) {
            return static_cast<int>(shape[1]);
        }
    }
    std::fprintf(stderr, "DeepRttyEngine: inference error: log_probs is not float32 [1, frames, %d]\n",
                 DeepRttyEngine::kNumClasses);
    return 0;
}
#endif

} // namespace

// ---- OverlapMerger ---------------------------------------------------------------------------

DeepRttyMerger::DeepRttyMerger(int64_t edgeGuard, double tolerance)
    : m_edgeGuard(edgeGuard), m_tolerance(tolerance),
      m_pendingReliableEnd(-std::numeric_limits<double>::infinity()),
      m_cutoff(-std::numeric_limits<double>::infinity())
{
}

std::vector<DeepRttyToken> DeepRttyMerger::push(int64_t windowStart, int64_t windowLength,
                                                std::vector<DeepRttyToken> tokens)
{
    const double reliableStart = static_cast<double>(windowStart + (m_windows ? m_edgeGuard : 0));
    tokens.erase(std::remove_if(tokens.begin(), tokens.end(),
                                [&](const DeepRttyToken& t) { return t.sample < reliableStart; }),
                 tokens.end());
    ++m_windows;
    if (m_windows == 1) {
        m_pending = std::move(tokens);
        m_pendingReliableEnd = static_cast<double>(windowStart + windowLength - m_edgeGuard);
        return {};
    }

    double zoneStart = std::max(reliableStart, m_cutoff);
    double zoneEnd = m_pendingReliableEnd;
    if (zoneEnd < zoneStart) {
        // No reliable overlap: trust each window up to the middle of the gap.
        zoneStart = zoneEnd = 0.5 * (zoneStart + zoneEnd);
    }
    const double middle = 0.5 * (zoneStart + zoneEnd);

    std::vector<DeepRttyToken> committed, previous, current, merged;
    for (const auto& t : m_pending) {
        if (t.sample < zoneStart) committed.push_back(t);
        else if (t.sample <= zoneEnd) previous.push_back(t);
    }
    for (const auto& t : tokens) {
        if (t.sample >= zoneStart && t.sample <= zoneEnd) current.push_back(t);
    }
    for (const auto& [ia, ib] : align(previous, current, m_tolerance)) {
        if (ia >= 0 && ib >= 0) merged.push_back(previous[ia].score >= current[ib].score ? previous[ia] : current[ib]);
        else if (ia >= 0 && previous[ia].sample < middle) merged.push_back(previous[ia]);
        else if (ib >= 0 && current[ib].sample >= middle) merged.push_back(current[ib]);
    }
    // Unpaired tokens between two pairs come back in arbitrary a/b order (Python's sort is stable).
    std::stable_sort(merged.begin(), merged.end(),
                     [](const DeepRttyToken& x, const DeepRttyToken& y) { return x.sample < y.sample; });
    committed.insert(committed.end(), merged.begin(), merged.end());

    m_cutoff = zoneEnd;
    m_pending.clear();
    for (const auto& t : tokens) {
        if (t.sample > zoneEnd) m_pending.push_back(t);
    }
    m_pendingReliableEnd = static_cast<double>(windowStart + windowLength - m_edgeGuard);
    return committed;
}

std::vector<DeepRttyToken> DeepRttyMerger::finish(int64_t streamEnd)
{
    std::vector<DeepRttyToken> committed;
    for (const auto& t : m_pending) {
        if (streamEnd < 0 || t.sample < streamEnd) committed.push_back(t);
    }
    m_pending.clear();
    return committed;
}

// ---- ITA2 ------------------------------------------------------------------------------------

char DeepRttyIta2::decodeOne(int code)
{
    if (code < 0 || code > 31) return 0;
    if (code == kLtrs) { m_figures = false; return 0; }
    if (code == kFigs) { m_figures = true; return 0; }
    if (code == kNul) return 0;
    if (code == 2 || code == 4 || code == 8) {
        if (code == kSpace && m_usos) m_figures = false;
        return kLetters[code];
    }
    return m_figures ? kFigures[code] : kLetters[code];
}

char DeepRttyIta2::decodeToken(const DeepRttyToken& token, double* score)
{
    if (token.code == kLtrs || token.code == kFigs || (token.code == kSpace && m_usos)) { m_shiftScore = token.score; }
    *score = std::min(token.score, m_shiftScore);
    return decodeOne(token.code);
}

std::string DeepRttyIta2::decode(const std::vector<int>& codes)
{
    std::string out;
    for (int code : codes) {
        if (const char c = decodeOne(code)) out.push_back(c);
    }
    return out;
}

// ---- Engine ----------------------------------------------------------------------------------

DeepRttyEngine::DeepRttyEngine()
#ifdef HAVE_ONNX
    : m_env(ORT_LOGGING_LEVEL_WARNING, "AetherSDR-DeepRTTY"),
      m_memInfo(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault))
#endif
{
#ifdef HAVE_ONNX
    // One intra-op thread keeps inference off the hot path (as DeepCwEngine); the graph
    // optimisation level is the reference's create_session().
    m_sessionOpts.SetIntraOpNumThreads(1);
    m_sessionOpts.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
#endif
    start(Config{});
}

DeepRttyEngine::~DeepRttyEngine() = default;

bool DeepRttyEngine::loadModel(const std::string& path)
{
#ifdef HAVE_ONNX
    try {
#ifdef _WIN32
        // path is UTF-8; widen it as UTF-8, not byte by byte.
        const std::wstring wpath = std::filesystem::path(std::u8string(path.begin(), path.end())).wstring();
        m_session = std::make_unique<Ort::Session>(m_env, wpath.c_str(), m_sessionOpts);
#else
        m_session = std::make_unique<Ort::Session>(m_env, path.c_str(), m_sessionOpts);
#endif
        m_loaded = true;
        return true;
    } catch (const Ort::Exception& ex) {
        std::fprintf(stderr, "DeepRttyEngine: failed to load model '%s': %s\n", path.c_str(), ex.what());
        return false;
    }
#else
    std::fprintf(stderr, "DeepRttyEngine: built without HAVE_ONNX; cannot load %s\n", path.c_str());
    return false;
#endif
}

// audio_to_spectrogram(): torch.stft(center=True, pad_mode='reflect') with a periodic Hann of
// win_length centred in fft_length, |rFFT| over 650-950 Hz, then noise_q25_active_log1p.
// numpy runs this in float32 (rfft keeps float32; a float32 array / Python float stays float32).
std::vector<float> DeepRttyEngine::spectrogram(const float* audio, int count, int* frames)
{
    *frames = 0;
    constexpr int pad = kFftLength / 2;
    if (!audio || count <= pad) return {};
    const double binHz = static_cast<double>(kSampleRate) / kFftLength;
    const int startBin = static_cast<int>(std::ceil(kMinFreqHz / binHz));
    const int stopBin = static_cast<int>(std::floor(kMaxFreqHz / binHz)) + 1;
    if (stopBin - startBin != kFreqBins) return {};

    std::array<float, kFftLength> window{};
    constexpr int offset = (kFftLength - kWinLength) / 2;
    for (int n = 0; n < kWinLength; ++n) {
        window[offset + n] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * n / kWinLength));
    }
    // np.pad(mode="reflect"): mirror without repeating the edge sample.
    std::vector<float> padded;
    padded.reserve(static_cast<size_t>(count) + 2 * pad);
    for (int i = 0; i < pad; ++i) padded.push_back(audio[pad - i]);
    padded.insert(padded.end(), audio, audio + count);
    for (int i = 0; i < pad; ++i) padded.push_back(audio[count - 2 - i]);

    const int nFrames = count / kHopLength + 1;
    std::vector<float> mag(static_cast<size_t>(nFrames) * kFreqBins);
    std::array<float, kFftLength> re{}, im{};
    float peak = 0.0f;
    for (int f = 0; f < nFrames; ++f) {
        const float* frame = padded.data() + static_cast<size_t>(f) * kHopLength;
        for (int n = 0; n < kFftLength; ++n) { re[n] = frame[n] * window[n]; im[n] = 0.0f; }
        fftRadix2(re.data(), im.data(), kFftLength);
        float* row = &mag[static_cast<size_t>(f) * kFreqBins];
        for (int k = 0; k < kFreqBins; ++k) {
            const int bin = startBin + k;
            row[k] = std::sqrt(re[bin] * re[bin] + im[bin] * im[bin]);
            // Finite samples can still overflow here; the quantiles below need ordered values.
            if (!std::isfinite(row[k])) return {};
            peak = std::max(peak, row[k]);
        }
    }

    // noise_q25_active_log1p: each frame's level is its 25 % quantile bin; frames below 1 % of
    // the 90 % quantile frame level are silent and left out of the noise estimate.
    const size_t frameRank = static_cast<size_t>(std::floor(0.25 * (kFreqBins - 1)));
    std::vector<float> levels(static_cast<size_t>(nFrames));
    std::vector<float> row(kFreqBins);
    for (int f = 0; f < nFrames; ++f) {
        std::copy_n(&mag[static_cast<size_t>(f) * kFreqBins], kFreqBins, row.begin());
        levels[static_cast<size_t>(f)] = kthSmallest(row, frameRank);
    }
    std::vector<float> sortedLevels = levels;
    const float reference = kthSmallest(sortedLevels, static_cast<size_t>(std::floor(0.9 * (nFrames - 1))));
    const float activeFloor = reference * static_cast<float>(0.01);
    std::vector<float> noiseSource;
    noiseSource.reserve(mag.size());
    for (int f = 0; f < nFrames; ++f) {
        if (levels[static_cast<size_t>(f)] >= activeFloor) {
            const float* r = &mag[static_cast<size_t>(f) * kFreqBins];
            noiseSource.insert(noiseSource.end(), r, r + kFreqBins);
        }
    }
    const float q25 = kthSmallest(noiseSource, static_cast<size_t>(std::floor(0.25 * (noiseSource.size() - 1))));
    const double noiseLevel = std::max({static_cast<double>(q25) / 0.7585276164409321,
                                        static_cast<double>(peak) * 0.001, 0.00001});
    const float nl = static_cast<float>(noiseLevel);
    for (float& v : mag) v = std::log1p(v / nl);
    *frames = nFrames;
    return mag;
}

// ctc_greedy_tokens(): argmax path; one token per non-blank run at the run's centre frame
// (possibly .5), scored by exp(the run's peak log-probability).
std::vector<DeepRttyToken> DeepRttyEngine::greedyTokens(const float* logProbs, int frames, int64_t windowStart)
{
    std::vector<DeepRttyToken> tokens;
    int runStart = 0, runCode = -1;
    float runPeak = 0.0f;
    const auto close = [&](int stop) {
        if (runCode >= 0 && runCode != kBlankIndex) {
            const double frame = (runStart + stop - 1) * 0.5;
            tokens.push_back({windowStart + static_cast<int64_t>(std::nearbyint(frame * kOutputHop)), runCode,
                              std::exp(static_cast<double>(runPeak))});
        }
    };
    for (int t = 0; t < frames; ++t) {
        const float* row = logProbs + static_cast<size_t>(t) * kNumClasses;
        int best = 0;
        for (int c = 1; c < kNumClasses; ++c) {
            if (row[c] > row[best]) best = c;   // first maximum, as numpy argmax
        }
        if (best != runCode) {
            close(t);
            runStart = t; runCode = best; runPeak = row[best];
        } else {
            runPeak = std::max(runPeak, row[best]);
        }
    }
    close(frames);
    return tokens;
}

std::vector<float> DeepRttyEngine::inferLogProbs(const std::vector<float>& window, int* frames) const
{
    *frames = 0;
#ifdef HAVE_ONNX
    if (!m_loaded || !m_session) return {};
    int specFrames = 0;
    const std::vector<float> spec = spectrogram(window.data(), static_cast<int>(window.size()), &specFrames);
    if (specFrames == 0) return {};
    try {
        const std::array<int64_t, 4> shape{1, 1, specFrames, kFreqBins};
        Ort::Value input = Ort::Value::CreateTensor<float>(m_memInfo, const_cast<float*>(spec.data()), spec.size(),
                                                           shape.data(), shape.size());
        const char* inputNames[] = {"spectrogram"};
        const char* outputNames[] = {"log_probs"};
        auto outputs = m_session->Run(Ort::RunOptions{nullptr}, inputNames, &input, 1, outputNames, 1);
        const int outFrames = checkedOutputFrames(outputs[0]);
        if (outFrames == 0) return {};
        const float* lp = outputs[0].GetTensorData<float>();
        *frames = outFrames;
        return std::vector<float>(lp, lp + static_cast<size_t>(outFrames) * kNumClasses);
    } catch (const Ort::Exception& ex) {
        std::fprintf(stderr, "DeepRttyEngine: inference error: %s\n", ex.what());
        return {};
    }
#else
    (void)window;
    return {};
#endif
}

bool DeepRttyEngine::start(const Config& config)
{
    m_hop = std::max<int64_t>(kOutputHop, pyRound(config.hopSeconds * kSampleRate / kOutputHop) * kOutputHop);
    const int64_t edgeGuard = pyRound(config.edgeGuardSeconds * kSampleRate);
    const double character = (1.0 + 5.0 + 1.5) / kBaud * kSampleRate;
    const double tolerance = 0.45 * character;
    if (kWindowSamples - m_hop - 2 * edgeGuard < 2 * character) return false;
    m_merger = std::make_unique<DeepRttyMerger>(edgeGuard, tolerance);
    m_buffer.assign(static_cast<size_t>(kWindowSamples + m_hop), 0.0f);
    m_fill = 0;
    m_bufferStart = 0;
    m_nextWindow = 0;
    m_lastWindowEnd = 0;
    return true;
}

std::vector<DeepRttyToken> DeepRttyEngine::runWindow(int64_t start, const std::vector<float>& audio)
{
    int frames = 0;
    const std::vector<float> lp = inferLogProbs(audio, &frames);
    std::vector<DeepRttyToken> tokens;
    if (frames > 0) tokens = greedyTokens(lp.data(), frames, start);
    return m_merger->push(start, kWindowSamples, std::move(tokens));
}

std::vector<DeepRttyToken> DeepRttyEngine::cutWindows()
{
    std::vector<DeepRttyToken> committed;
    while (m_nextWindow + kWindowSamples <= totalSamples()) {
        const int64_t offset = m_nextWindow - m_bufferStart;
        const std::vector<float> audio(m_buffer.begin() + offset, m_buffer.begin() + offset + kWindowSamples);
        const int64_t start = m_nextWindow;
        m_lastWindowEnd = m_nextWindow + kWindowSamples;
        m_nextWindow += m_hop;
        auto tokens = runWindow(start, audio);
        committed.insert(committed.end(), tokens.begin(), tokens.end());
    }
    return committed;
}

void DeepRttyEngine::compact()
{
    // Drop samples no future window needs, keeping enough for a tail window at flush. A full
    // buffer always holds a cut window, so this frees at least one sample.
    const int64_t keepFrom = std::min(m_nextWindow, totalSamples() - kWindowSamples);
    const int64_t drop = keepFrom - m_bufferStart;
    std::memmove(m_buffer.data(), m_buffer.data() + drop, static_cast<size_t>(m_fill - drop) * sizeof(float));
    m_fill -= drop;
    m_bufferStart = keepFrom;
}

std::vector<DeepRttyToken> DeepRttyEngine::push(const float* audio, size_t count)
{
    std::vector<DeepRttyToken> committed;
    size_t position = 0;
    while (position < count) {
        if (m_fill == static_cast<int64_t>(m_buffer.size())) compact();
        const size_t take = std::min(static_cast<size_t>(static_cast<int64_t>(m_buffer.size()) - m_fill), count - position);
        std::memcpy(m_buffer.data() + m_fill, audio + position, take * sizeof(float));
        m_fill += static_cast<int64_t>(take);
        position += take;
        auto tokens = cutWindows();
        committed.insert(committed.end(), tokens.begin(), tokens.end());
    }
    return committed;
}

std::vector<DeepRttyToken> DeepRttyEngine::flush()
{
    const int64_t total = totalSamples();
    std::vector<DeepRttyToken> committed;
    if (total && (total > m_lastWindowEnd || m_lastWindowEnd == 0)) {
        const int64_t start = std::max<int64_t>(0, total - kWindowSamples);
        std::vector<float> audio(m_buffer.begin() + (start - m_bufferStart), m_buffer.begin() + (total - m_bufferStart));
        if (static_cast<int64_t>(audio.size()) < kWindowSamples) {
            // Shorter than one window: np.pad(mode="symmetric") (period 2n, edge sample repeated).
            const size_t n = audio.size();
            audio.resize(kWindowSamples);
            for (size_t i = n; i < audio.size(); ++i) {
                const size_t k = i % (2 * n);
                audio[i] = k < n ? audio[k] : audio[2 * n - 1 - k];
            }
        }
        auto tokens = runWindow(start, audio);
        committed.insert(committed.end(), tokens.begin(), tokens.end());
    }
    auto rest = m_merger->finish(total);
    committed.insert(committed.end(), rest.begin(), rest.end());
    return committed;
}

} // namespace AetherSDR
