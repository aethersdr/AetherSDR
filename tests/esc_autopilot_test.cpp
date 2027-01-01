// Socket-free test of EscAutopilot against a made-up radio: it combines two
// antennas as a FLEX-8600 does (measured 2026-12-31), sends its ESC level ten
// times a second and is heard after 0.14 s.

#include "core/EscAutopilot.h"

#include <cmath>
#include <cstdio>
#include <deque>
#include <numbers>
#include <random>
#include <vector>

using namespace AetherSDR;
using Cplx = std::complex<double>;
using State = EscAutopilot::State;

namespace {
int g_failed = 0;
void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    g_failed += ok ? 0 : 1;
}

constexpr double kRate = 48000.0;
constexpr double kPi = std::numbers::pi;
constexpr double kDelay = 0.14;

struct Radio {
    EscAutopilot pilot;
    EscAutopilot::Setting esc;
    Cplx wantedOnB{0.8, 0.0};
    Cplx neighborOnB{0.0, 0.7};
    double neighbor{10.0};
    double splatter{0.05};
    double neighborHz{3400.0};
    double offset{2.0};
    double t{0.0};
    int changes{0};
    std::mt19937 rng{7};
    std::normal_distribution<double> gauss;
    struct Tone { double hz, phase; };
    std::vector<Tone> wantedTones, neighborTones, splatterTones;
    std::deque<std::pair<double, EscAutopilot::Setting>> onItsWay;
    double meter{0.0};
    double wantedOut{0.0}, wantedOne{0.0}, badOut{0.0}, badOne{0.0};

    Radio()
    {
        pilot.setSecondAllowed(true);
        std::uniform_real_distribution<double> any(0.0, 2.0 * kPi);
        for (int i = 0; i < 12; ++i) {
            wantedTones.push_back({400.0 + i * 187.3, any(rng)});
            neighborTones.push_back({i * 187.3, any(rng)});
            splatterTones.push_back({420.0 + i * 181.1, any(rng)});
        }
        begin();
    }
    void begin() { pilot.begin({kRate, 300.0, 2700.0}, esc); }
    Cplx weight() const { return std::polar(esc.gain, offset - esc.phaseRad); }
    void forget() { wantedOut = wantedOne = badOut = badOne = 0.0; }
    // Wanted over splatter, against the first antenna alone.
    double betterDb() const { return 10.0 * std::log10(wantedOut / badOut * badOne / wantedOne); }

    void run(double seconds)
    {
        const int pieces = static_cast<int>(std::lround(seconds / 0.01));
        const int n = static_cast<int>(kRate / 100.0);
        std::vector<std::complex<float>> a(n), b(n);
        for (int p = 0; p < pieces; ++p) {
            while (!onItsWay.empty() && onItsWay.front().first <= t) {
                esc = onItsWay.front().second;
                onItsWay.pop_front();
            }
            const Cplx w = weight();
            const double talk = std::fmod(t, 0.61) < 0.24 ? 0.0 : 0.4 + 0.6 * std::abs(std::sin(5.1 * t));
            const double other = std::fmod(t, 0.83) < 0.2 ? 0.0 : neighbor;
            for (int i = 0; i < n; ++i) {
                const double at = t + i / kRate;
                Cplx wanted, near, bad;
                for (const Tone& tone : wantedTones) { wanted += std::polar(0.25 * talk, tone.phase + 2 * kPi * tone.hz * at); }
                if (other > 0.0) {
                    for (const Tone& tone : neighborTones) { near += std::polar(0.25 * other, tone.phase + 2 * kPi * (neighborHz + tone.hz) * at); }
                    for (const Tone& tone : splatterTones) { bad += std::polar(0.25 * other * splatter, tone.phase + 2 * kPi * tone.hz * at); }
                }
                const Cplx na = 0.05 * Cplx(gauss(rng), gauss(rng));
                const Cplx nb = 0.05 * Cplx(gauss(rng), gauss(rng));
                a[i] = std::complex<float>(wanted + near + bad + na);
                b[i] = std::complex<float>(wanted * wantedOnB + (near + bad) * neighborOnB + nb);
                meter += std::norm(Cplx(a[i]) + w * Cplx(b[i]));  // not only the passband
                wantedOut += std::norm(wanted * (1.0 + w * wantedOnB));
                wantedOne += std::norm(wanted);
                badOut += std::norm(bad * (1.0 + w * neighborOnB) + 0.2 * (na + w * nb));
                badOne += std::norm(bad + 0.2 * na);
            }
            t += 0.01;
            pilot.process(a.data(), b.data(), a.size());
            if (static_cast<long>(std::lround(t * 100.0)) % 10 == 0) {
                pilot.level(10.0 * std::log10(meter / (kRate / 10.0) + 1e-12) - 80.0);
                meter = 0.0;
            }
            if (const auto next = pilot.takeSetting()) {
                ++changes;
                onItsWay.emplace_back(t + kDelay, *next);
            }
        }
    }
};
} // namespace

