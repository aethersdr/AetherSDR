#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "core/backends/icom/CivCodec.h"

namespace AetherSDR::icom {

struct CurvePoint {
    int raw = 0;
    double value = 0.0;
};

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

inline constexpr double kS9DbmHf  = -73.0;
inline constexpr double kS9DbmVhf = -93.0;
[[nodiscard]] double sMeterDbm(int raw, double s9Dbm);
[[nodiscard]] constexpr bool usesVhfSReference(std::uint64_t hz) noexcept
{
    return hz >= 30'000'000ULL;
}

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
    Always,
    RxOnly,
    TxOnly,
};

struct MeterSpec {
    MeterId id{};
    std::uint8_t sub = 0;
    std::string_view source;
    std::string_view name;
    std::string_view unit;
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
    Ic7610,
    Ic7760,
};

[[nodiscard]] std::span<const CurvePoint>
powerCurveForCalibration(MeterCalibration calibration);
[[nodiscard]] bool hasVoltageCalibration(MeterCalibration calibration) noexcept;
[[nodiscard]] bool hasCurrentCalibration(MeterCalibration calibration) noexcept;

[[nodiscard]] double meterValue(MeterId id, int raw, double s9Dbm,
                                MeterCalibration calibration = MeterCalibration::Ic705);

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

    void setLinkRttMs(int rttMs) noexcept;
    [[nodiscard]] int pollIntervalMs(MeterId id) const noexcept;

    // Icom's TX meters are polled one at a time. On the IC-705 and
    // IC-7300MK2 an isolated 0000 reply can arrive between real SWR/ALC
    // samples while keyed; publishing it makes the display fall toward its
    // rest position and then jump back on the next sample. Hold that isolated
    // minimum, but accept a sustained minimum so a real 1:1 SWR or zero ALC
    // remains radio-authoritative.
    [[nodiscard]] bool shouldPublish(MeterId id, int raw, std::int64_t nowMs,
                                     bool holdIsolatedMinimums);

    [[nodiscard]] std::vector<MeterId> due(std::int64_t nowMs);

    void markAnswered(MeterId id, std::int64_t nowMs);
    void markExpired(MeterId id, std::int64_t nowMs);
    void resetInFlight(MeterId id) noexcept;

    [[nodiscard]] std::int64_t lastReadingAtMs(MeterId id) const;

    void noteUserCommand(std::int64_t nowMs) noexcept { m_quietUntilMs = nowMs + kUserGuardMs; }
    void clearUserGuard() noexcept { m_quietUntilMs = 0; }

    void reset() noexcept;

    static constexpr int kUserGuardMs = 80;
    static constexpr int kInFlightTimeoutMs = 1500;
    static constexpr int kMinimumConfirmationMs = 200;
    static constexpr int kTxFastMinIntervalMs = 80;
    static constexpr int kTxFastMaxIntervalMs = 200;

private:
    // Only a backend supplying link metrics can synchronize these polls.
    // Independent deadlines keep healthy meters moving after a lost reply.
    [[nodiscard]] bool synchronizedTx() const noexcept
    {
        return m_transmitting && m_linkRttMs >= 0;
    }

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

}
