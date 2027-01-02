#include "core/terrain/TerrainAnalysis.h"

#include "core/terrain/TerrainAntennaModel.h"
#include "core/terrain/TerrainFullWave.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace AetherSDR {
namespace {

using Complex = std::complex<double>;

constexpr double kPi = std::numbers::pi;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kHalfPi = kPi / 2.0;
constexpr double kRadPerDeg = kPi / 180.0;
constexpr double kBinRad = TerrainPattern::kStepDegrees * kRadPerDeg;
constexpr double kMaxOutRad = 35.0 * kRadPerDeg;
constexpr double kLightFtMhz = 983.5712;
constexpr double kFarPointFt = 100000.0;
constexpr double kMinDiffraction = 0.1;
constexpr int kLowestLaunchBin = -220;
constexpr int kHighestLaunchBin = 140;
// Averaging the top angles needs rays two steps above them.
constexpr int kHighestLossyLaunchBin = 142;
constexpr int kBins = 182;

struct AntennaShape {
    double beamwidthDeg;
    double fieldGain;
};

// OpenHFTA's antennas.
AntennaShape antennaShape(TerrainAntenna antenna)
{
    switch (antenna) {
    case TerrainAntenna::Dipole: return {90.0, 1.281};
    case TerrainAntenna::Yagi2: return {70.0, 1.884};
    case TerrainAntenna::Yagi3: return {65.0, 2.239};
    case TerrainAntenna::Yagi4: return {60.0, 2.661};
    case TerrainAntenna::Yagi5: return {55.0, 2.985};
    case TerrainAntenna::Yagi6: return {50.0, 3.548};
    case TerrainAntenna::Yagi8: return {45.0, 3.981};
    default: break;
    }
    return {90.0, 1.281};
}

// The UTD transition function F(x) for x >= 0: a series for small x, linear
// interpolation from Kouyoumjian and Pathak's table, then the asymptote.
Complex transition(double x)
{
    struct Row {
        double x;
        Complex slope;
        Complex value;
    };
    static constexpr std::array<Row, 7> kTable{{
        {0.5, {0.5195, 0.0025}, {0.6768, 0.2682}},
        {0.7, {0.3355, -0.0655}, {0.7439, 0.2549}},
        {1.0, {0.2187, -0.0757}, {0.8095, 0.2322}},
        {1.5, {0.127, -0.068}, {0.873, 0.1982}},
        {2.3, {0.0638, -0.0506}, {0.924, 0.1577}},
        {4.0, {0.0246, -0.0296}, {0.9658, 0.1073}},
        {5.5, {0.0093, -0.0163}, {0.9797, 0.0828}},
    }};

    if (x <= 0.3) {
        const double root = 1.253 * std::sqrt(x);
        return std::polar(1.0, x) * Complex(root - 0.6667 * x * x, root - 2.0 * x);
    }
    if (x > 5.5) {
        return {1.0 - 0.75 / (x * x), 0.5 / x};
    }
    const auto row = std::ranges::find_if(kTable, [x](const Row& r) { return x < r.x; });
    const Row& r = row == kTable.end() ? kTable.back() : *row;
    return (x - r.x) * r.slope + r.value;
}

// One edge of the profile as a wave arriving at `incidence` meets it.
// Angles around the edge are measured from the face on the antenna's side.
struct Wedge {
    double nearSlope;
    double n;
    double incident;
    double firstScan;
    int scanSteps;

    Wedge(double slopeIn, double slopeOut, double incidence)
        : nearSlope(slopeIn)
    {
        const double inner = kPi - slopeIn + slopeOut;
        n = 2.0 - inner / kPi;
        incident = slopeIn - incidence;
        firstScan = kTwoPi - inner - kBinRad;
        const double last = slopeOut > slopeIn
            ? kTwoPi - inner - 30.0 * kRadPerDeg
            : kPi - incident - 10.0 * kRadPerDeg;
        scanSteps = static_cast<int>(4.0 * std::abs(firstScan - last) / kRadPerDeg);
    }

