#include "core/terrain/TerrainAntennaModel.h"

#include "core/terrain/TerrainWireAntennas.h"
#include "core/terrain/TerrainWireSolver.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <optional>
#include <span>
#include <utility>

// Lengths here are in wavelengths, currents are peak values and time runs as
// exp(+jwt), as in TerrainFullWave.

namespace AetherSDR {
namespace {

using Complex = std::complex<double>;

constexpr double kPi = std::numbers::pi;
constexpr double kK = 2.0 * kPi;
constexpr double kFreeSpaceOhms = 376.730313668;
constexpr double kHalfWaveOhms = 73.08;
// A typical figure for aluminum tubing.
constexpr double kElementLossOhms = 0.35;
constexpr double kQuarterWave = 0.25;
constexpr double kLightFtMhz = 983.5712;
// Lower than this the ground integral no longer settles, and neither would a
// real antenna's tuning.
constexpr double kLowestHeight = 0.01;
// The reflected field of a pair this far from its image moves the impedance by
// about an ohm.
constexpr double kFarthestImage = 20.0;
constexpr Complex kJ{0.0, 1.0};

struct Node {
    double at;
    double weight;
};

// Gauss-Legendre nodes between two limits.
std::vector<Node> gaussNodes(int count, double from, double to)
{
    std::vector<Node> nodes(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        double x = std::cos(kPi * (i + 0.75) / (count + 0.5));
        double slope = 1.0;
        for (int pass = 0; pass < 8; ++pass) {
            double before = 1.0;
            double now = x;
            for (int n = 2; n <= count; ++n) {
                before = std::exchange(now, ((2.0 * n - 1.0) * x * now - (n - 1.0) * before) / n);
            }
            slope = count * (x * now - before) / (x * x - 1.0);
            x -= now / slope;
        }
        nodes[static_cast<std::size_t>(i)] = {
            0.5 * ((to - from) * x + to + from),
            (to - from) / ((1.0 - x * x) * slope * slope)};
    }
    return nodes;
}

// One plane wave of the field between the antennas and the ground: its
// horizontal wavenumber, its vertical one, and the ground's reflection of it.
struct Wave {
    double kr;
    Complex kz;
    Complex weight;
    Complex electric;  // for a field across the direction of travel
    Complex magnetic;  // for a field in the plane of incidence
};

std::pair<Complex, Complex> reflections(double kr, const Complex& kz, const Complex& soil)
{
    Complex inside = std::sqrt(soil - kr * kr);
    if (inside.imag() > 0.0) {
        inside = -inside;
    }
    return {(kz - inside) / (kz + inside), (soil * kz - inside) / (soil * kz + inside)};
}

// The waves that matter between heights that add up to `heightSum`: first those
// that travel, then those that die away with height.
std::vector<Wave> groundWaves(double heightSum, const Complex& soil)
{
    std::vector<Wave> waves;
    for (const Node& node : gaussNodes(24 + static_cast<int>(4.0 * heightSum), 0.0, kPi / 2.0)) {
        const double kr = std::sin(node.at);
        const Complex kz = std::cos(node.at);
        const auto [electric, magnetic] = reflections(kr, kz, soil);
        waves.push_back({kr, kz, node.weight * kr, electric, magnetic});
    }
    for (const Node& node : gaussNodes(48, 0.0, std::asinh(8.0 / (kK * heightSum)))) {
        const double kr = std::cosh(node.at);
        const Complex kz(0.0, -std::sinh(node.at));
        const auto [electric, magnetic] = reflections(kr, kz, soil);
        waves.push_back({kr, kz, kJ * (node.weight * kr), electric, magnetic});
    }
    return waves;
}

const std::vector<Node>& directions()
{
    static const std::vector<Node> nodes = gaussNodes(16, 0.0, kPi / 2.0);
    return nodes;
}

// ── Horizontal half-wave elements ───────────────────────────────────────

struct Element {
    double x{0.0};       // along the boom, in wavelengths from the reflector
    double reactance{0.0};
};

// Monoband designs with a front-to-back ratio of 20 dB (10 dB with two
// elements) and at least 25 ohms at the feed, on booms of 0.14, 0.35, 0.5, 0.7,
// 0.9 and 1.4 wavelengths. Each element is given by its reactance alone in free
// space, so that the tubing's diameter does not matter. The second is fed.
std::span<const Element> design(TerrainAntenna antenna)
{
    static constexpr std::array<Element, 1> kDipole{{{0.0, 0.0}}};
    static constexpr std::array<Element, 2> kYagi2{{{0.0, 39.4}, {0.140, 0.0}}};
    static constexpr std::array<Element, 3> kYagi3{{{0.0, 45.2}, {0.170, 0.0}, {0.350, -58.0}}};
    static constexpr std::array<Element, 4> kYagi4{
        {{0.0, 88.8}, {0.115, 0.0}, {0.294, -18.7}, {0.500, -28.1}}};
    static constexpr std::array<Element, 5> kYagi5{
        {{0.0, 38.7}, {0.127, 0.0}, {0.252, -51.4}, {0.476, -30.7}, {0.700, -42.4}}};
    static constexpr std::array<Element, 6> kYagi6{
        {{0.0, 63.1}, {0.135, 0.0}, {0.299, -24.6}, {0.530, -89.3}, {0.664, -65.8}, {0.900, -65.5}}};
    static constexpr std::array<Element, 8> kYagi8{
        {{0.0, 53.4}, {0.152, 0.0}, {0.300, -31.1}, {0.457, -82.1}, {0.672, -68.7},
         {0.897, -89.6}, {1.144, -63.1}, {1.400, -72.7}}};
    switch (antenna) {
    case TerrainAntenna::Yagi2: return kYagi2;
    case TerrainAntenna::Yagi3: return kYagi3;
    case TerrainAntenna::Yagi4: return kYagi4;
    case TerrainAntenna::Yagi5: return kYagi5;
    case TerrainAntenna::Yagi6: return kYagi6;
    case TerrainAntenna::Yagi8: return kYagi8;
    default: return kDipole;
    }
}

// Mutual impedance of two parallel half-wave elements side by side, by the
// induced-EMF method.
Complex mutualImpedance(double distance)
{
    static const std::vector<Node> nodes = gaussNodes(24, 0.0, kQuarterWave);
    distance = std::max(distance, 1e-3);
    Complex sum{};
    for (const Node& node : nodes) {
        const double low = std::hypot(distance, node.at - kQuarterWave);
        const double high = std::hypot(distance, node.at + kQuarterWave);
        sum += node.weight * std::cos(kK * node.at)
            * (std::polar(1.0 / low, -kK * low) + std::polar(1.0 / high, -kK * high));
    }
    return kJ * (kFreeSpaceOhms / kK) * sum;
}

// What the ground under two parallel elements adds to their mutual impedance:
// the field of one, as waves, reflected to the other.
Complex groundImpedance(const std::vector<Wave>& waves, double distance, double heightSum)
{
    Complex total{};
    for (const Wave& wave : waves) {
        Complex around{};
        for (const Node& node : directions()) {
            const double c = std::cos(node.at);  // from the elements' direction
            const double s = std::sin(node.at);
            const double along = wave.kr * c;
            const double rest = 1.0 - along * along;
            const double current = std::abs(rest) < 1e-9
                ? kPi / 2.0 : 2.0 * std::cos(0.5 * kPi * along) / rest;
            around += node.weight * current * current * std::cos(kK * distance * wave.kr * s)
                * (wave.electric * (s * s) - wave.magnetic * wave.kz * wave.kz * (c * c));
        }
        total += wave.weight * std::exp(-kJ * (kK * heightSum) * wave.kz) * around;
    }
    return kFreeSpaceOhms / (2.0 * kPi * kPi) * total;
}

// Solves the symmetric system for the currents; `matrix` is by rows.
std::vector<Complex> solveCurrents(std::vector<Complex> matrix, std::vector<Complex> volts)
{
    const std::size_t size = volts.size();
    const auto at = [&](std::size_t row, std::size_t column) -> Complex& {
        return matrix[row * size + column];
    };
    for (std::size_t pivot = 0; pivot < size; ++pivot) {
        std::size_t best = pivot;
        for (std::size_t row = pivot + 1; row < size; ++row) {
            if (std::abs(at(row, pivot)) > std::abs(at(best, pivot))) {
                best = row;
            }
        }
        if (best != pivot) {
            for (std::size_t column = 0; column < size; ++column) {
                std::swap(at(pivot, column), at(best, column));
            }
            std::swap(volts[pivot], volts[best]);
        }
        for (std::size_t row = pivot + 1; row < size; ++row) {
            const Complex factor = at(row, pivot) / at(pivot, pivot);
            for (std::size_t column = pivot; column < size; ++column) {
                at(row, column) -= factor * at(pivot, column);
            }
            volts[row] -= factor * volts[pivot];
        }
    }
    for (std::size_t row = size; row-- > 0;) {
        for (std::size_t column = row + 1; column < size; ++column) {
            volts[row] -= at(row, column) * volts[column];
        }
        volts[row] /= at(row, row);
    }
    return volts;
}

std::vector<FullWaveSource> horizontalSources(const TerrainRequest& request, double wavelengthFt,
                                              const Complex& soil)
{
    const std::span<const Element> elements = design(request.antenna);
    const std::size_t each = elements.size();
    const std::size_t antennas = request.elements.size();
    const std::size_t size = each * antennas;
    const std::size_t fed = each > 1 ? 1 : 0;

    std::vector<Complex> matrix(size * size);
    std::vector<Complex> volts(size);
    for (std::size_t a = 0; a < antennas; ++a) {
        volts[a * each + fed] = request.elements[a].outOfPhase ? -1.0 : 1.0;
        const double heightA = std::max(kLowestHeight, request.elements[a].heightFt / wavelengthFt);
        for (std::size_t b = a; b < antennas; ++b) {
            const double heightB = std::max(kLowestHeight,
                                            request.elements[b].heightFt / wavelengthFt);
            const double sum = heightA + heightB;
            const std::vector<Wave> waves = sum < kFarthestImage ? groundWaves(sum, soil)
                                                                 : std::vector<Wave>{};
            for (std::size_t i = 0; i < each; ++i) {
                for (std::size_t j = a == b ? i : 0; j < each; ++j) {
                    const double apart = std::abs(elements[i].x - elements[j].x);
                    Complex z = groundImpedance(waves, apart, sum);
                    z += a == b && i == j
                        ? Complex(kHalfWaveOhms + kElementLossOhms, elements[i].reactance)
                        : mutualImpedance(std::hypot(apart, heightA - heightB));
                    const std::size_t row = a * each + i;
                    const std::size_t column = b * each + j;
                    matrix[row * size + column] = matrix[column * size + row] = z;
                }
            }
        }
    }
    const std::vector<Complex> currents = solveCurrents(std::move(matrix), volts);

    double watts = 0.0;
    for (std::size_t i = 0; i < size; ++i) {
        watts += 0.5 * std::real(volts[i] * std::conj(currents[i]));
    }
    // Field of one ampere, as the square root of its gain at this power.
    const double scale = std::sqrt(kFreeSpaceOhms / (2.0 * kPi) / watts);
    std::vector<FullWaveSource> sources;
    for (std::size_t a = 0; a < antennas; ++a) {
        const auto first = currents.begin() + static_cast<std::ptrdiff_t>(a * each);
        std::vector<Complex> own(first, first + static_cast<std::ptrdiff_t>(each));
        sources.push_back({request.elements[a].heightFt,
                           [own = std::move(own), elements, scale](double elevation) {
                               Complex field{};
                               for (std::size_t i = 0; i < own.size(); ++i) {
                                   field += own[i] * std::polar(1.0, kK * elements[i].x
                                                                         * std::cos(elevation));
                               }
                               return scale * field;
                           }});
    }
    return sources;
}

// ── Wires ───────────────────────────────────────────────────────────────

TerrainSources wireSources(const TerrainRequest& request, double wavelengthFt,
                           const std::atomic<bool>* cancelled)
{
    constexpr double kMetersPerFoot = 0.3048;
    // Radials lie 5 mm above the soil, or higher where nec2++ needs it.
    constexpr double kOnGroundFt = 0.0164;
    constexpr double kLowestWire = 1e-4;
    // Coils are at the foot, and no better than most.
    constexpr double kCoilQ = 200.0;

    std::vector<TerrainAntennaElement> heights = request.elements;
    if (request.antenna == TerrainAntenna::VerticalOnGround) {
        heights.front().heightFt = std::max(kOnGroundFt, kLowestWire * wavelengthFt);
    }
    const bool own = request.antenna == TerrainAntenna::OwnModel;
    const std::optional<WireSolution> solved
        = solveWires(own ? *request.options.model : terrainWireModel(request),
                     request.frequencyMhz, request.ground, heights,
                     isTurnable(request.antenna) ? request.options.turnedDegrees : 0.0,
                     cancelled);
    if (!solved) {
        return {};
    }
    double watts = solved->watts;
    if (request.antenna == TerrainAntenna::VerticalOnGround
        || request.antenna == TerrainAntenna::VerticalRaised) {
        // A short one is tuned with a coil, which takes its share.
        const double coil = std::max(0.0, -solved->ohms.imag()) / kCoilQ;
        watts *= (solved->ohms.real() + coil) / solved->ohms.real();
    }

    // Everything at one height is one source.
    struct Level {
        double heightFt{0.0};
        std::vector<WireCurrent> currents;
    };
    const double wavelength = wavelengthFt * kMetersPerFoot;
    const double scale = std::sqrt(kPi * kFreeSpaceOhms / (2.0 * watts)) / wavelength;
    std::vector<Level> levels;
    std::vector<WireCurrent> currents = solved->currents;
    std::ranges::sort(currents, {}, [](const WireCurrent& current) { return current.at[2]; });
    double strongest = 0.0;
    for (WireCurrent& current : currents) {
        for (Complex& moment : current.moment) {
            moment *= scale;
            strongest = std::max(strongest, std::abs(moment));
        }
        const double heightFt = current.at[2] / kMetersPerFoot;
        if (levels.empty() || heightFt - levels.back().heightFt > 1e-4 * wavelengthFt) {
            levels.push_back({heightFt, {}});
        }
        current.at[0] /= wavelength;
        levels.back().currents.push_back(current);
    }

    TerrainSources sources;
    const double least = 1e-9 * strongest;
    for (const Level& level : levels) {
        const auto any = [&](auto&& has) { return std::ranges::any_of(level.currents, has); };
        if (any([least](const WireCurrent& c) { return std::abs(c.moment[1]) > least; })) {
            sources.horizontal.push_back(
                {level.heightFt, [currents = level.currents](double elevation) {
                     Complex field{};
                     for (const WireCurrent& c : currents) {
                         field += c.moment[1]
                             * std::polar(1.0, kK * c.at[0] * std::cos(elevation));
                     }
                     return field;
                 }});
        }
        if (any([least](const WireCurrent& c) {
                return std::abs(c.moment[0]) > least || std::abs(c.moment[2]) > least;
            })) {
            sources.vertical.push_back(
                {level.heightFt, [currents = level.currents](double elevation) {
                     const double forward = std::cos(elevation);
                     const double up = std::sin(elevation);
                     Complex field{};
                     for (const WireCurrent& c : currents) {
                         field += (c.moment[2] * forward - c.moment[0] * up)
                             * std::polar(1.0, kK * c.at[0] * forward);
                     }
                     return field;
                 }});
        }
    }
    return sources;
}

} // namespace

TerrainSources terrainAntennaSources(const TerrainRequest& request,
                                     const std::atomic<bool>* cancelled)
{
    const double wavelengthFt = kLightFtMhz / request.frequencyMhz;
    if (usesWires(request.antenna)) {
        return wireSources(request, wavelengthFt, cancelled);
    }
    const Complex soil(request.ground.relativePermittivity,
                       -request.ground.conductivitySm * 18000.0 / request.frequencyMhz);
    if (request.antenna != TerrainAntenna::OwnGain) {
        return {horizontalSources(request, wavelengthFt, soil), {}};
    }

    // The built-in design with the nearest gain, made as strong as the
    // operator's own.
    const double wanted = std::pow(10.0, request.options.gainDbi / 20.0);
    TerrainRequest nearest = request;
    double ratio = 0.0;
    for (const TerrainAntenna type :
         {TerrainAntenna::Dipole, TerrainAntenna::Yagi2, TerrainAntenna::Yagi3, TerrainAntenna::Yagi4,
          TerrainAntenna::Yagi5, TerrainAntenna::Yagi6, TerrainAntenna::Yagi8}) {
        TerrainRequest high = request;
        high.antenna = type;
        high.elements = {{kFarthestImage * wavelengthFt, false}};
        const double own = wanted
            / std::abs(horizontalSources(high, wavelengthFt, soil).front().field(0.0));
        if (ratio == 0.0 || std::abs(std::log(own)) < std::abs(std::log(ratio))) {
            ratio = own;
            nearest.antenna = type;
        }
    }
    std::vector<FullWaveSource> sources = horizontalSources(nearest, wavelengthFt, soil);
    for (FullWaveSource& source : sources) {
        source.field = [field = std::move(source.field), ratio](double elevation) {
            return ratio * field(elevation);
        };
    }
    return {std::move(sources), {}};
}

} // namespace AetherSDR
