#include "core/terrain/TerrainWireSolver.h"

#include <c_geometry.h>
#include <nec_context.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <numbers>

namespace AetherSDR {
namespace {

constexpr double kRadPerDeg = std::numbers::pi / 180.0;
constexpr double kMetersPerFoot = 0.3048;
constexpr double kLightMMhz = 299.792458;
// Above this loss tangent times permittivity the ground is a perfect conductor.
constexpr double kPerfectSoil = 1e5;
// In wavelengths. A piece of a current is sent out from its middle.
constexpr double kLongestPiece = 0.05;
// A tall antenna on top of the highest one a request can have. The full wave's
// grid grows with the height.
constexpr double kHighestWire = 2.0 * kTerrainMaxElementFt * kMetersPerFoot;

struct Refused {
    WireProblem problem{WireProblem::Unsolvable};
    int line{0};
};

// nec2++ trusts its input, so the size is checked before each card. Returns the
// line each segment is from.
std::vector<int> addGeometry(c_geometry& wires, const std::vector<NecCard>& cards)
{
    std::vector<int> lines;
    int line = 0;
    const auto expect = [&line](bool fits) {
        if (!fits) {
            throw Refused{WireProblem::BadWire, line};
        }
    };
    const auto room = [&](std::int64_t more) {
        expect(more > 0);
        if (wires.n_segments + more > static_cast<std::int64_t>(kMaxWireSegments)) {
            throw Refused{WireProblem::TooManySegments, line};
        }
    };
    for (std::size_t i = 0; i < cards.size(); ++i) {
        line = cards[i].line;
        const std::string& name = cards[i].name;
        const int first = cards[i].whole[0];
        const int second = cards[i].whole[1];
        const std::array<double, 7>& f = cards[i].real;
        expect(std::ranges::all_of(f, [](double value) { return std::isfinite(value); }));
        if (name == "GW") {
            room(second);
            expect(f[6] >= 0.0 && std::hypot(f[3] - f[0], f[4] - f[1], f[5] - f[2]) > 0.0);
            double radius = f[6];
            double lengthRatio = 1.0;
            double radiusRatio = 1.0;
            if (radius == 0.0) {  // the next card tapers it
                expect(i + 1 < cards.size() && cards[i + 1].name == "GC" && second > 1);
                const std::array<double, 7>& taper = cards[++i].real;
                expect(taper[0] > 0.0 && taper[1] > 0.0 && taper[2] > 0.0);
                lengthRatio = taper[0];
                radius = taper[1];
                radiusRatio = std::pow(taper[2] / taper[1], 1.0 / (second - 1));
            }
            wires.wire(first, second, f[0], f[1], f[2], f[3], f[4], f[5], radius, lengthRatio,
                       radiusRatio);
        } else if (name == "GA") {
            room(second);
            expect(f[0] > 0.0 && f[3] > 0.0);
            wires.arc(first, second, f[0], f[1], f[2], f[3]);
        } else if (name == "GH") {
            room(second);
            expect(f[6] > 0.0);
            wires.helix(first, second, f[0], f[1], f[2], f[3], f[4], f[5], f[6]);
        } else if (name == "GM") {
            expect(second >= 0 && second <= static_cast<int>(kMaxWireSegments)
                   && f[6] >= 0.0 && f[6] < 1e6);
            room(std::max<std::int64_t>(1, second * std::int64_t{wires.n_segments}));
            wires.move(f[0] * kRadPerDeg, f[1] * kRadPerDeg, f[2] * kRadPerDeg, f[3], f[4], f[5],
                       static_cast<int>(f[6] + 0.5), second, first);
        } else if (name == "GR") {
            expect(second >= 1 && second <= static_cast<int>(kMaxWireSegments));
            room(std::max<std::int64_t>(1, (second - 1) * std::int64_t{wires.n_segments}));
            wires.reflect(-1, 0, 0, first, second);
        } else if (name == "GX") {
            room(7 * std::max<std::int64_t>(1, wires.n_segments));
            wires.gx_card(first, second);
        } else if (name == "GS") {
            expect(f[0] > 0.0);
            wires.scale(f[0]);
        } else {
            expect(false);
        }
        lines.resize(static_cast<std::size_t>(wires.n_segments), line);
    }
    expect(wires.n_segments > 0);
    return lines;
}

// How many segments have this tag, or are in the whole model for tag 0.
int segmentsTagged(const c_geometry& wires, int tag)
{
    int count = 0;
    for (int i = 0; i < wires.n_segments; ++i) {
        count += tag == 0 || static_cast<int>(wires.segment_tags[i]) == tag ? 1 : 0;
    }
    return count;
}

void addProgram(nec_context& nec, const std::vector<NecCard>& cards, int tagOffset, double volts)
{
    const c_geometry& wires = *nec.get_geometry();
    // nec2++ takes a segment that does not exist without a word.
    int line = 0;
    const auto segment = [&wires, &line](int tag, int number) {
        if (tag < 0 || number < 1 || number > segmentsTagged(wires, tag)) {
            throw Refused{WireProblem::NoSuchSegment, line};
        }
        return number;
    };
    // A tag of 0 means the whole model, or a count from its first segment. Both
    // would reach across a stack, so a stacked model has to use tags.
    const auto tag = [tagOffset](int own) {
        if (own == 0 && tagOffset > 0) {
            throw Refused{};
        }
        return own + tagOffset;
    };
    for (const NecCard& card : cards) {
        const std::array<int, 4>& n = card.whole;
        const std::array<double, 7>& f = card.real;
        line = card.line;
        if (!std::ranges::all_of(f, [](double value) { return std::isfinite(value); })) {
            throw Refused{};
        }
        if (card.name == "EX") {
            if (n[0] != 0) {
                throw Refused{};
            }
            const int own = tag(n[1]);
            nec.ex_card(EXCITATION_VOLTAGE, own, segment(own, n[2]), 0, volts * f[0],
                        volts * f[1], 0.0, 0.0, 0.0, 0.0);
        } else if (card.name == "LD") {
            // Conductivity of the whole model is for every wire, and given once.
            const bool whole = n[0] == 5 && n[1] == 0 && n[2] == 0 && n[3] == 0;
            if (whole && tagOffset > 0) {
                continue;
            }
            const int own = whole ? 0 : tag(n[1]);
            int from = n[2];
            int to = n[3];
            if (from != 0 || to != 0) {  // a range may end past the last segment
                from = segment(own, std::max(from, 1));
                to = to == 0 ? from : std::min(to, segmentsTagged(wires, own));
            }
            if (segmentsTagged(wires, own) == 0) {
                throw Refused{WireProblem::NoSuchSegment, line};
            }
            nec.ld_card(n[0], own, from, to, f[0], f[1], f[2]);
        } else if (card.name == "TL" || card.name == "NT") {
            const int one = tag(n[0]);
            const int other = tag(n[2]);
            const int from = segment(one, n[1]);
            const int to = segment(other, n[3]);
            if (card.name == "TL") {
                nec.tl_card(one, from, other, to, f[0], f[1], f[2], f[3], f[4], f[5]);
            } else {
                nec.nt_card(one, from, other, to, f[0], f[1], f[2], f[3], f[4], f[5]);
            }
        } else if (card.name == "EK") {
            nec.set_extended_thin_wire_kernel(n[0] != -1);
        } else {
            throw Refused{};
        }
    }
}

int highestTag(c_geometry& wires)
{
    int highest = 0;
    for (int i = 0; i < wires.n_segments; ++i) {
        highest = std::max(highest, static_cast<int>(wires.segment_tags[i]));
    }
    return highest;
}

WireSolution solve(const NecModel& model, double frequencyMhz, const TerrainGround& ground,
                   const std::vector<TerrainAntennaElement>& heights, double turnedDegrees)
{
    nec_context nec;
    nec.initialize();
    c_geometry& wires = *nec.get_geometry();
    addGeometry(wires, model.geometry);

    const auto each = static_cast<std::size_t>(wires.n_segments);
    const int tags = highestTag(wires);
    if (each * heights.size() > kMaxWireSegments) {
        throw Refused{};
    }
    const double first = heights.front().heightFt * kMetersPerFoot;
    wires.move(0.0, 0.0, turnedDegrees * kRadPerDeg, 0.0, 0.0, first, 0, 0, 0);
    for (std::size_t i = 1; i < heights.size(); ++i) {
        // Copies the last one and adds to its tags.
        const double step = (heights[i].heightFt - heights[i - 1].heightFt) * kMetersPerFoot;
        const int from = static_cast<int>(i - 1) * tags + static_cast<int>(wires.segment_tags[0]);
        if (wires.segment_tags[0] == 0) {
            throw Refused{};
        }
        wires.move(0.0, 0.0, 0.0, 0.0, 0.0, step, from, 1, tags);
    }
    // A symmetry from GR or GX may no longer hold over the ground.
    wires.np = wires.n_segments;
    wires.m_ipsym = 0;
    for (int i = 0; i < wires.n_segments; ++i) {
        if (!(std::min(wires.z[i], wires.z2[i]) > 0.0)
            || !(std::max(wires.z[i], wires.z2[i]) <= kHighestWire)) {
            throw Refused{};
        }
    }
    nec.geometry_complete(1);

    nec.fr_card(0, 1, frequencyMhz, 0.0);
    const double loss = ground.conductivitySm * 60.0 * kLightMMhz / frequencyMhz;
    if (loss > kPerfectSoil) {
        nec.gn_card(1, 0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    } else {
        nec.gn_card(2, 0, ground.relativePermittivity, ground.conductivitySm, 0.0, 0.0, 0.0, 0.0);
    }
    for (std::size_t i = 0; i < heights.size(); ++i) {
        addProgram(nec, model.program, static_cast<int>(i) * tags,
                   heights[i].outOfPhase ? -1.0 : 1.0);
    }
    nec.xq_card(0);

    nec_antenna_input* input = nec.get_input_parameters(0);
    if (!input) {
        throw Refused{};
    }
    WireSolution result;
    for (const double watts : input->get_power()) {
        result.watts += watts;
    }
    const std::vector<std::complex<double>> ohms = input->get_impedance();
    if (ohms.empty() || nec.air.size() < wires.n_segments || !std::isfinite(result.watts)
        || result.watts <= 0.0) {
        throw Refused{};
    }
    result.ohms = ohms.front();
    // By now nec2++ has every length in wavelengths, and its currents as well.
    // Along a segment the current is a + b sin(2 pi s) + c cos(2 pi s), with s
    // from its middle.
    constexpr double kTurn = 2.0 * std::numbers::pi;
    const double wavelength = kLightMMhz / frequencyMhz;
    for (int n = 0; n < wires.n_segments; ++n) {
        const std::complex<double> a(nec.air[n], nec.aii[n]);
        const std::complex<double> b(nec.bir[n], nec.bii[n]);
        const std::complex<double> c(nec.cir[n], nec.cii[n]);
        const double length = wires.segment_length[n];
        if (!(length < kLongestWireSegment)) {
            throw Refused{};
        }
        const int pieces = static_cast<int>(std::ceil(length / kLongestPiece));
        for (int piece = 0; piece < pieces; ++piece) {
            const double from = length * (static_cast<double>(piece) / pieces - 0.5);
            const double to = length * (static_cast<double>(piece + 1) / pieces - 0.5);
            const double middle = (from + to) / 2.0;
            const std::complex<double> moment
                = (a * (to - from) + b * (std::cos(kTurn * from) - std::cos(kTurn * to)) / kTurn
                   + c * (std::sin(kTurn * to) - std::sin(kTurn * from)) / kTurn)
                * wavelength * wavelength;
            result.currents.push_back({{(wires.x[n] + middle * wires.cab[n]) * wavelength,
                                        (wires.y[n] + middle * wires.sab[n]) * wavelength,
                                        (wires.z[n] + middle * wires.salp[n]) * wavelength},
                                       {moment * wires.cab[n], moment * wires.sab[n],
                                        moment * wires.salp[n]}});
        }
    }
    return result;
}

// nec2++ keeps some of its working values in static storage.
std::mutex& oneAtATime()
{
    static std::mutex mutex;
    return mutex;
}

// Runs `work`, and returns what was wrong if it did not get through. Besides its
// own exceptions nec2++ throws whole numbers and text.
template <typename Work>
std::optional<Refused> refusalOf(const Work& work)
{
    try {
        work();
        return std::nullopt;
    } catch (const Refused& refused) {
        return refused;
    } catch (...) {
        return Refused{};
    }
}

} // namespace

WireCheck checkWires(const NecModel& model)
{
    WireCheck check;
    const auto failed = [&check](const std::optional<Refused>& refused) {
        if (refused) {
            check.problem = refused->problem;
            check.line = refused->line;
        }
        return refused.has_value();
    };
    const std::scoped_lock lock(oneAtATime());
    nec_context nec;
    if (failed(refusalOf([&] {
            nec.initialize();
            c_geometry& wires = *nec.get_geometry();
            const std::vector<int> lines = addGeometry(wires, model.geometry);
            check.lowestMeters = std::numeric_limits<double>::infinity();
            check.highestMeters = -check.lowestMeters;
            for (int i = 0; i < wires.n_segments; ++i) {
                const int line = lines[static_cast<std::size_t>(i)];
                const auto [low, high] = std::minmax(wires.z[i], wires.z2[i]);
                if (low < check.lowestMeters) {
                    check.lowestMeters = low;
                    check.lowestLine = line;
                }
                if (high > check.highestMeters) {
                    check.highestMeters = high;
                    check.highestLine = line;
                }
                check.longestSegmentMeters
                    = std::max(check.longestSegmentMeters,
                               std::hypot(wires.x2[i] - wires.x[i], wires.y2[i] - wires.y[i],
                                          wires.z2[i] - wires.z[i]));
            }
        }))) {
        return check;
    }
    if (refusalOf([&nec] { nec.geometry_complete(0); })) {
        check.problem = WireProblem::WiresCross;
        return check;
    }
    failed(refusalOf([&] { addProgram(nec, model.program, 0, 1.0); }));
    return check;
}

std::optional<WireSolution> solveWires(const NecModel& model, double frequencyMhz,
                                       const TerrainGround& ground,
                                       const std::vector<TerrainAntennaElement>& heights,
                                       double turnedDegrees, const std::atomic<bool>* cancelled)
{
    struct Last {
        NecModel model;
        double frequencyMhz{0.0};
        TerrainGround ground;
        std::vector<TerrainAntennaElement> heights;
        double turnedDegrees{0.0};
        WireSolution solution;
    };
    static std::optional<Last> last;
    const std::scoped_lock lock(oneAtATime());
    if (cancelled && cancelled->load()) {
        return std::nullopt;
    }
    if (last && last->frequencyMhz == frequencyMhz && last->ground == ground
        && last->turnedDegrees == turnedDegrees && last->heights == heights
        && last->model == model) {
        return last->solution;
    }
    std::optional<WireSolution> solution;
    refusalOf([&] { solution = solve(model, frequencyMhz, ground, heights, turnedDegrees); });
    if (solution) {
        last = {model, frequencyMhz, ground, heights, turnedDegrees, *solution};
    }
    return solution;
}

} // namespace AetherSDR