    double scanAngle(int step) const { return firstScan - (step + 1) * kBinRad; }
    double rayAngle(double around) const { return kPi - around + nearSlope; }
    double aroundAngle(double ray) const { return kPi - ray + nearSlope; }
};

struct Polar {
    double magnitude;
    double phase;
};

struct Trace {
    double amplitude{1.0};
    double phase{0.0};
    double height{0.0};
    double angle{0.0};
    double slantFt{0.0};
    bool cleared{false};
    bool hit{false};
};

class Solver {
public:
    Solver(const TerrainRequest& request, const std::atomic<bool>* cancelled)
        : m_cancelled(cancelled)
        , m_lossy(request.model == TerrainModel::LossyGround)
        , m_elements(request.elements)
        , m_lambda(kLightFtMhz / request.frequencyMhz)
        , m_k(kTwoPi / m_lambda)
        , m_soil(request.ground.relativePermittivity,
                 -request.ground.conductivitySm * 18000.0 / request.frequencyMhz)
    {
        const AntennaShape shape = antennaShape(request.antenna);
        m_patternScale = 60.0 / shape.beamwidthDeg;
        m_elementGain = shape.fieldGain / std::sqrt(static_cast<double>(m_elements.size()));
        if (m_lossy) {
            m_sources = terrainAntennaSources(request).horizontal;
        }
        buildProfile(request.profile);
        m_isEdge.assign(m_points.size(), false);
        m_direct.assign(m_elements.size(), std::vector<Direct>(m_points.size()));
    }

    std::optional<TerrainPattern> run(bool diffraction)
    {
        if (diffraction) {
            findEdges();
            addSingleEdges();
            addEdgePairs();
        }
        addRays();
        if (isCancelled()) {
            return std::nullopt;
        }
        return pattern();
    }

private:
    struct Direct {
        bool visible{false};
        double angle{0.0};
        double slantFt{0.0};
    };

    enum class EdgeSearch {
        Diffracted,
        NotReached,
        Stopped,
    };

    bool isCancelled() const
    {
        return m_cancelled != nullptr && m_cancelled->load(std::memory_order_relaxed);
    }
    double dx(std::size_t i) const { return m_points[i].distanceFt - m_points[i - 1].distanceFt; }
    double dh(std::size_t i) const { return m_points[i].heightFt - m_points[i - 1].heightFt; }
    double slope(std::size_t i) const { return std::atan2(dh(i), dx(i)); }
    double height(std::size_t i) const { return m_points[i].heightFt; }
    double elementHeight(std::size_t e) const { return height(0) + m_elements[e].heightFt; }
    // Path phase is counted as +ks here, so the antenna's enters conjugated.
    double elementPhase(std::size_t e, double angle) const
    {
        if (m_lossy) {
            return -std::arg(m_sources[e].field(angle));
        }
        return m_elements[e].outOfPhase ? kPi : 0.0;
    }
    double elementField(std::size_t e, double angle) const
    {
        return m_lossy ? std::abs(m_sources[e].field(angle))
                       : std::cos(angle * m_patternScale) * m_elementGain;
    }

    // Points that differ in height by less than an eighth of a wavelength from
    // the last one kept are dropped, and the last height runs on level.
    void buildProfile(const std::vector<TerrainPoint>& profile)
    {
        const TerrainPoint last = profile[profile.size() - 1];
        const bool extend = last.distanceFt < kFarPointFt;
        m_points = {profile[0], profile[1]};
        for (std::size_t i = 2; i + (extend ? 0 : 1) < profile.size(); ++i) {
            if (std::abs(profile[i].heightFt - m_points.back().heightFt) >= m_lambda / 8.0) {
                m_points.push_back(profile[i]);
            }
        }
        if (extend) {
            m_points.push_back({kFarPointFt, last.heightFt});
        } else if (profile.size() > 2) {
            m_points.push_back(last);
        }
    }

    Complex fresnel(double grazing) const
    {
        const double s = std::sin(std::abs(grazing));
        const Complex root = std::sqrt(m_soil - (1.0 - s * s));
        return (s - root) / (s + root);
    }

    // `outgoing` is the reflected ray's elevation. Path phase is counted as
    // +ks here, so a coefficient defined for exp(+jwt) enters conjugated.
    Polar reflection(double outgoing, double segmentSlope) const
    {
        if (!m_lossy) {
            const Complex gamma = fresnel(outgoing);
            return {std::abs(gamma), std::arg(gamma)};
        }
        const Complex gamma = fresnel(outgoing - segmentSlope);
        return {std::abs(gamma), -std::arg(gamma)};
    }

