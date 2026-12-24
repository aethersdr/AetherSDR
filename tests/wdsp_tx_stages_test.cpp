// WdspChannel's TXA voice stages (setTxVoiceStages and its thin per-stage
// forms), driven offline through the facade: phase rotator, EQ, leveler, CFC,
// compressor and CESSB. Every channel blocks for output, so a feed needs no
// pacing; meters are read on a settled signal. Stage effects are read as a
// ratio against the same channel with the stage off, which cancels bp0, the
// ALC and the up-ramp. No radio, no socket.
//
// Ids in the check names are the spec's (hl2-lab
// reference/planning/tx-path-2026-11/SPEC-wdsp-txa-stages.md section 7).

#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/dsp/WdspChannel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

using AetherSDR::hl2::Hl2TxDsp;
using Mode = WdspChannel::Mode;
using Stages = WdspChannel::TxVoiceStages;
using Tx = WdspChannel::TxMeter;
using Iq = std::vector<std::complex<float>>;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what, double value = 0.0)
{
    std::fprintf(stderr, "%s: %s (%.4f)\n", ok ? "PASS" : "FAIL", what.c_str(), value);
    if (!ok) {
        ++g_failures;
    }
}

void note(const std::string& what, double value)
{
    std::fprintf(stderr, "INFO: %s (%.4f)\n", what.c_str(), value);
}

constexpr double kPi = 3.14159265358979323846;
constexpr double kIn = 24000.0;
constexpr double kOut = 48000.0;

double db(double ratio) { return 20.0 * std::log10(std::max(ratio, 1e-30)); }

// The product's channel (Hl2TxDsp::modulatorChannelConfig), blocking for output.
WdspChannel::Config product(Mode mode)
{
    Hl2TxDsp::Config tx;
    tx.mode = mode;
    WdspChannel::Config c = Hl2TxDsp::modulatorChannelConfig(tx);
    c.blockForOutput = true;
    return c;
}

// Linear phase, so an impulse's peak moves exactly by an added delay.
WdspChannel::Config linear(Mode mode = Mode::Usb)
{
    WdspChannel::Config c = product(mode);
    c.minimumPhase = false;
    return c;
}

// A wide USB passband for EQ shape checks.
WdspChannel::Config wide()
{
    WdspChannel::Config c = linear(Mode::Usb);
    c.filterLowHz = 40.0;
    c.filterHighHz = 9000.0;
    return c;
}

std::unique_ptr<WdspChannel> open(const WdspChannel::Config& c)
{
    std::string error;
    auto channel = WdspChannel::create(c, &error);
    if (!channel) {
        check(false, "channel opens: " + error);
    }
    return channel;
}

// Whole input blocks of `audio` through the channel; the IQ out, empty on a
// non-Ok block.
Iq feed(WdspChannel& ch, const std::vector<float>& audio)
{
    const std::size_t block = ch.config().inputBlockSize;
    std::vector<float> zero(block, 0.0f), outI(ch.outputBlockSize()), outQ(ch.outputBlockSize());
    Iq out;
    out.reserve(audio.size() * 2);
    for (std::size_t b = 0; b + block <= audio.size(); b += block) {
        const std::span<const float> in(audio.data() + b, block);
        if (ch.processIq(in, zero, outI, outQ) != WdspChannel::ProcessResult::Ok) {
            check(false, "block processed", static_cast<double>(b));
            return {};
        }
        for (std::size_t k = 0; k < outI.size(); ++k) {
            out.emplace_back(outI[k], outQ[k]);
        }
    }
    return out;
}

std::size_t samples(double seconds) { return static_cast<std::size_t>(seconds * kIn) / 256 * 256; }

std::vector<float> tone(double seconds, double hz, double amp, double hz2 = 0.0)
{
    std::vector<float> x(samples(seconds));
    for (std::size_t n = 0; n < x.size(); ++n) {
        const double t = static_cast<double>(n) / kIn;
        double v = std::sin(2.0 * kPi * hz * t);
        if (hz2 > 0.0) {
            v = 0.5 * (v + std::sin(2.0 * kPi * hz2 * t));
        }
        x[n] = static_cast<float>(amp * v);
    }
    return x;
}

// Silence with one sample of `amp` at `at` seconds. A -120 dB tone in the
// first 0.2 s opens TXA's up-slew, which starts at the first non-zero input
// and would otherwise swallow a lone impulse.
std::vector<float> impulse(double seconds, double at, double amp)
{
    std::vector<float> x(samples(seconds), 0.0f);
    for (std::size_t n = 0; n < static_cast<std::size_t>(0.2 * kIn); ++n) {
        x[n] = static_cast<float>(1e-6 * std::sin(2.0 * kPi * 1000.0 * static_cast<double>(n) / kIn));
    }
    x[static_cast<std::size_t>(at * kIn)] = static_cast<float>(amp);
    return x;
}

double envRms(const Iq& iq, double fromSec, double toSec)
{
    const auto a = static_cast<std::size_t>(fromSec * kOut);
    const auto b = std::min(iq.size(), static_cast<std::size_t>(toSec * kOut));
    double s = 0.0;
    for (std::size_t k = a; k < b; ++k) {
        s += std::norm(iq[k]);
    }
    return b > a ? std::sqrt(s / static_cast<double>(b - a)) : 0.0;
}

double envPeak(const Iq& iq, double fromSec, double toSec = 1e9)
{
    const auto a = static_cast<std::size_t>(fromSec * kOut);
    const auto b = std::min(iq.size(), static_cast<std::size_t>(toSec * kOut));
    double p = 0.0;
    for (std::size_t k = a; k < b; ++k) {
        p = std::max(p, static_cast<double>(std::abs(iq[k])));
    }
    return p;
}

long peakIndex(const Iq& iq)
{
    long best = -1;
    double p = -1.0;
    for (std::size_t k = 0; k < iq.size(); ++k) {
        const double v = std::abs(iq[k]);
        if (v > p) {
            p = v;
            best = static_cast<long>(k);
        }
    }
    return best;
}

bool allFinite(const Iq& iq)
{
    return std::all_of(iq.begin(), iq.end(), [](const std::complex<float>& v) {
        return std::isfinite(v.real()) && std::isfinite(v.imag());
    });
}

// Wanted over unwanted sideband power, dB, on a whole number of cycles from
// `fromSec`: the larger of the +hz and -hz bins over the smaller (TXA puts USB
// on the negative bin in this convention; see Hl2TxDsp.h on handedness).
double sidebandDb(const Iq& iq, double hz, double fromSec, double lenSec)
{
    const auto a = static_cast<std::size_t>(fromSec * kOut);
    const auto cycles = std::floor(lenSec * hz);
    const auto n = static_cast<std::size_t>(cycles / hz * kOut);
    std::complex<double> up, down;
    for (std::size_t k = 0; k < n && a + k < iq.size(); ++k) {
        const double w = 2.0 * kPi * hz * static_cast<double>(k) / kOut;
        const std::complex<double> x(iq[a + k].real(), iq[a + k].imag());
        up += x * std::polar(1.0, -w);
        down += x * std::polar(1.0, w);
    }
    return std::fabs(10.0 * std::log10(std::max(std::norm(up), 1e-300)
                                       / std::max(std::norm(down), 1e-300)));
}

