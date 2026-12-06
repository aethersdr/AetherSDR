// The HL2 transmit channel's IQ, hashed: what "every TXA voice stage off is
// byte-identical to the channel without them" is checked against.
//
// A fixed stimulus (two tones plus seeded noise, a level step and silence) goes
// through Hl2TxDsp::modulatorChannelConfig()'s channel in USB, LSB, AM and FM,
// after setMode/setFilter, after a setMinimumPhase round trip, after
// reconfigure(), and on two channels fed in turn. Every case prints one FNV-1a
// hash of its output floats; open()'s WDSP allocation count is printed too. This file uses no stage API, so the same source
// builds against a tree without the stages: run both with one
// AETHER_WDSP_WISDOM_DIR (FFTW plans are wisdom-dependent) and pass the first
// run's output to the second with --expect <file>.
//
// Without --expect it checks only what holds in one process: each case twice is
// identical, and the interleaved pair equals its sequential runs.

#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/dsp/WdspChannel.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using AetherSDR::hl2::Hl2TxDsp;
using Mode = WdspChannel::Mode;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what)
{
    std::fprintf(stderr, "%s: %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) {
        ++g_failures;
    }
}

constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kBlocks = 240;   // 2.56 s at 256 samples / 24 kHz

WdspChannel::Config channelConfig(Mode mode)
{
    Hl2TxDsp::Config tx;
    tx.mode = mode;
    WdspChannel::Config c = Hl2TxDsp::modulatorChannelConfig(tx);
    c.blockForOutput = true;   // offline feed; moves no sample (hl2_tx_latency_test)
    return c;
}

// Two tones, seeded noise at -40 dB, a 2x level step at a third and silence in
// the last sixth: exercises the ALC, the up-ramp and a decay.
std::vector<float> stimulus(std::size_t samples)
{
    std::vector<float> x(samples);
    std::uint32_t lcg = 12345u;
    for (std::size_t n = 0; n < samples; ++n) {
        lcg = lcg * 1664525u + 1013904223u;
        const double noise = (static_cast<double>(lcg >> 8) / 16777216.0 - 0.5) * 0.02;
        const double t = static_cast<double>(n) / 24000.0;
        double v = 0.3 * std::sin(2.0 * kPi * 700.0 * t) + 0.3 * std::sin(2.0 * kPi * 1900.0 * t)
            + noise;
        if (n > samples / 3) {
            v *= 2.0;
        }
        if (n > samples * 5 / 6) {
            v = 0.0;
        }
        x[n] = static_cast<float>(v);
    }
    return x;
}

class Run {
public:
    explicit Run(WdspChannel& channel)
        : m_channel(channel), m_block(channel.config().inputBlockSize), m_zero(m_block, 0.0f),
          m_outI(channel.outputBlockSize()), m_outQ(channel.outputBlockSize()) {}

    bool step(const std::vector<float>& audio, std::size_t b)
    {
        const std::span<const float> in(audio.data() + b * m_block, m_block);
        if (m_channel.processIq(in, m_zero, m_outI, m_outQ) != WdspChannel::ProcessResult::Ok) {
            return false;
        }
        mix(m_outI);
        mix(m_outQ);
        return true;
    }
    [[nodiscard]] std::uint64_t hash() const { return m_hash; }

private:
    void mix(const std::vector<float>& v)
    {
        const auto* p = reinterpret_cast<const unsigned char*>(v.data());
        for (std::size_t i = 0; i < v.size() * sizeof(float); ++i) {
            m_hash = (m_hash ^ p[i]) * 1099511628211ull;
        }
    }
    WdspChannel& m_channel;
    std::size_t m_block;
    std::vector<float> m_zero, m_outI, m_outQ;
    std::uint64_t m_hash = 1469598103934665603ull;
};

// 0 on a refusal or non-Ok block, which the caller reports.
std::uint64_t runCase(const WdspChannel::Config& config,
                      void (*prepare)(WdspChannel&) = nullptr)
{
    std::string error;
    const auto channel = WdspChannel::create(config, &error);
    if (!channel) {
        std::fprintf(stderr, "channel refused: %s\n", error.c_str());
        return 0;
    }
    if (prepare) {
        prepare(*channel);
    }
    const std::vector<float> audio = stimulus(kBlocks * config.inputBlockSize);
    Run run(*channel);
    for (std::size_t b = 0; b < kBlocks; ++b) {
        if (!run.step(audio, b)) {
            return 0;
        }
    }
    return run.hash();
}

