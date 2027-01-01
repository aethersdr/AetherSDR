#pragma once

#include "LiveSnapshot.h"

#include <complex>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// Turns the sampler's IQ back into the audio another station would hear.
//
// A plain receiver on the operator's own carrier: one filter, a little wider
// than the transmit filter, and a demodulator. No AGC, no noise reduction and
// one gain for the whole recording, so what is heard is the transmitter. No Qt,
// no radio, no way to key anything: it only receives samples.
namespace AetherSDR::txlin {

struct OnAirTake {
    std::vector<std::int16_t> stereo;   // 24 kHz, interleaved, from the start of the recording
    bool overloaded = false;            // the receiver was driven too hard to be trusted

    [[nodiscard]] bool empty() const { return stereo.empty(); }
};

class OnAirRecorder {
public:
    static constexpr int kRate = 24000;
    static constexpr int kMaxSeconds = 30;

    struct Signal {
        LivePassband passband;      // as the live measurement's, from the capture center
        double fmDeviationHz = 0.0;

        bool operator==(const Signal&) const = default;
    };
    // SSB, digital on SSB, AM and FM. Not CW, whose tone is the listener's.
    [[nodiscard]] static bool hears(LiveMode mode) { return mode != LiveMode::Cw; }

    void start(std::int64_t nowMs);
    [[nodiscard]] bool recording() const { return m_recording; }
    // Interleaved I/Q whose magnitude at full scale is `fullScale`; the block
    // ended at `nowMs`. What it cannot demodulate stays silent.
    void feed(std::span<const float> iq, int rate, double fullScale, std::int64_t nowMs,
              const std::optional<Signal>& signal);
    // Samples were lost: silence in their place.
    void gap() { m_anchored = false; }
    // The transmission ended; what the receiver hears after it is not wanted.
    void end(std::int64_t nowMs) { m_endMs = nowMs; }
    // Ends it. `chain` is what AetherTX sent meanwhile, 24 kHz stereo from the
    // same start, or empty: the take is moved onto its words, which reach the
    // sampler later, and brought to its loudness.
    [[nodiscard]] OnAirTake finish(std::span<const std::int16_t> chain);

private:
    void configure(const Signal& signal, int rate);
    void anchor(std::int64_t nowMs, std::size_t frames);
    void demodulate(std::complex<float> z);
    void clearGaps();
    [[nodiscard]] std::size_t delayBehind(std::span<const std::int16_t> chain) const;

    bool m_recording = false;
    bool m_anchored = false;
    int m_overloadedBlocks = 0;
    std::int64_t m_startMs = 0;
    std::int64_t m_endMs = -1;
    std::optional<Signal> m_signal;
    int m_rate = 0;
    int m_step = 1;
    int m_phase = 0;                             // samples until the next output
    std::complex<double> m_oscillator{1.0, 0.0};
    std::complex<double> m_turn{1.0, 0.0};
    std::vector<float> m_decimator;
    std::vector<std::complex<float>> m_input;    // the decimator's window and what follows
    std::vector<std::complex<float>> m_channel;  // filter taps
    std::vector<std::complex<float>> m_window;   // its samples, twice over
    std::size_t m_at = 0;
    std::complex<float> m_last{0.0f, 0.0f};

    std::vector<float> m_audio;                  // from the start, silent where nothing came
    std::vector<float> m_level;                  // the carrier's, for AM and FM; -1 for SSB
};

}  // namespace AetherSDR::txlin