    Polar diffraction(const Wedge& wedge, double distanceFt, double around) const
    {
        if (wedge.n < 0.501) {
            return {0.0, 0.0};
        }
        const double waves = distanceFt / m_lambda;
        const auto term = [&](double psi, double sign) {
            const double turns =
                std::trunc((psi / kTwoPi + sign * 0.5) / wedge.n
                           + std::copysign(0.5, psi / kTwoPi + sign * 0.5));
            const double delta = turns * kTwoPi * wedge.n - psi;
            const double c = std::cos(delta / 2.0);
            const double x = 2.0 * c * c * kTwoPi * waves;
            const double cotArg = (kPi + sign * psi) / (2.0 * wedge.n);
            if (x >= 1e-10) {
                return transition(x) / std::tan(cotArg);
            }
            if (std::abs(std::cos(cotArg)) < 0.001) {
                return Complex{};
            }
            const double root = std::copysign(std::sqrt(kTwoPi * waves), kPi + sign * psi);
            return wedge.n
                * (root * Complex(1.7725, 1.7725)
                   - (kPi - delta * sign) * kTwoPi * waves * Complex(0.0, 2.0));
        };

        Complex nearFace{-1.0};
        Complex farFace{-1.0};
        if (m_lossy) {
            nearFace = fresnel(std::asin(std::abs(std::sin(wedge.incident))));
            farFace = fresnel(std::asin(std::abs(std::sin(wedge.n * kPi - around))));
        }
        const double minus = around - wedge.incident;
        const double plus = around + wedge.incident;
        const Complex sum = term(minus, 1.0) + term(minus, -1.0)
            + farFace * term(plus, 1.0) + nearFace * term(plus, -1.0);
        const Complex d =
            sum * Complex(-1.0, 1.0) * (0.056269769 / (wedge.n * std::sqrt(waves)));
        const double grazing = wedge.incident <= 10.0 * kRadPerDeg ? 0.5 : 1.0;
        return {std::abs(d) * grazing, std::arg(d)};
    }

    // Follows a ray from point `from` to point `to`, reflecting off any
    // segment it meets.
    Trace trace(std::size_t from, std::size_t to, double angle, double phase) const
    {
        Trace t;
        t.angle = angle;
        t.phase = phase;
        double h = height(from);
        for (std::size_t i = from + 1; i <= to; ++i) {
            t.height = h + std::tan(t.angle) * dx(i);
            if (t.height + 0.001 > height(i)) {
                const double slant = dx(i) / std::cos(t.angle);
                t.slantFt += slant;
                t.phase += slant * m_k;
                if (!m_lossy) {
                    t.amplitude = 1.0;
                }
            } else {
                const double rise = dh(i) / dx(i);
                const double along = (h - height(i - 1)) / (rise - std::tan(t.angle));
                const double inSlant = along / std::cos(t.angle);
                t.phase += inSlant * m_k;
                t.slantFt += m_lossy ? inSlant : along + m_points[i - 1].distanceFt;
                t.angle = 2.0 * slope(i) - t.angle;
                if (std::abs(t.angle) >= kHalfPi) {
                    t.angle = -kHalfPi;
                    return t;
                }
                const double outSlant = (dx(i) - along) / std::cos(t.angle);
                t.height = std::sin(t.angle) * outSlant + rise * along + height(i - 1);
                t.slantFt += outSlant;
                const Polar r = reflection(t.angle, slope(i));
                t.phase += outSlant * m_k + r.phase;
                t.amplitude = m_lossy ? t.amplitude * r.magnitude : r.magnitude;
            }
            h = t.height;
        }
        t.cleared = height(to) + 0.01 < t.height;
        t.hit = !t.cleared && std::abs(t.height - height(to)) < 0.01;
        return t;
    }

    void add(int bin, double amplitude, double phase, double exitHeight)
    {
        if (bin >= 0 && bin < kBins) {
            m_field[bin] += std::polar(1.0, phase - m_k * exitHeight * std::sin(bin * kBinRad))
                * amplitude;
        }
    }

