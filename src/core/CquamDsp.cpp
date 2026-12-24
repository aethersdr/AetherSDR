#include "core/CquamDsp.h"
#include "core/Resampler.h"

#include <QByteArray>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

namespace AetherSDR {

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi;
constexpr int    kResampleBlock = 4096;

// Carrier PLL natural frequencies. Narrow enough once locked that the 25 Hz
// pilot and program L-R phase modulation pass through untracked (|E(25 Hz)|
// ≈ 0.999); wide while acquiring so a ±50 Hz tuning error pulls in quickly.
constexpr double kLoopFnAcquireHz = 25.0;
constexpr double kLoopFnTrackHz   = 5.0;
constexpr double kLoopZeta        = 0.707;
constexpr double kMaxCarrierOffsetHz = 300.0;

// Carrier coherence |avg(z·e^-jθ)| / avg|z| over ~100 ms: ~1 for a locked AM
// carrier, near 0 for noise or an unlocked loop.
constexpr double kCoherenceTauSec = 0.1;
constexpr float  kCoherenceLockOn  = 0.5f;
constexpr float  kCoherenceLockOff = 0.3f;
constexpr double kCarrierLockHoldSec = 0.2;

// Envelope mean = carrier amplitude, the AGC reference for both channels.
constexpr double kCarrierTauSec = 0.08;

// Pilot: NRSC/Motorola inject 25 Hz at 4 % of full L-R modulation. Detector
// bandwidth ≈ 0.4 Hz; lock needs ≥1.5 % for 0.5 s, unlock below 0.8 % for 1 s.
// The level alone is not enough: selective fading turns a mono carrier's phase
// into broadband L-R noise that can exceed 1.5 % at 25 Hz. A pilot is a single
// line, so 25 Hz must also stand clear of the mean of the bins around it.
constexpr double kPilotHz        = 25.0;
constexpr double kPilotTauSec    = 0.4;
constexpr float  kPilotLockOn    = 0.015f;
constexpr float  kPilotLockOff   = 0.008f;
constexpr int    kPilotLockTicks   = 50;   // at 100 Hz
constexpr int    kPilotUnlockTicks = 100;
constexpr int    kPilotSettleTicks = 50;    // 0.5 s after carrier lock
constexpr double kPilotClearOn   = 3.0;   // 25 Hz over the neighbour mean
constexpr double kPilotClearOff  = 1.5;
constexpr double kPilotBinHz[]   = {kPilotHz, 17.0, 21.0, 29.0, 33.0};
constexpr double kPilotRate      = 100.0;
constexpr double kAaCutoffHz     = 30.0;

constexpr double kBlendTauSec  = 0.05;
constexpr double kMinCos   = 0.4;   // |phase| <= 66°
constexpr double kTroughLo = 0.05;  // envelope/carrier: L-R fully off below
constexpr double kTroughHi = 0.20;  // ... and fully on above
constexpr double kOutputHpfHz  = 40.0;

double onePoleCoeff(double tauSec, double fs)
{
    return 1.0 - std::exp(-1.0 / (tauSec * fs));
}

} // namespace

CquamDsp::Biquad CquamDsp::lowPass(double fs, double fc, double q)
{
    const double w0 = kTwoPi * fc / fs;
    const double cw = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    Biquad b;
    b.b0 = (1.0 - cw) / 2.0 / a0;
    b.b1 = (1.0 - cw) / a0;
    b.b2 = b.b0;
    b.a1 = -2.0 * cw / a0;
    b.a2 = (1.0 - alpha) / a0;
    return b;
}

CquamDsp::Biquad CquamDsp::highPass(double fs, double fc, double q)
{
    const double w0 = kTwoPi * fc / fs;
    const double cw = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    Biquad b;
    b.b0 = (1.0 + cw) / 2.0 / a0;
    b.b1 = -(1.0 + cw) / a0;
    b.b2 = b.b0;
    b.a1 = -2.0 * cw / a0;
    b.a2 = (1.0 - alpha) / a0;
    return b;
}

CquamDsp::CquamDsp(double iqRateHz)
    : m_iqRate(iqRateHz > 0.0 ? iqRateHz : static_cast<double>(kAudioRate))
{
    if (std::abs(m_iqRate - kAudioRate) > 0.5) {
        constexpr double kTransBand = 5.0;
        m_resampleI = std::make_unique<Resampler>(m_iqRate, kAudioRate, kResampleBlock, kTransBand);
        m_resampleQ = std::make_unique<Resampler>(m_iqRate, kAudioRate, kResampleBlock, kTransBand);
    }
    reset();
}

CquamDsp::~CquamDsp() = default;

