// AetherAFSKDemod.h
//
// AFSK 1200 / 300 baud demodulators — AetherSDR / AetherAFSKDemod
//
// Derived from Dire Wolf by John Langner WB2OSZ
// Copyright (C) 2011-2020 John Langner WB2OSZ
// Dire Wolf: GPL-2.0-or-later — https://github.com/wb2osz/direwolf
// AetherSDR: GPL-3.0-or-later — compatible via GPL-2.0-or-later upgrade path
//
// Algorithms:
//   - AetherAFSKDemod: single-instance Profile-A demodulator (backwards-compatible)
//   - AetherAFSKBank: shared front-end (BPF -> IQ mix -> LPF -> envelope -> AGC)
//     feeding N amplitude slicers with HDLC-DCD-gated DPLLs (zero redundant DSP)
//   - AetherFmDiscBank: shared quadrature FM discriminator front-end feeding N
//     DC-offset slicers with HDLC-DCD-gated DPLLs
//   - DecimatingBpf: polyphase-style bandpass decimator (e.g. 24 kHz -> 6 kHz for HF 300)

#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace AetherDemod {

struct demod_result {
    uint8_t bit        = 0;
    double  confidence = 0.0;
};

enum class WindowType : uint8_t {
    Truncated = 0,
    Cosine,
    Hamming,
    Hann,
    Blackman,
};

struct BankBitResult {
    uint8_t slicerIndex = 0;
    uint8_t bit         = 0;
    float   confidence  = 0.0f;
};

// How far a slicer's data transitions fall from its bit clock, averaged over
// recent symbols. A modem signal keeps them close to the clock; noise and voice
// scatter them. It only observes the DPLL and never steers it.
class ClockJitter {
public:
    void configure(float averagingSymbols) noexcept;
    void onTransition(int32_t pll) noexcept;
    void onSymbol() noexcept;
    void reset() noexcept;

    // Mean distance as a fraction of half a symbol: 0 is on the clock, about
    // 0.5 is unrelated to it. Returns 1 when transitions are too sparse to tell.
    float value() const noexcept;

private:
    float m_alpha         {0.01f};
    float m_symbolSum     {0.0f};
    float m_symbolCount   {0.0f};
    float m_meanSum       {0.0f};
    float m_meanCount     {0.0f};
};

struct BankProfileConfig {
    double     fMark             = 1200.0;
    double     fSpace            = 2200.0;
    int        bitrate           = 1200;
    int        sampleRate        = 24000;

    // Bandpass prefilter
    bool       usePrefilter      = true;
    float      prefilterBaud     = 0.155f;
    float      prefilterLenSym   = 383.0f * 1200.0f / 44100.0f;
    WindowType prefilterWindow   = WindowType::Truncated;

    // Baseband lowpass filter (4-channel I/Q matched filter)
    bool       useRaisedCosine   = true;
    float      lpfCutoffBaud     = 0.50f;
    float      lpfLenSym         = 2.80f;
    float      rcRolloff         = 0.20f;
    WindowType lpfWindow         = WindowType::Cosine;

    // Sample-rate-independent AGC time constants (in symbol periods)
    float      agcFastTauSym     = 0.03f;
    float      agcSlowTauSym     = 180.0f;
    float      agcQuickDecaySym  = 25.0f;

    // DPLL inertia (locked when HDLC DCD is active, searching otherwise)
    float      pllLockedInertia    = 0.74f;
    float      pllSearchingInertia = 0.50f;
    float      clockJitterSym      = 96.0f;

    // Space-tone gain per slicer:
    //   < 0.0f = fast-decay AGC-normalized (tracks rapid HF QSB / mobile picket-fencing)
    //   == 0.0f = standard AGC-normalized (mNorm - sNorm)
    //   > 0.0f = raw envelope (mAmp - sAmp * spaceGain)
    std::vector<float> spaceGains;
};

struct FmDiscBankConfig {
    double     fMark             = 1200.0;
    double     fSpace            = 2200.0;
    int        bitrate           = 1200;
    int        sampleRate        = 24000;