void toLsb(WdspChannel& c)
{
    const auto [lo, hi] = Hl2TxDsp::txaPassband(Mode::Lsb, 300.0, 2700.0);
    if (!c.setMode(Mode::Lsb) || !c.setFilter(lo, hi)) {
        check(false, "setMode/setFilter accepted");
    }
}

void minimumPhaseRoundTrip(WdspChannel& c)
{
    if (!c.setMinimumPhase(false) || !c.setMinimumPhase(true)) {
        check(false, "setMinimumPhase round trip accepted");
    }
}

void reconfigureSame(WdspChannel& c)
{
    WdspChannel::Config same = c.config();
    std::string error;
    if (!c.reconfigure(same, &error)) {
        check(false, "reconfigure accepted: " + error);
    }
}

}  // namespace

int main(int argc, char** argv)
{
    std::map<std::string, std::uint64_t> hashes;
    hashes["usb"] = runCase(channelConfig(Mode::Usb));
    hashes["lsb"] = runCase(channelConfig(Mode::Lsb));
    hashes["am"] = runCase(channelConfig(Mode::Am));
    hashes["fm"] = runCase(channelConfig(Mode::Fm));
    hashes["usb-then-lsb"] = runCase(channelConfig(Mode::Usb), toLsb);
    hashes["usb-mp-round-trip"] = runCase(channelConfig(Mode::Usb), minimumPhaseRoundTrip);
    hashes["usb-reconfigured"] = runCase(channelConfig(Mode::Usb), reconfigureSame);

    // WDSP's own allocation count for one open(): any setter that allocates
    // (a phrot corner, an EQ profile, a bp1 redesign) shows here even when its
    // stage is off and the output cannot see it.
    for (const auto& [name, mode] : {std::pair{"open-allocations-usb", Mode::Usb},
                                     std::pair{"open-allocations-fm", Mode::Fm}}) {
        const std::uint64_t before = WdspChannel::allocationSequenceForTest();
        const auto channel = WdspChannel::create(channelConfig(mode));
        hashes[name] = channel ? WdspChannel::allocationSequenceForTest() - before : 0;
    }

    // Two channels in one process, fed block by block in turn.
    {
        std::string error;
        const auto a = WdspChannel::create(channelConfig(Mode::Usb), &error);
        const auto b = WdspChannel::create(channelConfig(Mode::Fm), &error);
        if (!a || !b) {
            check(false, "two channels open: " + error);
        } else {
            const std::vector<float> audio = stimulus(kBlocks * a->config().inputBlockSize);
            Run ra(*a), rb(*b);
            bool ok = true;
            for (std::size_t k = 0; k < kBlocks && ok; ++k) {
                ok = ra.step(audio, k) && rb.step(audio, k);
            }
            check(ok, "two channels: every block Ok");
            hashes["pair-usb"] = ok ? ra.hash() : 0;
            hashes["pair-fm"] = ok ? rb.hash() : 0;
        }
    }

    for (const auto& [name, h] : hashes) {
        std::printf("%s %016llx\n", name.c_str(), static_cast<unsigned long long>(h));
        check(h != 0, name + ": every block processed");
    }

    // In one process: repeatable, and channels do not leak into each other.
    {
        const std::uint64_t before = WdspChannel::allocationSequenceForTest();
        const auto channel = WdspChannel::create(channelConfig(Mode::Usb));
        check(channel && WdspChannel::allocationSequenceForTest() - before
                             == hashes["open-allocations-usb"],
              "open(): the same allocation count twice");
    }
    check(runCase(channelConfig(Mode::Usb)) == hashes["usb"], "usb: a second run is identical");
    check(runCase(channelConfig(Mode::Am)) == hashes["am"], "am: a second run is identical");
    check(hashes["pair-usb"] == hashes["usb"], "pair: usb channel equals its single run");
    check(hashes["pair-fm"] == hashes["fm"], "pair: fm channel equals its single run");
    check(hashes["usb-reconfigured"] == hashes["usb"], "reconfigure to the same config: identical");
    check(hashes["usb-then-lsb"] != hashes["usb"], "the hash sees a sideband change");

    if (argc == 3 && std::strcmp(argv[1], "--expect") == 0) {
        std::ifstream in(argv[2]);
        std::string line;
        std::size_t compared = 0;
        while (std::getline(in, line)) {
            std::istringstream fields(line);
            std::string name, hex;
            if (!(fields >> name >> hex)) {
                continue;
            }
            const auto it = hashes.find(name);
            const bool same = it != hashes.end()
                && std::strtoull(hex.c_str(), nullptr, 16) == it->second;
            check(same, "matches the expected run: " + name);
            ++compared;
        }
        check(compared == hashes.size(), "every case had an expected hash");
    }

    std::fprintf(stderr, "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