    // Scans the directions a wave can leave an edge in, and follows each one
    // off the end of the profile.
    void scanEdge(std::size_t edge, const Wedge& wedge, double distanceFt, double amplitude,
                  double phase, bool mustClear)
    {
        // The directions, and so the paths, depend on the edge alone: waves
        // that reach the same edge one after another share them.
        if (m_exitEdge != edge) {
            m_exitEdge = edge;
            m_exits.clear();
        }
        for (int step = 0; step < wedge.scanSteps; ++step) {
            const double around = wedge.scanAngle(step);
            if (static_cast<std::size_t>(step) == m_exits.size()) {
                const double ray = wedge.rayAngle(around);
                Trace out;
                out.angle = -kHalfPi;
                m_exits.push_back(ray > kHalfPi ? out : trace(edge, m_points.size() - 1, ray, 0.0));
            }
            const Trace& out = m_exits[static_cast<std::size_t>(step)];
            if ((mustClear && !out.cleared) || out.angle < 0.0 || out.angle > kMaxOutRad) {
                continue;
            }
            const Polar d = diffraction(wedge, distanceFt, around);
            if (d.magnitude < kMinDiffraction) {
                continue;
            }
            add(static_cast<int>(std::lround(out.angle / kBinRad)),
                out.amplitude * d.magnitude * amplitude, phase - d.phase + out.phase, out.height);
        }
    }

    void findEdges()
    {
        for (std::size_t i = 1; i + 1 < m_points.size(); ++i) {
            const double turnDeg = std::abs(slope(i + 1) - slope(i)) / kRadPerDeg;
            if (turnDeg <= 0.5 * kRadPerDeg || std::hypot(dx(i + 1), dh(i + 1)) <= 0.01 * m_lambda) {
                continue;
            }
            m_isEdge[i] = true;
            m_edges.push_back(i);
            for (std::size_t e = 0; e < m_elements.size(); ++e) {
                const double x = m_points[i].distanceFt;
                const double angle = std::atan2(height(i) - elementHeight(e), x);
                bool visible = true;
                for (std::size_t j = 1; j <= i && visible; ++j) {
                    visible = elementHeight(e) + std::tan(angle) * m_points[j].distanceFt + 0.001
                        >= height(j);
                }
                if (visible) {
                    m_direct[e][i] = {true, angle, x / std::cos(angle)};
                }
            }
        }
    }

    void addSingleEdges()
    {
        for (const std::size_t i : m_edges) {
            for (std::size_t e = 0; e < m_elements.size(); ++e) {
                const Direct& direct = m_direct[e][i];
                if (!direct.visible) {
                    continue;
                }
                if (isCancelled()) {
                    return;
                }
                scanEdge(i, Wedge(slope(i), slope(i + 1), direct.angle), direct.slantFt,
                         elementField(e, direct.angle),
                         direct.slantFt * m_k + elementPhase(e, direct.angle), true);
            }
        }
    }

    void addEdgePairs()
    {
        for (std::size_t b = 1; b < m_edges.size(); ++b) {
            for (std::size_t a = 0; a < b; ++a) {
                const std::size_t first = m_edges[a];
                const std::size_t second = m_edges[b];
                if (second - first == 1) {
                    continue;
                }
                if (isCancelled()) {
                    return;
                }
                const double angle =
                    std::atan2(height(second) - height(first),
                               m_points[second].distanceFt - m_points[first].distanceFt);
                const Trace between = trace(first, second, angle, 0.0);
                if (!between.hit) {
                    continue;
                }
                // Past the first edge the whole stack is one wave.
                Complex wave;
                for (std::size_t e = 0; e < m_elements.size(); ++e) {
                    const Direct& direct = m_direct[e][first];
                    if (!direct.visible) {
                        continue;
                    }
                    const Wedge wedge(slope(first), slope(first + 1), direct.angle);
                    const double phase = direct.slantFt * m_k + elementPhase(e, direct.angle);
                    const Polar d = diffraction(wedge, m_lossy ? direct.slantFt : phase / m_k,
                                                wedge.aroundAngle(angle));
                    wave += std::polar(1.0, phase - d.phase)
                        * (d.magnitude * elementField(e, direct.angle));
                }
                if (wave != Complex{}) {
                    scanEdge(second, Wedge(slope(second), slope(second + 1), angle),
                             between.slantFt, std::abs(wave),
                             std::arg(wave) + m_k * between.slantFt, true);
                }
            }
        }
    }

