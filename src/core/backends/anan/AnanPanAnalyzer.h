#pragma once

#include <complex>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace AetherSDR::anan {

class AnanPanAnalyzer {
public:
    struct Settings {
        int sampleRateHz = 48000;
        int numPoints = 1024;
        int framesPerSecond = 25;
        int averageTimeMs = 0;
        bool logAverage = true;
    };

    static constexpr int kBlockSize = 1024;
    static constexpr int kMaxFftSize = 65536;
    static constexpr int kMinFftSize = 16384;
    static constexpr int kMaxPoints = 16384;

    [[nodiscard]] static std::unique_ptr<AnanPanAnalyzer> create(int disp, const Settings& settings,
                                                                std::string* error = nullptr);
    ~AnanPanAnalyzer();
    AnanPanAnalyzer(const AnanPanAnalyzer&) = delete;
    AnanPanAnalyzer& operator=(const AnanPanAnalyzer&) = delete;

    [[nodiscard]] int disp() const noexcept { return m_disp; }
    [[nodiscard]] int fftSize() const noexcept { return m_fftSize; }
    [[nodiscard]] int numPoints() const noexcept { return m_settings.numPoints; }
    [[nodiscard]] int framesPerSecond() const noexcept { return m_settings.framesPerSecond; }

    void setFramesPerSecond(int fps);

    void setNumPoints(int points);

    void setAverageTimeMs(int ms);

    void setLogAverage(bool on);

    void feed(std::span<const std::complex<float>> iq);

    std::size_t dropStagedPartial() noexcept;

    bool takeFrame(std::vector<float>& pointsDb);

    struct Derived {
        int fftSize = 0;
        int overlap = 0;
        int maxWriteahead = 0;
        double avBackmult = 0.0;
        int numAverage = 0;
    };
    [[nodiscard]] static Derived derive(const Settings& settings) noexcept;

private:
    AnanPanAnalyzer(int disp, const Settings& settings);
    void applySettings();

    int m_disp;
    Settings m_settings;
    int m_fftSize = 0;
    double m_avBackmult = 0.0;
    void applyAveraging();
    bool m_seeded = false;
    std::vector<double> m_staged;
    std::size_t m_stagedCount = 0;
    std::vector<float> m_scratch;
};

}
