// FldigiRttyDemod — see the header for the fldigi sources and credits (GPL-3.0-or-later).
#include "FldigiRttyDemod.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <numbers>

namespace AetherSDR {
namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kTwoPi = 2.0 * kPi;   // TWOPI

// fldigi's settings that are not receive controls, at fldigi's defaults.
constexpr double kLowFreqCutoff = 0.0;      // LowFreqCutoff (configuration.h:204)
// HighFreqCutoff (configuration.h:207) is 3000 Hz in fldigi, where it stops the visible cursor.
// The slice's Mark and Shift can lie above it, so the limit here is what 8 kHz audio carries.
constexpr double kHighFreqCutoff = FldigiRttyDemod::kHighestToneHz;
constexpr int kWfLatency = 8;               // wf_latency (configuration.h:1019)
constexpr int kWfNormalSpeed = 2;           // WFspeed NORMAL: the spectrum every second block

// Character score and LOCKED: RttyDecoder's constants (#7427).
constexpr double kCleanFraction = 0.80;
constexpr double kEnergyWindowBits = 0.4;
constexpr double kAvgWeight = 0.10;
constexpr double kLockScore = 0.83;
constexpr double kUnlockScore = 0.70;
constexpr double kIdleSeconds = 1.5;
constexpr int kMinCharacters = 2;
constexpr int kMeanCharacters = 10;

constexpr char kLetters[32] = {
    '\0', 'E', '\n', 'A', ' ', 'S', 'I', 'U', '\r', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
    'T', 'Z', 'L', 'W', 'H', 'Y', 'P', 'Q', 'O', 'B', 'G', ' ', 'M', 'X', 'V', ' '};
constexpr char kUsttyFigures[32] = {
    '\0', '3', '\n', '-', ' ', '\a', '8', '7', '\r', '$', '4', '\'', ',', '!', ':', '(',
    '5', '"', ')', '2', '#', '6', '0', '1', '9', '?', '&', ' ', '.', '/', ';', ' '};
constexpr char kIta2Figures[32] = {
    '\0', '3', '\n', '-', ' ', '\'', '8', '7', '\r', ' ', '4', '\a', ',', '!', ':', '(',
    '5', '+', ')', '2', '#', '6', '0', '1', '9', '?', '&', ' ', '.', '/', '=', ' '};

double decayavg(double average, double input, int weight)
{
    if (weight <= 1) return input;
    return ((input - average) / static_cast<double>(weight)) + average;
}

double sinc(double x)
{
    return (std::fabs(x) < 1e-10) ? 1.0 : (std::sin(kPi * x) / (kPi * x));
}

double blackman(double x)
{
    return 0.42 - 0.50 * std::cos(2 * kPi * x) + 0.08 * std::cos(4 * kPi * x);
}

double clampLikeFldigi(double x, double low, double high)   // util.h CLAMP
{
    return (x > high) ? high : ((x < low) ? low : x);
}

double scoreFromShare(double share, double cleanShare)
{
    return std::clamp(0.5 + 0.5 * (share - 0.5) / std::max(cleanShare - 0.5, 1e-3), 0.5, 1.0);
}

// Radix-2 complex FFT, fldigi g_fft's conventions (measured): forward e^{-i}, unscaled;
// inverse e^{+i}, divided by N.
void fft(std::vector<std::complex<double>>& a, bool inverse)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = (inverse ? 2.0 : -2.0) * kPi / static_cast<double>(len);
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t k = 0; k < len / 2; ++k) {
                const std::complex<double> u = a[i + k];
                const std::complex<double> v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
    if (inverse) {
        for (auto& x : a) x /= static_cast<double>(n);
    }
}

int filterLengthForBaud(double baud)   // rtty::FILTLEN by rtty::BAUD
{
    if (baud <= 110.0) return 512;
    if (baud <= 150.0) return 256;
    if (baud <= 200.0) return 128;
    return 64;
}

}