    // Direct and reflected rays, one per launch angle. A reflected ray that
    // heads for an edge is aimed at it exactly, and diffracts there instead.
    void addRays()
    {
        for (std::size_t e = 0; e < m_elements.size(); ++e) {
            std::size_t lastEdge = 0;
            const int highest = m_lossy ? kHighestLossyLaunchBin : kHighestLaunchBin;
            for (int bin = kLowestLaunchBin; bin <= highest; ++bin) {
                if (isCancelled()) {
                    return;
                }
                addRay(e, bin * kBinRad, lastEdge);
            }
        }
    }

    void addRay(std::size_t e, double launch, std::size_t& lastEdge)
    {
        double angle = launch;
        double h = elementHeight(e);
        double next = h;
        double amplitude = elementField(e, launch);
        double phase = elementPhase(e, launch);
        for (std::size_t i = 1; i < m_points.size(); ++i) {
            next = h + std::tan(angle) * dx(i);
            if (next > height(i)) {
                phase += m_k * dx(i) / std::cos(angle);
                h = next;
                continue;
            }
            const double rise = dh(i) / dx(i);
            const double along = (h - height(i - 1)) / (rise - std::tan(angle));
            phase += m_k * along / std::cos(angle);
            angle = 2.0 * slope(i) - angle;
            if (angle >= kHalfPi) {
                return;
            }
            const double slant = (dx(i) - along) / std::cos(angle);
            next = std::sin(angle) * slant + rise * along + height(i - 1);
            const Polar r = reflection(angle, slope(i));
            phase += m_k * slant + r.phase;
            const double reflected = amplitude * r.magnitude;
            if (m_lossy) {
                amplitude = reflected;
            }

            if (lastEdge < i) {
                double ahead = next;
                for (std::size_t j = i + 1; j < m_points.size(); ++j) {
                    ahead += std::tan(angle) * dx(j);
                    if (!m_isEdge[j] || std::abs(ahead - height(j)) >= 100.0) {
                        continue;
                    }
                    lastEdge = j;
                    double searched = reflected;
                    double searchedAngle = angle;
                    const EdgeSearch found =
                        reflectToEdge(e, j, launch, std::abs(ahead - height(j)), r.phase, searched,
                                      searchedAngle);
                    if (found != EdgeSearch::NotReached) {
                        return;
                    }
                    if (!m_lossy) {
                        // OpenHFTA resumes from the height before the
                        // reflection, as the search left the ray.
                        amplitude = searched;
                        angle = searchedAngle;
                        next = h;
                    }
                    break;
                }
            }
            h = next;
        }
        add(static_cast<int>(std::lround(angle / kBinRad)), amplitude, phase, next);
    }

    EdgeSearch reflectToEdge(std::size_t e, std::size_t edge, double launch, double firstError,
                             double reflectionPhase, double& amplitude,
                             double& rayAngle)
    {
        constexpr int kMaxTries = 10000;
        constexpr double kCoarse = 0.05 * kRadPerDeg;
        constexpr double kFine = 0.001 * kRadPerDeg;
        const double incomingAmplitude = amplitude;
        double aim = launch;
        double direction = 1.0;
        double slantFt = 0.0;
        double arrival = 0.0;
        double strength = 1.0;
        double totalReflectionPhase = 0.0;

        for (int tries = 0;; ++tries) {
            if (tries > kMaxTries) {
                return EdgeSearch::NotReached;
            }
            if (isCancelled()) {
                return EdgeSearch::Stopped;
            }
            double angle = aim;
            double h = elementHeight(e);
            double next = h;
            slantFt = 0.0;
            arrival = m_lossy ? aim : 0.0;
            strength = 1.0;
            totalReflectionPhase = 0.0;
            for (std::size_t i = 1; i <= edge; ++i) {
                next = h + std::tan(angle) * dx(i);
                if (next > height(i)) {
                    slantFt += dx(i) / std::cos(angle);
                    h = next;
                    continue;
                }
                const double rise = dh(i) / dx(i);
                const double along = (h - height(i - 1)) / (rise - std::tan(angle));
                slantFt += along / std::cos(angle);
                angle = 2.0 * slope(i) - angle;
                if (i < edge) {
                    arrival = angle;
                }
                if (angle >= kHalfPi) {
                    angle = -kHalfPi;
                    continue;
                }
                const double slant = (dx(i) - along) / std::cos(angle);
                slantFt += slant;
                const Polar r = reflection(angle, slope(i));
                reflectionPhase = r.phase;
                totalReflectionPhase += r.phase;
                strength *= r.magnitude;
                amplitude = incomingAmplitude * r.magnitude;
                next = std::sin(angle) * slant + rise * along + height(i - 1);
                h = next;
            }

            const double error = std::abs(next - height(edge));
            if (error <= 0.1) {
                break;
            }
            if (firstError < error) {
                direction = -1.0;
            }
            aim -= direction * (error > 10.0 ? kCoarse : kFine);
            if (!(error <= 1000.0) || slope(edge) <= 0.0) {
                return EdgeSearch::NotReached;
            }
        }

        const Direct& direct = m_direct[e][edge];
        const double directFt = m_points[edge].distanceFt / std::cos(direct.angle);
        if (std::abs(slantFt - directFt) < 0.1 * m_lambda
            && std::abs(aim) - std::abs(direct.angle) < 0.0044) {
            rayAngle = aim;
            return EdgeSearch::NotReached;
        }
        const double phase = m_k * slantFt + elementPhase(e, aim)
            + (m_lossy ? totalReflectionPhase : reflectionPhase);
        scanEdge(edge, Wedge(slope(edge), slope(edge + 1), arrival), slantFt,
                 elementField(e, aim) * (m_lossy ? strength : 1.0), phase, false);
        return EdgeSearch::Diffracted;
    }