std::uint64_t hashIq(const Iq& iq)
{
    std::uint64_t h = 1469598103934665603ull;
    const auto* p = reinterpret_cast<const unsigned char*>(iq.data());
    for (std::size_t i = 0; i < iq.size() * sizeof(iq[0]); ++i) {
        h = (h ^ p[i]) * 1099511628211ull;
    }
    return h;
}

// The flat sets from the spec's section 4.
WdspChannel::TxEq flatEq()
{
    WdspChannel::TxEq eq;
    eq.enabled = true;
    eq.bands = {{0.0, 0.0}, {1000.0, 0.0}, {8000.0, 0.0}, {24000.0, 0.0}};
    return eq;
}

WdspChannel::TxCfc neutralCfc()
{
    WdspChannel::TxCfc cfc;
    cfc.enabled = true;
    for (const double hz : {200.0, 1000.0, 2000.0, 3000.0, 4000.0}) {
        cfc.points.push_back({hz, 0.0, 0.0});
    }
    return cfc;
}

// Every stage off, every parameter away from create_txa()'s and our defaults.
// cessb true with the compressor off has no effect.
Stages disabledButSet()
{
    Stages s;
    s.phaseRotator = {false, 1200.0, 3};
    s.eq.preampDb = 6.0;
    s.eq.bands = {{0.0, 12.0}, {500.0, -12.0}, {2000.0, 12.0}, {6000.0, -6.0}, {12000.0, 3.0}};
    s.leveler = {false, 20.0, 7, 50};
    s.cfc = neutralCfc();
    s.cfc.enabled = false;
    s.cfc.precompDb = 10.0;
    s.cfc.points[2].compressDb = 12.0;
    s.compressor = {false, 18.0, true};
    return s;
}

Iq run(const WdspChannel::Config& c, const std::vector<float>& audio,
       const std::function<void(WdspChannel&)>& prepare = {})
{
    auto ch = open(c);
    if (!ch) {
        return {};
    }
    if (prepare) {
        prepare(*ch);
    }
    return feed(*ch, audio);
}

// Ratio (dB) of the envelope RMS with `stages` applied at runtime over the same
// channel without them, on [from, to] seconds.
double gainDb(const WdspChannel::Config& c, const Stages& stages, const std::vector<float>& audio,
              double from, double to)
{
    const Iq off = run(c, audio);
    const Iq on = run(c, audio, [&](WdspChannel& ch) {
        check(ch.setTxVoiceStages(stages), "stages accepted");
    });
    return db(envRms(on, from, to) / std::max(envRms(off, from, to), 1e-30));
}

std::vector<float> stimulus()
{
    std::vector<float> x = tone(1.5, 700.0, 0.5, 1900.0);
    std::uint32_t lcg = 99u;
    for (std::size_t n = 0; n < x.size(); ++n) {
        lcg = lcg * 1664525u + 1013904223u;
        x[n] += static_cast<float>((static_cast<double>(lcg >> 8) / 16777216.0 - 0.5) * 0.02);
        if (n > x.size() / 2) {
            x[n] *= 2.0f;
        }
    }
    return x;
}

// ---- T-ALL ------------------------------------------------------------------

void allOff()
{
    const std::vector<float> audio = stimulus();
    for (const Mode mode : {Mode::Usb, Mode::Lsb, Mode::Am, Mode::Fm}) {
        const std::string m = std::to_string(static_cast<int>(mode));
        const WdspChannel::Config plain = product(mode);
        WdspChannel::Config carried = plain;
        carried.txStages = disabledButSet();

        // A disabled stage makes no WDSP call at open(): WDSP's own allocation
        // count (a phrot corner, an EQ profile or a bp1 redesign all allocate)
        // and the output agree with a channel that has no stages at all.
        const std::uint64_t a0 = WdspChannel::allocationSequenceForTest();
        auto p = open(plain);
        const std::uint64_t a1 = WdspChannel::allocationSequenceForTest();
        auto q = open(carried);
        const std::uint64_t a2 = WdspChannel::allocationSequenceForTest();
        if (!p || !q) {
            return;
        }
        check(a1 - a0 == a2 - a1, "T-ALL-1 mode " + m + ": disabled stages allocate nothing at open",
              static_cast<double>(a2 - a1) - static_cast<double>(a1 - a0));
        const Iq ip = feed(*p, audio);
        const Iq iq = feed(*q, audio);
        check(!ip.empty() && ip.size() == iq.size()
                  && std::equal(ip.begin(), ip.end(), iq.begin()),
              "T-ALL-1 mode " + m + ": disabled stages in Config, output identical");

        // At runtime: an all-off set and a disabled-but-set set leave the output identical.
        const Iq ir = run(plain, audio, [](WdspChannel& ch) {
            check(ch.setTxVoiceStages(Stages{}), "T-ALL-1: an all-off set is accepted");
            check(ch.setTxVoiceStages(disabledButSet()), "T-ALL-1: a disabled set is accepted");
        });
        check(hashIq(ir) == hashIq(ip), "T-ALL-1 mode " + m + ": runtime disabled set, output identical");
    }

    // Unchanged returns before the control fence.
    {
        auto ch = open(product(Mode::Usb));
        if (ch) {
            ch->refuseControlOperationsForTest(1);
            check(ch->setTxVoiceStages(Stages{}), "T-ALL-1: an unchanged set skips the fence");
            check(!ch->setMode(Mode::Usb), "T-ALL-1: the armed refusal was still unspent");
        }
    }

    // After setMode, setFilter, setMinimumPhase and reconfigure, still identical.
    const auto after = [&](const WdspChannel::Config& c) {
        return run(c, audio, [](WdspChannel& ch) {
            const auto [lo, hi] = Hl2TxDsp::txaPassband(Mode::Lsb, 300.0, 2700.0);
            check(ch.setMode(Mode::Lsb) && ch.setFilter(lo, hi), "setMode/setFilter accepted");
            check(ch.setMinimumPhase(false) && ch.setMinimumPhase(true), "setMinimumPhase accepted");
            WdspChannel::Config same = ch.config();
            check(ch.reconfigure(same), "reconfigure accepted");
        });
    };
    WdspChannel::Config carried = product(Mode::Usb);
    carried.txStages = disabledButSet();
    check(hashIq(after(product(Mode::Usb))) == hashIq(after(carried)),
          "T-ALL-1: identical after setMode, setFilter, setMinimumPhase, reconfigure");

    // Two channels in one process, one with the disabled set, fed in turn.
    {
        auto a = open(product(Mode::Usb));
        auto b = open(carried);
        if (a && b) {
            Iq ia, ib;
            const std::size_t block = a->config().inputBlockSize;
            for (std::size_t k = 0; k + block <= audio.size(); k += block) {
                const std::vector<float> one(audio.begin() + static_cast<long>(k),
                                             audio.begin() + static_cast<long>(k + block));
                const Iq oa = feed(*a, one);
                const Iq ob = feed(*b, one);
                ia.insert(ia.end(), oa.begin(), oa.end());
                ib.insert(ib.end(), ob.begin(), ob.end());
            }
            check(hashIq(ia) == hashIq(ib), "T-ALL-1: two channels in one process, identical");
        }
    }
}