void FldigiRttyDemod::FftFilter::build(double f, int len)
{
    // fftfilt(f, len): init_filter() + create_lpf(f), a Blackman-windowed sinc low-pass ...
    flen = len;
    flen2 = len >> 1;
    filter.assign(flen, 0.0);
    timedata.assign(flen, 0.0);
    freqdata.assign(flen, 0.0);
    output.assign(flen, 0.0);
    ovlbuf.assign(flen2, 0.0);
    inptr = 0;
    std::vector<cmplx> ht(flen, 0.0);
    for (int i = 0; i < flen2; ++i) {
        const double fs = (i == flen2 / 2) ? 2.0 * f
            : std::sin(2 * kPi * f * (i - flen2 / 2)) / (kPi * (i - flen2 / 2));
        const double w = 0.42 - 0.50 * std::cos(2.0 * kPi * i / flen2) + 0.08 * std::cos(4.0 * kPi * i / flen2);
        ht[i] = fs * w;
    }
    filter = ht;
    fft(filter, false);
    double scale = 0;
    for (int i = 0; i < flen2; ++i) scale = std::max(scale, std::abs(filter[i]));
    if (scale != 0) {
        for (auto& x : filter) x /= scale;
    }
    // ... then rtty_filter(f) overwrites every bin but flen2 with fldigi's raised-cosine shape.
    const double fr = f * 1.4;
    for (int i = 0; i < flen2; ++i) {
        const double x = static_cast<double>(i) / static_cast<double>(flen2);
        double dht = x <= 0 ? 1.0 : x > 2.0 * fr ? 0.0 : std::cos((kPi * x) / (fr * 4.0));
        dht *= dht;
        dht /= sinc(2.0 * i * fr);
        filter[i] = cmplx(dht * std::cos(i * -0.5 * kPi), dht * std::sin(i * -0.5 * kPi));
        filter[(flen - i) % flen] = cmplx(dht * std::cos(i * 0.5 * kPi), dht * std::sin(i * 0.5 * kPi));
    }
    pass = 1;
}

int FldigiRttyDemod::FftFilter::run(const cmplx& in, const cmplx** out)
{
    timedata[inptr++] = in;
    if (inptr < flen2) return 0;
    if (pass) --pass;   // filter output is not stable until 2 passes
    freqdata = timedata;
    fft(freqdata, false);
    for (int i = 0; i < flen; ++i) freqdata[i] *= filter[i];
    fft(freqdata, true);
    for (int i = 0; i < flen2; ++i) {
        output[i] = ovlbuf[i] + freqdata[i];
        ovlbuf[i] = freqdata[i + flen2];
    }
    inptr = 0;
    if (pass) return 0;
    *out = output.data();
    return flen2;
}

FldigiRttyDemod::FldigiRttyDemod()
{
    m_fftwindow.resize(kWfFftLen);
    double pwr = 0.0;
    for (int i = 0; i < kWfFftLen; ++i) {   // BlackmanWindow (misc.h)
        m_fftwindow[i] = blackman(static_cast<double>(i) / kWfFftLen);
        pwr += m_fftwindow[i] * m_fftwindow[i];
    }
    pwr = std::sqrt(static_cast<double>(kWfFftLen) / pwr);
    for (auto& w : m_fftwindow) w *= pwr;
    configure(m_markHz, m_spaceHz, m_baud, m_settings);
}

void FldigiRttyDemod::configure(double markHz, double spaceHz, double baud, const Settings& settings)
{
    m_markHz = markHz;
    m_spaceHz = spaceHz;
    m_baud = baud > 0 ? baud : 45.45;
    m_settings = settings;
    m_shift = std::fabs(spaceHz - markHz);
    m_reverse = markHz < spaceHz;
    restart();
    setFreq((markHz + spaceHz) / 2.0);
    m_configuredFrequency = m_frequency;
}

void FldigiRttyDemod::setSettings(const Settings& settings)
{
    const bool afcSwitchedOff = m_settings.afc && !settings.afc;
    m_settings = settings;
    if (afcSwitchedOff) {
        m_freqerr = 0;
        setFreq(m_configuredFrequency);
    }
}