    // Averages neighbouring angles, because rays land unevenly across them.
    TerrainPattern pattern() const
    {
        constexpr double kFloorDb = -30.0;
        TerrainPattern result;
        result.gainDbi.fill(kFloorDb);
        for (std::size_t i = 2; i < TerrainPattern::kAngles; ++i) {
            double sum = 0.0;
            for (std::size_t bin = i - 1; bin <= i + 3; ++bin) {
                sum += std::max(std::abs(m_field[bin]), 1e-4);
            }
            result.gainDbi[i] = 20.0 * std::log10(sum / 5.0);
        }
        return result;
    }

    const std::atomic<bool>* m_cancelled;
    bool m_lossy;
    std::vector<TerrainAntennaElement> m_elements;
    std::vector<FullWaveSource> m_sources;
    double m_lambda;
    double m_k;
    Complex m_soil;
    double m_patternScale{1.0};
    double m_elementGain{1.0};
    std::vector<TerrainPoint> m_points;
    std::vector<bool> m_isEdge;
    std::vector<std::size_t> m_edges;
    std::vector<std::vector<Direct>> m_direct;
    std::size_t m_exitEdge{0};
    std::vector<Trace> m_exits;
    std::array<Complex, kBins> m_field{};
};

} // namespace

namespace {

std::optional<TerrainPattern> fullWavePattern(const TerrainRequest& request,
                                              const std::atomic<bool>* cancelled)
{
    constexpr double kFloorDb = -30.0;
    constexpr std::size_t kFirst = 2;
    FullWaveRequest wave;
    wave.profile = request.profile;
    wave.frequencyMhz = request.frequencyMhz;
    wave.ground = request.ground;
    wave.earthCurvature = request.earthCurvature;
    for (std::size_t i = kFirst; i < TerrainPattern::kAngles; ++i) {
        wave.anglesDegrees.push_back(TerrainPattern::angleDegrees(i));
    }
    TerrainSources sources = terrainAntennaSources(request, cancelled);
    if (sources.horizontal.empty() && sources.vertical.empty()) {
        return std::nullopt;
    }
    // The two polarizations do not mix over this ground, so their power adds.
    std::vector<double> power(wave.anglesDegrees.size());
    for (const bool vertical : {false, true}) {
        wave.verticalPolarization = vertical;
        wave.sources = std::move(vertical ? sources.vertical : sources.horizontal);
        if (wave.sources.empty()) {
            continue;
        }
        const std::optional<std::vector<double>> field = fullWaveField(wave, cancelled);
        if (!field) {
            return std::nullopt;
        }
        for (std::size_t i = 0; i < power.size(); ++i) {
            power[i] += (*field)[i] * (*field)[i];
        }
    }
    TerrainPattern result;
    result.gainDbi.fill(kFloorDb);
    for (std::size_t i = kFirst; i < TerrainPattern::kAngles; ++i) {
        result.gainDbi[i] = 10.0 * std::log10(std::max(power[i - kFirst], 1e-8));
    }
    return result;
}

} // namespace

