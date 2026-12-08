#include "core/backends/icom/IcomScope.h"

#include <algorithm>

namespace AetherSDR::icom {
namespace {

// Offsets inside a 0x27 0x00 frame's data (i.e. after cmd + subcommand).
//
//   data[0]      scope selector: 00 MAIN / 01 SUB on receiver-addressed models
//   data[1]      division index, BCD 01..11
//   data[2]      division maximum, BCD — 01 over WLAN, 11 over USB
// then, ONLY when the division index is 1:
//   data[3]      mode: 00 centre, 01 fixed, 02 SCROLL-C, 03 SCROLL-F
//   data[4..8]   frequency A — centre (centre mode) or lower edge (fixed)
//   data[9..13]  frequency B — span   (centre mode) or upper edge (fixed)
//   data[14]     out-of-range flag
//   data[15..]   waveform, when this frame is also the LAST division (WLAN)
// and for every division after the first:
//   data[3..]    waveform
constexpr std::size_t kOffSelector   = 0;
constexpr std::size_t kOffDivision   = 1;
constexpr std::size_t kOffDivisionMax = 2;
constexpr std::size_t kOffMode       = 3;
constexpr std::size_t kOffFreqA      = 4;
constexpr std::size_t kOffContinuation = 3;

// Header size of a first-division frame, up to and including the out-of-range
// byte. Parameterised on the frequency width because the IC-905 uses 6-byte
// frequencies above 10 GHz and would otherwise silently misalign by two.
constexpr std::size_t firstDivisionHeader(std::size_t freqBytes)
{
    return kOffMode + 1 + freqBytes * 2 + 1;
}

std::optional<ScopeGeometry> canonicalGeometryForPoints(std::size_t points) noexcept
{
    if (points == static_cast<std::size_t>(kScopePointsIc705)) {
        return ScopeGeometry::ic705();
    }
    if (points == static_cast<std::size_t>(kScopePointsIc7851)) {
        return ScopeGeometry::ic7851();
    }
    return std::nullopt;
}

}  // namespace

std::optional<ScopeFrame> ScopeDecoder::feed(const CivFrame& frame)
{
    m_rejection.reset();
    if (frame.cmd != cmd::kScope || !frame.hasSub || frame.sub != scope::kWaveData)
        return std::nullopt;
    if (frame.data.size() <= kOffDivisionMax)
        return std::nullopt;

    // Both counters are BCD on the wire, so division 11 arrives as 0x11 rather
    // than 0x0b. Reading them as plain bytes works for 1..9 and then quietly
    // breaks at 10 — which over WLAN never happens, so it would ship.
    const int division    = decodeBcdByte(frame.data[kOffDivision]);
    const int divisionMax = decodeBcdByte(frame.data[kOffDivisionMax]);
    const int maxDivisions = m_geometryLocked
        ? m_geom.divisionsUsb
        : std::max(m_geom.divisionsUsb, kScopeDivisionsUsbIc7851);
    const int maxPoints = m_geometryLocked
        ? m_geom.points
        : std::max(m_geom.points, kScopePointsIc7851);
    if (frame.data[0] > 1 || (frame.data[1] & 0x0f) > 9 || (frame.data[1] >> 4) > 9
        || (frame.data[2] & 0x0f) > 9 || (frame.data[2] >> 4) > 9
        || division < 1 || divisionMax < 1 || division > divisionMax
        || divisionMax > maxDivisions || m_geom.points <= 0 || m_geom.points > 4096) {
        reset();
        return std::nullopt;
    }

    const std::size_t freqBytes = kFreqBytes;

    if (division == 1) {
        // A first division restarts assembly unconditionally. If a previous
        // sweep was left half-assembled by packet loss, this is where it gets
        // discarded — keeping it would splice two sweeps into one trace.
        reset();
        m_partial.selector = frame.data[kOffSelector];
        m_expectedDivision = 1;
        m_totalDivisions = divisionMax;

        if (frame.data.size() <= kOffMode)
            return std::nullopt;

        const std::uint8_t modeByte = frame.data[kOffMode];
        if (modeByte > static_cast<std::uint8_t>(ScopeMode::ScrollF)) {
            m_rejection = Rejection{Rejection::Kind::Mode,
                static_cast<std::size_t>(ScopeMode::ScrollF), modeByte};
            return std::nullopt;
        }
        m_partial.mode = static_cast<ScopeMode>(modeByte);

        const std::size_t header = firstDivisionHeader(freqBytes);
        if (frame.data.size() < header)
            return std::nullopt;

        // SIGNED, because a lower edge genuinely can be negative — the
        // IC-7300MK2 flags it with 0xF in the 1 GHz nibble when a wide span
        // sits near the bottom of the tuning range. The strict unsigned decode
        // would reject the byte and drop the entire sweep, so the panadapter
        // would go black at exactly the setting that produces it.
        const auto a = decodeFreqSigned(
            std::span<const std::uint8_t>(frame.data).subspan(kOffFreqA, freqBytes));
        const auto b = decodeFreqSigned(
            std::span<const std::uint8_t>(frame.data).subspan(kOffFreqA + freqBytes, freqBytes));
        if (!a || !b)
            return std::nullopt;

        if (m_partial.mode == ScopeMode::Centre) {
            // Centre mode reports CENTRE and SPAN, and Icom's span is a
            // HALF-WIDTH — the front panel reads "±100k" and the display covers
            // 200 kHz. So the edges are centre ∓ span, not centre ∓ span/2.
            m_partial.startHz = *a - *b;
            m_partial.endHz   = *a + *b;
        } else {
            // Fixed (and both scroll modes) report the edges directly.
            m_partial.startHz = *a;
            m_partial.endHz   = *b;
        }

        if (m_partial.endHz <= m_partial.startHz || frame.data[header - 1] > 1) {
            return std::nullopt;
        }
        m_assembling = true;
        m_partial.outOfRange = frame.data[header - 1] != 0x00;
        if (m_partial.outOfRange) {
            if (frame.data.size() != header) {
                m_assembling = false;
                m_rejection = Rejection{Rejection::Kind::Size, 0, frame.data.size() - header};
                return std::nullopt;
            }
            // The radio omits the waveform entirely when out of range, so there
            // is nothing to accumulate. Emit a floor-filled sweep immediately:
            // a waterfall that stops scrolling reads as a hung application,
            // while one that goes flat reads as "nothing here", which is what
            // the radio is actually saying.
            m_partial.raw.assign(static_cast<std::size_t>(m_geom.points), 0);
            m_assembling = false;
            return m_partial;
        }

        if (frame.data.size() > header)
            m_partial.raw.insert(m_partial.raw.end(), frame.data.begin() + header,
                                 frame.data.end());

        if (division == divisionMax) {
            // The WLAN case: one frame, whole sweep. This is the path the
            // IC-705 backend runs, and it is why the multi-division machinery
            // below never executes over WiFi.
            m_assembling = false;
            if (m_partial.raw.size() != static_cast<std::size_t>(m_geom.points)) {
                if (!m_geometryLocked) {
                    if (const auto adopted = canonicalGeometryForPoints(m_partial.raw.size())) {
                        m_geom = *adopted;
                        return m_partial;
                    }
                }
                m_rejection = Rejection{Rejection::Kind::Size,
                    static_cast<std::size_t>(m_geom.points), m_partial.raw.size()};
                return std::nullopt;
            }
            return m_partial;
        }
        return std::nullopt;
    }

    // Continuation divisions (USB transport only).
    if (!m_assembling)
        return std::nullopt;   // mid-sweep frame with no first division — dropped
    if (division != m_expectedDivision + 1 || divisionMax != m_totalDivisions
        || frame.data[kOffSelector] != m_partial.selector) {
        // A gap means the sweep is unrecoverable: the waveform is positional and
        // there is no per-division index inside the payload to re-align against.
        // Abandon rather than concatenating a shifted trace.
        m_assembling = false;
        return std::nullopt;
    }
    m_expectedDivision = division;

    if (m_partial.raw.size() + frame.data.size() - kOffContinuation
        > static_cast<std::size_t>(maxPoints)) {
        const std::size_t received = m_partial.raw.size() + frame.data.size() - kOffContinuation;
        reset();
        m_rejection = Rejection{Rejection::Kind::Size,
            static_cast<std::size_t>(m_geom.points), received};
        return std::nullopt;
    }
    if (frame.data.size() > kOffContinuation)
        m_partial.raw.insert(m_partial.raw.end(), frame.data.begin() + kOffContinuation,
                             frame.data.end());

    if (division == divisionMax) {
        m_assembling = false;
        if (m_partial.raw.size() != static_cast<std::size_t>(m_geom.points)) {
            if (!m_geometryLocked) {
                if (const auto adopted = canonicalGeometryForPoints(m_partial.raw.size())) {
                    m_geom = *adopted;
                    return m_partial;
                }
            }
            m_rejection = Rejection{Rejection::Kind::Size,
                static_cast<std::size_t>(m_geom.points), m_partial.raw.size()};
            return std::nullopt;
        }
        return m_partial;
    }
    return std::nullopt;
}

void ScopeDecoder::setGeometry(ScopeGeometry geom) noexcept
{
    m_geom = geom;
    m_geometryLocked = geom.points > 0;
    reset();
}

void ScopeDecoder::reset() noexcept
{
    m_rejection.reset();
    m_partial = ScopeFrame{};
    m_assembling = false;
    m_expectedDivision = 0;
    m_totalDivisions = 0;
}

std::vector<float> toDbm(const ScopeFrame& frame, const ScopeGeometry& geom,
                         const ScopeCalibration& cal)
{
    std::vector<float> out(frame.raw.size());
    const double denom = geom.maxAmplitude > 0 ? static_cast<double>(geom.maxAmplitude) : 1.0;
    for (std::size_t i = 0; i < frame.raw.size(); ++i) {
        // Clamp rather than trust: the published range is 0..160 but the field
        // is a full byte, and a value above the range would otherwise project
        // above the top of the scale and drag the waterfall's auto-contrast
        // with it.
        const double v = std::min<double>(frame.raw[i], denom);
        out[i] = static_cast<float>(cal.floorDbm + (v / denom) * cal.spanDb - cal.referenceDb);
    }
    return out;
}

int spanForBandwidthHz(int totalBandwidthHz) noexcept
{
    return nearestScopeSpanHz(totalBandwidthHz / 2);
}

int bandwidthForSpanHz(int spanHz) noexcept
{
    return spanHz * 2;
}

std::vector<int> availableBandwidthsHz()
{
    std::vector<int> out;
    out.reserve(kScopeSpansHz.size());
    for (int s : kScopeSpansHz)
        out.push_back(bandwidthForSpanHz(s));
    return out;
}

std::vector<float> remapToWindow(const std::vector<float>& dbm,
                                 std::int64_t srcStartHz, std::int64_t srcEndHz,
                                 std::int64_t dstStartHz, std::int64_t dstEndHz,
                                 float fillDbm)
{
    const std::size_t n = dbm.size();
    std::vector<float> out(n, fillDbm);
    if (n == 0 || srcEndHz <= srcStartHz || dstEndHz <= dstStartHz) {
        return out;
    }
    const double srcWidth = static_cast<double>(srcEndHz - srcStartHz);
    const double dstWidth = static_cast<double>(dstEndHz - dstStartHz);
    const double points = static_cast<double>(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double hz = static_cast<double>(dstStartHz)
            + (static_cast<double>(i) + 0.5) * dstWidth / points;
        const double pos = (hz - static_cast<double>(srcStartHz)) / srcWidth * points;
        if (pos < 0.0 || pos >= points) {
            continue;
        }
        out[i] = dbm[static_cast<std::size_t>(pos)];
    }
    return out;
}

std::optional<double> scopeFollowCentre(double lowerHz, double upperHz, double previousHz,
                                        double hz, double zoneFraction, double insetFraction)
{
    const double width = upperHz - lowerHz;
    if (!(width > 0.0)) {
        return std::nullopt;
    }
    const double zone = width * zoneFraction;
    const double inset = width * insetFraction;
    if (hz > upperHz + width || hz < lowerHz - width) {
        return hz;
    }
    const bool rising = previousHz <= 0.0 || hz > previousHz;
    if (hz > upperHz - zone && (hz > upperHz || rising)) {
        return hz + inset - width / 2.0;
    }
    const bool falling = previousHz <= 0.0 || hz < previousHz;
    if (hz < lowerHz + zone && (hz < lowerHz || falling)) {
        return hz - inset + width / 2.0;
    }
    return std::nullopt;
}

double scopeCentreHoldingVfo(double requestedHz, double widthHz, double vfoHz, double marginHz)
{
    const double lowest = vfoHz + marginHz - widthHz / 2.0;
    const double highest = vfoHz - marginHz + widthHz / 2.0;
    if (lowest > highest) {
        return vfoHz;
    }
    return std::clamp(requestedHz, lowest, highest);
}

}  // namespace AetherSDR::icom