void CquamDsp::reset()
{
    m_ncoPhase = 0.0;
    if (m_resampleI) {
        m_resampleI->reset();
        m_resampleQ->reset();
    }
    configureChannelFilter();

    m_pllPhase = 0.0;
    m_pllFreq = 0.0;
    setLoopBandwidth(kLoopFnAcquireHz);
    m_coherentAvg = {0.0, 0.0};
    m_envAvg = 0.0;
    m_magAvg = 0.0;
    m_coherence = 0.0f;
    m_carrierLocked = false;
    m_lockHoldSamples = 0;

    // 4th-order anti-alias ahead of the 240:1 pilot decimation (100 Hz out).
    m_pilotAa[0] = lowPass(kAudioRate, kAaCutoffHz, 0.5412);
    m_pilotAa[1] = lowPass(kAudioRate, kAaCutoffHz, 1.3066);
    m_pilotSample = 0;
    m_pilotDecimCount = 0;
    std::fill(std::begin(m_pilotLp1), std::end(m_pilotLp1), std::complex<double>{});
    std::fill(std::begin(m_pilotLp2), std::end(m_pilotLp2), std::complex<double>{});
    m_pilotHoldTicks = 0;
    m_pilotSettleTicks = 0;
    m_pilotLevel = 0.0f;
    m_pilotLocked = false;

    m_blend = 0.0;
    m_hpL[0] = highPass(kAudioRate, kOutputHpfHz, 0.5412);
    m_hpL[1] = highPass(kAudioRate, kOutputHpfHz, 1.3066);
    m_hpR[0] = m_hpL[0];
    m_hpR[1] = m_hpL[1];
}

float CquamDsp::maxFreqOffsetHz() const
{
    // The NCO runs at the IQ rate, ahead of the resampler, so the shifted
    // channel only has to fit inside the IQ window.
    const double usableHz = 0.95 * 0.5 * m_iqRate;
    return static_cast<float>(std::max(0.0, usableHz - m_bandwidthHz));
}

void CquamDsp::setFreqOffsetHz(float offsetHz)
{
    m_ncoStep = -kTwoPi * static_cast<double>(offsetHz) / m_iqRate;
}

void CquamDsp::setAudioBandwidthHz(float hz)
{
    const float nyquist = 0.45f * static_cast<float>(std::min(m_iqRate, static_cast<double>(kAudioRate)));
    const float clamped = std::clamp(hz, 2500.0f, nyquist);
    if (std::abs(clamped - m_bandwidthHz) < 1.0f) {
        return;
    }
    m_bandwidthHz = clamped;
    configureChannelFilter();
}

void CquamDsp::configureChannelFilter()
{
    const float nyquist = 0.45f * static_cast<float>(std::min(m_iqRate, static_cast<double>(kAudioRate)));
    m_bandwidthHz = std::min(m_bandwidthHz, nyquist);
    m_chanI[0] = lowPass(kAudioRate, m_bandwidthHz, 0.5412);
    m_chanI[1] = lowPass(kAudioRate, m_bandwidthHz, 1.3066);
    m_chanQ[0] = m_chanI[0];
    m_chanQ[1] = m_chanI[1];
}

void CquamDsp::setLoopBandwidth(double fnHz)
{
    if (fnHz == m_loopFnHz) {
        return;
    }
    m_loopFnHz = fnHz;
    const double wnT = kTwoPi * fnHz / kAudioRate;
    m_alpha = 2.0 * kLoopZeta * wnT;
    m_beta = wnT * wnT;
}

float CquamDsp::carrierOffsetHz() const
{
    return static_cast<float>(m_pllFreq * kAudioRate / kTwoPi);
}

void CquamDsp::process(const float* iqInterleaved, int frames, std::vector<float>& audioOut)
{
    audioOut.clear();
    if (!iqInterleaved || frames <= 0) {
        return;
    }

    for (int base = 0; base < frames; base += kResampleBlock) {
        const int n = std::min(kResampleBlock, frames - base);
        const float* src = iqInterleaved + 2 * static_cast<size_t>(base);

        m_workI.resize(static_cast<size_t>(n));
        m_workQ.resize(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            const double c = std::cos(m_ncoPhase);
            const double s = std::sin(m_ncoPhase);
            const double I = src[2 * i];
            const double Q = src[2 * i + 1];
            m_workI[static_cast<size_t>(i)] = static_cast<float>(I * c - Q * s);
            m_workQ[static_cast<size_t>(i)] = static_cast<float>(I * s + Q * c);
            m_ncoPhase += m_ncoStep;
            if (m_ncoPhase > std::numbers::pi) {
                m_ncoPhase -= kTwoPi;
            } else if (m_ncoPhase < -std::numbers::pi) {
                m_ncoPhase += kTwoPi;
            }
        }

        const float* pI = m_workI.data();
        const float* pQ = m_workQ.data();
        int count = n;
        QByteArray bufI;
        QByteArray bufQ;
        if (m_resampleI) {
            bufI = m_resampleI->process(pI, n);
            bufQ = m_resampleQ->process(pQ, n);
            count = static_cast<int>(std::min(bufI.size(), bufQ.size())
                                     / static_cast<qsizetype>(sizeof(float)));
            pI = reinterpret_cast<const float*>(bufI.constData());
            pQ = reinterpret_cast<const float*>(bufQ.constData());
        }

        const size_t start = audioOut.size();
        audioOut.resize(start + 2 * static_cast<size_t>(std::max(count, 0)));
        for (int i = 0; i < count; ++i) {
            processSample(pI[i], pQ[i],
                          audioOut[start + 2 * static_cast<size_t>(i)],
                          audioOut[start + 2 * static_cast<size_t>(i) + 1]);
        }
    }
}

