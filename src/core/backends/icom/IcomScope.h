#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/backends/icom/CivCodec.h"

namespace AetherSDR::icom {

inline constexpr int kScopePointsIc705 = 475;
inline constexpr int kScopeMaxAmplitude = 160;

struct ScopeGeometry {
    int points       = kScopePointsIc705;
    int maxAmplitude = kScopeMaxAmplitude;
    int divisionsLan = 1;
    int divisionsUsb = 11;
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
    double spanDb = 80.0;
    double referenceDb = 0.0;
    bool measured = false;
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
    explicit ScopeDecoder(ScopeGeometry geom = {}) : m_geom(geom) {}

    [[nodiscard]] std::optional<ScopeFrame> feed(const CivFrame& frame);

    void reset() noexcept;
    [[nodiscard]] const ScopeGeometry& geometry() const noexcept { return m_geom; }
    [[nodiscard]] const std::optional<Rejection>& rejection() const noexcept { return m_rejection; }

private:
    std::optional<Rejection> m_rejection;
    ScopeGeometry m_geom;
    ScopeFrame m_partial;
    bool m_assembling = false;
    int  m_expectedDivision = 0;
    int  m_totalDivisions = 0;
};

[[nodiscard]] int spanForBandwidthHz(int totalBandwidthHz) noexcept;
[[nodiscard]] int bandwidthForSpanHz(int spanHz) noexcept;

[[nodiscard]] std::vector<int> availableBandwidthsHz();

}