// enable -> feed -> disable -> discard -> restart -> feed equals a channel that
// went the same way with nothing enabled; re-enabled equals freshly enabled
// except where WDSP keeps state across a flush.
void enableDisable()
{
    const std::vector<float> loud = tone(0.6, 1000.0, 1.2, 1700.0);
    const std::vector<float> probe = tone(0.6, 800.0, 0.3);
    struct Case {
        const char* name;
        Stages stages;
        bool reenableIdentical;
    };
    Stages phr; phr.phaseRotator.enabled = true; phr.phaseRotator.cornerHz = 600.0;
    Stages eq; eq.eq = flatEq(); eq.eq.bands[1].gainDb = 6.0;
    Stages lvl; lvl.leveler.enabled = true;
    Stages cfc; cfc.cfc = neutralCfc(); cfc.cfc.precompDb = 6.0;
    Stages comp; comp.compressor = {true, 6.0, false};
    Stages cessb; cessb.compressor = {true, 6.0, true};
    // Leveler `volts` and CESSB `max_env` survive flush_txa (wcpAGC.c,
    // osctrl.c): expected to differ on re-enable.
    const std::vector<Case> cases = {
        {"phrot", phr, true}, {"eq", eq, true}, {"leveler", lvl, false},
        {"cfc", cfc, true}, {"compressor", comp, true}, {"cessb", cessb, false},
    };
    const auto sequence = [&](const Stages& during, const Stages& after, bool restartWithAfter) {
        auto ch = open(product(Mode::Usb));
        if (!ch) {
            return Iq{};
        }
        check(ch->setTxVoiceStages(during), "T-ALL-2: enable accepted");
        feed(*ch, loud);
        check(ch->setTxVoiceStages(restartWithAfter ? Stages{} : after), "T-ALL-2: change accepted");
        check(ch->discardTransmitData(), "T-ALL-2: discard accepted");
        if (restartWithAfter) {
            check(ch->setTxVoiceStages(after), "T-ALL-2: re-enable accepted");
        }
        check(ch->setRunning(true), "T-ALL-2: restart accepted");
        return feed(*ch, probe);
    };
    // The ALC's own volts survive the flush too (flush_wcpagc), and a stage
    // that changed the level during the loud over leaves it elsewhere; so the
    // comparison is on the tail, once the ALC is back at unity on the probe.
    const auto tail = [](const Iq& iq) {
        const auto from = static_cast<std::ptrdiff_t>(std::min(iq.size(), static_cast<std::size_t>(0.3 * kOut)));
        return hashIq(Iq(iq.begin() + from, iq.end()));
    };
    const Iq reference = sequence(Stages{}, Stages{}, false);
    for (const Case& c : cases) {
        const Iq off = sequence(c.stages, Stages{}, false);
        check(tail(off) == tail(reference),
              std::string("T-ALL-2 ") + c.name + ": enabled, disabled, discarded = never enabled");
        if (hashIq(off) != hashIq(reference)) {
            note(std::string("T-ALL-2 ") + c.name + ": first 0.3 s differ (ALC volts after the loud over)", 0.0);
        }
        const Iq again = sequence(c.stages, c.stages, true);
        const Iq fresh = sequence(Stages{}, c.stages, true);
        const bool same = tail(again) == tail(fresh);
        const double diff = db(envRms(again, 0.3, 0.6) / std::max(envRms(fresh, 0.3, 0.6), 1e-30));
        if (c.reenableIdentical) {
            check(same, std::string("T-ALL-2 ") + c.name + ": re-enabled = freshly enabled", diff);
        } else {
            note(std::string("T-ALL-2 ") + c.name
                     + ": re-enabled vs freshly enabled, dB (WDSP state kept across a flush; "
                       "identical = " + (same ? "yes)" : "no)"),
                 diff);
        }
    }
}

void survivesRebuild()
{
    Stages s;
    s.leveler.enabled = true;
    s.eq = flatEq();
    s.eq.bands[1].gainDb = 4.0;
    s.compressor = {true, 3.0, true};
    WdspChannel::Config c = product(Mode::Usb);
    c.txStages = s;
    const std::vector<float> audio = tone(0.8, 1000.0, 0.2);
    // The reference applies the set at runtime, before the first block.
    const Iq reference = run(product(Mode::Usb), audio, [&](WdspChannel& ch) {
        check(ch.setTxVoiceStages(s), "T-ALL-3: reference set accepted");
    });
    const Iq fresh = run(c, audio);
    check(!fresh.empty() && hashIq(fresh) == hashIq(reference),
          "T-ALL-3: open() applies Config::txStages (output = set at runtime)");
    const Iq rebuilt = run(product(Mode::Usb), audio, [&](WdspChannel& ch) {
        check(ch.setTxVoiceStages(s), "T-ALL-3: runtime set accepted");
        WdspChannel::Config same = ch.config();
        check(ch.reconfigure(same), "T-ALL-3: reconfigure accepted");
        check(ch.config().txStages == s, "T-ALL-3: readback after reconfigure");
    });
    check(!rebuilt.empty() && hashIq(rebuilt) == hashIq(reference),
          "T-ALL-3: reconfigure reopens with the stages (output = set at runtime)");
    const Iq modeTrip = run(c, audio, [&](WdspChannel& ch) {
        check(ch.setMode(Mode::Lsb) && ch.setMode(Mode::Usb), "T-ALL-3: mode round trip accepted");
        check(ch.config().txStages == s, "T-ALL-3: readback after a mode round trip");
    });
    check(envRms(modeTrip, 0.4, 0.8) > 0.0
              && std::fabs(db(envRms(modeTrip, 0.4, 0.8) / envRms(fresh, 0.4, 0.8))) < 0.05,
          "T-ALL-3: level after a mode round trip", db(envRms(modeTrip, 0.4, 0.8) / envRms(fresh, 0.4, 0.8)));
}

