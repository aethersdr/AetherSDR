#pragma once

#include <complex>
#include <cstddef>
#include <deque>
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
        bool second{false};         // antenna b alone, which ESC itself can't give
    };

    static constexpr double kMaxGain = 2.0;

    // `wanted` is the slice's passband, `interference` the neighbor's own
    // signal beside it. How much of the neighbor reaches the passband is
    // measured in the pauses of the wanted signal, so a clean neighbor is left
    // alone. The pauses must fill about a fifth of the time, as in speech;
    // with fewer, wanted signal is taken for splatter.
    DiversitySteering(double sampleRate, Band wanted, Band interference, double skirtHz = 400.0);

    // How long the measurement looks back, in seconds.
    void setMemory(double seconds);
    // How far back it can compare, 3 s unless set.
    void setHistory(double seconds);
    // Whether antenna b can be heard alone. If not, it is never chosen.
    void setSecondAllowed(bool allowed) { m_secondAllowed = allowed; }
    // The smallest improvement worth moving the controls for.
    void setDeadBandDb(double db) { m_deadBandDb = db; }

    // From the end of a measurement until its setting is heard.
    void setDelay(double seconds) { m_delaySeconds = seconds; }

    // While held (transmitting, or the user has the controls), samples are
    // ignored and there is no advice. Releasing starts a new measurement.
    void setHeld(bool held);
    bool held() const { return m_held; }
    void reset();

    // The same `count` samples from both antennas, aligned by time stamp.
    void process(const std::complex<float>* a, const std::complex<float>* b, std::size_t count);

    // One reading of the radio's ESC level meter.
    struct EscReading {
        double secondsAgo{0.0};  // before the newest sample here
        double phaseRad{0.0};    // the setting it was taken with
        double gain{1.0};
        double levelDb{0.0};     // any reference
    };
    struct EscFit {
        double offsetRad{0.0};
        double lagSeconds{0.0};  // of the meter behind the IQ
        double errorDb{0.0};     // rms, between the readings and the IQ
        double referenceDb{0.0}; // the meter's 0 dB in terms of the IQ
    };

    // The offset between the IQ's phase and the ESC phase, with what the meter
    // measures as the wanted band. Every reading is held
    // against what the antennas had at that moment, so speech doesn't disturb
    // it. Needs readings at three phases or so, from the last 3 s.
    std::optional<EscFit> escOffset(const std::vector<EscReading>& readings) const;
    // How much stronger the first antenna is in the wanted band, as amplitude.
    std::optional<double> balance() const;
    // Whether the readings clearly speak for another offset by now.
    bool escMoved(const std::vector<EscReading>& readings, const EscFit& fit) const;

    // The setting to move to, or nothing while there is too little to go by or
    // the one in use is good enough. That is whatever did best over the last
    // seconds: both antennas combined, antenna a alone (gain 0) or antenna b
    // alone. Without an offset only one antenna can be chosen.
    std::optional<Setting> advise(std::optional<double> offsetRad, double phaseRad, double gain,
                                  bool second = false) const;

    // What each would have gained over antenna a alone in the last seconds, a
    // combined setting heard only after the delay. An estimate: it takes the
    // splatter to come from the neighbor's own direction.
    struct Replayed {
        double combinedDb{0.0};
        double secondDb{0.0};
        double firstDb{0.0};  // antenna a's own wanted signal over splatter and noise
    };
    std::optional<Replayed> replayed() const;

    // What each setting, left alone, would have gained over antenna a in the
    // same seconds: kMapPhases rows of kMapGains, the phase as the radio takes
    // it, the gain from 0 to kMaxGain. Empty while there is too little to go by.
    static constexpr int kMapPhases = 72;
    static constexpr int kMapGains = 21;
    std::vector<float> map(double offsetRad) const;

    // How much of the neighbor's power reaches the passband, as last measured.
    // Nothing while no neighbor is heard.
    std::optional<double> splatterShare() const;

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
        Stats step;  // since the last entry in m_history
        int stepCount{0};
    };

    // Both bands over one short step, for finding the pauses.
    struct Step {
        Stats wanted;
        Stats neighbor;
    };

    // What disturbs the passband: the neighbor's share of it, and the noise.
    struct Disturbance {
        double share{0.0};
        double noiseA{0.0};
        double noiseB{0.0};
    };

    Channel makeChannel(Band band) const;
    void run(Channel& channel, double keep) const;
    void take(const std::complex<float>* a, const std::complex<float>* b, std::size_t count);
    void remember();
    std::optional<Disturbance> disturbance() const;
    static double ratio(const Step& mean, std::complex<double> weight, const Disturbance& d);
    static std::complex<double> best(const Step& mean, const Disturbance& d);
    Replayed replay(const Disturbance& d) const;
    // The moments replay() and map() judge by: those in which somebody talks.
    Step moment(std::size_t from) const;
    double talking() const;
    static double ratioSecond(const Step& mean, const Disturbance& d);
    // A reading beside what the antennas had at that moment.
    struct Compared {
        Stats heard;
        std::complex<double> setting;  // the weight on b without the offset
        double levelDb;
        double weight;
    };
    std::vector<Compared> compare(const std::vector<EscReading>& readings, double lag) const;
    // The rms error in dB, against `reference` or else against the mean error,
    // which it then gives back.
    static double misfit(const std::vector<Compared>& compared, double offset,
                         std::optional<double> reference = {}, double* mean = nullptr);

    double m_sampleRate;
    double m_skirtHz;
    double m_memorySeconds{0.2};
    double m_delaySeconds{0.14};
    double m_deadBandDb{1.0};
    double m_seconds{0.0};
    std::size_t m_mostHistory{150};
    std::size_t m_step{1};
    std::size_t m_phase{0};
    std::size_t m_stepSamples{0};  // taken since the last entry in m_history
    bool m_held{false};
    bool m_secondAllowed{true};
    std::deque<Step> m_history;
    Channel m_wanted;
    Channel m_interference;
};

} // namespace AetherSDR
