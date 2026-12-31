#include "TxLinearitySafety.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR::txlin {
namespace {

// Advisory clearance between the occupied span and the allocation edge. Below
// this the run is still permitted — the products are inside the band — but the
// operator is told, because the tone estimates and the radio's own filtering
// both carry uncertainty and "just inside" is not a comfortable place to put a
// -30 dBc product.
constexpr double kBandEdgeWarnHz = 500.0;

std::string hzText(double hz)
{
    // Plain kHz with three decimals: this text goes into operator-facing
    // refusal messages, where a raw float in Hz is unreadable.
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f kHz", hz / 1000.0);
    return std::string(buf);
}

struct Span {
    double lowHz = 0.0;            // the tones
    double highHz = 0.0;
    double occupiedLowHz = 0.0;    // with their products
    double occupiedHighHz = 0.0;
};

Span spanOf(const RunRequest& request)
{
    const double lo = std::min(request.tone1Hz, request.tone2Hz);
    const double hi = std::max(request.tone1Hz, request.tone2Hz);
    // Order N reaches ((N-1)/2) tone spacings beyond each tone.
    const double reach = (hi - lo) * double(std::max(1, (request.maxOrder - 1) / 2));
    return {lo, hi, lo - reach, hi + reach};
}

const AllocationRange* allocationOf(const RunRequest& request, const Span& span)
{
    const auto it = std::find_if(request.allocations.begin(), request.allocations.end(),
                                 [&](const AllocationRange& r) {
                                     return span.lowHz >= r.lowHz && span.highHz <= r.highHz;
                                 });
    return it == request.allocations.end() ? nullptr : &*it;
}

}  // namespace

std::string abortReasonText(AbortReason reason)
{
    switch (reason) {
    case AbortReason::None:             return "";
    case AbortReason::TransmitTimeout:  return "Time limit reached";
    case AbortReason::HighSwr:          return "SWR too high";
    case AbortReason::PaOverTemp:       return "PA too hot";
    case AbortReason::LowSupplyVoltage: return "Supply voltage too low";
    case AbortReason::TelemetryStale:   return "Power and SWR meters stopped";
    case AbortReason::CaptureLost:      return "Feedback stopped";
    case AbortReason::FeedbackSilent:
        return "Only zeros from this input while transmitting";
    case AbortReason::VitalsLost:
        return "PA temperature or supply voltage stopped reporting";
    case AbortReason::ConditionsChanged:
        return "Frequency, mode, slice or antenna changed";
    case AbortReason::TransmitEnded:    return "Transmission ended early";
    case AbortReason::OperatorStop:     return "Stopped";
    }
    return "";
}

bool TxLinearitySafety::setLimits(const SafetyLimits& limits, bool allowOverride)
{
    if (!allowOverride) {
        if (limits.maxTransmitMs > m_limits.maxTransmitMs) {
            return false;
        }
        if (limits.maxSwr > m_limits.maxSwr || limits.maxPaTempC > m_limits.maxPaTempC) {
            return false;
        }
        if (limits.minSupplyVolts < m_limits.minSupplyVolts) {
            return false;
        }
    }
    m_limits = limits;
    // A zero or negative timeout would mean "no timeout", which is the one
    // configuration that must not exist.
    m_limits.maxTransmitMs = std::max(1, m_limits.maxTransmitMs);
    return true;
}

std::vector<std::string> bandEdgeWarnings(const RunRequest& request)
{
    std::vector<std::string> out;
    const Span span = spanOf(request);
    const AllocationRange* const it = allocationOf(request, span);
    if (!it) {
        return out;
    }
    if (span.occupiedLowHz < it->lowHz) {
        out.push_back(
            "Order-" + std::to_string(request.maxOrder) + " products reach "
            + hzText(span.occupiedLowHz) + ", below the band edge at " + hzText(it->lowHz));
    } else if (span.occupiedLowHz - it->lowHz < kBandEdgeWarnHz) {
        out.push_back("Occupied bandwidth comes within "
                               + hzText(span.occupiedLowHz - it->lowHz)
                               + " of the lower band edge");
    }
    if (span.occupiedHighHz > it->highHz) {
        out.push_back(
            "Order-" + std::to_string(request.maxOrder) + " products reach "
            + hzText(span.occupiedHighHz) + ", above the band edge at " + hzText(it->highHz));
    } else if (it->highHz - span.occupiedHighHz < kBandEdgeWarnHz) {
        out.push_back("Occupied bandwidth comes within "
                               + hzText(it->highHz - span.occupiedHighHz)
                               + " of the upper band edge");
    }
    return out;
}