void refusals()
{
    // Receive channel.
    {
        WdspChannel::Config rx;
        auto ch = open(rx);
        Stages on;
        on.leveler.enabled = true;
        if (ch) {
            check(!ch->setTxVoiceStages(on), "T-ALL-4: receive channel refuses");
            check(!ch->setTxLeveler(on.leveler), "T-ALL-4: receive channel refuses the thin form");
            check(!ch->txPhaseRotatorState().has_value(), "T-ALL-4: receive channel has no phrot state");
        }
        rx.txStages = on;
        std::string error;
        check(WdspChannel::create(rx, &error) == nullptr, "T-ALL-4: receive Config with stages refused");
    }
    const auto bad = [](const char* what, const std::function<void(Stages&)>& edit) {
        Stages s;
        edit(s);
        check(!WdspChannel::txVoiceStagesValid(s, 48000), std::string("T-ALL-4: refused: ") + what);
    };
    const auto good = [](const char* what, const std::function<void(Stages&)>& edit) {
        Stages s;
        edit(s);
        check(WdspChannel::txVoiceStagesValid(s, 48000), std::string("T-ALL-4: accepted: ") + what);
    };
    const double nan = std::numeric_limits<double>::quiet_NaN();
    bad("phrot corner NaN", [&](Stages& s) { s.phaseRotator = {true, nan, 8}; });
    bad("phrot corner 49", [](Stages& s) { s.phaseRotator = {true, 49.0, 8}; });
    bad("phrot corner 2001", [](Stages& s) { s.phaseRotator = {true, 2001.0, 8}; });
    good("phrot corner 50 and 2000, stages 1 and 16", [](Stages& s) { s.phaseRotator = {true, 50.0, 1}; });
    good("phrot corner 2000, 16 stages", [](Stages& s) { s.phaseRotator = {true, 2000.0, 16}; });
    bad("phrot stages 0", [](Stages& s) { s.phaseRotator = {true, 338.0, 0}; });
    bad("phrot stages 17", [](Stages& s) { s.phaseRotator = {true, 338.0, 17}; });
    bad("T-EQ-1 eq 3 bands", [](Stages& s) { s.eq = flatEq(); s.eq.bands.pop_back(); });
    bad("eq 65 bands", [](Stages& s) {
        s.eq.enabled = true;
        for (int i = 0; i < 65; ++i) { s.eq.bands.push_back({100.0 * i, 0.0}); }
    });
    good("eq 64 bands", [](Stages& s) {
        s.eq.enabled = true;
        for (int i = 0; i < 64; ++i) { s.eq.bands.push_back({100.0 * i, 0.0}); }
    });
    bad("eq band unsorted", [](Stages& s) { s.eq = flatEq(); std::swap(s.eq.bands[1], s.eq.bands[2]); });
    bad("eq band duplicate", [](Stages& s) { s.eq = flatEq(); s.eq.bands[2].hz = s.eq.bands[1].hz; });
    bad("eq band above fs/2", [](Stages& s) { s.eq = flatEq(); s.eq.bands[3].hz = 24001.0; });
    bad("eq gain 24.1", [](Stages& s) { s.eq = flatEq(); s.eq.bands[1].gainDb = 24.1; });
    bad("eq preamp NaN", [&](Stages& s) { s.eq = flatEq(); s.eq.preampDb = nan; });
    good("eq gain -24 and 24", [](Stages& s) { s.eq = flatEq(); s.eq.bands[1].gainDb = -24.0; s.eq.bands[2].gainDb = 24.0; });
    bad("leveler max gain 20.1", [](Stages& s) { s.leveler = {true, 20.1, 1, 500}; });
    bad("leveler max gain -0.1", [](Stages& s) { s.leveler = {true, -0.1, 1, 500}; });
    bad("leveler attack 0", [](Stages& s) { s.leveler = {true, 5.0, 0, 500}; });
    bad("leveler attack 11", [](Stages& s) { s.leveler = {true, 5.0, 11, 500}; });
    bad("leveler decay 0", [](Stages& s) { s.leveler = {true, 5.0, 1, 0}; });
    bad("leveler decay 5001", [](Stages& s) { s.leveler = {true, 5.0, 1, 5001}; });
    good("leveler 0..20 dB, 10 ms, 5000 ms", [](Stages& s) { s.leveler = {true, 20.0, 10, 5000}; });
    bad("T-CFC-2 cfc last point at 24000", [](Stages& s) { s.cfc = neutralCfc(); s.cfc.points.back().hz = 24000.0; });
    bad("T-CFC-2 cfc point above 24000", [](Stages& s) { s.cfc = neutralCfc(); s.cfc.points.back().hz = 30000.0; });
    bad("T-CFC-2 cfc point at 0 Hz", [](Stages& s) { s.cfc = neutralCfc(); s.cfc.points.front().hz = 0.0; });
    bad("T-CFC-2 cfc negative compression", [](Stages& s) { s.cfc = neutralCfc(); s.cfc.points[1].compressDb = -0.1; });
    bad("T-CFC-2 cfc compression 16.1", [](Stages& s) { s.cfc = neutralCfc(); s.cfc.points[1].compressDb = 16.1; });
    bad("T-CFC-2 cfc 0 points", [](Stages& s) { s.cfc.enabled = true; });
    bad("T-CFC-2 cfc 65 points", [](Stages& s) {
        s.cfc.enabled = true;
        for (int i = 1; i <= 65; ++i) { s.cfc.points.push_back({100.0 * i, 0.0, 0.0}); }
    });
    bad("T-CFC-2 cfc 257 points", [](Stages& s) {
        s.cfc.enabled = true;
        for (int i = 1; i <= 257; ++i) { s.cfc.points.push_back({50.0 * i, 0.0, 0.0}); }
    });
    bad("cfc precomp 16.1", [](Stages& s) { s.cfc = neutralCfc(); s.cfc.precompDb = 16.1; });
    good("T-CFC-2 cfc last point at 23999", [](Stages& s) { s.cfc = neutralCfc(); s.cfc.points.back().hz = 23999.0; });
    bad("compressor gain 20.1", [](Stages& s) { s.compressor = {true, 20.1, false}; });
    bad("compressor gain -0.1", [](Stages& s) { s.compressor = {true, -0.1, false}; });
    good("compressor gain 0 and 20", [](Stages& s) { s.compressor = {true, 20.0, true}; });

    // A refused fence leaves config() and the output unchanged.
    const std::vector<float> audio = tone(0.5, 1000.0, 0.3);
    const Iq plain = run(product(Mode::Usb), audio);
    const Iq refused = run(product(Mode::Usb), audio, [nan](WdspChannel& ch) {
        Stages s;
        s.compressor = {true, 12.0, true};
        ch.refuseControlOperationsForTest(1);
        check(!ch.setTxVoiceStages(s), "T-ALL-4: refused fence refuses");
        check(ch.config().txStages == Stages{}, "T-ALL-4: refused fence leaves config()");
        Stages badSet;
        badSet.leveler = {true, nan, 1, 500};
        check(!ch.setTxVoiceStages(badSet), "T-ALL-4: invalid set refused at runtime");
        check(ch.config().txStages == Stages{}, "T-ALL-4: invalid set leaves config()");
    });
    check(hashIq(plain) == hashIq(refused), "T-ALL-4: refused requests leave the output unchanged");

    // CFC needs a block it can overlap-add.
    WdspChannel::Config big = product(Mode::Usb);
    big.inputBlockSize = 4096;
    big.dspBlockSize = 8192;
    big.filterTaps = 8192;
    big.txStages.cfc = neutralCfc();
    std::string error;
    check(WdspChannel::create(big, &error) == nullptr, "T-ALL-4: CFC on an 8192 DSP block refused");
}

