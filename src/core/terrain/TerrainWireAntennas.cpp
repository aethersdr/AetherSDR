#include "core/terrain/TerrainWireAntennas.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

// The beams are typical designs, worked out with nec2++ for gain and
// front-to-back ratio in free space. They are not any maker's dimensions.

namespace AetherSDR {
namespace {

constexpr double kLightMMhz = 299.792458;
constexpr double kMetersPerFoot = 0.3048;
constexpr double kWireRadius = 0.001;
constexpr double kTubeRadius = 0.0125;
constexpr double kCopper = 5.8e7;
constexpr double kAluminum = 3.5e7;

struct Spot {
    double x{0.0};
    double y{0.0};
    double z{0.0};
};

Spot between(const Spot& a, const Spot& b, double share)
{
    return {a.x + (b.x - a.x) * share, a.y + (b.y - a.y) * share, a.z + (b.z - a.z) * share};
}

double apart(const Spot& a, const Spot& b)
{
    return std::hypot(b.x - a.x, b.y - a.y, b.z - a.z);
}

// Wires get their numbers in order, from 1.
class Builder {
public:
    explicit Builder(double frequencyMhz)
        : m_wavelength(kLightMMhz / frequencyMhz)
    {
    }

    double wavelength() const { return m_wavelength; }

    // 24 to a wavelength, and an odd number.
    int segmentsFor(double meters) const
    {
        return static_cast<int>(std::ceil(12.0 * meters / m_wavelength)) * 2 + 1;
    }

    int wire(const Spot& from, const Spot& to, double radius, int segments = 0)
    {
        if (segments == 0) {
            segments = segmentsFor(apart(from, to));
        }
        m_model.geometry.push_back(
            {"GW", {++m_wires, segments}, {from.x, from.y, from.z, to.x, to.y, to.z, radius}});
        m_segments = segments;
        return m_wires;
    }
    // Each segment is `ratio` times as long as the one before.
    void gradedWire(const Spot& from, const Spot& to, double radius, int segments, double ratio)
    {
        wire(from, to, 0.0, segments);
        m_model.geometry.push_back({"GC", {}, {ratio, radius, radius}});
    }
    int segments() const { return m_segments; }  // of the last wire

    void feed(int wire, int segment)
    {
        m_model.program.push_back({"EX", {0, wire, segment, 0}, {1.0}});
    }

    // A coil and a capacitor side by side, as in a trap.
    void trap(int wire, double ohms, double henries, double farads)
    {
        m_model.program.push_back({"LD", {1, wire, 1, 1}, {ohms, henries, farads}});
    }

