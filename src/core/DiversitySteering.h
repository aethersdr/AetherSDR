#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <optional>
#include <vector>

namespace AetherSDR {

// Works out the best diversity setting from the IQ of both antennas (#6589).
// Pure DSP: no radio, no timers, no widgets.
//
// The radio's ESC output is  a + gain * e^(j(offset - phase)) * b  for antennas
// a and b (measured on a FLEX-8600, firmware 4.3.19). The best weight on b is
// the one with the most wanted signal for the least interference, so it can
// neither chase the loudest signal nor null the wanted one.
//
// `offset` changes whenever a panadapter or slice is retuned or a stream is
// made again. Find it with escOffset() before using a setting.
class DiversitySteering {
public:
    struct Band {
        double lowHz{0.0};   // from the IQ center
        double highHz{0.0};
    };

    struct Setting {
        double phaseRad{0.0};       // 0 to 2 pi, as the radio takes it
        double gain{1.0};           // 0 to maxGain
        double improvementDb{0.0};  // expected, against the setting in use
    };

    static constexpr double kMaxGain = 2.0;

    // `wanted` is the slice's passband, `interference` a part of the spectrum
    // with only what has to go: the neighbor's own signal, or band noise.
    DiversitySteering(double sampleRate, Band wanted, Band interference);

    // How long the measurement looks back, in seconds.
    void setMemory(double seconds);
    // The smallest improvement worth moving the controls for.
    void setDeadBandDb(double db) { m_deadBandDb = db; }

    // While held (transmitting, or the user has the controls), samples are
    // ignored and there is no advice. Releasing starts a new measurement.
    void setHeld(bool held);
    bool held() const { return m_held; }
    void reset();

    // The same `count` samples from both antennas, aligned by time stamp.
    void process(const std::complex<float>* a, const std::complex<float>* b, std::size_t count);

    // The offset between the IQ's phase and the ESC phase, from the ESC level
    // (linear power) at phases 0, 120 and 240 degrees with equal gain.
    std::optional<double> escOffset(const std::array<double, 3>& power) const;

    // The setting to move to, or nothing while there is too little to go by or
    // the one in use is good enough.
    std::optional<Setting> advise(double offsetRad, double phaseRad, double gain) const;

private:
    // Second-order statistics of the two antennas in one band.
    struct Stats {
        double aa{0.0};
        double bb{0.0};
        std::complex<double> ab;  // a * conj(b)
        double power(std::complex<double> weight) const;
    };

    // Shifts one band to 0 Hz, filters it and keeps every m_step-th sample.
    struct Channel {
        std::vector<std::complex<double>> taps;
        std::vector<std::complex<double>> a;
        std::vector<std::complex<double>> b;
        Stats stats;
    };

    Channel makeChannel(Band band) const;
    void run(Channel& channel, double keep) const;
    double ratio(std::complex<double> weight) const;

    double m_sampleRate;
    double m_memorySeconds{0.5};
    double m_deadBandDb{0.5};
    double m_seconds{0.0};
    std::size_t m_step{1};
    std::size_t m_phase{0};
    bool m_held{false};
    Channel m_wanted;
    Channel m_interference;
};

} // namespace AetherSDR
