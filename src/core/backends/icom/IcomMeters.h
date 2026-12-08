#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "core/backends/icom/CivCodec.h"

// Icom metering. An Icom returns a meter only when polled, one at a time, over
// the same CI-V stream that carries tuning (5-30 ms per poll on WiFi). Two halves:
//   * CALIBRATION — raw 0..255 to real units: non-linear, per-model,
//     piecewise-linear between published breakpoints.
//   * SCHEDULING  — what to poll, how often, and when to yield to tuning.
// Qt-free; icom_meters_test drives both with a synthetic clock.

namespace AetherSDR::icom {

// ---------------------------------------------------------------------------
// Calibration
// ---------------------------------------------------------------------------

// One published breakpoint. These come from Icom's own CI-V Reference Guide
// where it gives them, and from Hamlib/flrig's measured tables where Icom only
// gives percentages.
struct CurvePoint {
    int raw = 0;
    double value = 0.0;
};

// Piecewise-linear interpolation between the published points, clamped at both
// ends; never a single endpoint fit. A straight line reads POWER as 6.7 W for
// 5 W and 1.0 W for 0.5 W, and the S-meter up to 2.76 dB off at S9. Both errors
// are zero at the endpoints, so tests must check interior points.
[[nodiscard]] double interpolateCurve(std::span<const CurvePoint> curve, int raw);

// The IC-705's published curves. Each is documented at its definition with the
// source it came from.
[[nodiscard]] std::span<const CurvePoint> powerCurveIc705();   // raw -> watts
[[nodiscard]] std::span<const CurvePoint> powerCurveIc9700(); // raw -> relative percent
[[nodiscard]] std::span<const CurvePoint> powerCurveIc7300Mk2(); // raw -> watts
[[nodiscard]] std::span<const CurvePoint> powerCurveIc7851(); // raw -> watts
// DERIVED watt estimate from a relative Po indication and the active RF deck's
// published rating. This is not a calibrated directional power measurement.
[[nodiscard]] double derivedPowerWatts(double relativePercent,
                                       double bandRatedWatts);
[[nodiscard]] std::span<const CurvePoint> swrCurve();          // raw -> SWR
[[nodiscard]] std::span<const CurvePoint> compCurve();         // raw -> dB
[[nodiscard]] std::span<const CurvePoint> vdCurve();           // raw -> volts
[[nodiscard]] std::span<const CurvePoint> vdCurveIc7851();     // raw -> volts
[[nodiscard]] std::span<const CurvePoint> idCurve();           // raw -> amps
[[nodiscard]] std::span<const CurvePoint> idCurveIc7851();     // raw -> amps
[[nodiscard]] std::span<const CurvePoint> alcCurve();          // raw -> percent
[[nodiscard]] std::span<const CurvePoint> alcCurveIc7851();    // raw -> percent

// S-meter, in dBm.
//
// The reference is BAND-DEPENDENT, not model-dependent: IARU Region 1 defines
// S9 as -73 dBm below 30 MHz and -93 dBm above it. A single -73 everywhere
// reports VHF signals 20 dB hot, which on a 2 m weak-signal band is the whole
// usable range.
//
// Icom publishes the raw breakpoints (0 = S0, 120 = S9, 241 = S9+60 dB); the
// dBm mapping is the IARU convention applied to them.
inline constexpr double kS9DbmHf  = -73.0;
inline constexpr double kS9DbmVhf = -93.0;
[[nodiscard]] double sMeterDbm(int raw, double s9Dbm);
// True when this frequency uses the VHF-and-above S9 reference.
[[nodiscard]] constexpr bool usesVhfSReference(std::uint64_t hz) noexcept
{
    return hz >= 30'000'000ULL;
}

// ---------------------------------------------------------------------------
// The meter set
// ---------------------------------------------------------------------------

enum class MeterId : std::uint8_t {
    SMeter,
    Power,
    Swr,
    Alc,
    Comp,
    Vd,
    Id,
    Overflow,
    CompositeSquelch,
};

inline constexpr std::uint8_t kCompositeSquelchSub = 0x05;

// When a meter is worth asking for at all.
enum class MeterWhen : std::uint8_t {
    Always,   // meaningful in both states
    RxOnly,   // asking while transmitting wastes a round trip
    TxOnly,   // and reads zero while receiving, which looks like a fault
};

struct MeterSpec {
    MeterId id{};
    std::uint8_t sub = 0;          // the 0x15 subcommand
    // MeterDef::source — "SLC" for receive, "TX" for transmit, "RAD" for the
    // radio itself. NOT cosmetic: consumers look a meter up by source AND name,
    // so a receive level published under "RAD" is invisible to everything that
    // wants "SLC:LEVEL", and radiocert reports it as never defined.
    std::string_view source;
    std::string_view name;         // MeterDef::name
    std::string_view unit;         // MeterDef::unit
    double low = 0.0;
    double high = 0.0;
    MeterWhen when = MeterWhen::Always;
    int intervalMs = 200;
    std::uint8_t cmd = cmd::kMeter;
};

[[nodiscard]] std::span<const MeterSpec> meterSpecs();
[[nodiscard]] std::span<const MeterSpec> allMeterSpecs();
[[nodiscard]] const MeterSpec* meterSpecFor(MeterId id);
[[nodiscard]] const MeterSpec* meterSpecForSub(std::uint8_t sub);
[[nodiscard]] const MeterSpec* meterSpecForCommand(std::uint8_t cmd, std::uint8_t sub);

enum class MeterCalibration : std::uint8_t {
    Uncalibrated,
    Ic705,
    Ic9700,
    Ic7300Mk2,
    Ic7851,
};

[[nodiscard]] std::span<const CurvePoint>
powerCurveForCalibration(MeterCalibration calibration);
[[nodiscard]] bool hasVoltageCalibration(MeterCalibration calibration) noexcept;
[[nodiscard]] bool hasCurrentCalibration(MeterCalibration calibration) noexcept;

// Convert a raw reading to the spec's unit. `s9Dbm` selects the S-meter
// reference and is ignored by every other meter.
[[nodiscard]] double meterValue(MeterId id, int raw, double s9Dbm,
                                MeterCalibration calibration = MeterCalibration::Ic705);

// ---------------------------------------------------------------------------
// The poll scheduler
// ---------------------------------------------------------------------------

// Decides which meters to poll, and when to stay quiet:
//   1. Poll only what is VISIBLE.
//   2. Respect the TX/RX split (SWR reads zero while receiving).
//   3. One request in flight per meter, or a slow link builds a backlog.
//   4. Yield to user commands so tuning never queues behind meter polls.
// Clock-injected rather than owning a QTimer, so the policy is unit-testable.
class MeterPoller {
public:
    static constexpr bool isTxTripletMeter(MeterId id) noexcept
    {
        return id == MeterId::Power || id == MeterId::Swr || id == MeterId::Alc;
    }

