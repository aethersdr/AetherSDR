#pragma once

// Provenance: a port of examples/python/rtty_stream.py from e04/DeepRTTY
// (https://github.com/e04/DeepRTTY at commit 9cc243b7, MIT, Copyright (c) 2026 e04). The ported
// code ships in the binary; the trained weights do not (download on demand, SHA-256 pinned). See
// THIRD_PARTY_LICENSES.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#ifdef HAVE_ONNX
#include <onnxruntime_cxx_api.h>
#endif

namespace AetherSDR {

// One CTC spike of the DeepRTTY model: absolute stream position in samples (3200 Hz), the raw
// 5-bit ITA2 code, and the peak posterior probability of its run.
struct DeepRttyToken {
    int64_t sample;
    int code;
    double score;
};

// rtty_stream.py OverlapMerger: merges the token streams of overlapping windows so each
// transmitted character is emitted once. Windows are pushed in order of increasing start; only
// the reliable part of each window (edge guard excluded at interior edges) competes. Output is final.
class DeepRttyMerger {
public:
    DeepRttyMerger(int64_t edgeGuard, double tolerance);
    std::vector<DeepRttyToken> push(int64_t windowStart, int64_t windowLength, std::vector<DeepRttyToken> tokens);
    // Every outstanding token, cut at streamEnd when streamEnd >= 0.
    std::vector<DeepRttyToken> finish(int64_t streamEnd);

private:
    int64_t m_edgeGuard;
    double m_tolerance;
    std::vector<DeepRttyToken> m_pending;
    double m_pendingReliableEnd;
    double m_cutoff;
    int m_windows = 0;
};

// rtty_stream.py Ita2Decoder: the LTRS/FIGS shift persists across calls; with unshift on space a
// space returns to letters. US TTY figures (the model's alphabet).
class DeepRttyIta2 {
public:
    static constexpr int kLtrs = 31, kFigs = 27, kSpace = 4;
    explicit DeepRttyIta2(bool unshiftOnSpace = true) : m_usos(unshiftOnSpace) {}
    void setUnshiftOnSpace(bool on) { m_usos = on; }
    std::string decode(const std::vector<int>& codes);
    // One code; returns the character, or 0 for LTRS, FIGS and NUL.
    char decodeOne(int code);
    // One token with its score: the lower of its own and of the LTRS, FIGS or unshifting space
    // before it, because one doubtful shift makes every character after it doubtful.
    char decodeToken(const DeepRttyToken& token, double* score);

private:
    bool m_usos;
    bool m_figures = false;
    double m_shiftScore = 1.0;
};

// rtty_stream.py StreamingDecoder: overlapping windows, each decoded on its own and merged.
// Input MUST be 3200 Hz audio with the pair centred at 800 Hz and the mark on the LOWER tone
// (715 / 885 Hz). Without HAVE_ONNX nothing decodes. Not thread-safe: one instance per worker.
// The constants below are the model's own (model.onnx.json) and change only with it.
class DeepRttyEngine {
public:
    struct Config {
        double hopSeconds = 4.0;          // StreamConfig.hop_seconds
        double edgeGuardSeconds = 0.5;    // StreamConfig.edge_guard_seconds
    };

    static constexpr int kSampleRate = 3200;
    static constexpr int kWindowSamples = 19200;     // round(6 s x 3200)
    static constexpr int kFftLength = 256;
    static constexpr int kWinLength = 96;
    static constexpr int kHopLength = 24;
    static constexpr int kOutputHop = 48;
    static constexpr double kMinFreqHz = 650.0;
    static constexpr double kMaxFreqHz = 950.0;
    static constexpr int kFreqBins = 25;
    static constexpr int kNumClasses = 33;
    static constexpr int kBlankIndex = 32;
    static constexpr double kBaud = 45.45;
    static constexpr double kShiftHz = 170.0;
    static constexpr double kCentreHz = 800.0;

    DeepRttyEngine();
    ~DeepRttyEngine();

    bool loadModel(const std::string& path);
    bool isLoaded() const { return m_loaded; }

    // Starts a new stream. False when the overlap left by the hop and both edge guards is under
    // two characters (the reference refuses such a config).
    bool start(const Config& config);
    // Push audio of any length; returns the tokens that became final.
    std::vector<DeepRttyToken> push(const float* audio, size_t count);
    // Decodes the remaining tail and returns every outstanding token.
    std::vector<DeepRttyToken> flush();
    int64_t totalSamples() const { return m_bufferStart + m_fill; }

    // The reference's building blocks, public for tests.
    // Normalised spectrogram, row-major [frames x kFreqBins]; *frames set on return.
    static std::vector<float> spectrogram(const float* audio, int count, int* frames);
    // Greedy CTC over log_probs [frames x kNumClasses]: one token per non-blank run, stamped at the
    // run's centre frame x kOutputHop + windowStart, scored by exp(the run's peak log-probability).
    static std::vector<DeepRttyToken> greedyTokens(const float* logProbs, int frames, int64_t windowStart);
    // One model run on a window; row-major log_probs [*frames x kNumClasses], empty on error.
    std::vector<float> inferLogProbs(const std::vector<float>& window, int* frames) const;

private:
    std::vector<DeepRttyToken> runWindow(int64_t start, const std::vector<float>& audio);
    std::vector<DeepRttyToken> cutWindows();
    void compact();

    bool m_loaded = false;
    int64_t m_hop = 0;
    std::unique_ptr<DeepRttyMerger> m_merger;
    std::vector<float> m_buffer;
    int64_t m_fill = 0;
    int64_t m_bufferStart = 0;
    int64_t m_nextWindow = 0;
    int64_t m_lastWindowEnd = 0;
#ifdef HAVE_ONNX
    Ort::Env m_env;
    Ort::SessionOptions m_sessionOpts;
    std::unique_ptr<Ort::Session> m_session;
    Ort::MemoryInfo m_memInfo;
#endif
};

} // namespace AetherSDR