int main()
{
    {
        Radio r;
        r.run(1.5);
        r.begin();  // still tuning
        r.run(1.9);
        report("nothing moves while the frequency does", r.changes == 0 && r.pilot.state() == State::Settling);
        r.run(0.2);
        report("then it measures", r.pilot.state() == State::Measuring);
        r.run(3.6);
        report("for three and a half seconds", r.pilot.state() == State::Steering);
        r.run(1.0);
        r.forget();
        r.run(6.0);
        std::printf("       %.1f dB better than one antenna\n", r.betterDb());
        report("the splatter goes and the station stays", r.betterDb() > 6.0);
        const int changes = r.changes;
        r.run(6.0);
        std::printf("       %d changes in 6 s\n", r.changes - changes);
        report("it holds still when nothing changes", r.changes - changes <= 6);

        r.neighborOnB = {-0.7, 0.1};
        r.run(3.0);
        r.forget();
        r.run(4.0);
        report("it follows the neighbor", r.betterDb() > 6.0 && r.pilot.state() == State::Steering);

        r.pilot.setHeld(true);
        const int before = r.changes;
        r.run(2.0);
        report("nothing moves while transmitting", r.changes == before);
        r.pilot.setHeld(false);
        r.run(0.5);
        report("afterwards it goes on without measuring", r.pilot.state() == State::Steering);

        r.offset += 2.0;  // as after an RF gain change
        bool again = false;
        for (int i = 0; i < 80 && !again; ++i) {
            r.run(0.1);
            again = r.pilot.state() == State::Measuring;
        }
        report("a phase that no longer holds is measured again", again);
        r.run(5.0);
        r.forget();
        r.run(4.0);
        report("and it works again", r.betterDb() > 6.0);
    }
    {
        Radio r;
        r.neighborHz = -2700.0;  // below the passband
        r.run(7.0);
        r.forget();
        r.run(5.0);
        std::printf("       below: %.1f dB better\n", r.betterDb());
        report("a neighbor on the other side is found too", r.betterDb() > 6.0);
    }
    {
        Radio r;  // 10 dB weaker, as an antenna can be
        r.wantedOnB *= 0.316;
        r.neighborOnB *= 0.316;
        r.run(6.0);
        report("a weak second antenna can still be measured", r.pilot.state() == State::Steering);
    }
    {
        Radio r;
        r.neighbor = 0.0;
        r.run(7.0);
        r.forget();
        r.run(5.0);
        std::printf("       no neighbor: %.1f dB\n", r.betterDb());
        report("without splatter it does no harm", r.betterDb() > -0.5);
    }
    {
        Radio r;
        r.esc = {1.0, 0.6};
        r.wantedOnB = r.neighborOnB = 0.0;  // nothing on the second antenna
        r.begin();
        r.run(6.5);
        report("with nothing in common it says so", r.pilot.state() == State::NoSignal);
        r.run(1.0);
        report("and takes the first antenna alone", r.esc.gain == 0.0 && !r.esc.second);
    }
    {
        Radio r;
        r.run(8.0);
        const auto own = r.esc;
        r.pilot.setComparing(true);
        r.run(1.0);
        report("comparing plays one antenna alone", r.pilot.isComparing() && (r.esc.second || r.esc.gain == 0.0));
        const auto picture = r.pilot.picture();
        report("and says what its own choice would do", picture && picture->chosenDb > picture->heardDb + 3.0
            && picture->heardDb == std::max(picture->firstDb, picture->secondDb));
        const int changes = r.changes;
        r.run(40.0);
        report("nothing else is played meanwhile", r.changes == changes && r.pilot.state() == State::Steering);
        r.pilot.setComparing(false);
        r.run(0.5);
        report("then its own choice again", own.gain > 0.0 && r.esc.gain > 0.0 && !r.esc.second);
        r.forget();
        r.run(12.0);
        report("without measuring again", r.pilot.state() == State::Steering && r.betterDb() > 6.0);
        r.pilot.setComparing(true);
        r.pilot.setHeld(true);
        r.pilot.setHeld(false);
        report("transmitting ends it", !r.pilot.isComparing());
        r.begin();
        r.pilot.setComparing(true);
        report("before it has chosen there is nothing to compare", !r.pilot.isComparing());
    }
    {
        Radio r;  // streams that could not be lined up
        r.pilot.setComparable(false);
        r.wantedOnB = 20.0;
        r.neighbor = 0.0;
        r.begin();
        r.run(5.0);
        report("without a common signal it never measures", r.pilot.state() == State::NoSignal);
        report("but still takes the better antenna", r.esc.second);
        r.pilot.setComparable(true);
        r.run(0.2);
        report("once they are lined up it measures at once", r.pilot.state() == State::Measuring);
    }
    {
        Radio r;  // samples lost while steering
        r.run(12.0);
        r.forget();
        r.run(5.0);
        report("it steers before samples are lost", r.pilot.state() == State::Steering && r.betterDb() > 6.0);
        const int changes = r.changes;
        r.pilot.setComparable(false);
        r.run(3.0);
        report("it holds still until they are lined up", r.changes == changes && r.pilot.state() == State::Steering);
        r.pilot.setComparable(true);
        r.run(1.0); r.forget(); r.run(10.0);
        report("and goes on without measuring", r.pilot.state() == State::Steering && r.betterDb() > 6.0);
        r.pilot.setComparable(false);
        r.run(12.0);
        report("apart for long, it only chooses an antenna", r.pilot.state() == State::NoSignal);
        r.pilot.setComparable(true);
        r.run(0.3);
        r.run(12.0); r.forget(); r.run(5.0);
        report("and measures again once they are lined up", r.pilot.state() == State::Steering && r.betterDb() > 6.0);
    }
    {
        Radio r;  // the second antenna can't be played alone
        r.pilot.setSecondAllowed(false);
        r.pilot.setComparable(false);
        r.wantedOnB = 20.0;
        r.neighbor = 0.0;
        r.begin();
        r.run(5.0);
        report("what can't be played is not chosen", !r.esc.second && r.pilot.gainDb().value_or(0.0) == 0.0);
    }
    {
        Radio r;  // now one antenna is better, now the other
        r.pilot.setComparable(false);
        r.neighbor = 0.0;
        r.begin();
        int switches = 0;
        bool last = r.esc.second;
        for (int i = 0; i < 40; ++i) {
            r.wantedOnB = i % 3 == 0 ? 6.0 : 0.15;
            r.run(0.6);
            switches += r.esc.second != last ? 1 : 0;
            last = r.esc.second;
        }
        std::printf("       %d switches in 24 s\n", switches);
        report("it doesn't hop between antennas", switches <= 6);
    }
    {
        Radio r;
        r.esc = {1.0, 0.6};
        r.begin();
        r.run(3.0);
        report("measuring", r.pilot.state() == State::Measuring);
        r.pilot.begin({kRate, 300.0, 2700.0}, {0.0, 1.0});  // retuned meanwhile
        r.run(0.5);
        report("a retune in between puts the setting back", r.esc.phaseRad == 1.0 && r.esc.gain == 0.6);
    }
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
