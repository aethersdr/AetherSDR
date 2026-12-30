#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace AetherSDR::certmath {

// Measurement primitives for RadioCertification, in a header so they're
// testable. tonePower() reports power at whatever bin the caller's `fs`
// implies; tests pin that a wrong `fs` moves the probe off the tone, which is
// why callers must read the rate from the capture.

inline constexpr double kPi = 3.14159265358979323846;

// Correlate a real audio buffer against one frequency. Used instead of a full
// FFT because we are asking one question about one known frequency.
//
// `fs` MUST be the rate the samples were actually captured at. Passing a
// constant here makes the probe land on hz*(fsActual/fs), read the noise floor,
// and misreport a real signal as "no signal".
inline double tonePower(const std::vector<float>& mono, double hz, double fs)
{
    if (mono.empty() || fs <= 0.0)
        return 0.0;
    std::complex<double> acc{0.0, 0.0};
    const double w = -2.0 * kPi * hz / fs;
    for (std::size_t n = 0; n < mono.size(); ++n) {
        const double ph = w * static_cast<double>(n);
        acc += static_cast<double>(mono[n])
             * std::complex<double>(std::cos(ph), std::sin(ph));
    }
    return std::abs(acc) / static_cast<double>(mono.size());
}

inline double rms(const std::vector<float>& mono)
{
    if (mono.empty())
        return 0.0;
    double acc = 0.0;
    for (const float v : mono)
        acc += static_cast<double>(v) * static_cast<double>(v);
    return std::sqrt(acc / static_cast<double>(mono.size()));
}

inline double db(double v) { return 20.0 * std::log10(std::max(1e-12, v)); }

// Strongest bin within +/- `spanHz` of `hz`; use instead of tonePower() when
// the tone's exact frequency isn't ours. tonePower() is coherent over the whole
// buffer (1.5 s ≈ 0.67 Hz bins), so a 1 ppm dial error at 10 MHz (~10 Hz)
// puts an off-air reference like WWV fifteen bins away and it reads as noise.
inline double tonePowerNear(const std::vector<float>& mono, double hz,
                            double fs, double spanHz, double stepHz = 1.0)
{
    if (mono.empty() || fs <= 0.0 || stepHz <= 0.0)
        return 0.0;
    double best = 0.0;
    for (double f = hz - spanHz; f <= hz + spanHz; f += stepHz)
        best = std::max(best, tonePower(mono, f, fs));
    return best;
}

// ---- control-domain probes ----

// Values to write across a published 0..maximum control. Every step when the
// range is small (COMP 0-10 snapped on two of its eleven), else both ends, their
// neighbours and the quarters. The ends are always in: the on-at-0 squelch
// defect lived only at 0.
inline std::vector<int> domainProbeValues(int maximum)
{
    if (maximum <= 0)
        return {0};
    std::vector<int> v;
    if (maximum <= 10) {
        for (int i = 0; i <= maximum; ++i)
            v.push_back(i);
        return v;
    }
    v = {0, 1, maximum / 4, maximum / 2, (3 * maximum) / 4, maximum - 1, maximum};
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

// Where a written value showed up in the model, sampled from the write on.
// A model that confirms from the radio agrees only after the readback; an
// optimistic one agrees at once and a wrong readback then moves it. Held means
// it agreed and never left: one landing elsewhere is enough, because the next
// write is built from it. -1 for "never".
struct Readback {
    int agreedAt = -1;
    int departedAt = -1;
    [[nodiscard]] bool held() const { return agreedAt >= 0 && departedAt < 0; }
};

inline Readback readbackOf(const std::vector<int>& samples, int written)
{
    Readback r;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (r.agreedAt < 0) {
            if (samples[i] == written)
                r.agreedAt = static_cast<int>(i);
        } else if (samples[i] != written) {
            r.departedAt = static_cast<int>(i);
            break;
        }
    }
    return r;
}

// ---- coupled-control convergence ----

struct TimedSample {
    int ms = 0;     // since the write
    int value = 0;
};