void FldigiRttyDemod::restart()
{
    m_nbits = 5;   // rtty_bits default: Baudot, no parity
    m_symbollen = std::max(2, static_cast<int>(kSampleRate / m_baud + 0.5));
    const int filterLength = filterLengthForBaud(m_baud);
    m_markFilt.build(m_baud / kSampleRate, filterLength);
    m_spaceFilt.build(m_baud / kSampleRate, filterLength);
    m_markNoise = m_spaceNoise = 0;
    m_freqerr = 0;
    m_bitBuf.assign(m_symbollen, false);
    m_bitHead = 0;
    m_metric = 0;
    m_sigpwr = m_noisepwr = 0;
    m_markPhase = m_spacePhase = 0;
    m_markMag = m_spaceMag = m_markEnv = m_spaceEnv = 0;
    m_inpPtr = 0;
    m_markHistory.assign(kMaxPipe, 0.0);
    m_spaceHistory.assign(kMaxPipe, 0.0);
    m_rxstate = RxState::Idle;   // rx_init
    m_figures = false;
    m_lastchar = 0;

    m_circbuff.assign(kWfFftLen, 0.0);
    m_pwr.assign(kImageWidth + 1, 0.0);
    m_dispcnt = 1.0 * kBlockSize / kSampleRate;
    m_block.clear();

    m_eUpper.assign(m_symbollen, 0.0);
    m_eLower.assign(m_symbollen, 0.0);
    m_sampleIndex = 0;
    m_frameWeakest = m_letterWeakest = 1.0;
    m_avgShare = 0.0;
    m_avgFrames = 0;
    m_samplesSinceFrame = 0;
    m_lockState = false;
    m_statsTick = 0;
    // The share a clean tone reaches: each filter's gain at the other tone, Shift away.
    const double bin = m_shift / (kSampleRate / m_markFilt.flen);
    const int b0 = static_cast<int>(bin);
    double k = 0.0;
    if (b0 + 1 < m_markFilt.flen2) {
        const double g0 = std::abs(m_markFilt.filter[b0]);
        const double g1 = std::abs(m_markFilt.filter[b0 + 1]);
        k = (g0 + (g1 - g0) * (bin - b0)) / std::max(std::abs(m_markFilt.filter[0]), 1e-12);
    }
    m_cleanShare = 0.5 + kCleanFraction * (1.0 / (1.0 + k * k) - 0.5);
}

void FldigiRttyDemod::setFreq(double freq)   // modem::set_freq, bandwidth = shift
{
    m_frequency = clampLikeFldigi(freq, kLowFreqCutoff + m_shift / 2, kHighFreqCutoff - m_shift / 2);
}

void FldigiRttyDemod::process(const float* samples, int count)
{
    // fldigi runs rx_process once per SCBLOCKSIZE block, with Metric() at its start.
    for (int i = 0; i < count; ++i) {
        m_block.push_back(samples[i]);
        if (static_cast<int>(m_block.size()) == kBlockSize) {
            processBlock(m_block.data());
            m_block.clear();
        }
    }
}

