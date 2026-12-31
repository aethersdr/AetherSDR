// Socket-free test of DiversitySteering: made-up antennas with a known answer.

#include "core/DiversitySteering.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <random>
#include <vector>

using namespace AetherSDR;
using Cplx = std::complex<double>;

namespace {
int g_failed = 0;
void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    g_failed += ok ? 0 : 1;
}

constexpr double kRate = 24000.0;
constexpr double kPi = std::numbers::pi;
const DiversitySteering::Band kWanted{300.0, 2700.0};
const DiversitySteering::Band kNeighbor{3300.0, 5700.0};

struct Scene {
    Cplx wantedOnB{0.8, 0.0};
    Cplx neighborOnB{0.0, 0.7};
    double neighbor{10.0};
    double noise{0.03};
};

// Many tones per band, so each band acts like speech or noise.
void feed(DiversitySteering& s, const Scene& scene, double seconds, unsigned seed = 1)
{
    std::mt19937 rng(seed);
    std::normal_distribution<double> gauss;
    std::uniform_real_distribution<double> any(0.0, 2.0 * kPi);
    struct Tone { double hz; double phase; bool wanted; };
    std::vector<Tone> tones;
    for (int i = 0; i < 24; ++i) {
        tones.push_back({400.0 + i * 93.7, any(rng), true});
        tones.push_back({3400.0 + i * 93.7, any(rng), false});
    }
    const int count = static_cast<int>(seconds * kRate);
    std::vector<std::complex<float>> a(count);
    std::vector<std::complex<float>> b(count);
    for (int n = 0; n < count; ++n) {
        Cplx w;
        Cplx q;
        for (const Tone& t : tones) {
            (t.wanted ? w : q) += std::polar(0.2, t.phase + 2.0 * kPi * t.hz * n / kRate);
        }
        q *= scene.neighbor;
        a[n] = std::complex<float>(w + q + scene.noise * Cplx(gauss(rng), gauss(rng)));
        b[n] = std::complex<float>(w * scene.wantedOnB + q * scene.neighborOnB
                                   + scene.noise * Cplx(gauss(rng), gauss(rng)));
    }
    // Uneven pieces, as packets arrive.
    for (int at = 0, piece = 1; at < count; at += piece, piece = piece % 487 + 61) {
        s.process(a.data() + at, b.data() + at, std::min(piece, count - at));
    }
}

double db(double power) { return 10.0 * std::log10(power); }
Cplx weight(const DiversitySteering::Setting& s, double offset)
{
    return std::polar(s.gain, offset - s.phaseRad);
}
} // namespace

int main()
{
    const double offset = 2.0;  // the radio's own, arbitrary
    {
        DiversitySteering s(kRate, kWanted, kNeighbor);
        report("no advice before anything was heard", !s.advise(offset, 0.0, 1.0));
        const Scene scene;
        feed(s, scene, 2.0);
        const auto best = s.advise(offset, 0.0, 1.0);
        report("a neighbor from another direction gives advice", best.has_value());
        if (best) {
            const Cplx w = weight(*best, offset);
            const double neighbor = db(std::norm(1.0 + w * scene.neighborOnB));
            const double wanted = db(std::norm(1.0 + w * scene.wantedOnB));
            std::printf("       neighbor %.1f dB, wanted %.1f dB, expected better %.1f dB\n",
                        neighbor, wanted, best->improvementDb);
            report("the neighbor drops by 25 dB or more", neighbor < -25.0);
            report("the wanted signal stays", wanted > -3.0);
            report("the setting is one the radio takes", best->phaseRad >= 0.0
                       && best->phaseRad < 2.0 * kPi && best->gain >= 0.0
                       && best->gain <= DiversitySteering::kMaxGain);
            report("no more advice once it is set", !s.advise(offset, best->phaseRad, best->gain));
        }
    }
    {
        // The wanted station is the loud one: it must not be nulled.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        Scene scene;
        scene.neighbor = 0.05;
        feed(s, scene, 2.0);
        const auto best = s.advise(offset, 0.0, 1.0);
        const Cplx w = best ? weight(*best, offset) : std::polar(1.0, offset);
        report("a loud wanted signal is never nulled", db(std::norm(1.0 + w * scene.wantedOnB)) > -3.0);
    }
    {
        // Both from the same direction: nothing to gain, so nothing moves far.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        Scene scene;
        scene.neighborOnB = scene.wantedOnB;
        scene.noise = 1e-4;
        feed(s, scene, 2.0);
        const auto best = s.advise(offset, offset, 1.0);
        report("the same direction leaves the controls alone", !best);
    }
    {
        // Weaker on the second antenna than the gain can make up for.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        Scene scene;
        scene.neighborOnB = {0.0, 0.25};
        scene.wantedOnB = {0.05, 0.0};
        feed(s, scene, 2.0);
        const auto best = s.advise(offset, 0.0, 0.0);
        report("a null out of reach stops at the gain limit",
               best && std::abs(best->gain - DiversitySteering::kMaxGain) < 0.01);
        report("and still helps", best && best->improvementDb > 4.0);
    }
    {
        // The three-step calibration against the radio's measured ESC math.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        Scene scene;
        scene.wantedOnB = std::polar(0.4, -1.1);
        feed(s, scene, 2.0);
        std::array<double, 3> power{};
        for (int i = 0; i < 3; ++i) {
            power[i] = std::norm(1.0 + std::polar(1.0, offset - 2.0 * kPi * i / 3.0) * scene.wantedOnB);
        }
        const auto found = s.escOffset(power);
        report("three levels give the radio's phase offset",
               found && std::abs(std::remainder(*found - offset, 2.0 * kPi)) < 0.03);
        report("equal levels give none", !s.escOffset({1.0, 1.0, 1.0}));
    }
    {
        DiversitySteering s(kRate, kWanted, kNeighbor);
        feed(s, {}, 2.0);
        s.setHeld(true);
        report("no advice while held", !s.advise(offset, 0.0, 1.0));
        feed(s, {}, 2.0);
        s.setHeld(false);
        report("a release starts over", !s.advise(offset, 0.0, 1.0));
        Scene moved;
        moved.neighborOnB = {-0.6, 0.0};
        feed(s, moved, 2.0);
        const auto best = s.advise(offset, 0.0, 0.0);
        report("only what came after the release counts",
               best && db(std::norm(1.0 + weight(*best, offset) * moved.neighborOnB)) < -25.0);
    }
    {
        // The neighbor turns up from elsewhere: the measurement follows.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        feed(s, {}, 2.0);
        Scene moved;
        moved.neighborOnB = {-0.6, 0.2};
        feed(s, moved, 4.0, 2);
        const auto best = s.advise(offset, 0.0, 0.0);
        report("the setting follows a change",
               best && db(std::norm(1.0 + weight(*best, offset) * moved.neighborOnB)) < -25.0);
    }
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