    bool       usePrefilter      = true;
    float      prefilterBaud     = 0.25f;
    float      prefilterLenSym   = 8.0f;
    WindowType prefilterWindow   = WindowType::Cosine;

    // Complex baseband channel filter before atan2 discriminator (fraction of shift)
    float      iqLpfHz           = 850.0f;
    float      iqLpfLenSym       = 2.5f;

    // Post-detection baseband matched filter (fraction of baud)
    float      postLpfBaud       = 0.62f;
    float      postLpfLenSym     = 3.0f;
    WindowType postLpfWindow     = WindowType::Hamming;

    float      pllLockedInertia    = 0.76f;
    float      pllSearchingInertia = 0.50f;
    float      clockJitterSym      = 96.0f;

    // DC offset thresholds in normalized frequency units (1.0 = half shift).
    std::vector<float> dcOffsets;
};

// Polyphase-style bandpass decimator: accepts samples at inputRate and emits
// one filtered float every `decimFactor` samples.
class DecimatingBpf {
public:
    DecimatingBpf() = default;
    DecimatingBpf(double fLowHz, double fHighHz, int taps, int inputRate,
                  int decimFactor, WindowType window = WindowType::Blackman);

    bool processSample(float sample, float& outSample) noexcept;
    void reset() noexcept;

    int decimFactor() const noexcept { return m_decim; }
    int outputRate() const noexcept { return m_decim > 0 ? m_inputRate / m_decim : m_inputRate; }

private:
    std::vector<float> m_coeffs;
    std::vector<float> m_buf; // 2x mirrored ring buffer for branchless SIMD dot product
    int m_taps      {0};
    int m_pos       {0};
    int m_decim     {1};
    int m_phase     {0};
    int m_inputRate {24000};
};

// Shared-frontend multi-slicer dual-tone IQ AFSK demodulator bank.
class AetherAFSKBank {
public:
    static constexpr size_t kMaxSlicers = 16;

    explicit AetherAFSKBank(const BankProfileConfig& cfg);

    // Process one input sample; writes ready bits into `out` (capacity >= slicerCount())
    // and returns how many slicers produced a bit on this sample.
    int processSample(float sample, BankBitResult* out) noexcept;

    void setSlicerDataDetect(size_t slicerIndex, bool active) noexcept;
    float slicerClockJitter(size_t slicerIndex) const noexcept;
    void resetClockJitter() noexcept;
    size_t slicerCount() const noexcept { return m_slicers.size(); }
    void reset() noexcept;

private:
    struct Slicer {
        float   spaceGain  {0.0f};
        int32_t pll        {0};
        int32_t prevPll    {0};
        bool    prevDemod  {false};
        bool    dataDetect {false};
        ClockJitter clockJitter;
    };

    bool               m_usePrefilter {true};
    std::vector<float> m_preCoeffs;
    std::vector<float> m_preBuf; // 2x mirrored
    int                m_preTaps      {0};
    int                m_prePos       {0};

    std::vector<float> m_lpCoeffs;
    std::vector<float> m_mIBuf;  // 2x mirrored
    std::vector<float> m_mQBuf;
    std::vector<float> m_sIBuf;
    std::vector<float> m_sQBuf;
    int                m_lpTaps       {0};
    int                m_lpPos        {0};

    uint32_t m_mOscPhase {0};
    uint32_t m_mOscDelta {0};
    uint32_t m_sOscPhase {0};
    uint32_t m_sOscDelta {0};

    float m_agcFast   {0.70f};
    float m_agcSlow   {0.00025f};
    float m_agcQuick  {0.002f};
    float m_mPeak     {0.0f};
    float m_mValley   {0.0f};
    float m_sPeak     {0.0f};
    float m_sValley   {0.0f};
    float m_mPeakQ    {0.0f};
    float m_mValleyQ  {0.0f};
    float m_sPeakQ    {0.0f};
    float m_sValleyQ  {0.0f};
    bool  m_hasQuickAgc {false};

    int32_t m_pllStep           {0};
    float   m_pllLockedInertia  {0.74f};
    float   m_pllSearchInertia  {0.50f};