void FldigiRttyDemod::processBlock(const float* block)
{
    metricUpdate();
    for (int s = 0; s < kBlockSize; ++s) {
        const cmplx z(block[s], block[s]);
        // mixer(): shift each tone to 0 Hz; the two filters stay in step.
        const cmplx zmark = cmplx(std::cos(m_markPhase), std::sin(m_markPhase)) * z;
        m_markPhase -= kTwoPi * (m_frequency + m_shift / 2.0) / kSampleRate;
        if (m_markPhase < -kTwoPi) m_markPhase += kTwoPi;
        const cmplx* zpMark = nullptr;
        m_markFilt.run(zmark, &zpMark);
        const cmplx zspace = cmplx(std::cos(m_spacePhase), std::sin(m_spacePhase)) * z;
        m_spacePhase -= kTwoPi * (m_frequency - m_shift / 2.0) / kSampleRate;
        if (m_spacePhase < -kTwoPi) m_spacePhase += kTwoPi;
        const cmplx* zpSpace = nullptr;
        const int nOut = m_spaceFilt.run(zspace, &zpSpace);

        for (int i = 0; i < nOut; ++i) {
            const int sl = m_symbollen;
            m_markMag = std::abs(zpMark[i]);
            m_markEnv = decayavg(m_markEnv, m_markMag, (m_markMag > m_markEnv) ? sl / 4 : sl * 16);
            m_markNoise = decayavg(m_markNoise, m_markMag, (m_markMag < m_markNoise) ? sl / 4 : sl * 48);
            m_spaceMag = std::abs(zpSpace[i]);
            m_spaceEnv = decayavg(m_spaceEnv, m_spaceMag, (m_spaceMag > m_spaceEnv) ? sl / 4 : sl * 16);
            m_spaceNoise = decayavg(m_spaceNoise, m_spaceMag, (m_spaceMag < m_spaceNoise) ? sl / 4 : sl * 48);
            const double noiseFloor = std::min(m_spaceNoise, m_markNoise);
            double mclipped = m_markMag > m_markEnv ? m_markEnv : m_markMag;
            double sclipped = m_spaceMag > m_spaceEnv ? m_spaceEnv : m_spaceMag;
            if (mclipped < noiseFloor) mclipped = noiseFloor;
            if (sclipped < noiseFloor) sclipped = noiseFloor;
            switch (m_settings.selective) {
            case 1: m_spaceEnv = sclipped = noiseFloor; break;   // mark only
            case 2: m_markEnv = mclipped = noiseFloor; break;    // space only
            default: break;
            }
            // Optimal ATC
            const double v3 = (mclipped - noiseFloor) * (m_markEnv - noiseFloor)
                - (sclipped - noiseFloor) * (m_spaceEnv - noiseFloor)
                - 0.25 * ((m_markEnv - noiseFloor) * (m_markEnv - noiseFloor)
                          - (m_spaceEnv - noiseFloor) * (m_spaceEnv - noiseFloor));
            const bool bit = v3 > 0;

            m_markHistory[m_inpPtr] = zpMark[i];
            m_spaceHistory[m_inpPtr] = zpSpace[i];
            m_inpPtr = (m_inpPtr + 1) % kMaxPipe;

            const int slot = static_cast<int>(m_sampleIndex % sl);
            m_eUpper[slot] = m_markMag * m_markMag;
            m_eLower[slot] = m_spaceMag * m_spaceMag;
            ++m_sampleIndex;
            ++m_samplesSinceFrame;

            if (rx(m_reverse ? !bit : bit)) {
                // AFC from the mark tone's phase step across the last stop-bit samples.
                int mp0 = m_inpPtr - 2;
                int mp1 = mp0 + 1;
                if (mp0 < 0) mp0 += kMaxPipe;
                if (mp1 < 0) mp1 += kMaxPipe;
                double ferr = (kTwoPi * kSampleRate / m_baud)
                    * (!m_reverse ? std::arg(std::conj(m_markHistory[mp1]) * m_markHistory[mp0])
                                  : std::arg(std::conj(m_spaceHistory[mp1]) * m_spaceHistory[mp0]));
                if (std::fabs(ferr) > m_baud / 2) ferr = 0;
                m_freqerr = decayavg(m_freqerr, ferr / 8,
                                     m_settings.afcSpeed == 0 ? 8 : m_settings.afcSpeed == 1 ? 4 : 1);
                if (m_settings.afc && (m_metric > m_settings.squelchLevel || !m_settings.squelch)) {
                    setFreq(m_frequency - m_freqerr);
                }
            }
            if (++m_statsTick >= static_cast<int>(kSampleRate / 2)) {
                m_statsTick = 0;
                emitStatistics();
            }
        }
    }
    waterfallUpdate(block);
}

