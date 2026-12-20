// AetherAFSKDemod.cpp
//
// Derived from Dire Wolf by John Langner WB2OSZ
// Copyright (C) 2011-2020 John Langner WB2OSZ
// Dire Wolf: GPL-2.0-or-later — https://github.com/wb2osz/direwolf
// AetherSDR: GPL-3.0-or-later — compatible via GPL-2.0-or-later upgrade path
//
// Reference: src/demod_afsk.c (profile A) and src/dsp.c from Dire Wolf.

#include "AetherAFSKDemod.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <numeric>

namespace AetherDemod {

namespace {

// ── Profile-A defaults ────────────────────────────────────────────────────────

constexpr float kPrefilterBaud       = 0.155f;
constexpr float kPrefilterLenSym     = 383.0f * 1200.0f / 44100.0f; // ~10.42 symbols
constexpr float kRrcRolloff          = 0.20f;
constexpr float kRrcWidthSym         = 2.80f;
constexpr float kAgcFastTauSym       = 0.03f;
constexpr float kAgcSlowTauSym       = 180.0f;
constexpr float kPllLockedInertia    = 0.74f;
constexpr float kPllSearchingInertia = 0.50f;
constexpr int   kMaxFilterTaps       = 2048;

// ── Shared 1024-entry cosine LUT (4 KB, L1-resident) ──────────────────────────

constexpr uint32_t kCosTableSize = 1024u;
constexpr uint32_t kCosTableMask = kCosTableSize - 1u;
constexpr uint32_t kCosShift     = 22u; // 32 - 10
constexpr uint32_t kSinOffset    = kCosTableSize / 4u;

float          g_cosTable[kCosTableSize];
std::once_flag g_cosOnce;

void initCosTable() noexcept
{
    for (uint32_t j = 0; j < kCosTableSize; ++j) {
        g_cosTable[j] = std::cos(
            static_cast<float>(j) * 2.0f * std::numbers::pi_v<float> / static_cast<float>(kCosTableSize));
    }
}

inline void ensureCosTable() noexcept
{
    std::call_once(g_cosOnce, initCosTable);
}

inline float fcos(uint32_t phase) noexcept
{
    return g_cosTable[(phase >> kCosShift) & kCosTableMask];
}

inline float fsin(uint32_t phase) noexcept
{
    return g_cosTable[((phase >> kCosShift) - kSinOffset) & kCosTableMask];
}

// ── Branchless 2x-mirrored FIR ring buffer helpers (auto-vectorizable) ────────

inline void pushMirrored(float val, float* buf, int& pos, int taps) noexcept
{
    if (--pos < 0) {
        pos = taps - 1;
    }
    buf[pos] = val;
    buf[pos + taps] = val;
}

inline float dotProduct(const float* __restrict a,
                        const float* __restrict b,
                        int taps) noexcept
{
    float sum = 0.0f;
    for (int j = 0; j < taps; ++j) {
        sum += a[j] * b[j];
    }
    return sum;
}

inline void quadDotProduct(const float* __restrict coeffs,
                           const float* __restrict mI,
                           const float* __restrict mQ,
                           const float* __restrict sI,
                           const float* __restrict sQ,
                           int taps,
                           float& outMI,
                           float& outMQ,
                           float& outSI,
                           float& outSQ) noexcept
{
    float rMI = 0.0f;
    float rMQ = 0.0f;
    float rSI = 0.0f;
    float rSQ = 0.0f;
    for (int j = 0; j < taps; ++j) {
        const float c = coeffs[j];
        rMI += c * mI[j];
        rMQ += c * mQ[j];
        rSI += c * sI[j];
        rSQ += c * sQ[j];
    }
    outMI = rMI;
    outMQ = rMQ;
    outSI = rSI;
    outSQ = rSQ;
}

inline void dualDotProduct(const float* __restrict coeffs,
                           const float* __restrict iPtr,
                           const float* __restrict qPtr,
                           int taps,
                           float& outI,
                           float& outQ) noexcept
{
    float rI = 0.0f;
    float rQ = 0.0f;
    for (int j = 0; j < taps; ++j) {
        const float c = coeffs[j];
        rI += c * iPtr[j];
        rQ += c * qPtr[j];
    }
    outI = rI;
    outQ = rQ;
}

// ── Window & filter generators ────────────────────────────────────────────────

float windowSample(WindowType type, int j, int taps) noexcept
{
    if (taps <= 1 || type == WindowType::Truncated) {
        return 1.0f;
    }
    constexpr float kPi = std::numbers::pi_v<float>;
    const float n = static_cast<float>(j);
    const float denom = static_cast<float>(taps - 1);
    switch (type) {
    case WindowType::Cosine:
        return std::sin(kPi * (n + 0.5f) / static_cast<float>(taps));
    case WindowType::Hann:
        return 0.5f - 0.5f * std::cos(2.0f * kPi * n / denom);
    case WindowType::Hamming:
        return 0.54f - 0.46f * std::cos(2.0f * kPi * n / denom);
    case WindowType::Blackman:
        return 0.42f - 0.5f * std::cos(2.0f * kPi * n / denom)
            + 0.08f * std::cos(4.0f * kPi * n / denom);
    case WindowType::Truncated:
        break;
    }
    return 1.0f;
}

float raisedCosineKernel(float t, float rolloff) noexcept
{
    constexpr float kPi = std::numbers::pi_v<float>;
    const float sinc = (std::fabs(t) < 0.001f)
        ? 1.0f
        : std::sin(kPi * t) / (kPi * t);

    const float at = rolloff * t;
    float win = 1.0f;
    if (std::fabs(std::fabs(at) - 0.5f) < 0.001f) {
        win = kPi / 4.0f;
    } else {
        win = std::cos(kPi * at) / (1.0f - (2.0f * at) * (2.0f * at));
    }
    return sinc * win;
}

std::vector<float> designBandpass(double fLowHz, double fHighHz, int taps,
                                  int sampleRate, WindowType window)
{
    taps = std::clamp(taps | 1, 3, kMaxFilterTaps);
    const float fs = static_cast<float>(std::max(1, sampleRate));
    const float f1 = std::clamp(static_cast<float>(fLowHz) / fs, 1.0f / fs, 0.495f);
    const float f2 = std::clamp(static_cast<float>(fHighHz) / fs, f1 + 1.0f / fs, 0.499f);
    const float center = 0.5f * static_cast<float>(taps - 1);
    constexpr float kPi = std::numbers::pi_v<float>;

    std::vector<float> coeffs(static_cast<size_t>(taps), 0.0f);
    for (int j = 0; j < taps; ++j) {
        const float d = static_cast<float>(j) - center;
        const float raw = (std::fabs(d) < 1e-6f)
            ? 2.0f * (f2 - f1)
            : (std::sin(2.0f * kPi * f2 * d) - std::sin(2.0f * kPi * f1 * d)) / (kPi * d);
        coeffs[static_cast<size_t>(j)] = raw * windowSample(window, j, taps);
    }

    // Unity gain at midband (true FIR magnitude response has no factor of 2).
    const float w = 2.0f * kPi * 0.5f * (f1 + f2);
    float gain = 0.0f;
    for (int j = 0; j < taps; ++j) {
        gain += coeffs[static_cast<size_t>(j)] * std::cos((static_cast<float>(j) - center) * w);
    }
    if (std::fabs(gain) > 1e-12f) {
        const float invGain = 1.0f / gain;
        for (float& c : coeffs) {
            c *= invGain;
        }
    }
    return coeffs;
}

std::vector<float> designLowpass(double cutoffHz, int taps, int sampleRate,
                                 bool useRaisedCosine, float rcRolloff,
                                 WindowType window, double bitrate)
{
    taps = std::clamp(taps | 1, 3, kMaxFilterTaps);
    const float fs = static_cast<float>(std::max(1, sampleRate));
    const float center = 0.5f * static_cast<float>(taps - 1);
    constexpr float kPi = std::numbers::pi_v<float>;

    std::vector<float> coeffs(static_cast<size_t>(taps), 0.0f);
    if (useRaisedCosine && bitrate > 0.0) {
        const float sps = fs / static_cast<float>(bitrate);
        const float scale = static_cast<float>((2.0 * cutoffHz) / bitrate);
        for (int j = 0; j < taps; ++j) {
            const float t = ((static_cast<float>(j) - center) / sps) * scale;
            coeffs[static_cast<size_t>(j)] = raisedCosineKernel(t, rcRolloff);
        }
    } else {
        const float fc = std::clamp(static_cast<float>(cutoffHz) / fs, 1.0f / fs, 0.495f);
        for (int j = 0; j < taps; ++j) {
            const float d = static_cast<float>(j) - center;
            const float raw = (std::fabs(d) < 1e-6f)
                ? 2.0f * fc
                : std::sin(2.0f * kPi * fc * d) / (kPi * d);
            coeffs[static_cast<size_t>(j)] = raw * windowSample(window, j, taps);
        }
    }

    const float sum = std::accumulate(coeffs.begin(), coeffs.end(), 0.0f);
    if (std::fabs(sum) > 1e-12f) {
        const float invSum = 1.0f / sum;
        for (float& c : coeffs) {
            c *= invSum;
        }
    }
    return coeffs;
}

inline float agcAlphaFromTauSymbols(float tauSym, int bitrate, int sampleRate) noexcept
{
    if (tauSym <= 0.0f || bitrate <= 0 || sampleRate <= 0) {
        return 1.0f;
    }
    const float sps = static_cast<float>(sampleRate) / static_cast<float>(bitrate);
    const float samples = tauSym * sps;
    if (samples <= 1e-4f) {
        return 1.0f;
    }
    return std::clamp(1.0f - std::exp(-1.0f / samples), 1e-7f, 1.0f);
}

// Peak/valley AGC — output settles to ≈ [-0.5, +0.5].
inline float agcStep(float in, float fast, float slow,
                     float& peak, float& valley) noexcept
{
    peak = (in >= peak)
        ? in * fast + peak * (1.0f - fast)
        : in * slow + peak * (1.0f - slow);
    valley = (in <= valley)
        ? in * fast + valley * (1.0f - fast)
        : in * slow + valley * (1.0f - slow);

    const float x = std::clamp(in, valley, peak);
    const float span = peak - valley;
    if (span > 1e-9f) {
        return (x - 0.5f * (peak + valley)) / span;
    }
    return 0.0f;
}

inline uint32_t oscDeltaForFreq(double freqHz, int sampleRate) noexcept
{
    return static_cast<uint32_t>(
        std::round(4294967296.0 * freqHz / static_cast<double>(std::max(1, sampleRate))));
}

inline int32_t pllStepForBaud(int bitrate, int sampleRate) noexcept
{
    return static_cast<int32_t>(
        std::round(4294967296.0 * static_cast<double>(bitrate) / static_cast<double>(std::max(1, sampleRate))));
}

} // namespace

// ── DecimatingBpf ─────────────────────────────────────────────────────────────

DecimatingBpf::DecimatingBpf(double fLowHz, double fHighHz, int taps,
                             int inputRate, int decimFactor, WindowType window)
    : m_decim(std::max(1, decimFactor))
    , m_inputRate(std::max(1, inputRate))
{
    m_coeffs = designBandpass(fLowHz, fHighHz, taps, m_inputRate, window);
    m_taps = static_cast<int>(m_coeffs.size());
    m_buf.assign(static_cast<size_t>(m_taps * 2), 0.0f);
    m_pos = 0;
    m_phase = 0;
}

bool DecimatingBpf::processSample(float sample, float& outSample) noexcept
{
    if (m_taps <= 0) {
        outSample = sample;
        return true;
    }
    pushMirrored(sample, m_buf.data(), m_pos, m_taps);
    if (++m_phase < m_decim) {
        return false;
    }
    m_phase = 0;
    outSample = dotProduct(m_coeffs.data(), m_buf.data() + m_pos, m_taps);
    return true;
}

void DecimatingBpf::reset() noexcept
{
    std::fill(m_buf.begin(), m_buf.end(), 0.0f);
    m_pos = 0;
    m_phase = 0;
}

// ── ClockJitter ───────────────────────────────────────────────────────────────

namespace {
// A reset starts from what noise measures, so a lock has to be earned.
constexpr float kNoiseJitter = 0.5f;
constexpr float kNoiseTransitionsPerSymbol = 0.5f;
// Flag fill has 0.25 transitions per symbol. A carrier or a much slower mode
// has fewer than this.
constexpr float kMinTransitionsPerSymbol = 0.15f;
}

void ClockJitter::configure(float averagingSymbols) noexcept
{
    m_alpha = 1.0f / std::max(averagingSymbols, 1.0f);
    reset();
}

void ClockJitter::onTransition(int32_t pll) noexcept
{
    m_symbolSum += std::fabs(static_cast<float>(pll)) / 2147483648.0f;
    m_symbolCount += 1.0f;
}

void ClockJitter::onSymbol() noexcept
{
    m_meanSum += m_alpha * (m_symbolSum - m_meanSum);
    m_meanCount += m_alpha * (m_symbolCount - m_meanCount);
    m_symbolSum = 0.0f;
    m_symbolCount = 0.0f;
}

void ClockJitter::reset() noexcept
{
    m_symbolSum = 0.0f;
    m_symbolCount = 0.0f;
    m_meanCount = kNoiseTransitionsPerSymbol;
    m_meanSum = kNoiseJitter * kNoiseTransitionsPerSymbol;
}

float ClockJitter::value() const noexcept
{
    return m_meanCount < kMinTransitionsPerSymbol ? 1.0f : m_meanSum / m_meanCount;
}

// ── AetherAFSKBank ────────────────────────────────────────────────────────────

AetherAFSKBank::AetherAFSKBank(const BankProfileConfig& cfg)
    : m_usePrefilter(cfg.usePrefilter)
    , m_pllLockedInertia(cfg.pllLockedInertia)
    , m_pllSearchInertia(cfg.pllSearchingInertia)
{
    ensureCosTable();

    const int fs = std::max(1, cfg.sampleRate);
    const int baud = std::max(1, cfg.bitrate);
    const double sps = static_cast<double>(fs) / static_cast<double>(baud);

    if (m_usePrefilter) {
        const double fLow = std::min(cfg.fMark, cfg.fSpace) - static_cast<double>(cfg.prefilterBaud) * baud;
        const double fHigh = std::max(cfg.fMark, cfg.fSpace) + static_cast<double>(cfg.prefilterBaud) * baud;
        const int preTaps = static_cast<int>(std::round(static_cast<double>(cfg.prefilterLenSym) * sps)) | 1;
        m_preCoeffs = designBandpass(fLow, fHigh, preTaps, fs, cfg.prefilterWindow);
        m_preTaps = static_cast<int>(m_preCoeffs.size());
        m_preBuf.assign(static_cast<size_t>(m_preTaps * 2), 0.0f);
    }

    const int lpTaps = static_cast<int>(std::round(static_cast<double>(cfg.lpfLenSym) * sps)) | 1;
    m_lpCoeffs = designLowpass(static_cast<double>(cfg.lpfCutoffBaud) * baud,
                               lpTaps, fs, cfg.useRaisedCosine, cfg.rcRolloff,
                               cfg.lpfWindow, static_cast<double>(baud));
    m_lpTaps = static_cast<int>(m_lpCoeffs.size());
    m_mIBuf.assign(static_cast<size_t>(m_lpTaps * 2), 0.0f);
    m_mQBuf.assign(static_cast<size_t>(m_lpTaps * 2), 0.0f);
    m_sIBuf.assign(static_cast<size_t>(m_lpTaps * 2), 0.0f);
    m_sQBuf.assign(static_cast<size_t>(m_lpTaps * 2), 0.0f);

    m_mOscDelta = oscDeltaForFreq(cfg.fMark, fs);
    m_sOscDelta = oscDeltaForFreq(cfg.fSpace, fs);

    m_agcFast = agcAlphaFromTauSymbols(cfg.agcFastTauSym, baud, fs);
    m_agcSlow = agcAlphaFromTauSymbols(cfg.agcSlowTauSym, baud, fs);
    m_agcQuick = agcAlphaFromTauSymbols(cfg.agcQuickDecaySym, baud, fs);

    m_pllStep = pllStepForBaud(baud, fs);

    const size_t n = std::min(cfg.spaceGains.size(), kMaxSlicers);
    m_slicers.resize(n);
    for (size_t i = 0; i < n; ++i) {
        m_slicers[i].spaceGain = cfg.spaceGains[i];
        if (cfg.spaceGains[i] < 0.0f) {
            m_hasQuickAgc = true;
        }
    }
    if (m_slicers.empty()) {
        m_slicers.emplace_back();
    }
    for (Slicer& sl : m_slicers) {
        sl.clockJitter.configure(cfg.clockJitterSym);
    }
}

int AetherAFSKBank::processSample(float sample, BankBitResult* out) noexcept
{
    float fsam = sample;
    if (m_usePrefilter && m_preTaps > 0) {
        pushMirrored(fsam, m_preBuf.data(), m_prePos, m_preTaps);
        fsam = dotProduct(m_preCoeffs.data(), m_preBuf.data() + m_prePos, m_preTaps);
    }

    const float mC = fcos(m_mOscPhase);
    const float mS = fsin(m_mOscPhase);
    m_mOscPhase += m_mOscDelta;
    const float sC = fcos(m_sOscPhase);
    const float sS = fsin(m_sOscPhase);
    m_sOscPhase += m_sOscDelta;

    if (--m_lpPos < 0) {
        m_lpPos = m_lpTaps - 1;
    }
    const int p0 = m_lpPos;
    const int p1 = m_lpPos + m_lpTaps;
    m_mIBuf[p0] = m_mIBuf[p1] = fsam * mC;
    m_mQBuf[p0] = m_mQBuf[p1] = fsam * mS;
    m_sIBuf[p0] = m_sIBuf[p1] = fsam * sC;
    m_sQBuf[p0] = m_sQBuf[p1] = fsam * sS;

    float mI = 0.0f;
    float mQ = 0.0f;
    float sI = 0.0f;
    float sQ = 0.0f;
    quadDotProduct(m_lpCoeffs.data(),
                   m_mIBuf.data() + p0, m_mQBuf.data() + p0,
                   m_sIBuf.data() + p0, m_sQBuf.data() + p0,
                   m_lpTaps, mI, mQ, sI, sQ);

    const float mAmp = std::sqrt(mI * mI + mQ * mQ);
    const float sAmp = std::sqrt(sI * sI + sQ * sQ);

    const float mNorm = agcStep(mAmp, m_agcFast, m_agcSlow, m_mPeak, m_mValley);
    const float sNorm = agcStep(sAmp, m_agcFast, m_agcSlow, m_sPeak, m_sValley);
    float mNormQ = 0.0f;
    float sNormQ = 0.0f;
    if (m_hasQuickAgc) {
        mNormQ = agcStep(mAmp, m_agcFast, m_agcQuick, m_mPeakQ, m_mValleyQ);
        sNormQ = agcStep(sAmp, m_agcFast, m_agcQuick, m_sPeakQ, m_sValleyQ);
    }
    const float mSpan = m_mPeak - m_mValley;
    const float sSpan = m_sPeak - m_sValley;

    int readyCount = 0;
    const size_t n = m_slicers.size();
    for (size_t i = 0; i < n; ++i) {
        Slicer& sl = m_slicers[i];
        float demodOut = 0.0f;
        float amplitude = 1.0f;
        if (sl.spaceGain < 0.0f) {
            demodOut = mNormQ - sNormQ;
            amplitude = 1.0f;
        } else if (sl.spaceGain == 0.0f) {
            demodOut = mNorm - sNorm;
            amplitude = 1.0f;
        } else {
            demodOut = mAmp - sAmp * sl.spaceGain;
            amplitude = 0.5f * (mSpan + sSpan * sl.spaceGain);
            if (amplitude < 1e-7f) {
                amplitude = 1.0f;
            }
        }

        sl.prevPll = sl.pll;
        sl.pll = static_cast<int32_t>(
            static_cast<uint32_t>(sl.pll) + static_cast<uint32_t>(m_pllStep));

        if (sl.pll < 0 && sl.prevPll >= 0) {
            sl.clockJitter.onSymbol();
            const float conf = std::min(std::fabs(demodOut) / amplitude, 1.0f);
            out[readyCount++] = BankBitResult{
                static_cast<uint8_t>(i),
                (demodOut > 0.0f) ? uint8_t{1} : uint8_t{0},
                conf
            };
        }

        const bool d = (demodOut > 0.0f);
        if (d != sl.prevDemod) {
            sl.clockJitter.onTransition(sl.pll);
            const float inertia = sl.dataDetect ? m_pllLockedInertia : m_pllSearchInertia;
            sl.pll = static_cast<int32_t>(static_cast<float>(sl.pll) * inertia);
        }
        sl.prevDemod = d;
    }
    return readyCount;
}

void AetherAFSKBank::setSlicerDataDetect(size_t slicerIndex, bool active) noexcept
{
    if (slicerIndex < m_slicers.size()) {
        m_slicers[slicerIndex].dataDetect = active;
    }
}

float AetherAFSKBank::slicerClockJitter(size_t slicerIndex) const noexcept
{
    return slicerIndex < m_slicers.size() ? m_slicers[slicerIndex].clockJitter.value() : 1.0f;
}

void AetherAFSKBank::resetClockJitter() noexcept
{
    for (Slicer& sl : m_slicers) {
        sl.clockJitter.reset();
    }
}

void AetherAFSKBank::reset() noexcept
{
    std::fill(m_preBuf.begin(), m_preBuf.end(), 0.0f);
    std::fill(m_mIBuf.begin(), m_mIBuf.end(), 0.0f);
    std::fill(m_mQBuf.begin(), m_mQBuf.end(), 0.0f);
    std::fill(m_sIBuf.begin(), m_sIBuf.end(), 0.0f);
    std::fill(m_sQBuf.begin(), m_sQBuf.end(), 0.0f);
    m_prePos = 0;
    m_lpPos = 0;
    m_mOscPhase = 0;
    m_sOscPhase = 0;
    m_mPeak = m_mValley = m_sPeak = m_sValley = 0.0f;
    m_mPeakQ = m_mValleyQ = m_sPeakQ = m_sValleyQ = 0.0f;
    for (Slicer& sl : m_slicers) {
        sl.pll = 0;
        sl.prevPll = 0;
        sl.prevDemod = false;
        sl.dataDetect = false;
        sl.clockJitter.reset();
    }
}

// ── AetherFmDiscBank ──────────────────────────────────────────────────────────

AetherFmDiscBank::AetherFmDiscBank(const FmDiscBankConfig& cfg)
    : m_usePrefilter(cfg.usePrefilter)
    , m_pllLockedInertia(cfg.pllLockedInertia)
    , m_pllSearchInertia(cfg.pllSearchingInertia)
{
    ensureCosTable();

    const int fs = std::max(1, cfg.sampleRate);
    const int baud = std::max(1, cfg.bitrate);
    const double sps = static_cast<double>(fs) / static_cast<double>(baud);
    const double fCenter = 0.5 * (cfg.fMark + cfg.fSpace);
    const double halfShift = 0.5 * (cfg.fMark - cfg.fSpace);

    if (m_usePrefilter) {
        const double fLow = std::min(cfg.fMark, cfg.fSpace) - static_cast<double>(cfg.prefilterBaud) * baud;
        const double fHigh = std::max(cfg.fMark, cfg.fSpace) + static_cast<double>(cfg.prefilterBaud) * baud;
        const int preTaps = static_cast<int>(std::round(static_cast<double>(cfg.prefilterLenSym) * sps)) | 1;
        m_preCoeffs = designBandpass(fLow, fHigh, preTaps, fs, cfg.prefilterWindow);
        m_preTaps = static_cast<int>(m_preCoeffs.size());
        m_preBuf.assign(static_cast<size_t>(m_preTaps * 2), 0.0f);
    }

    m_cOscDelta = oscDeltaForFreq(fCenter, fs);

    const int iqTaps = static_cast<int>(std::round(static_cast<double>(cfg.iqLpfLenSym) * sps)) | 1;
    m_iqCoeffs = designLowpass(static_cast<double>(cfg.iqLpfHz), iqTaps, fs,
                               false, 0.0f, WindowType::Hamming, static_cast<double>(baud));
    m_iqTaps = static_cast<int>(m_iqCoeffs.size());
    m_iBuf.assign(static_cast<size_t>(m_iqTaps * 2), 0.0f);
    m_qBuf.assign(static_cast<size_t>(m_iqTaps * 2), 0.0f);

    const double nominalRadPerSample = 2.0 * std::numbers::pi * halfShift / static_cast<double>(fs);
    m_normScale = (std::fabs(nominalRadPerSample) > 1e-9)
        ? static_cast<float>(1.0 / nominalRadPerSample)
        : 1.0f;

    const int postTaps = static_cast<int>(std::round(static_cast<double>(cfg.postLpfLenSym) * sps)) | 1;
    m_postCoeffs = designLowpass(static_cast<double>(cfg.postLpfBaud) * baud, postTaps, fs,
                                 false, 0.0f, cfg.postLpfWindow, static_cast<double>(baud));
    m_postTaps = static_cast<int>(m_postCoeffs.size());
    m_postBuf.assign(static_cast<size_t>(m_postTaps * 2), 0.0f);

    m_pllStep = pllStepForBaud(baud, fs);

    const size_t n = std::min(cfg.dcOffsets.size(), kMaxSlicers);
    m_slicers.resize(n);
    for (size_t i = 0; i < n; ++i) {
        m_slicers[i].dcOffset = cfg.dcOffsets[i];
    }
    if (m_slicers.empty()) {
        m_slicers.emplace_back();
    }
    for (Slicer& sl : m_slicers) {
        sl.clockJitter.configure(cfg.clockJitterSym);
    }
}

int AetherFmDiscBank::processSample(float sample, BankBitResult* out) noexcept
{
    float fsam = sample;
    if (m_usePrefilter && m_preTaps > 0) {
        pushMirrored(fsam, m_preBuf.data(), m_prePos, m_preTaps);
        fsam = dotProduct(m_preCoeffs.data(), m_preBuf.data() + m_prePos, m_preTaps);
    }

    // Complex downconversion by exp(-j * w_c * n)
    const float c = fcos(m_cOscPhase);
    const float s = fsin(m_cOscPhase);
    m_cOscPhase += m_cOscDelta;

    if (--m_iqPos < 0) {
        m_iqPos = m_iqTaps - 1;
    }
    const int p0 = m_iqPos;
    const int p1 = m_iqPos + m_iqTaps;
    m_iBuf[p0] = m_iBuf[p1] = fsam * c;
    m_qBuf[p0] = m_qBuf[p1] = -fsam * s;

    float iVal = 0.0f;
    float qVal = 0.0f;
    dualDotProduct(m_iqCoeffs.data(), m_iBuf.data() + p0, m_qBuf.data() + p0, m_iqTaps, iVal, qVal);

    // Quadrature phase-difference discriminator with click limiting
    const float re = iVal * m_prevI + qVal * m_prevQ;
    const float im = qVal * m_prevI - iVal * m_prevQ;
    m_prevI = iVal;
    m_prevQ = qVal;

    float normFreq = 0.0f;
    if (re * re + im * im > 1e-18f) {
        normFreq = std::clamp(std::atan2(im, re) * m_normScale, -2.5f, 2.5f);
    }

    pushMirrored(normFreq, m_postBuf.data(), m_postPos, m_postTaps);
    const float filtered = dotProduct(m_postCoeffs.data(), m_postBuf.data() + m_postPos, m_postTaps);

    int readyCount = 0;
    const size_t n = m_slicers.size();
    for (size_t i = 0; i < n; ++i) {
        Slicer& sl = m_slicers[i];
        const float demodOut = filtered + sl.dcOffset;

        sl.prevPll = sl.pll;
        sl.pll = static_cast<int32_t>(
            static_cast<uint32_t>(sl.pll) + static_cast<uint32_t>(m_pllStep));

        if (sl.pll < 0 && sl.prevPll >= 0) {
            sl.clockJitter.onSymbol();
            const float conf = std::min(std::fabs(demodOut), 1.0f);
            out[readyCount++] = BankBitResult{
                static_cast<uint8_t>(i),
                (demodOut > 0.0f) ? uint8_t{1} : uint8_t{0},
                conf
            };
        }

        const bool d = (demodOut > 0.0f);
        if (d != sl.prevDemod) {
            sl.clockJitter.onTransition(sl.pll);
            const float inertia = sl.dataDetect ? m_pllLockedInertia : m_pllSearchInertia;
            sl.pll = static_cast<int32_t>(static_cast<float>(sl.pll) * inertia);
        }
        sl.prevDemod = d;
    }
    return readyCount;
}

void AetherFmDiscBank::setSlicerDataDetect(size_t slicerIndex, bool active) noexcept
{
    if (slicerIndex < m_slicers.size()) {
        m_slicers[slicerIndex].dataDetect = active;
    }
}

float AetherFmDiscBank::slicerClockJitter(size_t slicerIndex) const noexcept
{
    return slicerIndex < m_slicers.size() ? m_slicers[slicerIndex].clockJitter.value() : 1.0f;
}

void AetherFmDiscBank::resetClockJitter() noexcept
{
    for (Slicer& sl : m_slicers) {
        sl.clockJitter.reset();
    }
}

void AetherFmDiscBank::reset() noexcept
{
    std::fill(m_preBuf.begin(), m_preBuf.end(), 0.0f);
    std::fill(m_iBuf.begin(), m_iBuf.end(), 0.0f);
    std::fill(m_qBuf.begin(), m_qBuf.end(), 0.0f);
    std::fill(m_postBuf.begin(), m_postBuf.end(), 0.0f);
    m_prePos = 0;
    m_iqPos = 0;
    m_postPos = 0;
    m_cOscPhase = 0;
    m_prevI = 0.0f;
    m_prevQ = 0.0f;
    for (Slicer& sl : m_slicers) {
        sl.pll = 0;
        sl.prevPll = 0;
        sl.prevDemod = false;
        sl.dataDetect = false;
        sl.clockJitter.reset();
    }
}

// ── Backwards-compatible AetherAFSKDemod ──────────────────────────────────────

void AetherAFSKDemod::buildPrefilter(double fMark, double fSpace,
                                     int bitrate, int sampleRate)
{
    const double sps = static_cast<double>(sampleRate) / static_cast<double>(std::max(1, bitrate));
    const int taps = static_cast<int>(std::round(static_cast<double>(kPrefilterLenSym) * sps)) | 1;
    const double f1 = std::min(fMark, fSpace) - static_cast<double>(kPrefilterBaud) * bitrate;
    const double f2 = std::max(fMark, fSpace) + static_cast<double>(kPrefilterBaud) * bitrate;
    m_preCoeffs = designBandpass(f1, f2, taps, sampleRate, WindowType::Truncated);
    m_preTaps = static_cast<int>(m_preCoeffs.size());
    m_preBuf.assign(static_cast<size_t>(m_preTaps * 2), 0.0f);
    m_preBufPos = 0;
}

void AetherAFSKDemod::buildRrcLowpass(int bitrate, int sampleRate)
{
    const double sps = static_cast<double>(sampleRate) / static_cast<double>(std::max(1, bitrate));
    const int taps = static_cast<int>(std::round(static_cast<double>(kRrcWidthSym) * sps)) | 1;
    m_lpCoeffs = designLowpass(0.5 * bitrate, taps, sampleRate,
                               true, kRrcRolloff, WindowType::Truncated, static_cast<double>(bitrate));
    m_lpTaps = static_cast<int>(m_lpCoeffs.size());
    m_mIBuf.assign(static_cast<size_t>(m_lpTaps * 2), 0.0f);
    m_mQBuf.assign(static_cast<size_t>(m_lpTaps * 2), 0.0f);
    m_sIBuf.assign(static_cast<size_t>(m_lpTaps * 2), 0.0f);
    m_sQBuf.assign(static_cast<size_t>(m_lpTaps * 2), 0.0f);
    m_lpBufPos = 0;
}

AetherAFSKDemod::AetherAFSKDemod(
        double fMark,  double fSpace,  int bitrate,  int sampleRate,
        double /*prefilterBaud*/, double /*filterSymLengths*/,
        double /*sincBw*/,        double /*sincRw*/,
        double /*dfbAlphaMark*/,  double /*dfbAlphaSpace*/,
        double /*pllAlpha*/,
        float  spaceGain)
    : m_spaceGain(spaceGain)
{
    ensureCosTable();

    buildPrefilter(fMark, fSpace, bitrate, sampleRate);
    buildRrcLowpass(bitrate, sampleRate);

    m_mOscDelta = oscDeltaForFreq(fMark, sampleRate);
    m_sOscDelta = oscDeltaForFreq(fSpace, sampleRate);
    m_agcFast = agcAlphaFromTauSymbols(kAgcFastTauSym, bitrate, sampleRate);
    m_agcSlow = agcAlphaFromTauSymbols(kAgcSlowTauSym, bitrate, sampleRate);
    m_pllStep = pllStepForBaud(bitrate, sampleRate);
}

void AetherAFSKDemod::nudgePll(float demodOut, float amplitude) noexcept
{
    m_prevPll = m_pll;
    m_pll = static_cast<int32_t>(
        static_cast<uint32_t>(m_pll) + static_cast<uint32_t>(m_pllStep));

    if (m_pll < 0 && m_prevPll >= 0) {
        const float conf = (amplitude > 1e-7f)
            ? std::min(std::fabs(demodOut) / amplitude, 1.0f)
            : 0.0f;
        m_readyBit  = (demodOut > 0.0f) ? uint8_t{1} : uint8_t{0};
        m_readyConf = conf;
        m_bitReady  = true;

        if (!m_externalDcd) {
            const bool good = (conf > 0.1f);
            m_goodHist = (m_goodHist << 1) | (good ? 1u : 0u);
            m_dcdScore = (m_dcdScore << 1);
            if (std::popcount(m_goodHist & 0xffu) >= 5) {
                m_dcdScore |= 1u;
            }
            const int sc = std::popcount(m_dcdScore & 0xffu);
            if (!m_dataDetect && sc >= 6) {
                m_dataDetect = true;
            }
            if (m_dataDetect && sc < 2) {
                m_dataDetect = false;
            }
        }
    }

    const bool d = (demodOut > 0.0f);
    if (d != m_prevDemod) {
        const float inertia = m_dataDetect ? kPllLockedInertia : kPllSearchingInertia;
        m_pll = static_cast<int32_t>(static_cast<float>(m_pll) * inertia);
    }
    m_prevDemod = d;
}

bool AetherAFSKDemod::try_demodulate(double sample, demod_result& result) noexcept
{
    float fsam = static_cast<float>(sample);

    pushMirrored(fsam, m_preBuf.data(), m_preBufPos, m_preTaps);
    fsam = dotProduct(m_preCoeffs.data(), m_preBuf.data() + m_preBufPos, m_preTaps);

    const float mC = fcos(m_mOscPhase);
    const float mS = fsin(m_mOscPhase);
    m_mOscPhase += m_mOscDelta;
    const float sC = fcos(m_sOscPhase);
    const float sS = fsin(m_sOscPhase);
    m_sOscPhase += m_sOscDelta;

    if (--m_lpBufPos < 0) {
        m_lpBufPos = m_lpTaps - 1;
    }
    const int p0 = m_lpBufPos;
    const int p1 = m_lpBufPos + m_lpTaps;
    m_mIBuf[p0] = m_mIBuf[p1] = fsam * mC;
    m_mQBuf[p0] = m_mQBuf[p1] = fsam * mS;
    m_sIBuf[p0] = m_sIBuf[p1] = fsam * sC;
    m_sQBuf[p0] = m_sQBuf[p1] = fsam * sS;

    float mI = 0.0f;
    float mQ = 0.0f;
    float sI = 0.0f;
    float sQ = 0.0f;
    quadDotProduct(m_lpCoeffs.data(),
                   m_mIBuf.data() + p0, m_mQBuf.data() + p0,
                   m_sIBuf.data() + p0, m_sQBuf.data() + p0,
                   m_lpTaps, mI, mQ, sI, sQ);

    const float mAmp = std::sqrt(mI * mI + mQ * mQ);
    const float sAmp = std::sqrt(sI * sI + sQ * sQ);

    const float mNorm = agcStep(mAmp, m_agcFast, m_agcSlow, m_mPeak, m_mValley);
    const float sNorm = agcStep(sAmp, m_agcFast, m_agcSlow, m_sPeak, m_sValley);

    float demodOut = 0.0f;
    float amplitude = 1.0f;
    if (m_spaceGain == 0.0f) {
        demodOut = mNorm - sNorm;
        amplitude = 1.0f;
    } else {
        demodOut = mAmp - sAmp * m_spaceGain;
        amplitude = 0.5f * ((m_mPeak - m_mValley) + (m_sPeak - m_sValley) * m_spaceGain);
        if (amplitude < 1e-7f) {
            amplitude = 1.0f;
        }
    }

    nudgePll(demodOut, amplitude);

    if (m_bitReady) {
        m_bitReady = false;
        result.bit = m_readyBit;
        result.confidence = static_cast<double>(m_readyConf);
        return true;
    }
    return false;
}

void AetherAFSKDemod::reset() noexcept
{
    std::fill(m_preBuf.begin(), m_preBuf.end(), 0.0f);
    std::fill(m_mIBuf.begin(), m_mIBuf.end(), 0.0f);
    std::fill(m_mQBuf.begin(), m_mQBuf.end(), 0.0f);
    std::fill(m_sIBuf.begin(), m_sIBuf.end(), 0.0f);
    std::fill(m_sQBuf.begin(), m_sQBuf.end(), 0.0f);

    m_mOscPhase = m_sOscPhase = 0;
    m_mPeak = m_mValley = m_sPeak = m_sValley = 0.0f;
    m_pll = m_prevPll = 0;
    m_prevDemod = m_dataDetect = false;
    m_goodHist = m_dcdScore = 0;
    m_preBufPos = m_lpBufPos = 0;
    m_bitReady = false;
    m_readyBit = 0;
    m_readyConf = 0.0f;
}

} // namespace AetherDemod
