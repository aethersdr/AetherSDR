#pragma once

#include "core/DiversitySteering.h"

#include <complex>
#include <cstddef>
#include <optional>
#include <vector>

namespace AetherSDR {

// Decides when Auto ESC measures, steers and waits (#8354). Pure logic: its
// clock is the IQ itself, and it says what to set instead of setting it.
//
// After begin() it leaves ESC alone until the frequency has been still for 2 s.
// Then it moves ESC through three phases (3.5 s, audible) to learn how the IQ's
// phase stands to the radio's, and steers from there. The radio's ESC meter
// keeps telling whether that still holds; if not, it measures again.
class EscAutopilot {
public:
    enum class State {
        Settling,   // waiting for the frequency to stay
        Measuring,  // audible
        Steering,
        NoSignal,   // too little in common to combine: the better antenna alone; tries again
    };
    struct Setting {
        double phaseRad{0.0};
        double gain{1.0};
        bool second{false};  // hear the second antenna alone; ESC is off then
    };
    struct Spot {
        double sampleRate{48000.0};
        double lowHz{0.0};  // the slice's passband from the IQ center
        double highHz{0.0};
        double carrierHz{0.0};
    };

    // What the radio's ESC level meter covers on either side of the carrier,
    // whatever the filter: FLEX-8600, firmware 4.3.19, measured 2026-12-31.
    static constexpr double kMeterHz = 10000.0;

    static constexpr double kStillSeconds = 2.0;
    // Each try is heard, so they get rarer.
    static constexpr double kRetrySeconds = 30.0;
    static constexpr double kLongestRetrySeconds = 300.0;
    // Between one antenna, the other and both: heard, so not at every breath.
    static constexpr double kSourceSeconds = 4.0;   // at least this long on one
    static constexpr double kSourceSureSeconds = 1.0;  // the same advice all along

    // A new frequency, filter or stream. `current` is what ESC is set to.
    void begin(const Spot& spot, const Setting& current);
    // Transmitting: nothing is taken in and nothing changes.
    void setHeld(bool held);
    // The same samples of both antennas.
    void process(const std::complex<float>* a, const std::complex<float>* b, std::size_t count);
    // The radio's ESC level meter, as it comes in.
    void level(double db);
    // Whether the samples of both antennas are known to belong together. If
    // not, they can't be combined, but still be chosen from.
    void setComparable(bool comparable);
    // Samples were lost. Lined up again, the phase is what it was; only what
    // was being measured is void.
    void interrupted();
    // Whether the second antenna can be played alone. Off unless set.
    void setSecondAllowed(bool allowed);

    // Plays the better antenna alone, to compare with. What ESC would do is
    // still worked out, and played again when it ends. Only once it has
    // chosen something; a new frequency or transmitting ends it.
    void setComparing(bool on);
    [[nodiscard]] bool isComparing() const { return m_compare.has_value(); }

    // What ESC is to be set to now, once.
    std::optional<Setting> takeSetting();

    [[nodiscard]] State state() const { return m_state; }
    // What the choice gained over the first antenna alone; an estimate.
    [[nodiscard]] std::optional<double> gainDb() const;

    // What both antennas do right now, estimated from their IQ.
    struct Picture {
        double firstDb{0.0};   // wanted signal over splatter and noise
        double secondDb{0.0};
        double heardDb{0.0};   // with the setting in use
        double chosenDb{0.0};  // with its own choice; not heard while comparing
        std::vector<float> map;  // DiversitySteering::map(); empty without a phase
    };
    [[nodiscard]] std::optional<Picture> picture() const;

private:
    enum class Source { First, Second, Both };
    [[nodiscard]] static Source sourceOf(const Setting& s);
    struct Reading {
        double at;
        Setting with;
        double db;
    };
    void step();
    void set(const Setting& setting);
    void measure(int stage);
    void steer();
    [[nodiscard]] bool settled(const Setting& advice);
    void resetEngines();
    [[nodiscard]] DiversitySteering* engine();
    [[nodiscard]] std::vector<DiversitySteering::EscReading> readings(double since) const;

    // One for a neighbor below the passband, one for above.
    std::vector<DiversitySteering> m_engines;
    std::optional<DiversitySteering> m_meter;  // the same, over what the meter covers
    std::size_t m_side{0};
    Spot m_spot;
    State m_state{State::Settling};
    Setting m_current;
    Setting m_before;  // the measurement
    std::optional<Setting> m_next;
    std::optional<Setting> m_compare;  // played instead of m_current
    std::optional<DiversitySteering::EscFit> m_fit;
    std::vector<Reading> m_readings;
    double m_now{0.0};
    double m_since{0.0};     // in this state, or this part of the measurement
    double m_setAt{0.0};     // when ESC last changed
    double m_steeredAt{0.0};
    double m_checkedFrom{0.0};
    double m_apartFrom{0.0};  // since when not comparable
    std::size_t m_untilStep{0};
    int m_stage{0};
    double m_testGain{1.0};
    double m_retry{kRetrySeconds};
    bool m_held{false};
    bool m_comparable{true};
    bool m_secondAllowed{false};
    std::optional<double> m_sourceAt;  // when the source was last chosen, on this spot
    std::optional<Source> m_leaning;
    double m_leaningSince{0.0};
};

} // namespace AetherSDR