// How long a coupled control may take to show what the radio did to it. The
// IC-7300MK2 answers a read queued 60 ms behind the write in ~0.2 s, and polls
// its front end every 3 s; 0.5 s sits between them. A poll can land early, so
// one transition proves little.
inline constexpr int kCoupledSettleBudgetMs = 500;

// When a control coupled to the one written reached the value it finally held:
// the time of the first sample from which every later sample agrees with the
// last. -1 for no samples. A radio that changes the other control without
// reporting it converges at the next periodic poll; a read after the write
// converges in a round trip.
inline int settledAtMs(const std::vector<TimedSample>& samples)
{
    if (samples.empty())
        return -1;
    const int last = samples.back().value;
    int settled = samples.back().ms;
    for (std::size_t i = samples.size(); i-- > 0;) {
        if (samples[i].value != last)
            break;
        settled = samples[i].ms;
    }
    return settled;
}

// ---- squelch gate ----

// A gate is closed when audio that was audible with it open drops this far.
// Far inside the measured gap: an Icom closes to digital silence, about
// -200 dBFS against -17 dBFS open.
inline constexpr double kGateClosedDropDb = 20.0;

inline bool gateClosed(double openDb, double sampleDb)
{
    return sampleDb < openDb - kGateClosedDropDb;
}

// How far the SQL line may sit from the carrier the radio's gate closed on.
// The MK2's measured record fits within 1.6 dB below S9; Flex's scale missed the
// same gates by 7-10 dB at low levels (#6180). Above S9 the MK2 sits 6-10 dB
// under its own record, so a strong carrier is reported, not trusted.
inline constexpr double kSquelchLineToleranceDb = 6.0;

// S9 on HF, 50 µV into 50 Ω. Above it the MK2's measured line and Flex's
// -160 + level miss the gate by similar amounts, so a carrier there cannot
// tell a right scale from a wrong one.
inline constexpr double kS9Dbm = -73.0;

// The lowest level in [lo, hi] at which closedAt() is true, assuming the gate is
// monotonic in level; -1 when it is still open at hi. closedAt is a live
// measurement, called once per probe.
template <typename ClosedAt>
int lowestClosedLevel(int lo, int hi, ClosedAt&& closedAt)
{
    if (lo > hi || !closedAt(hi))
        return -1;
    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;
        if (closedAt(mid))
            hi = mid;
        else
            lo = mid + 1;
    }
    return lo;
}

// One gate probe, approached from a gate heard closed. A squelch that was open
// can hold its audio for a tail after the level rises past the signal (WDSP's
// amsq: up to 1.5 s), so a probe that follows an open one hears the tail and
// reads open at a level that is closed. Setting `topLevel` and listening until
// the audio stops first makes every probe read the same gate whatever came
// before it. closedOver(ms) listens for ms and says whether the gate was shut.
struct GateProbeTiming {
    int settleMs = 900;
    int listenMs = 700;
    int closePollMs = 200;
    int closeMaxMs = 4000;
};

struct GateProbe {
    bool closed = false;
    // False when the gate never shut at topLevel within closeMaxMs, so this
    // probe could follow an open gate.
    bool fromClosed = true;
};

template <typename SetLevel, typename Wait, typename ClosedOver>
GateProbe probeFromClosedGate(int level, int topLevel, const GateProbeTiming& t,
                              SetLevel&& setLevel, Wait&& wait, ClosedOver&& closedOver)
{
    GateProbe r;
    if (level < topLevel) {
        setLevel(topLevel);
        r.fromClosed = false;
        for (int waited = 0; waited < t.closeMaxMs; waited += t.closePollMs) {
            if (closedOver(t.closePollMs)) {
                r.fromClosed = true;
                break;
            }
        }
    }
    setLevel(level);
    wait(t.settleMs);
    r.closed = closedOver(t.listenMs);
    return r;
}