void noLeaks()
{
    auto ch = open(product(Mode::Usb));
    if (!ch) {
        return;
    }
    Stages all;
    all.phaseRotator.enabled = true;
    all.eq = flatEq();
    all.leveler.enabled = true;
    all.cfc = neutralCfc();
    all.compressor = {true, 6.0, true};
    const std::vector<float> one = tone(256.0 / kIn, 1000.0, 0.3);
    feed(*ch, one);
    const std::uint64_t start = WdspChannel::outstandingAllocationsForTest();
    bool ok = true;
    for (int i = 0; i < 100 && ok; ++i) {
        ok = ch->setTxVoiceStages(i % 2 == 0 ? all : Stages{});
        const Iq out = feed(*ch, one);   // feed() fails on AllocationViolation
        ok = ok && !out.empty();
    }
    check(ok, "T-ALL-5: 100 toggles accepted, every block Ok");
    check(WdspChannel::outstandingAllocationsForTest() == start,
          "T-ALL-5: outstanding WDSP allocations back to the start",
          static_cast<double>(WdspChannel::outstandingAllocationsForTest())
              - static_cast<double>(start));
}

// ---- per stage ----------------------------------------------------------------

void phaseRotator()
{
    // An asymmetric pulse train: narrow positive pulses at 150 Hz, voice-like.
    std::vector<float> pulses(samples(1.5), 0.0f);
    for (std::size_t n = 0; n < pulses.size(); ++n) {
        const double ph = std::fmod(static_cast<double>(n) * 150.0 / kIn, 1.0);
        pulses[n] = static_cast<float>(ph < 0.08 ? 0.6 : -0.6 * 0.08 / 0.92);
    }
    Stages s;
    s.phaseRotator = {true, 338.0, 8};
    const WdspChannel::Config c = product(Mode::Usb);
    double micOff = 0.0, micOn = 0.0;
    const Iq off = run(c, pulses, [&](WdspChannel&) {});
    {
        auto ch = open(c);
        if (ch) {
            feed(*ch, pulses);
            micOff = ch->txMeter(Tx::MicPeak);
        }
    }
    Iq on;
    {
        auto ch = open(c);
        if (ch) {
            check(ch->setTxPhaseRotator(s.phaseRotator), "T-PHR-1: accepted");
            on = feed(*ch, pulses);
            micOn = ch->txMeter(Tx::MicPeak);
            const auto state = ch->txPhaseRotatorState();
            check(state && std::fabs(state->cornerHz - 338.0) < 1e-9, "T-PHR-1: corner read back",
                  state ? state->cornerHz : -1.0);
        }
    }
    check(micOn < micOff - 1.0, "T-PHR-1: rotated audio has a lower peak (MIC_PK after phrot)",
          micOn - micOff);
    const double rmsDiff = db(envRms(on, 0.5, 1.5) / envRms(off, 0.5, 1.5));
    check(std::fabs(rmsDiff) < 0.1, "T-PHR-1: RMS unchanged within 0.1 dB", rmsDiff);
    double worst = 0.0;
    for (const double hz : {400.0, 1000.0, 2500.0}) {
        worst = std::max(worst, std::fabs(gainDb(c, s, tone(0.8, hz, 0.3), 0.4, 0.8)));
    }
    check(worst < 0.1, "T-PHR-1: 300-2700 Hz magnitude flat within 0.1 dB", worst);
}

void equalizer()
{
    const WdspChannel::Config c = wide();
    Stages flat;
    flat.eq = flatEq();
    double worst = 0.0;
    for (const double hz : {60.0, 300.0, 1000.0, 3000.0, 7900.0}) {
        worst = std::max(worst, std::fabs(gainDb(c, flat, tone(0.8, hz, 0.2), 0.5, 0.8)));
    }
    check(worst < 0.01, "T-EQ-1: flat 4-point within 0.01 dB, 60 Hz..7.9 kHz", worst);

    Stages boost;
    boost.eq.enabled = true;
    boost.eq.bands = {{0.0, 0.0}, {500.0, 0.0}, {1000.0, 6.0}, {2000.0, 0.0}, {24000.0, 0.0}};
    const double g = gainDb(c, boost, tone(0.8, 1000.0, 0.1), 0.5, 0.8);
    check(std::fabs(g - 6.0) < 0.2, "T-EQ-1: +6 dB band at 1 kHz, tone gain", g);
    {
        auto ch = open(c);
        if (ch) {
            check(ch->setTxEq(boost.eq), "T-EQ-1: accepted");
            feed(*ch, tone(0.8, 1000.0, 0.1));
            const double d = ch->txMeter(Tx::EqPeak) - ch->txMeter(Tx::MicPeak);
            check(std::fabs(d - 6.0) < 0.3, "T-EQ-1: EQ_PK - MIC_PK", d);
        }
    }

    // A profile swap on a running EQ: no NaN, no sample above 1.5x the steady
    // level; and create_txa's default curve (+12 dB at 4 kHz) is never heard.
    {
        auto ch = open(c);
        if (ch) {
            check(ch->setTxEq(flat.eq), "T-EQ-2: flat accepted");
            const std::vector<float> t4k = tone(0.4, 4000.0, 0.1);
            const Iq first = feed(*ch, t4k);
            const double steady = envRms(first, 0.2, 0.4);
            double peak = 0.0;
            bool finite = allFinite(first);
            for (int i = 0; i < 6; ++i) {
                Stages next = flat;
                next.eq.bands[1].gainDb = (i % 2 == 0) ? 2.0 : 0.0;
                check(ch->setTxEq(next.eq), "T-EQ-2: running profile change accepted");
                const Iq out = feed(*ch, tone(0.1, 4000.0, 0.1));
                finite = finite && allFinite(out);
                peak = std::max(peak, envPeak(out, 0.0));
            }
            check(finite, "T-EQ-2: no NaN across profile changes");
            check(peak < 1.5 * steady * std::sqrt(2.0), "T-EQ-2: no sample above 1.5x steady",
                  peak / std::max(steady, 1e-30));
            const double offRms = envRms(run(c, t4k), 0.2, 0.4);
            check(std::fabs(db(steady / offRms)) < 0.1, "T-EQ-2: default +12 dB at 4 kHz never applied",
                  db(steady / offRms));
        }
    }
}