    NecModel finish(double conductivity)
    {
        m_model.program.push_back({"LD", {5, 0, 0, 0}, {conductivity}});
        return std::move(m_model);
    }

private:
    NecModel m_model;
    double m_wavelength;
    int m_wires{0};
    int m_segments{0};
};

// ── Wires ───────────────────────────────────────────────────────────────

// A feed next to segments of another length can be off by most of a dB, so each
// wire has segments of one length, with the feed in one of them.

NecModel invertedV(Builder build, double cutMeters, double heightMeters)
{
    // The legs fall 30 degrees, or less where their ends would be lower than a
    // quarter of the height. The feed is a level segment between them.
    constexpr double kFall = 0.5;
    const double arm = 0.239 * cutMeters;
    const int segments = std::max(20, build.segmentsFor(arm));
    const double half = arm / (2 * segments + 1);
    const double leg = arm - half;
    const double fall = std::min(kFall, 0.75 * heightMeters / leg);
    const double out = half + leg * std::sqrt(1.0 - fall * fall);
    const int middle = build.wire({0.0, -half, 0.0}, {0.0, half, 0.0}, kWireRadius, 1);
    build.wire({0.0, half, 0.0}, {0.0, out, -leg * fall}, kWireRadius, segments);
    build.wire({0.0, -half, 0.0}, {0.0, -out, -leg * fall}, kWireRadius, segments);
    build.feed(middle, 1);
    return build.finish(kCopper);
}

// A level wire, fed this far along it.
NecModel levelWire(Builder build, double length, double feedShare)
{
    const int segments = std::max(41, build.segmentsFor(length));
    const int wire = build.wire({0.0, -length / 2.0, 0.0}, {0.0, length / 2.0, 0.0}, kWireRadius,
                                segments);
    build.feed(wire, static_cast<int>(feedShare * segments) + 1);
    return build.finish(kCopper);
}

// A level square, fed in the middle of the side away from the far end.
NecModel horizontalLoop(Builder build, double cutMeters)
{
    const double half = 1.03 * cutMeters / 8.0;
    const std::array<Spot, 4> corners{{{-half, -half}, {-half, half}, {half, half}, {half, -half}}};
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const int side = build.wire(corners[i], corners[(i + 1) % corners.size()], kWireRadius);
        if (i == 0) {
            build.feed(side, build.segments() / 2 + 1);
        }
    }
    return build.finish(kCopper);
}

// ── Beams, in wavelengths ───────────────────────────────────────────────

// As thick as 1 mm wire radius is at 14.15 MHz.
constexpr double kBeamWire = 4.72e-5;

NecModel hexbeam(Builder build)
{
    constexpr double kSpoke = 0.1503;
    constexpr double kDriverTail = 0.1070;
    constexpr double kReflectorTail = 0.0217;  // past the side spokes
    const double unit = build.wavelength();
    const double radius = kBeamWire * unit;
    const auto spoke = [&](double degrees) {
        const double angle = degrees * std::numbers::pi / 180.0;
        return Spot{kSpoke * unit * std::cos(angle), kSpoke * unit * std::sin(angle), 0.0};
    };
    const double half = 0.00625 * unit;
    const int middle = build.wire({0.0, -half, 0.0}, {0.0, half, 0.0}, radius, 1);
    build.feed(middle, 1);
    for (const double side : {1.0, -1.0}) {
        const Spot front = spoke(30.0 * side);
        const Spot beside = spoke(90.0 * side);
        build.wire({0.0, half * side, 0.0}, front, radius, 9);
        build.wire(front, between(front, beside, kDriverTail / kSpoke), radius, 7);
        build.wire(between(beside, front, kReflectorTail / kSpoke), beside, radius, 1);
        build.wire(beside, spoke(150.0 * side), radius, 9);
    }
    build.wire(spoke(150.0), spoke(210.0), radius, 9);
    return build.finish(kCopper);
}

NecModel moxon(Builder build)
{
    const double unit = build.wavelength();
    const double radius = kBeamWire * unit;
    const double half = 0.3722 * unit / 2.0;
    const double driverEnd = -0.0502 * unit;
    const double reflectorEnd = driverEnd - 0.0052 * unit;
    const double back = reflectorEnd - 0.0620 * unit;
    build.feed(build.wire({0.0, -half, 0.0}, {0.0, half, 0.0}, radius, 21), 11);
    build.wire({back, -half, 0.0}, {back, half, 0.0}, radius, 21);
    for (const double y : {half, -half}) {
        build.wire({0.0, y, 0.0}, {driverEnd, y, 0.0}, radius, 4);
        build.wire({back, y, 0.0}, {reflectorEnd, y, 0.0}, radius, 5);
    }
    return build.finish(kCopper);
}

NecModel quad(Builder build)
{
    struct Loop {
        double side;
        double x;
    };
    const double unit = build.wavelength();
    for (const Loop& loop : {Loop{0.2511, 0.0}, Loop{0.2630, -0.1272}}) {
        const double half = loop.side * unit / 2.0;
        const double x = loop.x * unit;
        const std::array<Spot, 4> corners{{{x, -half, -half}, {x, half, -half},
                                           {x, half, half}, {x, -half, half}}};
        for (std::size_t i = 0; i < corners.size(); ++i) {
            const int side = build.wire(corners[i], corners[(i + 1) % corners.size()],
                                        kBeamWire * unit, 9);
            if (i == 0 && loop.x == 0.0) {
                build.feed(side, 5);
            }
        }
    }
    return build.finish(kCopper);
}

// Three elements with traps on a 4.2 m (14 ft) boom, in meters. Unlike the
// others it stays as it is on every band.
NecModel tribander(Builder build)
{
    struct Element {
        double x;
        double inner;   // to the 10 m trap
        double middle;  // from there to the 15 m trap
        double tip;
    };
    constexpr std::array<Element, 3> kElements{
        {{-2.1, 2.504, 0.335, 0.738}, {0.0, 2.388, 0.314, 0.754}, {2.1, 2.244, 0.260, 0.760}}};
    constexpr double kTrapLength = 0.25;
    constexpr double kTrapQ = 180.0;
    const auto trap = [&build](int wire, double megahertz, double henries) {
        const double turn = 2.0 * std::numbers::pi * megahertz * 1e6;
        build.trap(wire, kTrapQ * turn * henries, henries, 1.0 / (turn * turn * henries));
    };
    for (const Element& element : kElements) {
        const int inner = build.wire({element.x, -element.inner, 0.0}, {element.x, element.inner, 0.0},
                                     kTubeRadius, 21);
        if (element.x == 0.0) {
            build.feed(inner, 11);
        }
        for (const double side : {1.0, -1.0}) {
            double at = element.inner;
            const auto next = [&](double length, int segments) {
                const double from = std::exchange(at, at + length);
                return build.wire({element.x, side * from, 0.0}, {element.x, side * at, 0.0},
                                  kTubeRadius, segments);
            };
            trap(next(kTrapLength, 1), 28.5, 1.3e-6);
            next(element.middle, 3);
            trap(next(kTrapLength, 1), 21.25, 1.9e-6);
            next(element.tip, 3);
        }
    }
    return build.finish(kAluminum);
}

// ── Verticals ───────────────────────────────────────────────────────────

// How much longer each of `segments` is than the one before, if the first is
// `first` long and together they are `length`. At least 1.
double growth(double first, double length, int segments)
{
    double low = 1.0;
    double high = 10.0;
    for (int i = 0; i < 50; ++i) {
        const double ratio = (low + high) / 2.0;
        double total = 0.0;
        for (int k = 0; k < segments; ++k) {
            total = total * ratio + first;
        }
        (total < length ? low : high) = ratio;
    }
    return low;
}

NecModel vertical(Builder build, double lengthMeters, int radials)
{
    // Next to the foot the radials have segments as short as the vertical's own.
    // With even ones a short vertical can be off by 3 dB. Many radials need fewer
    // segments each, which keeps the solve short. The vertical's segments stay
    // longer than twice the tube is thick.
    const bool many = radials > 80;
    const int radialSegments = many ? 8 : 12;
    const int segments = std::max({5, static_cast<int>(std::ceil(40.0 * lengthMeters / build.wavelength())),
                                   std::min(many ? 10 : 20,
                                            static_cast<int>(lengthMeters / (4.0 * kTubeRadius)))});
    build.feed(build.wire({}, {0.0, 0.0, lengthMeters}, kTubeRadius, segments), 1);
    const double reach = 0.25 * build.wavelength();
    const double ratio = growth(lengthMeters / segments, reach, radialSegments);
    for (int i = 0; i < radials; ++i) {
        const double angle = 2.0 * std::numbers::pi * i / radials;
        build.gradedWire({}, {reach * std::cos(angle), reach * std::sin(angle), 0.0}, kWireRadius,
                         radialSegments, ratio);
    }
    return build.finish(kAluminum);
}

NecModel verticalDipole(Builder build)
{
    const double length = 0.475 * build.wavelength();
    build.feed(build.wire({}, {0.0, 0.0, length}, kTubeRadius, 21), 11);
    return build.finish(kAluminum);
}

} // namespace