// Strongest bin within +/- spanHz of targetHz, on a pan whose bins spread
// evenly over [lowHz, highHz). NaN when the window is off the pan or holds no
// finite bin. The bins are on the pan's own dBm axis, where the SQL line is drawn.
inline double panPeakNear(const std::vector<float>& bins, double lowHz, double highHz,
                          double targetHz, double spanHz)
{
    double best = std::nan("");
    if (bins.empty() || !(highHz > lowHz))
        return best;
    const double binHz = (highHz - lowHz) / static_cast<double>(bins.size());
    const auto toBin = [&](double hz) {
        return static_cast<long long>(std::floor((hz - lowHz) / binHz));
    };
    const long long first = std::max<long long>(0, toBin(targetHz - spanHz));
    const long long last = std::min<long long>(static_cast<long long>(bins.size()) - 1,
                                               toBin(targetHz + spanHz));
    for (long long i = first; i <= last; ++i) {
        const double v = bins[static_cast<std::size_t>(i)];
        if (std::isfinite(v) && !(v <= best))
            best = v;
    }
    return best;
}

// NaN when nothing finite is left.
inline double median(std::vector<double> values)
{
    values.erase(std::remove_if(values.begin(), values.end(),
                                [](double v) { return !std::isfinite(v); }),
                 values.end());
    if (values.empty())
        return std::nan("");
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    return n % 2 ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

// ---- receive sidebands ----

// How far the reference tone stands above everything else the mode delivered,
// in dB of rms against rms. Relative on purpose: an absolute floor reads a
// mode that runs quieter BY DESIGN as deaf. The HL2 runs DIGU/DIGL with AGC
// off (#5629), 29-41 dB below USB/LSB at the same tone-to-rest ratio, and an
// absolute floor of -55 dB would call DIGU "not recovered" at -75.7 dB while
// it carried the tone exactly as well as USB did.
//
// `tone` is tonePowerNear()'s figure, |sum x e^-jwn| / N, which is half a
// sinusoid's amplitude; its rms is therefore tone * sqrt(2). The background is
// what remains of the overall rms once that tone is taken out.
inline double toneAboveBackgroundDb(double tone, double overallRms)
{
    const double toneRms = tone * std::sqrt(2.0);
    const double rest2 = overallRms * overallRms - toneRms * toneRms;
    const double floorRms = 1e-12;   // db()'s own floor: a pure tone reads high, not inf
    return db(toneRms) - db(std::sqrt(std::max(rest2, floorRms * floorRms)));
}

// A mode recovered the reference when its tone stands no further than this
// below the rest of its audio. Measured on the HL2 (1.5 s, 48 kHz tap): a
// recovered WWV carrier sits at about 0 dB on two hosts, band noise alone at
// -28 to -31 dB (the strongest bin of the search span), and the opposite
// sideband at -38 to -59 dB. -15 dB is midway between recovered and noise.
inline constexpr double kRecoveredToneAboveBackgroundDb = -15.0;

inline bool toneRecovered(double tone, double overallRms)
{
    // Both energies must exceed db()'s floor; flooring silence on both sides
    // of the ratio would otherwise make it indistinguishable from a tone.
    return std::isfinite(tone) && tone > 1e-12
        && std::isfinite(overallRms) && overallRms > 1e-12
        && toneAboveBackgroundDb(tone, overallRms) > kRecoveredToneAboveBackgroundDb;
}

// What the four modes' recoveries say together. With the carrier ABOVE the
// dial (offset > 0) USB and DIGU should hear it and LSB and DIGL should not;
// below the dial, the reverse.
enum class RxSidebandPattern {
    NoneRecovered,    // no carrier, or no antenna: inconclusive, not a pass
    AllRecovered,     // the dial is probably not where the stage thinks
    PairsDisagree,    // USB vs DIGU, or LSB vs DIGL, differ: a per-mode fault
    Inverted,         // only the wrong pair recovered: a handedness inversion
    Expected,
};

inline RxSidebandPattern rxSidebandPattern(bool usb, bool lsb, bool digu, bool digl,
                                           bool carrierAboveDial)
{
    if (!usb && !lsb && !digu && !digl)
        return RxSidebandPattern::NoneRecovered;
    if (usb && lsb && digu && digl)
        return RxSidebandPattern::AllRecovered;
    if (usb != digu || lsb != digl)
        return RxSidebandPattern::PairsDisagree;
    // Each pair agrees and exactly one pair recovered.
    return usb == carrierAboveDial ? RxSidebandPattern::Expected
                                   : RxSidebandPattern::Inverted;
}

// ---- mode map ----

// How a mode that did not come back as written behaved when it was asked for
// again from a different, known mode. A refusal leaves the slice where it was;
// an alias lands on the same other spelling again. Readback alone cannot tell
// them apart, because the mode before an alias in the list is often its twin
// (CW before CWU, FM before NFM).
enum class ModeReadback { Retained, Alias, Refused, Unstable };

inline ModeReadback classifyModeReadback(bool firstReadbackIsRequested,
                                         bool reprobeKeptBaseline,
                                         bool reprobeMatchesFirstReadback)
{
    if (firstReadbackIsRequested) {
        return ModeReadback::Retained;
    }
    if (reprobeKeptBaseline) {
        return ModeReadback::Refused;
    }
    if (reprobeMatchesFirstReadback) {
        return ModeReadback::Alias;
    }
    return ModeReadback::Unstable;
}

// ---- tune proof: passband geometry, transitions, DATA separation, squelch ----

enum class PassbandGeometry {
    Valid,
    NonPositiveWidth,
    MissingCarrierStraddle,
    InvertedSideband,
    UnexpectedWidth,
};

inline std::string asciiUpper(std::string_view in)
{
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    return out;
}

inline bool isCarrierStraddlingMode(std::string_view mode)
{
    const std::string u = asciiUpper(mode);
    return u == "AM" || u == "SAM" || u == "AME" || u == "DAM"
        || u == "DSB" || u == "DRM"
        || u == "FM" || u == "NFM" || u == "FMN" || u == "DFM"
        || u == "WFM" || u == "WBFM";
}

inline PassbandGeometry classifyPassbandGeometry(std::string_view mode,
                                                 int lowHz, int highHz)
{
    const auto width = static_cast<long long>(highHz) - lowHz;
    if (width <= 0) {
        return PassbandGeometry::NonPositiveWidth;
    }
    const std::string u = asciiUpper(mode);
    if (isCarrierStraddlingMode(u)) {
        if (!(lowHz < 0 && highHz > 0)) {
            return PassbandGeometry::MissingCarrierStraddle;
        }
        if ((u == "WFM" || u == "WBFM") && width < 20000) {
            return PassbandGeometry::UnexpectedWidth;
        }
        if (width < 2500) {
            return PassbandGeometry::UnexpectedWidth;
        }
        return PassbandGeometry::Valid;
    }
    if (u == "USB" || u == "DIGU" || u == "FDV" || u == "FDVU" || u == "NT") {
        // Wide SSB IF filters (e.g. 3.6 kHz centered at +1500 Hz -> -300..3300)
        // can extend slightly past 0 Hz while still centered strictly above the carrier.
        return (static_cast<long long>(lowHz) + highHz > 0 && highHz > 0)
            ? PassbandGeometry::Valid
            : PassbandGeometry::InvertedSideband;
    }
    if (u == "LSB" || u == "DIGL" || u == "FDVL") {
        return (static_cast<long long>(lowHz) + highHz < 0 && lowHz < 0)
            ? PassbandGeometry::Valid
            : PassbandGeometry::InvertedSideband;
    }
    if (u == "CW" || u == "CWU") {
        // Carrier-centered or upper-sideband BFO convention; strictly negative is inverted.
        return highHz <= 0 ? PassbandGeometry::InvertedSideband
                           : PassbandGeometry::Valid;
    }
    if (u == "CWL" || u == "CWR") {
        // Carrier-centered or lower-sideband BFO convention; strictly positive is inverted.
        return lowHz >= 0 ? PassbandGeometry::InvertedSideband
                          : PassbandGeometry::Valid;
    }
    return PassbandGeometry::Valid;
}

inline const char* passbandGeometryName(PassbandGeometry g)
{
    switch (g) {
    case PassbandGeometry::Valid:                  return "valid";
    case PassbandGeometry::NonPositiveWidth:       return "non-positive-width";
    case PassbandGeometry::MissingCarrierStraddle: return "missing-carrier-straddle";
    case PassbandGeometry::InvertedSideband:       return "inverted-sideband";
    case PassbandGeometry::UnexpectedWidth:        return "unexpected-width";
    }
    return "unknown";
}

enum class DataModeSeparation {
    Unobserved,
    Separated,
    VoiceHasData,
    DataMissingFlag,
    Identical,
};

inline DataModeSeparation classifyDataModePair(std::optional<int> voiceHwData,
                                               std::optional<int> dataHwData)
{
    if (!voiceHwData.has_value() || !dataHwData.has_value()) {
        return DataModeSeparation::Unobserved;
    }
    if (*voiceHwData == *dataHwData) {
        return DataModeSeparation::Identical;
    }
    if (*voiceHwData != 0) {
        return DataModeSeparation::VoiceHasData;
    }
    if (*dataHwData <= 0) {
        return DataModeSeparation::DataMissingFlag;
    }
    return DataModeSeparation::Separated;
}

inline const char* dataModeSeparationName(DataModeSeparation s)
{
    switch (s) {
    case DataModeSeparation::Unobserved:      return "unobserved";
    case DataModeSeparation::Separated:       return "separated";
    case DataModeSeparation::VoiceHasData:    return "voice-has-data";
    case DataModeSeparation::DataMissingFlag: return "data-missing-flag";
    case DataModeSeparation::Identical:       return "identical";
    }
    return "unknown";
}

enum class PassbandTransitionResult {
    Valid,
    DidNotWiden,
    DidNotFlipPolarity,
    DidNotStraddleCarrier,
    TargetInvalid,
};

inline PassbandTransitionResult classifyPassbandTransition(
    std::string_view toMode,
    int fromLowHz, int fromHighHz,
    int toLowHz, int toHighHz,
    bool expectWider,
    bool expectPolarityFlip,
    bool expectCarrierStraddle)
{
    if (classifyPassbandGeometry(toMode, toLowHz, toHighHz) != PassbandGeometry::Valid) {
        return PassbandTransitionResult::TargetInvalid;
    }
    if (expectWider && (static_cast<long long>(toHighHz) - toLowHz)
                       <= (static_cast<long long>(fromHighHz) - fromLowHz)) {
        return PassbandTransitionResult::DidNotWiden;
    }
    if (expectPolarityFlip) {
        const auto fromCenter = static_cast<long long>(fromLowHz) + fromHighHz;
        const auto toCenter = static_cast<long long>(toLowHz) + toHighHz;
        if (!((fromCenter > 0 && toCenter < 0) || (fromCenter < 0 && toCenter > 0))) {
            return PassbandTransitionResult::DidNotFlipPolarity;
        }
    }
    if (expectCarrierStraddle && !(toLowHz < 0 && toHighHz > 0)) {
        return PassbandTransitionResult::DidNotStraddleCarrier;
    }
    return PassbandTransitionResult::Valid;
}

enum class SquelchConsistency {
    Consistent,
    UnexpectedActivation,
    PolicyDisagreement,
};

// Evaluates whether leaving a data/CW mode into a voice mode kept squelch off
// when it started off, and whether the backend's squelch capability agrees with
// the mode's voice/data policy when mode-independent squelch is absent.
inline SquelchConsistency classifySquelchTransition(bool startedOff,
                                                    bool endedOn,
                                                    bool policyAgrees)
{
    if (startedOff && endedOn) {
        return SquelchConsistency::UnexpectedActivation;
    }
    if (!policyAgrees) {
        return SquelchConsistency::PolicyDisagreement;
    }
    return SquelchConsistency::Consistent;
}

}  // namespace AetherSDR::certmath