// Delay of the impulse peak with `stages` against without, in output samples.
long addedDelay(const WdspChannel::Config& c, const Stages& stages, double amp = 0.1)
{
    const std::vector<float> x = impulse(1.2, 0.5, amp);
    const Iq offIq = run(c, x);
    const Iq onIq = run(c, x, [&](WdspChannel& ch) {
        check(ch.setTxVoiceStages(stages), "delay probe: stages accepted");
    });
    const long off = peakIndex(offIq);
    const long on = peakIndex(onIq);
    return on - off;
}

void leveler()
{
    const WdspChannel::Config c = linear();
    Stages s;
    s.leveler.enabled = true;   // Top 5 dB, attack 1, decay 500
    const double g = gainDb(c, s, tone(1.5, 1000.0, 0.1), 1.0, 1.5);
    check(std::fabs(g - 5.0) < 0.3, "T-LVL-1: -20 dBFS tone gains Top", g);
    {
        auto ch = open(c);
        if (ch) {
            check(ch->setTxLeveler(s.leveler), "T-LVL-1: accepted");
            feed(*ch, tone(1.5, 1000.0, 0.1));
            const double lg = ch->txMeter(Tx::LevelerGain);
            check(lg < -4.5 && lg > -5.5, "T-LVL-1: LVLR_GAIN negative for gain", lg);
            const Iq loud = feed(*ch, tone(1.0, 1000.0, 1.0));
            check(envPeak(loud, 0.5) <= 1.0473 + 0.01, "T-LVL-1: 0 dBFS output held (leveler, then ALC)",
                  envPeak(loud, 0.5));
        }
    }
    Stages unity = s;
    unity.leveler.maxGainDb = 0.0;
    const long d1 = addedDelay(c, unity);
    check(std::labs(d1 - 288) <= 1, "T-LVL-1: delay 288 samples at 1 ms attack", static_cast<double>(d1));
    const double t = gainDb(c, unity, tone(1.0, 1000.0, 0.1), 0.6, 1.0);
    check(std::fabs(t) < 0.01, "T-LVL-1: Top 0 dB transparent", t);
    Stages slow = unity;
    slow.leveler.attackMs = 5;
    const long d5 = addedDelay(c, slow);
    check(std::labs((d5 - d1) - 1152) <= 1, "T-LVL-2: attack 1 -> 5 ms adds 6 x 4 ms x 48 kHz",
          static_cast<double>(d5 - d1));
}

void cfc()
{
    const WdspChannel::Config c = linear();
    Stages s;
    s.cfc = neutralCfc();
    const long delay = addedDelay(c, s);
    check(delay == 3584, "T-CFC-1: latency 3584 samples at block 512 (WDSP 2.2.0 fsize 4096)",
          static_cast<double>(delay));
    // The block limit is a quarter of the 4096-point FFT: 1024 is accepted and
    // keeps the fsize - bsize delay, 2048 is refused (it runs, but at another
    // delay, and 4096 outputs silence).
    {
        WdspChannel::Config big = c;
        big.inputBlockSize = 512;   // 24 kHz in, 48 kHz DSP
        big.dspBlockSize = 1024;
        check(addedDelay(big, s) == 3072, "T-CFC-1: block 1024 accepted, latency 3072",
              static_cast<double>(addedDelay(big, s)));
        big.inputBlockSize = 1024;
        big.dspBlockSize = 2048;
        auto ch = open(big);
        check(ch && !ch->setTxVoiceStages(s), "T-CFC-1: CFC refused at block 2048");
    }
    // Levels after the 75 ms the stage adds.
    const double g25 = gainDb(c, s, tone(1.6, 1000.0, 0.25), 1.0, 1.6);
    check(std::fabs(g25) < 0.01, "T-CFC-1: flat, 0.25 tone gain 1.000", g25);
    const double g5 = gainDb(c, s, tone(1.6, 1000.0, 0.5), 1.0, 1.6);
    check(std::fabs(g5) < 0.05, "T-CFC-1: flat, 0.5 tone unchanged", g5);
    const std::vector<float> full = tone(1.6, 1000.0, 1.0);
    WdspChannel::Config noAlc = c;
    const Iq on = run(noAlc, full, [&](WdspChannel& ch) { check(ch.setTxVoiceStages(s), "accepted"); });
    const Iq off = run(noAlc, full);
    const double ratio = envRms(on, 1.0, 1.6) / envRms(off, 1.0, 1.6);
    check(std::fabs(ratio - 0.955) < 0.01, "T-CFC-1: full-scale tone leaves at 0.955 of off", ratio);
    check(allFinite(on), "T-CFC-2: output finite");

    Stages edge = s;
    edge.cfc.points.back().hz = 23999.0;
    const Iq e = run(c, tone(0.8, 1000.0, 0.3), [&](WdspChannel& ch) {
        check(ch.setTxCfc(edge.cfc), "T-CFC-2: last point 23999 Hz accepted");
    });
    check(!e.empty() && allFinite(e), "T-CFC-2: last point 23999 Hz, output finite");

    // Quiet tone in a 10 dB band.
    Stages boost = s;
    for (auto& p : boost.cfc.points) {
        p.compressDb = (p.hz >= 1000.0 && p.hz <= 3000.0) ? 10.0 : 0.0;
    }
    const double g = gainDb(c, boost, tone(1.6, 2000.0, 0.01), 1.0, 1.6);
    check(std::fabs(g - 10.0) < 1.0, "T-CFC-3: 10 dB band, quiet 2 kHz tone", g);
    {
        auto ch = open(c);
        if (ch) {
            check(ch->txMeter(Tx::CfcGain) == WdspChannel::kTxMeterFlushedDb,
                  "T-CFC-3: CFC_GAIN flushed before the first block", ch->txMeter(Tx::CfcGain));
            feed(*ch, tone(0.2, 2000.0, 0.01));
            const double offGain = ch->txMeter(Tx::CfcGain);
            check(offGain == 0.0, "T-CFC-3: CFC_GAIN 0 while CFC is off", offGain);
            check(ch->setTxCfc(boost.cfc), "T-CFC-3: accepted");
            feed(*ch, tone(1.0, 2000.0, 0.3));
            const double onGain = ch->txMeter(Tx::CfcGain);
            check(onGain > -400.0, "T-CFC-3: CFC_GAIN rises once the CFC runs", onGain);
            note("T-CFC-3: CFC_GAIN, 0.3 tone in the 10 dB band", onGain);
        }
    }
}

