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
    double splatter{0.02};  // of the neighbor, inside the passband
    double noise{0.01};
    bool pauses{true};
    double start{0.0};  // seconds, to go on from an earlier piece
};

// Many tones per band, switched like syllables, so each band acts like speech.
void feed(DiversitySteering& s, const Scene& scene, double seconds, unsigned seed = 1)
{
    std::mt19937 rng(seed);
    std::normal_distribution<double> gauss;
    std::uniform_real_distribution<double> any(0.0, 2.0 * kPi);
    enum Kind { Wanted, Neighbor, Splatter };
    struct Tone { double hz; double phase; Kind kind; };
    std::vector<Tone> tones;
    for (int i = 0; i < 24; ++i) {
        tones.push_back({400.0 + i * 93.7, any(rng), Wanted});
        tones.push_back({3400.0 + i * 93.7, any(rng), Neighbor});
        tones.push_back({420.0 + i * 91.3, any(rng), Splatter});
    }
    const int count = static_cast<int>(seconds * kRate);
    std::vector<std::complex<float>> a(count);
    std::vector<std::complex<float>> b(count);
    for (int n = 0; n < count; ++n) {
        Cplx w;
        Cplx q;
        for (const Tone& t : tones) {
            const Cplx v = std::polar(0.2, t.phase + 2.0 * kPi * t.hz * n / kRate);
            if (t.kind == Wanted) {
                w += v;
            } else {
                q += t.kind == Neighbor ? v : scene.splatter * v;
            }
        }
        if (scene.pauses && std::fmod(scene.start + n / kRate, 0.31) < 0.13) {
            w = 0.0;
        }
        q *= std::fmod(scene.start + n / kRate, 0.47) < 0.12 ? 0.0 : scene.neighbor;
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
// Wanted over splatter and noise in the passband, against antenna a alone.
double betterDb(const Scene& s, Cplx w)
{
    const double bad = std::norm(s.neighbor * s.splatter);
    const double noise = 2.0 * s.noise * s.noise * 0.1 / (0.04 * 24.0);  // in the passband
    return db(std::norm(1.0 + w * s.wantedOnB) * (bad + noise)
              / (bad * std::norm(1.0 + w * s.neighborOnB) + noise * (1.0 + std::norm(w))));
}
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
        const std::vector<float> map = s.map(offset);
        report("the map has every setting", map.size() == 72 * 21);
        if (best && map.size() == 72 * 21) {
            const auto top = std::distance(map.begin(), std::max_element(map.begin(), map.end()));
            const Cplx there = std::polar(0.1 * static_cast<double>(top % 21), -2.0 * kPi * static_cast<double>(top / 21) / 72.0);
            const double apart = std::abs(there - std::polar(best->gain, -best->phaseRad));
            std::printf("       the map's best is %.2f from the advice, %.1f dB\n", apart, map[static_cast<std::size_t>(top)]);
            report("the map is brightest where the advice is", apart < 0.25);
            report("gain 0 is the first antenna alone", map[0] == 0.0f && map[21 * 36] == 0.0f);
        }
        if (best) {
            const Cplx w = weight(*best, offset);
            const double neighbor = db(std::norm(1.0 + w * scene.neighborOnB));
            const double wanted = db(std::norm(1.0 + w * scene.wantedOnB));
            std::printf("       neighbor %.1f dB, wanted %.1f dB, expected better %.1f dB\n",
                        neighbor, wanted, best->improvementDb);
            report("the neighbor drops by 20 dB or more", neighbor < -20.0);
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
        // A strong neighbor that stays in his own channel. Nulling him would
        // cost most of the wanted signal, which comes from nearly the same way.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        Scene scene;
        scene.splatter = 0.0;
        scene.noise = 0.1;  // 25 dB below the wanted signal
        scene.neighborOnB = {0.8, 0.15};
        feed(s, scene, 4.0);
        const auto best = s.advise(offset, 0.0, 0.0);
        const Cplx w = best ? weight(*best, offset) : Cplx{};
        std::printf("       clean neighbor: %.1f dB against one antenna\n", betterDb(scene, w));
        report("a clean neighbor is left alone", betterDb(scene, w) > -1.0);
        const auto share = s.splatterShare();
        report("and no splatter is measured", share && db(*share + 1e-12) < -40.0);
    }
    {
        DiversitySteering s(kRate, kWanted, kNeighbor);
        const Scene scene;
        feed(s, scene, 4.0);
        const auto share = s.splatterShare();
        std::printf("       splatter share %.1f dB, true -34.0\n", share ? db(*share) : 0.0);
        report("the splatter share is right within 3 dB", share && std::abs(db(*share) + 34.0) < 3.0);
    }
    {
        // Both from the same direction: nothing to gain, so one antenna does.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        Scene scene;
        scene.neighborOnB = scene.wantedOnB;
        scene.noise = 1e-4;
        feed(s, scene, 2.0);
        report("the same direction leaves one antenna alone", !s.advise(offset, offset, 0.0));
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
        // The phase measurement against the radio's measured ESC math, while the
        // stations talk. The meter comes 0.14 s after the IQ.
        for (const bool shared : {true, false}) {
            DiversitySteering s(kRate, kWanted, kNeighbor);
            Scene scene;
            scene.wantedOnB = shared ? std::polar(0.4, -1.1) : Cplx{};
            scene.splatter = 0.0;
            feed(s, scene, 3.0);
            std::vector<DiversitySteering::EscReading> readings;
            for (int i = 0; i < 24; ++i) {
                const double at = 0.3 + 0.1 * i;  // middle of what the meter averaged
                double power = 0.0;
                for (int k = -5; k <= 5; ++k) {
                    const double t = at + 0.01 * k;
                    power += std::fmod(t, 0.31) < 0.13 ? 1e-4 : 1.0;
                }
                const double phase = 2.0 * kPi * (i / 8) / 3.0;
                power *= std::norm(1.0 + std::polar(1.0, offset - phase) * scene.wantedOnB);
                readings.push_back({3.0 - at - 0.14, phase, 1.0, db(power) - 90.0});
            }
            const auto fit = s.escOffset(readings);
            if (shared) {
                std::printf("       offset %.2f (true 2.00), lag %.2f s, error %.2f dB\n",
                            fit ? fit->offsetRad : -1.0, fit ? fit->lagSeconds : -1.0, fit ? fit->errorDb : -1.0);
                report("the meter tells the radio's phase offset through speech",
                       fit && std::abs(std::remainder(fit->offsetRad - offset, 2.0 * kPi)) < 0.1);
                if (!fit) { continue; }
                auto turned = *fit;
                turned.offsetRad += 1.5;
                report("and later that it is still right", !s.escMoved(readings, *fit));
                report("or no longer", s.escMoved(readings, turned));
            } else {
                report("antennas with nothing in common give none", !fit);
            }
        }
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
               best && db(std::norm(1.0 + weight(*best, offset) * moved.neighborOnB)) < -20.0);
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
               best && db(std::norm(1.0 + weight(*best, offset) * moved.neighborOnB)) < -20.0);
    }
    {
        // Both stations turn around every 0.4 s, so each setting is heard only
        // after a turn and can only lose: it goes back to one antenna, and returns once it pays.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        s.setDelay(0.2);
        Scene fast;
        int asked = 0;
        int rested = 0;
        for (int i = 0; i < 30; ++i, fast.start += 0.4) {
            fast.neighborOnB = -fast.neighborOnB;
            fast.wantedOnB = -fast.wantedOnB;
            feed(s, fast, 0.4, 100 + i);
            if (i >= 10) {
                const auto next = s.advise(offset, 1.0, 1.0);
                ++asked;
                rested += next && next->gain == 0.0 ? 1 : 0;
            }
        }
        std::printf("       fast fading: at rest %d of %d times, %.1f dB replayed\n", rested, asked,
                    s.replayed().value_or(DiversitySteering::Replayed{99.0, 0.0}).combinedDb);
        report("fast fading goes back to one antenna", rested == asked);
        report("and stays there", !s.advise(offset, 1.0, 0.0));
        feed(s, {}, 4.0);
        const auto back = s.advise(offset, 1.0, 0.0);
        report("steady signals bring the steering back", back && back->gain > 0.0
                   && s.replayed().value_or(DiversitySteering::Replayed{}).combinedDb > 3.0);
    }
    {
        // The station is on antenna b, and a only adds noise.
        DiversitySteering s(kRate, kWanted, kNeighbor);
        Scene deaf;
        deaf.wantedOnB = {30.0, 0.0};
        deaf.neighbor = 0.0;
        deaf.noise = 0.5;
        feed(s, deaf, 4.0);
        const auto best = s.advise(std::nullopt, 0.0, 1.0);
        report("the better antenna alone is chosen without a phase", best && best->second);
        report("and kept", !s.advise(std::nullopt, 0.0, 1.0, true));
        deaf.wantedOnB = {0.03, 0.0};
        feed(s, deaf, 4.0, 3);
        const auto back = s.advise(std::nullopt, 0.0, 1.0, true);
        report("until the other is better", back && !back->second && back->gain == 0.0);
    }
    {
        DiversitySteering s(kRate, kWanted, kNeighbor);
        Scene alone;
        alone.neighbor = 0.0;
        feed(s, alone, 4.0);
        report("without a neighbor no splatter share is given", !s.splatterShare());
    }
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
