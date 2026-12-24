#pragma once

#include <complex>
#include <memory>
#include <vector>

namespace AetherSDR {

class Resampler;

// C-QUAM (Motorola AM stereo) decoder core, shared by Flex DAX IQ and KiwiSDR
// IQ (#176). C-QUAM sends envelope 1+(L+R) with the phase of (1+L+R)+j(L-R),
// so L+R = envelope - carrier and L-R = envelope * tan(phase). A 25 Hz pilot
// in L-R gates stereo. Pure DSP, no Qt audio or radio I/O; tuning constants
// are explained where they are defined in CquamDsp.cpp.
class CquamDsp
{
public:
    static constexpr int   kAudioRate = 24000;
    // Output scaling: 100 % single-channel modulation → ±kOutputGain.
    static constexpr float kOutputGain = 0.5f;

    explicit CquamDsp(double iqRateHz);
    ~CquamDsp();

    double iqRateHz() const { return m_iqRate; }

    // Slice frequency minus IQ centre frequency (Flex pan-centred IQ).
    void  setFreqOffsetHz(float offsetHz);
    float maxFreqOffsetHz() const;

    // One-sided RF channel half-width (audio bandwidth). Clamped to what the
    // source and output rates can carry. Default 9 kHz.
    void  setAudioBandwidthHz(float hz);
    float audioBandwidthHz() const { return m_bandwidthHz; }

    // Demodulate `frames` interleaved IQ pairs at iqRateHz(). Replaces
    // audioOut with interleaved stereo L/R at kAudioRate.
    void process(const float* iqInterleaved, int frames, std::vector<float>& audioOut);

    void reset();

    bool  carrierLocked() const { return m_carrierLocked; }
    bool  pilotLocked()   const { return m_pilotLocked; }
    // Samples the NaN/inf guards had to replace since construction. Not zero
    // means something upstream is feeding bad IQ or the loop was disturbed.
    unsigned long long nonFiniteCount() const { return m_nonFiniteCount; }
    // Diagnostics: pilot amplitude as a fraction of the carrier (nominal 0.04)
    // and carrier coherence (0 = noise, ~1 = steady carrier).
    float pilotLevel()       const { return m_pilotLevel; }
    float carrierCoherence() const { return m_coherence; }
    // Residual carrier frequency error the PLL is tracking, in Hz.
    float carrierOffsetHz()  const;

private:
    struct Biquad {
        double b0{1}, b1{0}, b2{0}, a1{0}, a2{0};
        double z1{0}, z2{0};
        double step(double x)
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
        void clear() { z1 = z2 = 0.0; }
    };
    static Biquad lowPass(double fs, double fc, double q);
    static Biquad highPass(double fs, double fc, double q);

    void configureChannelFilter();
    void setLoopBandwidth(double fnHz);
    void processSample(float i, float q, float& outL, float& outR);
    void updatePilot(double diff);

    const double m_iqRate;

    // NCO
    double m_ncoPhase{0.0};
    double m_ncoStep{0.0};

    // Resampling to kAudioRate
    std::unique_ptr<Resampler> m_resampleI;
    std::unique_ptr<Resampler> m_resampleQ;
    std::vector<float> m_workI, m_workQ;

    // Channel filter (identical cascades on I and Q)
    float  m_bandwidthHz{9000.0f};
    Biquad m_chanI[2], m_chanQ[2];

    // Carrier PLL (type 2)
    double m_pllPhase{0.0};
    double m_pllFreq{0.0};     // rad/sample
    double m_alpha{0.0};
    double m_beta{0.0};
    double m_loopFnHz{0.0};
    std::complex<double> m_coherentAvg{0.0, 0.0};
    double m_envAvg{0.0};      // carrier amplitude (slow envelope mean)
    double m_magAvg{0.0};      // mean |z| for coherence
    float  m_coherence{0.0f};
    bool   m_carrierLocked{false};
    int    m_lockHoldSamples{0};

    // Pilot detector (runs at kAudioRate / kPilotDecim = 100 Hz)
    static constexpr int kPilotDecim = 240;
    // Bin 0 is the pilot; the others measure the L-R noise either side of it.
    static constexpr int kPilotBins = 5;
    Biquad m_pilotAa[2];
    int    m_pilotSample{0};     // decimated sample count, wraps each second
    int    m_pilotDecimCount{0};
    std::complex<double> m_pilotLp1[kPilotBins]{};
    std::complex<double> m_pilotLp2[kPilotBins]{};
    int    m_pilotHoldTicks{0};
    int    m_pilotSettleTicks{0};
    float  m_pilotLevel{0.0f};
    bool   m_pilotLocked{false};

    // Stereo blend and output conditioning
    double m_blend{0.0};
    unsigned long long m_nonFiniteCount{0};
    Biquad m_hpL[2], m_hpR[2];
};

} // namespace AetherSDR