NecModel terrainWireModel(const TerrainRequest& request)
{
    const TerrainAntennaOptions& options = request.options;
    Builder build(request.frequencyMhz);
    const double cut = kLightMMhz
        / (options.cutForMhz > 0.0 ? options.cutForMhz : request.frequencyMhz);
    const double height = request.elements.front().heightFt * kMetersPerFoot;
    const double whip = terrainVerticalLengthFt(request.antenna, options, request.frequencyMhz)
        * kMetersPerFoot;
    switch (request.antenna) {
    case TerrainAntenna::InvertedV: return invertedV(std::move(build), cut, height);
    // With a counterpoise of a twentieth of a wavelength behind the feed.
    case TerrainAntenna::EndFedHalfWave: return levelWire(std::move(build), 0.53 * cut, 0.05 / 0.53);
    case TerrainAntenna::OffCenterFed: return levelWire(std::move(build), 0.48 * cut, 1.0 / 3.0);
    case TerrainAntenna::HorizontalLoop: return horizontalLoop(std::move(build), cut);
    case TerrainAntenna::Hexbeam: return hexbeam(std::move(build));
    case TerrainAntenna::Moxon: return moxon(std::move(build));
    case TerrainAntenna::Quad2: return quad(std::move(build));
    case TerrainAntenna::Tribander: return tribander(std::move(build));
    case TerrainAntenna::VerticalOnGround: return vertical(std::move(build), whip, options.radials);
    case TerrainAntenna::VerticalRaised: return vertical(std::move(build), whip, 4);
    case TerrainAntenna::VerticalDipole: return verticalDipole(std::move(build));
    default: return {};
    }
}

} // namespace AetherSDR
