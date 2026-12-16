#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/backends/icom/CivCodec.h"

namespace AetherSDR::icom {

inline constexpr int kScopePointsIc705 = 475;
inline constexpr int kScopeMaxAmplitude = 160;   // the published data range, 0..160
inline constexpr double kScopeDbPerUnitIc705 = 0.5;
inline constexpr double kScopeSpanDbIc705 = kScopeMaxAmplitude * kScopeDbPerUnitIc705;

inline constexpr int kScopePointsIc7851 = 689;
inline constexpr int kScopeMaxAmplitudeIc7851 = 200;
inline constexpr int kScopeDivisionsUsbIc7851 = 15;
inline constexpr double kScopeDbPerUnitIc7851 = 0.72;
inline constexpr double kScopeSpanDbIc7851 = kScopeMaxAmplitudeIc7851 * kScopeDbPerUnitIc7851;

struct ScopeGeometry {
    int points       = kScopePointsIc705;
    int maxAmplitude = kScopeMaxAmplitude;
    int divisionsLan = 1;
    int divisionsUsb = 11;

    [[nodiscard]] static constexpr ScopeGeometry ic705() noexcept
    {
        return {kScopePointsIc705, kScopeMaxAmplitude, 1, 11};
    }

    [[nodiscard]] static constexpr ScopeGeometry ic7851() noexcept
    {
        return {kScopePointsIc7851, kScopeMaxAmplitudeIc7851, 1, kScopeDivisionsUsbIc7851};
    }
};

enum class ScopeMode : std::uint8_t {
    Centre = 0x00,
    Fixed  = 0x01,
    ScrollC = 0x02,
    ScrollF = 0x03,
};

constexpr bool scopeModeHoldsView(ScopeMode mode)
{
    return mode == ScopeMode::ScrollF || mode == ScopeMode::Fixed;
}

struct ScopeFrame {
    ScopeMode mode = ScopeMode::Centre;
    std::uint8_t selector = 0;
    std::int64_t startHz = 0;
    std::int64_t endHz   = 0;
    bool outOfRange = false;
    std::vector<std::uint8_t> raw;

    [[nodiscard]] std::int64_t centreHz() const noexcept { return (startHz + endHz) / 2; }
    [[nodiscard]] std::int64_t bandwidthHz() const noexcept
    {
        return endHz > startHz ? endHz - startHz : 0;
    }
};

struct ScopeCalibration {
    double floorDbm = -140.0;
    // Display value maxAmplitude maps to floorDbm + spanDb.
    double spanDb = kScopeSpanDbIc705;
    // The radio's own reference level (0x27 0x19), in dB. Shifts the whole
    // trace; read it back rather than assuming zero, because the operator can
    // change it from the front panel and we would otherwise track 20 dB out.
    double referenceDb = 0.0;
    bool measured = false;

    [[nodiscard]] static constexpr ScopeCalibration forGeometry(const ScopeGeometry& geom) noexcept
    {
        ScopeCalibration cal;
        if (geom.points == kScopePointsIc7851 && geom.maxAmplitude == kScopeMaxAmplitudeIc7851) {
            cal.spanDb = kScopeSpanDbIc7851;
        }
        return cal;
    }
};

[[nodiscard]] std::vector<float> toDbm(const ScopeFrame& frame, const ScopeGeometry& geom,
                                        const ScopeCalibration& cal);

[[nodiscard]] std::vector<float> remapToWindow(const std::vector<float>& dbm,
                                               std::int64_t srcStartHz, std::int64_t srcEndHz,
                                               std::int64_t dstStartHz, std::int64_t dstEndHz,
                                               float fillDbm);

[[nodiscard]] std::optional<double> scopeFollowCentre(double lowerHz, double upperHz,
                                                      double previousHz, double hz,
                                                      double zoneFraction,
                                                      double insetFraction);
[[nodiscard]] double scopeCentreHoldingVfo(double requestedHz, double widthHz, double vfoHz,
                                           double marginHz);

class ScopeDecoder {
public:
    struct Rejection {
        enum class Kind { Size, Mode } kind;
        std::size_t expected;
        std::size_t received;
    };
    ScopeDecoder() = default;
    explicit ScopeDecoder(ScopeGeometry geom)
        : m_geom(geom)
        , m_geometryLocked(geom.points > 0)
    {}

    [[nodiscard]] std::optional<ScopeFrame> feed(const CivFrame& frame);

    void reset() noexcept;
    void setGeometry(ScopeGeometry geom) noexcept;
    [[nodiscard]] const ScopeGeometry& geometry() const noexcept { return m_geom; }
    [[nodiscard]] bool geometryLocked() const noexcept { return m_geometryLocked; }
    // Diagnostic for the most recent feed; absent for incomplete/ignored frames.
    [[nodiscard]] const std::optional<Rejection>& rejection() const noexcept { return m_rejection; }

private:
    std::optional<Rejection> m_rejection;
    ScopeGeometry m_geom;
    bool m_geometryLocked = false;
    ScopeFrame m_partial;
    bool m_assembling = false;
    int  m_expectedDivision = 0;
    int  m_totalDivisions = 0;
};

[[nodiscard]] int spanForBandwidthHz(int totalBandwidthHz) noexcept;
[[nodiscard]] int bandwidthForSpanHz(int spanHz) noexcept;

[[nodiscard]] std::vector<int> availableBandwidthsHz();

}
