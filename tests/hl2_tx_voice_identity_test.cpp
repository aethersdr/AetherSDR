// Hl2TxDsp's transmit IQ, hashed, for "with no TxProcessing setting changed the
// HL2 transmits byte-identically to the build without the voice-stage owner
// policy". Uses only the API origin/main already had (configure, setMode,
// setMicGain, the three-argument processAudioBlock, reset, iqReady), so the
// same source builds against a tree without the stages or the policy: run it
// there, then here with --expect <that output>.
//
// Cases: a microphone over in USB, LSB, AM and FM; TCI/DAX audio in USB and
// DIGU; a source change mid-over (microphone -> TCI -> engine), which the
// owner policy treats as an over boundary; a mode change while keyed; two
// overs with a reset between. Paced at real time like hl2_txdsp_test: a block
// the worker drops shifts the stream, so a case with any fault is retried.

#include "core/backends/hl2/Hl2TxDsp.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using AetherSDR::TxAudioSource;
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
constexpr std::size_t kChunk = 240;     // 10 ms at 24 kHz, the live cadence
constexpr std::size_t kChunks = 120;    // 1.2 s per over

std::vector<float> chunkAt(std::size_t k)
{
    std::vector<float> x(kChunk);
    std::uint32_t lcg = 12345u + static_cast<std::uint32_t>(k);
    for (std::size_t i = 0; i < kChunk; ++i) {
        const std::size_t n = k * kChunk + i;
        lcg = lcg * 1664525u + 1013904223u;
        const double noise = (static_cast<double>(lcg >> 8) / 16777216.0 - 0.5) * 0.02;
        const double t = static_cast<double>(n) / 24000.0;
        double v = 0.3 * std::sin(2.0 * kPi * 700.0 * t) + 0.3 * std::sin(2.0 * kPi * 1900.0 * t)
            + noise;
        if (k > kChunks / 3) {
            v *= 2.0;
        }
        x[i] = static_cast<float>(v);
    }
    return x;
}

struct Script {
    Mode mode = Mode::Usb;
    // Per chunk index: the source, and an action run before that chunk.
    std::function<TxAudioSource(std::size_t)> source = [](std::size_t) {
        return TxAudioSource::Microphone;
    };
    std::function<void(Hl2TxDsp&, std::size_t)> before = [](Hl2TxDsp&, std::size_t) {};
    std::size_t chunks = kChunks;
};

// 0 when every attempt had a fault.
std::uint64_t runOnce(const Script& s, unsigned long long* faults)
{
    TxTestAuthority authority;
    Hl2TxDsp tx;
    Hl2TxDsp::Config cfg;
    cfg.mode = s.mode;
    const auto [lo, hi] = Hl2TxDsp::txaPassband(s.mode, 300.0, 2700.0);
    cfg.filterLowHz = lo;
    cfg.filterHighHz = hi;
    std::string err;
    if (!tx.configure(cfg, &err)) {
        check(false, "configure: " + err);
        return 0;
    }
    tx.setMicGain(1.0);
    std::uint64_t hash = 1469598103934665603ull;
    QObject::connect(&tx, &Hl2TxDsp::iqReady, &tx,
                     [&](const std::vector<std::complex<float>>& iq) {
        const auto* p = reinterpret_cast<const unsigned char*>(iq.data());
        for (std::size_t i = 0; i < iq.size() * sizeof(std::complex<float>); ++i) {
            hash = (hash ^ p[i]) * 1099511628211ull;
        }
    });
    for (std::size_t k = 0; k < s.chunks; ++k) {
        s.before(tx, k);
        tx.processAudioBlock(chunkAt(k), s.source(k), authority.context);
        std::this_thread::sleep_for(std::chrono::duration<double>(
            static_cast<double>(kChunk) / cfg.inputSampleRateHz));
    }
    *faults = tx.modulatorFaultBlocks();
    return hash;
}

std::uint64_t runCase(const std::string& name, const Script& s)
{
    for (int attempt = 1; attempt <= 3; ++attempt) {
        unsigned long long faults = 0;
        const std::uint64_t h = runOnce(s, &faults);
        if (faults == 0) {
            return h;
        }
        std::fprintf(stderr, "RETRY: %s attempt %d had %llu fault block(s)\n", name.c_str(),
                     attempt, faults);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    std::map<std::string, Script> cases;
    for (const auto& [name, mode] : {std::pair{"mic-usb", Mode::Usb}, std::pair{"mic-lsb", Mode::Lsb},
                                     std::pair{"mic-am", Mode::Am}, std::pair{"mic-fm", Mode::Fm}}) {
        Script s;
        s.mode = mode;
        cases[name] = s;
    }
    {
        Script s;
        s.source = [](std::size_t) { return TxAudioSource::ClientLeveled; };
        cases["tci-usb"] = s;
        s.mode = Mode::Digu;
        cases["tci-digu"] = s;
    }
    {
        Script s;   // three producers in one over, no reset between them
        s.source = [](std::size_t k) {
            return k < kChunks / 3 ? TxAudioSource::Microphone
                 : k < 2 * kChunks / 3 ? TxAudioSource::ClientLeveled
                                       : TxAudioSource::EngineGenerated;
        };
        cases["source-change-mid-over"] = s;
    }
    {
        Script s;   // USB -> DIGU -> USB while keyed
        s.before = [](Hl2TxDsp& tx, std::size_t k) {
            if (k == kChunks / 3) {
                tx.setMode(Mode::Digu);
            } else if (k == 2 * kChunks / 3) {
                tx.setMode(Mode::Usb);
            }
        };
        cases["mode-change-keyed"] = s;
    }
    {
        Script s;   // two overs, unkeyed between
        s.before = [](Hl2TxDsp& tx, std::size_t k) {
            if (k == kChunks / 2) {
                tx.reset();
            }
        };
        cases["two-overs"] = s;
    }

    std::map<std::string, std::uint64_t> hashes;
    for (const auto& [name, script] : cases) {
        hashes[name] = runCase(name, script);
    }
    for (const auto& [name, h] : hashes) {
        std::printf("%s %016llx\n", name.c_str(), static_cast<unsigned long long>(h));
        check(h != 0, name + ": a run with every block on the wire");
    }
    check(hashes["mic-usb"] != hashes["mic-lsb"], "the hash sees a sideband change");
    check(runCase("mic-usb", cases["mic-usb"]) == hashes["mic-usb"], "mic-usb: a second run is identical");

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