void CquamDsp::processSample(float inI, float inQ, float& outL, float& outR)
{
    // A non-finite input sample (a corrupt network payload) would latch in the
    // channel and high-pass filter state for good. Drop it as silence so the
    // decoder recovers when clean IQ returns.
    if (!std::isfinite(inI) || !std::isfinite(inQ)) {
        inI = 0.0f;
        inQ = 0.0f;
        ++m_nonFiniteCount;
    }
    const double I = m_chanI[1].step(m_chanI[0].step(inI));
    const double Q = m_chanQ[1].step(m_chanQ[0].step(inQ));

    // Rotate onto the recovered carrier.
    const double c = std::cos(m_pllPhase);
    const double s = std::sin(m_pllPhase);
    const double rI = I * c + Q * s;
    const double rQ = -I * s + Q * c;
    const double env = std::hypot(I, Q);

    // Carrier level and lock.
    static const double kCarrierA = onePoleCoeff(kCarrierTauSec, kAudioRate);
    static const double kCohA = onePoleCoeff(kCoherenceTauSec, kAudioRate);
    m_envAvg += kCarrierA * (env - m_envAvg);
    m_coherentAvg += kCohA * (std::complex<double>(rI, rQ) - m_coherentAvg);
    m_magAvg += kCohA * (env - m_magAvg);
    m_coherence = m_magAvg > 1e-12
        ? static_cast<float>(std::abs(m_coherentAvg) / m_magAvg) : 0.0f;

    const bool wantLock = m_carrierLocked ? (m_coherence > kCoherenceLockOff)
                                          : (m_coherence > kCoherenceLockOn);
    if (wantLock != m_carrierLocked) {
        if (++m_lockHoldSamples >= static_cast<int>(kCarrierLockHoldSec * kAudioRate)) {
            m_carrierLocked = wantLock;
            m_lockHoldSamples = 0;
            setLoopBandwidth(m_carrierLocked ? kLoopFnTrackHz : kLoopFnAcquireHz);
        }
    } else {
        m_lockHoldSamples = 0;
    }

    // Demodulate, normalised to the carrier.
    const double carrier = m_envAvg;
    double sum = 0.0;
    double diff = 0.0;
    if (carrier > 1e-9) {
        sum = (env - carrier) / carrier;
        // Near carrier pinch-off (heavily processed audio hits -100 %) the
        // phase is mostly noise and 1/cos(phase) amplifies it into spikes.
        // Cap the angle at ~66° (legitimate C-QUAM peaks at 63°) and fade
        // L-R out as the envelope falls below 20 % of the carrier.
        // With the filtered I and Q both exactly 0 (a stopped stream sends
        // zeros) there is no phase to measure; env*rQ/cosPart would be 0/0 and
        // a NaN would latch in the PLL until reset().
        const double cosPart = std::max(rI, kMinCos * env);
        if (cosPart > 1e-12) {
            const double depth = std::clamp((env / carrier - kTroughLo) / (kTroughHi - kTroughLo), 0.0, 1.0);
            const double weight = depth * depth * (3.0 - 2.0 * depth);
            diff = std::clamp(weight * (env * rQ / cosPart) / carrier, -2.0, 2.0);
        }
    }

    // Carrier PLL. The raw C-QUAM phase is not zero-mean (atan of
    // (L-R)/(1+L+R) is asymmetric), so tracking it biases the reference and
    // leaks crosstalk. Once locked, steer on the corrected L-R instead, which
    // is zero-mean (the Motorola decoder's loop); acquire on the raw phase.
    double err = m_carrierLocked ? std::clamp(diff, -1.0, 1.0)
                                 : std::atan2(rQ, rI);
    if (!std::isfinite(err)) {
        err = 0.0;   // never let a bad sample into the loop state
        ++m_nonFiniteCount;
    }
    m_pllFreq += m_beta * err;
    const double maxFreq = kTwoPi * kMaxCarrierOffsetHz / kAudioRate;
    m_pllFreq = std::clamp(m_pllFreq, -maxFreq, maxFreq);
    m_pllPhase += m_pllFreq + m_alpha * err;
    if (m_pllPhase > std::numbers::pi) {
        m_pllPhase -= kTwoPi;
    } else if (m_pllPhase < -std::numbers::pi) {
        m_pllPhase += kTwoPi;
    }

    updatePilot(diff);

    const double target = (m_carrierLocked && m_pilotLocked) ? 1.0 : 0.0;
    static const double kBlendA = onePoleCoeff(kBlendTauSec, kAudioRate);
    m_blend += kBlendA * (target - m_blend);

    const double l = 0.5 * (sum + m_blend * diff);
    const double r = 0.5 * (sum - m_blend * diff);
    const double gain = carrier > 1e-9 ? kOutputGain : 0.0;
    const double hl = m_hpL[1].step(m_hpL[0].step(l));
    const double hr = m_hpR[1].step(m_hpR[0].step(r));
    outL = static_cast<float>(std::clamp(hl * gain, -1.0, 1.0));
    outR = static_cast<float>(std::clamp(hr * gain, -1.0, 1.0));
    // The audio mixer's final clamp lets NaN through, so one bad sample here
    // would spoil every source on the device. Emit silence instead.
    if (!std::isfinite(outL) || !std::isfinite(outR)) {
        outL = 0.0f;
        outR = 0.0f;
        ++m_nonFiniteCount;
    }
}