    // A meter nobody is looking at is not polled at all.
    void setVisible(MeterId id, bool visible);
    [[nodiscard]] bool isVisible(MeterId id) const;
    [[nodiscard]] bool isInFlight(MeterId id) const noexcept;

    void setTransmitting(bool tx) noexcept;
    [[nodiscard]] bool isTransmitting() const noexcept { return m_transmitting; }

    void setLinkRttMs(int rttMs) noexcept { m_linkRttMs = rttMs; }
    [[nodiscard]] int pollIntervalMs(MeterId id) const noexcept;

    // Icom's TX meters are polled one at a time. On the IC-705 and
    // IC-7300MK2 an isolated 0000 reply can arrive between real SWR/ALC
    // samples while keyed; publishing it makes the display fall toward its
    // rest position and then jump back on the next sample. Hold that isolated
    // minimum, but accept a sustained minimum so a real 1:1 SWR or zero ALC
    // remains radio-authoritative.
    [[nodiscard]] bool shouldPublish(MeterId id, int raw, std::int64_t nowMs,
                                     bool holdIsolatedMinimums);

    // Which meters should be requested now. Marks each returned meter in
    // flight, so it will not be returned again until markAnswered() or the
    // in-flight timeout.
    [[nodiscard]] std::vector<MeterId> due(std::int64_t nowMs);

    // A reply arrived. Clears the in-flight mark and starts the next interval.
    void markAnswered(MeterId id, std::int64_t nowMs);
    void markExpired(MeterId id, std::int64_t nowMs);
    void resetInFlight(MeterId id) noexcept;

    // WHEN a reply last arrived, or 0 if one never has. The poller already knows
    // this — markAnswered is called on every reading — and it is the one fact
    // that separates a meter that works from one that is merely defined. A
    // defined-but-never-fed meter renders as a real instrument reading a quiet
    // band, which is worse than a missing one.
    [[nodiscard]] std::int64_t lastReadingAtMs(MeterId id) const;

    // A user-initiated command just went out. Metering stays quiet for a short
    // guard so the command is not stuck behind a queue of polls.
    void noteUserCommand(std::int64_t nowMs) noexcept { m_quietUntilMs = nowMs + kUserGuardMs; }
    void clearUserGuard() noexcept { m_quietUntilMs = 0; }

    void reset() noexcept;

    // Long enough that a burst of tuning stays responsive, short enough that
    // meters do not visibly freeze while the operator turns the VFO.
    static constexpr int kUserGuardMs = 80;
    // A lost reply must eventually be re-asked or the meter dies silently.
    static constexpr int kInFlightTimeoutMs = 1500;
    // One complete 5 Hz TX-meter interval. The second consecutive minimum is
    // therefore accepted; only the between-sample placeholder is suppressed.
    static constexpr int kMinimumConfirmationMs = 200;
    static constexpr int kTxFastMinIntervalMs = 80;
    static constexpr int kTxFastMaxIntervalMs = 200;

private:
    struct State {
        bool visible = false;
        bool inFlight = false;
        std::int64_t nextDueMs = 0;
        std::int64_t sentAtMs = 0;
        std::int64_t answeredAtMs = 0;
        bool hasNonMinimumReading = false;
        std::int64_t minimumCandidateSinceMs = -1;
    };
    [[nodiscard]] State& stateFor(MeterId id);
    [[nodiscard]] const State& stateFor(MeterId id) const;
    [[nodiscard]] bool anyVisibleTripletInFlight() const noexcept;
    void syncTripletNextDue(std::int64_t nextDueMs) noexcept;
    void resetMinimumHolds() noexcept;

    static constexpr std::size_t kMeterCount = 9;
    std::array<State, kMeterCount> m_state{};
    bool m_transmitting = false;
    bool m_txTripletActive = false;
    std::int64_t m_txTripletStartedAtMs = 0;
    std::int64_t m_txTripletNextDueMs = 0;
    int m_lastPowerRaw = -1;
    int m_linkRttMs = -1;
    std::int64_t m_quietUntilMs = 0;
};

}  // namespace AetherSDR::icom
