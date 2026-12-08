#include "core/backends/hl2/Hl2Spectrum.h"

#include <fftw3.h>

#include "core/dsp/WdspChannel.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR::hl2 {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

Hl2Spectrum::Hl2Spectrum(int fftSize, double sampleRateHz)
    : m_fftSize(fftSize < 2 ? 2 : fftSize),
      m_sampleRateHz(sampleRateHz > 0.0 ? sampleRateHz : 0.0)
{
    m_acc.reserve(static_cast<std::size_t>(m_fftSize));
    m_window.resize(static_cast<std::size_t>(m_fftSize));
    double sum = 0.0;
    for (int n = 0; n < m_fftSize; ++n) {
        m_window[static_cast<std::size_t>(n)] =
            0.5 * (1.0 - std::cos(2.0 * kPi * n / (m_fftSize - 1)));
        sum += m_window[static_cast<std::size_t>(n)];
    }
    m_coherentGain = sum / 2.0;
    if (m_coherentGain < 1e-9)
        m_coherentGain = 1.0;
    m_coherentGainSq = m_coherentGain * m_coherentGain;
    m_avgPower.assign(static_cast<std::size_t>(m_fftSize), 0.0);
    const double dcTauSamples = m_sampleRateHz > 0.0
        ? kDcTimeConstantS * m_sampleRateHz
        : static_cast<double>(kDcFramesWithoutRate) * m_fftSize;
    m_dcAlpha = -std::expm1(-1.0 / dcTauSamples);
    m_dcOnsetRatio = std::pow(10.0, kDcOnsetDb / 10.0);

    {
        auto lock = WdspChannel::fftwSetupLock();
        m_in = fftw_malloc(sizeof(fftw_complex) * static_cast<std::size_t>(m_fftSize));
        m_out = fftw_malloc(sizeof(fftw_complex) * static_cast<std::size_t>(m_fftSize));
        m_plan = fftw_plan_dft_1d(m_fftSize, static_cast<fftw_complex*>(m_in),
                                  static_cast<fftw_complex*>(m_out), FFTW_FORWARD, FFTW_ESTIMATE);
    }
}

Hl2Spectrum::~Hl2Spectrum()
{
    auto lock = WdspChannel::fftwSetupLock();
    if (m_plan) fftw_destroy_plan(static_cast<fftw_plan>(m_plan));
    if (m_in) fftw_free(m_in);
    if (m_out) fftw_free(m_out);
}

int Hl2Spectrum::process(std::span<const std::complex<float>> iq, std::vector<float>& binsDbfs)
{
    int frames = 0;
    for (const auto& s : iq) {
        trackDc(s);
        m_acc.push_back(s);
        ++m_samplesSinceFrame;
        if (static_cast<int>(m_acc.size()) == m_fftSize) {
            computeFrame(binsDbfs);
            m_acc.clear();
            ++frames;
        }
    }
    return frames;
}

void Hl2Spectrum::setAverageFrames(int frames) noexcept
{
    if (frames < 1) {
        frames = 1;
    }
    if (frames == m_averageFrames && m_averageTimeMs == 0.0) {
        return;
    }
    m_averageFrames = frames;
    m_averageTimeMs = 0.0;
    dropAverage();
}

void Hl2Spectrum::setAverageTimeMs(double tauMs) noexcept
{
    if (!(tauMs > 0.0)) {
        tauMs = 0.0;
    }
    if (tauMs == m_averageTimeMs && m_averageFrames == 1) {
        return;
    }
    m_averageTimeMs = tauMs;
    m_averageFrames = 1;
    dropAverage();
}

void Hl2Spectrum::setLogAverage(bool on) noexcept
{
    if (on == m_logAverage) {
        return;
    }
    m_logAverage = on;
    dropAverage();
}

void Hl2Spectrum::dropAverage() noexcept
{
    m_avgPower.assign(static_cast<std::size_t>(m_fftSize), 0.0);
    m_haveAverage = false;
}

double Hl2Spectrum::blendAlpha(double dtSeconds, double tauSeconds) noexcept
{
    if (!(tauSeconds > 0.0)) {
        return 1.0;
    }
    if (!(dtSeconds > 0.0)) {
        return 0.0;
    }
    return -std::expm1(-dtSeconds / tauSeconds);
}

void Hl2Spectrum::accumulate(std::span<const std::complex<float>> iq)
{
    m_samplesSinceFrame += iq.size();
    for (const auto& s : iq) {
        trackDc(s);
    }
    m_acc.insert(m_acc.end(), iq.begin(), iq.end());
    const std::size_t keep = static_cast<std::size_t>(m_fftSize) - 1;
    if (m_acc.size() > keep) {
        m_acc.erase(m_acc.begin(),
                    m_acc.end() - static_cast<std::ptrdiff_t>(keep));
    }
}

void Hl2Spectrum::setTransmitting(bool on, double releaseHoldMs) noexcept
{
    if (on) {
        if (m_dcState == DcState::Rx) {
            m_dcState = DcState::Armed;
            m_dcOnsetRun = 0;
        } else if (m_dcState == DcState::Releasing) {
            m_dcState = DcState::Tx;
            m_dcReleaseIn = 0;
        }
        return;
    }
    if (m_dcState == DcState::Armed) {
        m_dcState = DcState::Rx;
        return;
    }
    if (m_dcState != DcState::Tx) {
        return;
    }
    const double hold = m_sampleRateHz > 0.0 && releaseHoldMs > 0.0
        ? std::round(releaseHoldMs * m_sampleRateHz / 1000.0) : 0.0;
    if (hold < 1.0) {
        m_dcState = DcState::Rx;
    } else {
        m_dcState = DcState::Releasing;
        m_dcReleaseIn = static_cast<std::uint64_t>(hold);
        m_dcOnsetRun = 0;
    }
}