double terrainVerticalLengthFt(TerrainAntenna antenna, const TerrainAntennaOptions& options,
                               double frequencyMhz)
{
    const double wavelength = 983.5712 / frequencyMhz;
    if (antenna == TerrainAntenna::VerticalDipole) {
        return 0.475 * wavelength;
    }
    if (!isVerticalAntenna(antenna)) {
        return 0.0;
    }
    return options.lengthFt > 0.0
        ? std::clamp(options.lengthFt, 0.05 * wavelength, 0.625 * wavelength) : 0.2425 * wavelength;
}

bool terrainAntennaCovers(TerrainAntenna antenna, double frequencyMhz)
{
    return antenna != TerrainAntenna::Tribander || (frequencyMhz >= 14.0 && frequencyMhz <= 14.35)
        || (frequencyMhz >= 21.0 && frequencyMhz <= 21.45)
        || (frequencyMhz >= 28.0 && frequencyMhz <= 29.7);
}

bool isValidTerrainRequest(const TerrainRequest& request)
{
    const std::vector<TerrainPoint>& profile = request.profile;
    if (profile.size() < 2 || profile.size() > kTerrainMaxPoints
        || profile.front().distanceFt != 0.0) {
        return false;
    }
    double lowest = kTerrainMaxHeightFt;
    double highest = -kTerrainMaxHeightFt;
    for (std::size_t i = 0; i < profile.size(); ++i) {
        if (!std::isfinite(profile[i].distanceFt) || !std::isfinite(profile[i].heightFt)
            || profile[i].distanceFt > kTerrainMaxDistanceFt
            || std::abs(profile[i].heightFt) > kTerrainMaxHeightFt
            || (i > 0
                && profile[i].distanceFt - profile[i - 1].distanceFt < kTerrainMinSpacingFt)) {
            return false;
        }
        lowest = std::min(lowest, profile[i].heightFt);
        highest = std::max(highest, profile[i].heightFt);
    }
    if (highest - lowest > kTerrainMaxReliefFt) {
        return false;
    }
    if ((usesWires(request.antenna) && request.model != TerrainModel::FullWave)
        || (!isStackable(request.antenna) && request.elements.size() != 1)
        || !terrainAntennaCovers(request.antenna, request.frequencyMhz)) {
        return false;
    }
    const TerrainAntennaOptions& options = request.options;
    if (!std::isfinite(options.turnedDegrees) || !(options.lengthFt >= 0.0)
        || !(options.cutForMhz == 0.0 || (options.cutForMhz >= 1.8 && options.cutForMhz <= 54.0))
        || options.radials < kTerrainMinRadials || options.radials > kTerrainMaxRadials
        || !(options.gainDbi >= kTerrainMinGainDbi && options.gainDbi <= kTerrainMaxGainDbi)
        || (request.antenna == TerrainAntenna::OwnModel && !options.model)) {
        return false;
    }
    const bool onGround = request.antenna == TerrainAntenna::VerticalOnGround;
    const bool own = request.antenna == TerrainAntenna::OwnModel;
    if (request.elements.empty() || request.elements.size() > kTerrainMaxElements
        || !std::ranges::all_of(request.elements, [=](const TerrainAntennaElement& element) {
               return (onGround ? element.heightFt == 0.0
                                : element.heightFt > 0.0 || (own && element.heightFt == 0.0))
                   && element.heightFt <= kTerrainMaxElementFt;
           })) {
        return false;
    }
    return request.frequencyMhz >= 1.8 && request.frequencyMhz <= 54.0
        && request.ground.relativePermittivity >= kTerrainMinPermittivity
        && request.ground.relativePermittivity <= kTerrainMaxPermittivity
        && request.ground.conductivitySm >= 0.0
        && request.ground.conductivitySm <= kTerrainMaxConductivitySm;
}

std::optional<TerrainPattern> analyzeTerrain(const TerrainRequest& request,
                                             const std::atomic<bool>* cancelled)
{
    if (!isValidTerrainRequest(request)) {
        return std::nullopt;
    }
    if (request.model == TerrainModel::FullWave) {
        return fullWavePattern(request, cancelled);
    }
    return Solver(request, cancelled).run(request.diffraction);
}

} // namespace AetherSDR
