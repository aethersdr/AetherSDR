#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

// What the live transmit monitor shows: plain values for any number of views.
// Everything a picture needs is here, so a view computes nothing itself.
namespace AetherSDR::txlin {

enum class LiveSource { None, RadioOutput };

// How a mode is measured. See LiveAnalyzer.h for what each one leaves out.
enum class LiveMode { Voice, Am, Fm, Cw, Digital };

enum class LiveState {
    Unavailable,  // nothing to measure; `reason` says why
    Idle,         // waiting for a transmission
    Collecting,   // keyed, not enough speech yet
    Valid,        // figures are current
    Held,         // unkeyed; figures are from `measuredAtMs`
    NoSignal,     // the feedback receiver delivers only zeros while keyed
    TooLow,       // feedback too weak to judge
    Overloaded,   // feedback above the level limit: receiver, not transmitter
    NoBaseline,   // other signals on the port have not been measured yet
};

// Where the signal belongs, in Hz relative to the capture center.
struct LivePassband {
    LiveMode mode = LiveMode::Voice;
    double carrierHz = 0.0;
    double lowHz = 0.0;
    double highHz = 0.0;

    bool operator==(const LivePassband&) const = default;
};

// How far the band is looked at on each side of the transmit filter. Each odd
// order spreads one more filter width: IMD3 one, IMD5 two, IMD7 three. A little
// more, so that the last one ends inside the picture.
constexpr double liveReachHz(double filterLowHz, double filterHighHz)
{
    return std::max(10000.0, 3.2 * (filterHighHz - filterLowHz));
}

// Energy on one side of the transmit filter.
struct SpillSide {
    bool valid = false;
    // Nothing above the noise floor or the other signals on the port: the
    // levels are upper bounds ("below -52 dB").
    bool limitedByFloor = false;
    // Part of the band held another signal and was left out.
    bool otherSignals = false;
    double shoulderDb = 0.0;   // strongest 100 Hz outside, vs strongest 100 Hz inside
    double shoulderHz = 0.0;   // where that is, relative to the carrier
    bool adjacentValid = false;  // off where the capture does not reach
    double adjacentDb = 0.0;   // whole adjacent channel vs whole passband
    double adjacentLowHz = 0.0;
    double adjacentHighHz = 0.0;
};

// A burst well above this operator's own average spill.
struct SplatterEvent {
    std::int64_t atMs = 0;     // epoch ms
    bool upper = false;
    double levelDb = 0.0;      // adjacent channel vs average passband power
};

struct LiveSnapshot {
    std::uint64_t sequence = 0;
    LiveSource source = LiveSource::None;
    LiveMode mode = LiveMode::Voice;
    LiveState state = LiveState::Unavailable;
    std::string reason;        // why there is no figure, or a caution beside one
    bool keyed = false;

    // Spectrum. Bin i sits at startHz + i * stepHz relative to the carrier.
    // All traces are dB relative to the strongest 100 Hz of the passband
    // (referenceDbfs) and have the same length, or are empty.
    double startHz = 0.0;
    double stepHz = 0.0;
    std::vector<float> currentDb;   // smoothed, falls back at 30 dB/s
    std::vector<float> averageDb;   // over speech only
    std::vector<float> heldDb;      // peaks, fall back at 3 dB/s
    std::vector<float> baselineDb;  // the port while the operator is silent
    double referenceDbfs = 0.0;

    double filterLowHz = 0.0;       // transmit filter, relative to the carrier
    double filterHighHz = 0.0;

    // Figures: meaningful only when figuresValid.
    bool figuresValid = false;
    std::int64_t measuredAtMs = 0;  // epoch ms of the newest speech in them
    double occupiedLowHz = 0.0;     // 99 % of the power lies between these
    double occupiedHighHz = 0.0;
    double noiseFloorDb = 0.0;      // in 100 Hz, relative to referenceDbfs
    SpillSide lower;
    SpillSide upper;
    bool powerValid = false;        // off for FM and digital modes
    double pepDbfs = 0.0;
    double averageDbfs = 0.0;
    double peakToAverageDb = 0.0;

    // Input condition, valid whenever keyed.
    double peakDbfs = -200.0;       // recent peak of the raw input
    double speechSeconds = 0.0;
    double neededSeconds = 0.0;

    std::vector<SplatterEvent> events;  // newest last, held 10 s

    [[nodiscard]] double occupiedHz() const { return occupiedHighHz - occupiedLowHz; }
};

}  // namespace AetherSDR::txlin