void Hl2Spectrum::restartRxDc() noexcept
{
    m_rxDc = {};
    m_rxPower = 0.0;
    m_dcSamples = 0;
}

void Hl2Spectrum::restartDc() noexcept
{
    restartRxDc();
    m_txDc = {};
    m_txDcSeeded = dcTransmitting();
}

void Hl2Spectrum::carryDcFrom(const Hl2Spectrum& old) noexcept
{
    m_rxDc = old.m_rxDc;
    m_txDc = old.m_txDc;
    m_rxPower = old.m_rxPower;
    m_txDcSeeded = old.m_txDcSeeded;
    m_dcState = old.m_dcState;
    m_dcOnsetRun = old.m_dcOnsetRun;
    m_dcReleaseIn = old.m_dcReleaseIn;
    m_dcSamples = old.m_dcSamples;
}

void Hl2Spectrum::trackDc(std::complex<float> s) noexcept
{
    const double re = static_cast<double>(s.real());
    const double im = static_cast<double>(s.imag());
    switch (m_dcState) {
    case DcState::Releasing:
        if (re * re + im * im <= m_rxPower * m_dcOnsetRatio) {
            if (++m_dcOnsetRun >= kDcOnsetRun) {
                m_dcState = DcState::Rx;
                return;
            }
        } else {
            m_dcOnsetRun = 0;
        }
        if (--m_dcReleaseIn == 0) {
            m_dcState = DcState::Rx;
        }
        return;
    case DcState::Tx:
        m_txDc.re += m_dcAlpha * (re - m_txDc.re);
        m_txDc.im += m_dcAlpha * (im - m_txDc.im);
        return;
    case DcState::Armed:
        if (re * re + im * im > m_rxPower * m_dcOnsetRatio) {
            if (++m_dcOnsetRun >= kDcOnsetRun) {
                if (!m_txDcSeeded) {
                    m_txDc = m_rxDc;
                    m_txDcSeeded = true;
                }
                m_dcState = DcState::Tx;
                return;
            }
        } else {
            m_dcOnsetRun = 0;
        }
        break;
    case DcState::Rx:
        break;
    }
    double alpha = m_dcAlpha;
    if (static_cast<double>(m_dcSamples) * alpha < 1.0) {
        ++m_dcSamples;
        alpha = std::max(alpha, 1.0 / static_cast<double>(m_dcSamples));
    }
    m_rxDc.re += alpha * (re - m_rxDc.re);
    m_rxDc.im += alpha * (im - m_rxDc.im);
    m_rxPower += alpha * (re * re + im * im - m_rxPower);
}

void Hl2Spectrum::computeFrame(std::vector<float>& binsDbfs)
{
    const Dc& dc = dcTransmitting() ? m_txDc : m_rxDc;
    auto* in = static_cast<fftw_complex*>(m_in);
    for (int n = 0; n < m_fftSize; ++n) {
        const double w = m_window[static_cast<std::size_t>(n)];
        in[n][0] = (static_cast<double>(m_acc[static_cast<std::size_t>(n)].real()) - dc.re) * w;
        in[n][1] = (static_cast<double>(m_acc[static_cast<std::size_t>(n)].imag()) - dc.im) * w;
    }

    fftw_execute(static_cast<fftw_plan>(m_plan));

    const auto* out = static_cast<fftw_complex*>(m_out);
    binsDbfs.resize(static_cast<std::size_t>(m_fftSize));
    const int half = m_fftSize / 2;
    const bool timed = m_averageTimeMs > 0.0 && m_sampleRateHz > 0.0;
    const bool blending = timed || m_averageFrames > 1;
    double alpha = 1.0;
    if (timed) {
        const double dt = static_cast<double>(m_samplesSinceFrame) / m_sampleRateHz;
        alpha = blendAlpha(dt, m_averageTimeMs / 1000.0);
    } else if (blending) {
        alpha = 1.0 / static_cast<double>(m_averageFrames);
    }
    m_samplesSinceFrame = 0;
    const bool logDomain = blending && m_logAverage;
    for (int k = 0; k < m_fftSize; ++k) {
        const int src = (k + half) % m_fftSize;
        const double re = out[src][0];
        const double im = out[src][1];
        double power = (re * re + im * im) / m_coherentGainSq;
        if (logDomain) {
            const double db = 10.0 * std::log10(power + 1e-24);
            double& state = m_avgPower[static_cast<std::size_t>(k)];
            state = m_haveAverage ? state + alpha * (db - state) : db;
            binsDbfs[static_cast<std::size_t>(k)] = static_cast<float>(state);
            continue;
        }
        if (blending) {
            double& state = m_avgPower[static_cast<std::size_t>(k)];
            state = m_haveAverage ? state + alpha * (power - state) : power;
            power = state;
        }
        binsDbfs[static_cast<std::size_t>(k)] =
            static_cast<float>(10.0 * std::log10(power + 1e-24));
    }
    if (blending) {
        m_haveAverage = true;
    }
}

}