void compressor()
{
    const WdspChannel::Config c = linear();
    Stages s;
    s.compressor = {true, 0.0, false};
    const double g = gainDb(c, s, tone(0.8, 1000.0, 0.3), 0.5, 0.8);
    check(std::fabs(g) < 0.05, "T-COMP-1: on at 0 dB, 0.3 tone level", g);
    const long d = addedDelay(c, s);
    check(std::labs(d - 1024) <= 2, "T-COMP-1: impulse delay grows by bp1 (2047/2 samples)",
          static_cast<double>(d));
    Stages six = s;
    six.compressor.gainDb = 6.0;
    const Iq loud = run(c, tone(0.8, 1000.0, 0.9), [&](WdspChannel& ch) {
        check(ch.setTxCompressor(six.compressor), "T-COMP-1: 6 dB accepted");
    });
    check(envPeak(loud, 0.4) <= std::pow(10.0, 1.0 / 20.0), "T-COMP-1: envelope within 1 dB of 1.0",
          envPeak(loud, 0.4));
    const double suppOn = sidebandDb(loud, 1000.0, 0.4, 0.35);
    const double suppOff = sidebandDb(run(c, tone(0.8, 1000.0, 0.9)), 1000.0, 0.4, 0.35);
    note("T-COMP-1: opposite sideband, COMP off, dB", suppOff);
    check(suppOn > 80.0, "T-COMP-1: opposite sideband with COMP (bp1 restores the analytic signal)",
          suppOn);
    {
        auto ch = open(c);
        if (ch) {
            check(ch->setTxCompressor(six.compressor), "T-COMP-1: accepted");
            feed(*ch, tone(0.6, 1000.0, 0.5));
            const double pk = ch->txMeter(Tx::CompPeak);
            check(pk > -3.0 && pk < 1.0, "T-COMP-1: COMP_PK reads the clipped level", pk);
        }
    }

    // AM, SAM, DSB, FM: COMP at a low level leaves level and modulation alone.
    for (const Mode mode : {Mode::Am, Mode::Sam, Mode::Dsb, Mode::Fm}) {
        const std::string m = std::to_string(static_cast<int>(mode));
        const WdspChannel::Config mc = product(mode);
        const std::vector<float> low = tone(0.8, 1000.0, 0.1);
        const Iq off = run(mc, low);
        const Iq on = run(mc, low, [&](WdspChannel& ch) {
            check(ch.setTxCompressor(s.compressor), "T-COMP-2: accepted");
        });
        if (mode == Mode::Fm) {
            // Peak instantaneous frequency deviation.
            const auto dev = [](const Iq& iq) {
                double mx = 0.0;
                for (std::size_t k = static_cast<std::size_t>(0.4 * kOut) + 1; k < iq.size(); ++k) {
                    const double dphi = std::arg(std::complex<double>(iq[k]) * std::conj(std::complex<double>(iq[k - 1])));
                    mx = std::max(mx, std::fabs(dphi) * kOut / (2.0 * kPi));
                }
                return mx;
            };
            const double r = db(dev(on) / std::max(dev(off), 1e-30));
            check(std::fabs(r) < 0.2, "T-COMP-2 mode " + m + ": FM deviation within 0.2 dB", r);
        } else {
            // Modulation: the envelope's AC part; level: its RMS.
            const auto ac = [](const Iq& iq) {
                double mean = 0.0, n = 0.0;
                for (std::size_t k = static_cast<std::size_t>(0.4 * kOut); k < iq.size(); ++k) {
                    mean += std::abs(iq[k]);
                    n += 1.0;
                }
                mean /= std::max(n, 1.0);
                double v = 0.0;
                for (std::size_t k = static_cast<std::size_t>(0.4 * kOut); k < iq.size(); ++k) {
                    v += std::pow(std::abs(iq[k]) - mean, 2.0);
                }
                return std::sqrt(v / std::max(n, 1.0));
            };
            const double level = db(envRms(on, 0.4, 0.8) / std::max(envRms(off, 0.4, 0.8), 1e-30));
            const double mod = db(ac(on) / std::max(ac(off), 1e-30));
            check(std::fabs(level) < 0.2, "T-COMP-2 mode " + m + ": level within 0.2 dB", level);
            check(std::fabs(mod) < 0.2, "T-COMP-2 mode " + m + ": modulation within 0.2 dB", mod);
        }
    }
}

double crest(const Iq& iq, double from)
{
    return db(envPeak(iq, from) / std::max(envRms(iq, from, 1e9), 1e-30));
}

// T-COMP-5: `bypassed` (WDSP patch 25): no gain and no clip, while the run
// flag and bp1 stay, so switching it mid-stream moves no sample in time.
void compressorBypass()
{
    const WdspChannel::Config c = linear();
    const std::vector<float> quiet = tone(0.8, 1000.0, 0.1);
    Stages zero;
    zero.compressor = {true, 0.0, false};
    Stages byp;
    byp.compressor = {true, 12.0, false, true};
    const Iq atZero = run(c, quiet, [&](WdspChannel& ch) { check(ch.setTxVoiceStages(zero), "T-COMP-5: 0 dB accepted"); });
    const Iq bypassed = run(c, quiet, [&](WdspChannel& ch) { check(ch.setTxVoiceStages(byp), "T-COMP-5: bypassed accepted"); });
    check(!atZero.empty() && atZero == bypassed,
          "T-COMP-5: bypassed at 12 dB is sample for sample the compressor at 0 dB below its clip (no gain, bp1 kept)");
    const long d = addedDelay(c, byp);
    check(std::labs(d - 1024) <= 2, "T-COMP-5: bypassed keeps bp1's delay", static_cast<double>(d));

    // No clip: a hot input passes the bypassed compressor above 1.0.
    const std::vector<float> hot = tone(0.6, 1000.0, 1.5);
    double clipped = 0.0, through = 0.0;
    for (const bool b : {false, true}) {
        auto ch = open(c);
        if (!ch) {
            continue;
        }
        Stages s;
        s.compressor = {true, 0.0, false, b};
        check(ch->setTxVoiceStages(s), "T-COMP-5: accepted");
        feed(*ch, hot);
        (b ? through : clipped) = ch->txMeter(Tx::CompPeak);
    }
    check(through > clipped + 2.0, "T-COMP-5: bypassed, COMP_PK is not clipped (dB over the clipped one)",
          through - clipped);

    // Switched mid-stream at 0 dB below the clip: nothing changes, not a sample.
    const Iq plain = run(c, quiet, [&](WdspChannel& ch) { check(ch.setTxVoiceStages(zero), "T-COMP-5: accepted"); });
    Iq switched;
    {
        auto ch = open(c);
        if (ch) {
            check(ch->setTxVoiceStages(zero), "T-COMP-5: accepted");
            const std::size_t half = quiet.size() / 2 / 256 * 256;
            switched = feed(*ch, std::vector<float>(quiet.begin(), quiet.begin() + half));
            Stages zb = zero;
            zb.compressor.bypassed = true;
            check(ch->setTxVoiceStages(zb), "T-COMP-5: bypass while streaming accepted");
            const Iq rest = feed(*ch, std::vector<float>(quiet.begin() + half, quiet.end()));
            switched.insert(switched.end(), rest.begin(), rest.end());
            zb.compressor.enabled = false;
            check(ch->setTxVoiceStages(zb) && !ch->config().txStages.compressor.enabled,
                  "T-COMP-5: a bypassed compressor stops like any other");
        }
    }
    check(!plain.empty() && switched == plain,
          "T-COMP-5: bypass switched on mid-stream at 0 dB is sample for sample the stream without it");
}

