#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace AetherSDR::hl2 {

class Hl2Spectrum {
public:
    explicit Hl2Spectrum(int fftSize = 1024, double sampleRateHz = 0.0);
    ~Hl2Spectrum();
    Hl2Spectrum(const Hl2Spectrum&) = delete;
    Hl2Spectrum& operator=(const Hl2Spectrum&) = delete;

    [[nodiscard]] int fftSize() const noexcept { return m_fftSize; }

    static constexpr double kToneGainDb = 6.020599913279624;

    static constexpr double kDcTimeConstantS = 1.0;
    static constexpr int kDcFramesWithoutRate = 200;

    void setTransmitting(bool on, double releaseHoldMs = 0.0) noexcept;
    [[nodiscard]] bool dcTransmitting() const noexcept
    {
        return m_dcState == DcState::Tx || m_dcState == DcState::Releasing;
    }
    [[nodiscard]] bool dcKeyed() const noexcept { return m_dcState != DcState::Rx; }
    static constexpr double kDcOnsetDb = 20.0;
    static constexpr int kDcOnsetRun = 64;

    void restartDc() noexcept;
    void carryDcFrom(const Hl2Spectrum& old) noexcept;

    void setAverageFrames(int frames) noexcept;
    [[nodiscard]] int averageFrames() const noexcept { return m_averageFrames; }

    void setAverageTimeMs(double tauMs) noexcept;
    [[nodiscard]] double averageTimeMs() const noexcept { return m_averageTimeMs; }

    [[nodiscard]] static double blendAlpha(double dtSeconds, double tauSeconds) noexcept;

    void setLogAverage(bool on) noexcept;
    [[nodiscard]] bool logAverage() const noexcept { return m_logAverage; }

    void dropAverage() noexcept;

    int process(std::span<const std::complex<float>> iq, std::vector<float>& binsDbfs);

    void accumulate(std::span<const std::complex<float>> iq);

    std::size_t reset() noexcept
    {
        const std::size_t discarded = discardPartialFrame();
        if (m_dcState == DcState::Rx) {
            restartRxDc();
        } else {
            m_dcOnsetRun = 0;
        }
        return discarded;
    }
    std::size_t discardPartialFrame() noexcept
    {
        const std::size_t discarded = m_acc.size();
        m_acc.clear();
        return discarded;
    }

private:
    void computeFrame(std::vector<float>& binsDbfs);
    void restartRxDc() noexcept;
    void trackDc(std::complex<float> s) noexcept;

    int m_fftSize;
    std::vector<std::complex<float>> m_acc;
    std::vector<double> m_window;
    double m_coherentGain = 1.0;
    double m_coherentGainSq = 1.0;
    int m_averageFrames = 1;
    double m_sampleRateHz = 0.0;
    double m_averageTimeMs = 0.0;
    bool m_logAverage = false;
    std::uint64_t m_samplesSinceFrame = 0;
    std::vector<double> m_avgPower;
    bool m_haveAverage = false;
    struct Dc {
        double re = 0.0;
        double im = 0.0;
    };
    enum class DcState { Rx, Armed, Tx, Releasing };
    double m_dcAlpha = 0.0;
    Dc m_rxDc;
    Dc m_txDc;
    double m_rxPower = 0.0;
    double m_dcOnsetRatio = 1.0;
    bool m_txDcSeeded = false;
    DcState m_dcState = DcState::Rx;
    int m_dcOnsetRun = 0;
    std::uint64_t m_dcReleaseIn = 0;
    std::uint64_t m_dcSamples = 0;
    void* m_in = nullptr;
    void* m_out = nullptr;
    void* m_plan = nullptr;
};

}