bool FldigiRttyDemod::isMarkSpace(int& correction) const
{
    correction = 0;
    if (bitAt(0) && !bitAt(m_symbollen - 1)) {   // rough bit position
        for (int i = 0; i < m_symbollen; ++i) correction += bitAt(i);
        if (std::abs(m_symbollen / 2 - correction) < 6) return true;   // mark/space straddle point
    }
    return false;
}

double FldigiRttyDemod::readShare(ShareWindow window) const
{
    // 0.4 bit, at the decision isMark() reads, half a symbol back. Centered on it for the letter's
    // score. Ending there for LOCKED and the level: that takes in the change from the previous bit,
    // so it is the stricter reading, and cleanly keyed gibberish (the wrong REV) rarely locks.
    const int sl = m_symbollen;
    const int delay = sl - 1 - sl / 2;
    const int length = std::max(2, static_cast<int>(std::lround(kEnergyWindowBits * sl)));
    const int newest = window == ShareWindow::Centered ? -length / 2 : 0;
    double eu = 0, el = 0;
    for (int k = newest; k < newest + length; ++k) {
        const long long s = m_sampleIndex - 1 - delay - k;
        if (s < 0) break;
        eu += m_eUpper[static_cast<size_t>(s % sl)];
        el += m_eLower[static_cast<size_t>(s % sl)];
    }
    const double total = eu + el;
    if (total <= 1e-18) return 0.5;
    const bool upper = isMark() != m_reverse;   // the mark tone is the upper one unless reversed
    return (upper ? eu : el) / total;
}

bool FldigiRttyDemod::rx(bool bit)
{
    bool flag = false;
    int correction = 0;
    m_bitBuf[m_bitHead] = bit;
    m_bitHead = (m_bitHead + 1) % m_symbollen;

    switch (m_rxstate) {
    case RxState::Idle:
        if (isMarkSpace(correction)) {
            m_rxstate = RxState::Start;
            m_counter = correction;
        }
        break;
    case RxState::Start:
        if (--m_counter == 0) {
            if (!isMark()) {
                m_rxstate = RxState::Data;
                m_counter = m_symbollen;
                m_bitcntr = 0;
                m_rxdata = 0;
                m_frameWeakest = m_letterWeakest = 1.0;
            } else {
                m_rxstate = RxState::Idle;
            }
        }
        break;
    case RxState::Data:
        if (--m_counter == 0) {
            m_frameWeakest = std::min(m_frameWeakest, readShare(ShareWindow::Ending));
            m_letterWeakest = std::min(m_letterWeakest, readShare(ShareWindow::Centered));
            m_rxdata |= (isMark() ? 1 : 0) << m_bitcntr++;
            m_counter = m_symbollen;
        }
        if (m_bitcntr == m_nbits) m_rxstate = RxState::Stop;
        break;
    case RxState::Stop:
        if (--m_counter == 0) {
            if (isMark()) {
                if ((m_metric >= m_settings.squelchLevel && m_settings.squelch) || !m_settings.squelch) {
                    const int c = decodeChar();
                    // The frame counts toward the average behind LOCKED and the level.
                    if (m_avgFrames == 0
                        || m_samplesSinceFrame > static_cast<long long>(kIdleSeconds * kSampleRate)) {
                        m_avgShare = m_frameWeakest;
                        m_avgFrames = 1;
                    } else {
                        m_avgFrames = std::min(m_avgFrames + 1, kMeanCharacters);
                        const double w = std::max(kAvgWeight, 1.0 / m_avgFrames);
                        m_avgShare = (1.0 - w) * m_avgShare + w * m_frameWeakest;
                    }
                    m_samplesSinceFrame = 0;
                    if (c != 0) {
                        // suppress <CR><CR> and <LF><LF> sequences
                        const bool repeat = (c == '\r' || c == '\n') && c == m_lastchar;
                        if (!repeat && character) {
                            const int out = m_settings.lowercase ? std::tolower(c) : c;
                            character(static_cast<char>(out),
                                      static_cast<float>(scoreFromShare(m_letterWeakest, m_cleanShare)));
                        }
                        m_lastchar = c;
                    }
                    flag = true;
                }
            }
            m_rxstate = RxState::Idle;
        }
        break;
    }
    return flag;
}

