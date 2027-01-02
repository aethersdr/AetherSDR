#include "core/terrain/TerrainAntennaModel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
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
// A quarter-wave vertical over a complete screen of ground radials.
constexpr double kScreenedVerticalOhms = 36.54;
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

// ── Quarter-wave verticals ──────────────────────────────────────────────

const std::vector<Node>& wireNodes()
{
    static const std::vector<Node> nodes = gaussNodes(12, 0.0, kQuarterWave);
    return nodes;
}

// Four radials on the two axes carry the vertical's current back to its foot.
// This is what the pair along one axis radiates along that axis.
Complex radialPair(double along)
{
    double sum = 0.0;
    for (const Node& node : wireNodes()) {
        sum += node.weight * std::cos(kK * node.at) * std::sin(kK * along * node.at);
    }
    return {0.0, -0.5 * sum};
}

// Resistance of the vertical and its raised radials: what it radiates in free
// space, and what the ground under it changes.
double raisedVerticalOhms(double height, const Complex& soil)
{
    const auto integrate = [](const std::vector<Wave>& waves, auto&& term) {
        Complex total{};
        for (const Wave& wave : waves) {
            Complex up{};
            for (const Node& node : wireNodes()) {
                up += node.weight * std::cos(kK * node.at)
                    * std::exp(-kJ * (kK * node.at) * wave.kz);
            }
            for (const Node& node : directions()) {
                const double c = std::cos(node.at);
                const double s = std::sin(node.at);
                const Complex x = radialPair(wave.kr * c);
                const Complex y = radialPair(wave.kr * s);
                const Complex across = y * c - x * s;
                const Complex inPlane = wave.kz * (x * c + y * s) + wave.kr * up;
                total += node.weight * wave.weight * term(wave, across, inPlane);
            }
        }
        return total;
    };
    const std::vector<Wave> waves = groundWaves(2.0 * height, soil);
    const Complex free = integrate(waves, [](const Wave& wave, const Complex& across,
                                             const Complex& inPlane) {
        return wave.kr < 1.0 ? Complex(std::norm(across) + std::norm(inPlane)) : Complex{};
    });
    const Complex ground = integrate(waves, [height](const Wave& wave, const Complex& across,
                                                     const Complex& inPlane) {
        return (wave.magnetic * inPlane * inPlane - wave.electric * across * across)
            * std::exp(-kJ * (2.0 * kK * height) * wave.kz);
    });
    return 2.0 * kFreeSpaceOhms * (free.real() + ground.real());
}

std::vector<FullWaveSource> verticalSources(const TerrainRequest& request, double wavelengthFt,
                                            const Complex& soil)
{
    const bool raised = request.antenna == TerrainAntenna::VerticalRaised;
    const double baseFt = raised ? request.elements.front().heightFt : 0.0;
    const double height = std::max(kLowestHeight, baseFt / wavelengthFt);
    const double ohms = kElementLossOhms
        + (!raised ? kScreenedVerticalOhms
                   : raisedVerticalOhms(std::min(height, kFarthestImage / 2.0), soil));
    const double scale = std::sqrt(kPi * kFreeSpaceOhms / ohms);

    std::vector<FullWaveSource> sources;
    for (const Node& node : wireNodes()) {
        const double field = scale * node.weight * std::cos(kK * node.at);
        sources.push_back({baseFt + node.at * wavelengthFt, [field](double elevation) {
                               return Complex(field * std::cos(elevation));
                           }});
    }
    if (raised) {
        sources.push_back({baseFt, [scale](double elevation) {
                               return -scale * std::sin(elevation)
                                   * radialPair(std::cos(elevation));
                           }});
    }
    return sources;
}

} // namespace

std::vector<FullWaveSource> terrainAntennaSources(const TerrainRequest& request)
{
    const double wavelengthFt = kLightFtMhz / request.frequencyMhz;
    const Complex soil(request.ground.relativePermittivity,
                       -request.ground.conductivitySm * 18000.0 / request.frequencyMhz);
    return isVerticalAntenna(request.antenna) ? verticalSources(request, wavelengthFt, soil)
                                              : horizontalSources(request, wavelengthFt, soil);
}

} // namespace AetherSDR