void CquamDsp::updatePilot(double diff)
{
    const double aa = m_pilotAa[1].step(m_pilotAa[0].step(diff));
    if (++m_pilotDecimCount < kPilotDecim) {
        return;
    }
    m_pilotDecimCount = 0;

    static_assert(kAudioRate / kPilotDecim == static_cast<int>(kPilotRate));
    static_assert(std::size(kPilotBinHz) == kPilotBins);
    // Every bin is a whole number of hertz, so one second is a whole number of
    // cycles and the sample counter can wrap there.
    const double t = m_pilotSample / kPilotRate;
    m_pilotSample = (m_pilotSample + 1) % static_cast<int>(kPilotRate);

    // Integrate only once the carrier loop has settled in tracking mode:
    // the acquisition transient is a large phase ramp that would otherwise
    // read as a pilot on a mono station.
    if (!m_carrierLocked) {
        m_pilotSettleTicks = 0;
        std::fill(std::begin(m_pilotLp1), std::end(m_pilotLp1), std::complex<double>{});
        std::fill(std::begin(m_pilotLp2), std::end(m_pilotLp2), std::complex<double>{});
    } else if (m_pilotSettleTicks < kPilotSettleTicks) {
        ++m_pilotSettleTicks;
    } else {
        static const double kA = onePoleCoeff(kPilotTauSec, kPilotRate);
        for (int k = 0; k < kPilotBins; ++k) {
            const std::complex<double> mixed = aa * std::polar(1.0, -kTwoPi * kPilotBinHz[k] * t);
            m_pilotLp1[k] += kA * (mixed - m_pilotLp1[k]);
            m_pilotLp2[k] += kA * (m_pilotLp1[k] - m_pilotLp2[k]);
        }
    }

    // Tone amplitude in a bin, with the anti-alias filter's droop taken out.
    auto level = [this](int k) {
        const double droop = std::sqrt(1.0 + std::pow(kPilotBinHz[k] / kAaCutoffHz, 8.0));
        return 2.0 * std::abs(m_pilotLp2[k]) * droop;
    };
    double noise = 0.0;
    for (int k = 1; k < kPilotBins; ++k) {
        noise += level(k);
    }
    noise /= kPilotBins - 1;
    m_pilotLevel = static_cast<float>(level(0));

    const bool want = m_pilotLocked
        ? (m_pilotLevel > kPilotLockOff && m_pilotLevel > kPilotClearOff * noise)
        : (m_pilotLevel > kPilotLockOn && m_pilotLevel > kPilotClearOn * noise);
    if (want != m_pilotLocked) {
        if (++m_pilotHoldTicks >= (m_pilotLocked ? kPilotUnlockTicks : kPilotLockTicks)) {
            m_pilotLocked = want;
            m_pilotHoldTicks = 0;
        }
    } else {
        m_pilotHoldTicks = 0;
    }
}

} // namespace AetherSDR