void cessb()
{
    // Voice-like: two tones at 10 dB of compressor gain, so the clipper works
    // and bp1 regrows peaks.
    const std::vector<float> voice = tone(1.0, 650.0, 0.7, 1550.0);
    for (const bool minPhase : {false, true}) {
        WdspChannel::Config c = linear();
        c.minimumPhase = minPhase;
        Stages comp;
        comp.compressor = {true, 10.0, false};
        Stages both = comp;
        both.compressor.cessb = true;
        const Iq onlyComp = run(c, voice, [&](WdspChannel& ch) { check(ch.setTxVoiceStages(comp), "accepted"); });
        const Iq withCessb = run(c, voice, [&](WdspChannel& ch) { check(ch.setTxVoiceStages(both), "accepted"); });
        const std::string p = minPhase ? "minimum phase" : "linear phase";
        const double cComp = crest(onlyComp, 0.5), cBoth = crest(withCessb, 0.5);
        note("T-CESSB-2 " + p + ": peak, COMP only", envPeak(onlyComp, 0.5));
        note("T-CESSB-2 " + p + ": peak, COMP + CESSB", envPeak(withCessb, 0.5));
        note("T-CESSB-2 " + p + ": added delay of CESSB, samples",
             static_cast<double>(addedDelay(c, both) - addedDelay(c, comp)));
        if (!minPhase) {
            check(cBoth < cComp, "T-CESSB-1: crest factor lower with CESSB", cBoth - cComp);
            const double supp = sidebandDb(run(c, tone(0.8, 1000.0, 0.9), [&](WdspChannel& ch) {
                check(ch.setTxVoiceStages(both), "accepted");
            }), 1000.0, 0.4, 0.35);
            check(supp > 80.0, "T-CESSB-1: opposite sideband kept with CESSB", supp);
        }
    }
    // CESSB without the compressor has no effect.
    {
        Stages alone;
        alone.compressor = {false, 10.0, true};
        const std::vector<float> x = tone(0.6, 1000.0, 0.9);
        check(hashIq(run(linear(), x, [&](WdspChannel& ch) { check(ch.setTxVoiceStages(alone), "accepted"); }))
                  == hashIq(run(linear(), x)),
              "T-CESSB-1: CESSB with the compressor off has no effect");
    }
    // Unkey at a peak > 1, then a 0.5 tone: against a channel that never clipped.
    {
        Stages both;
        both.compressor = {true, 10.0, true};
        // 0.05 x 10 dB = 0.16: below the clipper, so only a stale max_env can
        // move its level.
        const std::vector<float> after = tone(0.6, 1000.0, 0.05);
        Stages compOnly = both;
        compOnly.compressor.cessb = false;
        const auto over = [&](bool clipFirst, const Stages& stages) {
            auto ch = open(linear());
            if (!ch) {
                return Iq{};
            }
            check(ch->setTxVoiceStages(stages), "accepted");
            if (clipFirst) {
                feed(*ch, voice);
            }
            check(ch->discardTransmitData() && ch->setRunning(true), "discard and restart");
            return feed(*ch, after);
        };
        const double leak = db(envRms(over(true, both), 0.3, 0.6)
                               / std::max(envRms(over(false, both), 0.3, 0.6), 1e-30));
        const double control = db(envRms(over(true, compOnly), 0.3, 0.6)
                                  / std::max(envRms(over(false, compOnly), 0.3, 0.6), 1e-30));
        note("T-CESSB-4: the same with the compressor alone (control), dB", control);
        // osctrl's max_env survives flush_osctrl (osctrl.c): KNOWN, reported,
        // and not fixable without a WDSP patch. Flagged when it goes away.
        note("T-CESSB-4: level after an unkey at a clip peak vs never clipped, dB "
             "(KNOWN WDSP max_env leak; 0 = fixed)", leak);
        if (std::fabs(leak) < 0.1) {
            note("T-CESSB-4: the leak is gone; make this a check", leak);
        }
    }
}

void latencies()
{
    const WdspChannel::Config c = linear();
    Stages phr; phr.phaseRotator.enabled = true;
    Stages eq; eq.eq = flatEq();
    Stages lvl; lvl.leveler = {true, 0.0, 1, 500};
    Stages comp; comp.compressor = {true, 0.0, false};
    Stages cessbSet; cessbSet.compressor = {true, 0.0, true};
    for (const auto& [name, s] : std::vector<std::pair<const char*, Stages>>{
             {"phrot", phr}, {"eq (min phase)", eq}, {"leveler", lvl}, {"compressor", comp},
             {"compressor + cessb", cessbSet}}) {
        note(std::string("T-LAT-1: impulse peak moved by ") + name + ", samples at 48 kHz",
             static_cast<double>(addedDelay(c, s)));
    }
}

// Control-thread toggles while another thread feeds. The fence refuses one
// side or the other; nothing may crash, leak or go non-finite.
void stress()
{
    auto ch = open(product(Mode::Usb));
    if (!ch) {
        return;
    }
    Stages on;
    on.leveler.enabled = true;
    on.compressor = {true, 6.0, true};
    on.phaseRotator.enabled = true;
    std::atomic<bool> stop {false};
    std::atomic<int> accepted {0};
    std::thread control([&] {
        for (int i = 0; i < 200 && !stop.load(); ++i) {
            if (ch->setTxVoiceStages(i % 2 == 0 ? on : Stages{})) {
                accepted.fetch_add(1);
            }
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
    });
    // The feeder leaves gaps so toggles can win the fence as well as lose it.
    const std::size_t block = ch->config().inputBlockSize;
    const std::vector<float> one = tone(block / kIn, 1000.0, 0.4);
    std::vector<float> zero(block, 0.0f), oi(ch->outputBlockSize()), oq(ch->outputBlockSize());
    bool finite = true;
    int busy = 0;
    for (int k = 0; k < 400; ++k) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        const auto r = ch->processIq(one, zero, oi, oq);
        if (r == WdspChannel::ProcessResult::Busy) {
            ++busy;
            continue;
        }
        for (std::size_t j = 0; j < oi.size(); ++j) {
            finite = finite && std::isfinite(oi[j]) && std::isfinite(oq[j]);
        }
    }
    stop.store(true);
    control.join();
    check(finite, "T-TSAN: output finite under concurrent toggles");
    note("T-TSAN: toggles accepted", accepted.load());
    note("T-TSAN: blocks refused Busy", busy);
}

}  // namespace

int main()
{
    allOff();
    enableDisable();
    survivesRebuild();
    refusals();
    noLeaks();
    phaseRotator();
    equalizer();
    leveler();
    cfc();
    compressor();
    compressorBypass();
    cessb();
    latencies();
    stress();
    std::fprintf(stderr, "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