int FldigiRttyDemod::decodeChar()
{
    return baudotDec(m_rxdata & ((1 << m_nbits) - 1));
}

int FldigiRttyDemod::baudotDec(int data)
{
    switch (data) {
    case 0x1F: m_figures = false; return 0;   // letters
    case 0x1B: m_figures = true; return 0;    // figures
    case 0x04:                                 // unshift-on-space
        if (m_settings.unshiftOnSpace) m_figures = false;
        return ' ';
    default:
        if (!m_figures) return static_cast<unsigned char>(kLetters[data]);
        return static_cast<unsigned char>((m_settings.ita2Figures ? kIta2Figures : kUsttyFigures)[data]);
    }
}

void FldigiRttyDemod::metricUpdate()
{
    const double delta = m_baud / 8.0;
    double np = powerDensity(m_frequency, delta) * 3000 / delta + 1e-8;
    const double sp = powerDensity(m_frequency - m_shift / 2, delta)
        + powerDensity(m_frequency + m_shift / 2, delta) + 1e-8;
    if (np < 1e-6) np = sp * 100;
    m_sigpwr = decayavg(m_sigpwr, sp, sp > m_sigpwr ? 2 : 8);
    m_noisepwr = decayavg(m_noisepwr, np, 16);
    m_metric = clampLikeFldigi((3000 / delta) * (m_sigpwr / m_noisepwr), 0.0, 100.0);
}

double FldigiRttyDemod::powerDensity(double f0, double bw) const
{
    double pwrdensity = 0.0;
    const int flower = static_cast<int>(f0 - bw / 2);
    const int fupper = static_cast<int>(f0 + bw / 2);
    if (flower < 0 || fupper > kImageWidth) return 0.0;
    for (int i = flower; i <= fupper; ++i) pwrdensity += m_pwr[i];
    return pwrdensity / (bw + 1);
}

void FldigiRttyDemod::waterfallUpdate(const float* block)
{
    // handle_sig_data(): the newest block lands one sample short of the end, as in fldigi.
    for (int n = 0; n < kWfFftLen - kBlockSize; ++n) m_circbuff[n] = m_circbuff[n + kBlockSize];
    for (int n = 0; n < kBlockSize; ++n) m_circbuff[n + kWfFftLen - kBlockSize - 1] = block[n];
    // processFFT() at the default (normal) waterfall speed.
    const double dispdec = 1.0 * kBlockSize / kSampleRate;
    if ((m_dispcnt -= dispdec) > 0) return;
    m_dispcnt = dispdec * kWfNormalSpeed;
    const double vscale = 2.0 / kWfFftLen * std::sqrt(16.0 / kWfLatency);
    std::vector<cmplx> buf(kWfFftLen);
    for (int i = 0; i < kWfFftLen; ++i) buf[i] = m_fftwindow[i] * m_circbuff[i] * vscale;
    fft(buf, false);
    const double scale = kWfFftLen / 8000.0;
    for (int i = static_cast<int>(kLowFreqCutoff) + 1; i < kImageWidth; ++i) {
        const int n = static_cast<int>(std::round(scale * i));
        m_pwr[i] = std::norm(buf[n]);
    }
}

void FldigiRttyDemod::emitStatistics()
{
    float level = 0.0f;
    float snrDb = 0.0f;
    if (m_avgFrames < kMinCharacters
        || m_samplesSinceFrame > static_cast<long long>(kIdleSeconds * kSampleRate)) {
        m_lockState = false;
    } else {
        const double score = scoreFromShare(m_avgShare, m_cleanShare);
        m_lockState = score >= (m_lockState ? kUnlockScore : kLockScore);
        level = static_cast<float>(2.0 * (score - 0.5));
        const double m = std::clamp(m_avgShare, 1e-6, 1.0 - 1e-6);
        snrDb = static_cast<float>(10.0 * std::log10(m / (1.0 - m)));
    }
    if (statistics) statistics(level, snrDb, m_lockState);
}

}