PreflightResult TxLinearitySafety::preflight(const RunRequest& request) const
{
    PreflightResult out;

    const Span span = spanOf(request);
    out.occupiedLowHz = span.occupiedLowHz;
    out.occupiedHighHz = span.occupiedHighHz;

    if (m_running) {
        out.verdict = PreflightVerdict::AlreadyRunning;
        out.message = "A measurement is already running";
        return out;
    }
    if (span.highHz <= span.lowHz) {
        out.verdict = PreflightVerdict::InvalidToneSpacing;
        out.message = "The two test tones must be at different frequencies";
        return out;
    }
    if (!request.captureReady) {
        out.verdict = PreflightVerdict::NoCaptureSource;
        out.message = "No TX capture source is running";
        return out;
    }
    if (!m_dummyLoadConfirmed) {
        out.verdict = PreflightVerdict::NoDummyLoadConfirmation;
        out.message = "Confirm a dummy load or a verified-clear frequency before transmitting";
        return out;
    }
    // ── Band plan ───────────────────────────────────────────────────────────
    //
    // The TONES must sit inside one allocation: a test that puts a carrier
    // outside the licensed service's allocation is not a measurement, it is an
    // out-of-band emission. The PRODUCTS crossing an edge is a warning rather
    // than a refusal — they are real emissions and the operator must know, but
    // they are also 30+ dB down and the radio's own TX filtering acts on them,
    // so refusing outright would block legitimate near-edge measurements that
    // are the very ones worth making.
    //
    // An empty allocation list means the band plan has not loaded. Fail closed:
    // no data is not permission.
    if (!allocationOf(request, span)) {
        out.verdict = PreflightVerdict::OutsideAllocation;
        out.message = request.allocations.empty()
                          ? "No band plan is loaded, so the test frequency cannot be verified"
                          : ("Test tones at " + hzText(span.lowHz) + " to " + hzText(span.highHz)
                             + " are outside the licensed amateur allocation");
        return out;
    }
    if (const AbortReason unsafe = unsafeVitals(request.vitals); unsafe != AbortReason::None) {
        out.verdict = PreflightVerdict::UnsafeVitals;
        out.message = abortReasonText(unsafe);
        return out;
    }

    out.warnings = bandEdgeWarnings(request);
    out.verdict = PreflightVerdict::Ok;
    return out;
}

void TxLinearitySafety::noteRunStarted(std::int64_t nowMs, const TxTelemetry& atStart)
{
    m_needPaTemp = atStart.paTempC.has_value();
    m_needSupply = atStart.supplyVolts.has_value();
    m_running = true;
    m_runStartedMs = nowMs;
}

void TxLinearitySafety::noteRunStopped()
{
    m_running = false;
    // Single-use confirmation. The next run asks again — see the header.
    m_dummyLoadConfirmed = false;
}

AbortReason TxLinearitySafety::unsafeVitals(const TxTelemetry& telemetry) const
{
    if (telemetry.paTempC.has_value() && *telemetry.paTempC > m_limits.maxPaTempC) {
        return AbortReason::PaOverTemp;
    }
    if (telemetry.supplyVolts.has_value() && *telemetry.supplyVolts < m_limits.minSupplyVolts) {
        return AbortReason::LowSupplyVoltage;
    }
    return AbortReason::None;
}

AbortReason TxLinearitySafety::evaluate(std::int64_t nowMs,
                                        const TxTelemetry& telemetry,
                                        std::int64_t lastTelemetryMs) const
{
    if (!m_running) {
        return AbortReason::None;
    }

    // The timeout is checked first and unconditionally. Every other interlock
    // depends on data arriving; this one does not, which is precisely why it is
    // the backstop.
    if (transmitElapsedMs(nowMs) >= std::int64_t(m_limits.maxTransmitMs)) {
        return AbortReason::TransmitTimeout;
    }

    if (nowMs - lastTelemetryMs > std::int64_t(m_limits.telemetryMaxAgeMs)) {
        return AbortReason::TelemetryStale;
    }

    // SWR is only meaningful with real forward power behind it — a reflected
    // reading taken against a near-zero forward reading is a ratio of two noise
    // samples, and tripping on it would abort every run during key-up. This
    // mirrors MeterModel's own kMinForwardWattsForSwr gate.
    if (telemetry.swr.has_value()
        && (!telemetry.forwardWatts.has_value() || *telemetry.forwardWatts > 0.5)
        && *telemetry.swr > m_limits.maxSwr) {
        return AbortReason::HighSwr;
    }
    if (const AbortReason unsafe = unsafeVitals(telemetry); unsafe != AbortReason::None) {
        return unsafe;
    }
    if ((m_needPaTemp && !telemetry.paTempC) || (m_needSupply && !telemetry.supplyVolts)) {
        return AbortReason::VitalsLost;
    }
    return AbortReason::None;
}

std::int64_t TxLinearitySafety::transmitElapsedMs(std::int64_t nowMs) const
{
    return m_running ? std::max<std::int64_t>(0, nowMs - m_runStartedMs) : 0;
}

}  // namespace AetherSDR::txlin