    std::vector<Slicer> m_slicers;
};

// Shared-frontend quadrature FM discriminator bank for Bell 202 / AFSK.
class AetherFmDiscBank {
public:
    static constexpr size_t kMaxSlicers = 16;

    explicit AetherFmDiscBank(const FmDiscBankConfig& cfg);

    int processSample(float sample, BankBitResult* out) noexcept;
    void setSlicerDataDetect(size_t slicerIndex, bool active) noexcept;
    float slicerClockJitter(size_t slicerIndex) const noexcept;
    void resetClockJitter() noexcept;
    size_t slicerCount() const noexcept { return m_slicers.size(); }
    void reset() noexcept;

private:
    struct Slicer {
        float   dcOffset   {0.0f};
        int32_t pll        {0};
        int32_t prevPll    {0};
        bool    prevDemod  {false};
        bool    dataDetect {false};
        ClockJitter clockJitter;
    };

    bool               m_usePrefilter {true};
    std::vector<float> m_preCoeffs;
    std::vector<float> m_preBuf;
    int                m_preTaps      {0};
    int                m_prePos       {0};

    uint32_t m_cOscPhase {0};
    uint32_t m_cOscDelta {0};

    std::vector<float> m_iqCoeffs;
    std::vector<float> m_iBuf;
    std::vector<float> m_qBuf;
    int                m_iqTaps       {0};
    int                m_iqPos        {0};

    float m_prevI {0.0f};
    float m_prevQ {0.0f};
    float m_normScale {1.0f}; // converts radians/sample to +-1.0 nominal at mark/space

    std::vector<float> m_postCoeffs;
    std::vector<float> m_postBuf;
    int                m_postTaps     {0};
    int                m_postPos      {0};

    int32_t m_pllStep          {0};
    float   m_pllLockedInertia {0.76f};
    float   m_pllSearchInertia {0.50f};

    std::vector<Slicer> m_slicers;
};

// Backwards-compatible single-slicer Profile-A demodulator.
class AetherAFSKDemod {
public:
    AetherAFSKDemod() = delete;

    AetherAFSKDemod(double fMark, double fSpace, int bitrate, int sampleRate,
                    double prefilterBaud, double filterSymLengths,
                    double sincBw,        double sincRw,
                    double dfbAlphaMark,  double dfbAlphaSpace,
                    double pllAlpha,
                    float  spaceGain = 0.0f);

    bool try_demodulate(double sample, demod_result& result) noexcept;
    void setDataDetect(bool active) noexcept { m_externalDcd = true; m_dataDetect = active; }
    void reset() noexcept;

private:
    std::vector<float> m_preCoeffs;
    std::vector<float> m_preBuf;
    int m_preTaps {0};
    int m_preBufPos {0};

    std::vector<float> m_lpCoeffs;
    std::vector<float> m_mIBuf, m_mQBuf, m_sIBuf, m_sQBuf;
    int m_lpTaps {0};
    int m_lpBufPos {0};

    uint32_t m_mOscPhase {0};
    uint32_t m_mOscDelta {0};
    uint32_t m_sOscPhase {0};
    uint32_t m_sOscDelta {0};

    float m_agcFast {0.70f};
    float m_agcSlow {0.00025f};
    float m_mPeak   {0.0f};
    float m_mValley {0.0f};
    float m_sPeak   {0.0f};
    float m_sValley {0.0f};

    float   m_spaceGain {0.0f};

    int32_t m_pll         {0};
    int32_t m_prevPll     {0};
    int32_t m_pllStep     {0};
    bool    m_prevDemod   {false};
    bool    m_dataDetect  {false};
    bool    m_externalDcd {false};

    uint32_t m_goodHist {0};
    uint32_t m_dcdScore {0};

    bool    m_bitReady  {false};
    uint8_t m_readyBit  {0};
    float   m_readyConf {0.0f};

    void buildPrefilter(double fMark, double fSpace, int bitrate, int sampleRate);
    void buildRrcLowpass(int bitrate, int sampleRate);

    void nudgePll(float demodOut, float amplitude) noexcept;
};

} // namespace AetherDemod
