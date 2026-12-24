// The #7524 ruling's routing and ships-off conditions, on the real Hl2TxDsp:
//
//   T-ROUTE-1  every stage wanted: microphone audio through the strip and TCI /
//              DAX voice get the radio's stages in LSB, USB, DSB, AM and FM;
//              audio past the strip (AX.25, QSO playback, voice keyer) and the
//              engine's own audio get none, in every mode
//   T-ROUTE-2  TCI and DAX digital (DIGU, DIGL) and CW (CWL, CWU) bypass them
//              for every source, and the strip is told to skip nothing
//   T-SHIP-1   a fresh install: every default is off, a radio without its own
//              TxProcessing row requests nothing
//   T-SHIP-2   an update: rows of another radio and a family-wide row do not
//              switch this radio's stages on, whatever the strip runs
//   T-SHIP-3   nothing wanted: the IQ with strip facts equals the IQ through
//              the three-argument call the build before this one made
// Offline and socket-free, on a private settings profile; no radio.

#include "core/AppSettings.h"
#include "core/RadioSettingsScope.h"
#include "core/TxProcessingSettings.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/Hl2TxVoiceOwners.h"
#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QJsonObject>

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace AetherSDR;
using AetherSDR::hl2::Hl2TxDsp;
using Mode = WdspChannel::Mode;
using Stages = WdspChannel::TxVoiceStages;
using F = TxVoiceFunction;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what)
{
    std::fprintf(stderr, "%s: %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) {
        ++g_failures;
    }
}

Stages allWanted()
{
    Stages s;
    s.phaseRotator = {true, 338.0, 8};
    s.eq.enabled = true;
    s.eq.bands = {{0.0, 0.0}, {1000.0, 3.0}, {8000.0, 0.0}, {24000.0, 0.0}};
    s.leveler = {true, 5.0, 1, 500};
    s.cfc.enabled = true;
    s.cfc.points = {{200.0, 2.0, 0.0}, {1000.0, 2.0, 0.0}, {3000.0, 2.0, 0.0}};
    s.compressor = {true, 6.0, true};
    return s;
}

constexpr F kStages[] = {F::PhaseRotator, F::Eq, F::Leveler, F::Cfc, F::Compressor};

bool allOn(const Stages* s)
{
    if (s == nullptr) {
        return false;
    }
    for (F f : kStages) {
        if (!hl2::txStageEnabled(*s, f)) {
            return false;
        }
    }
    return true;
}

bool noneOn(const Stages* s)
{
    return s != nullptr && !s->anyEnabled();
}

const char* modeName(Mode m)
{
    switch (m) {
    case Mode::Lsb:  return "LSB";
    case Mode::Usb:  return "USB";
    case Mode::Dsb:  return "DSB";
    case Mode::Am:   return "AM";
    case Mode::Fm:   return "FM";
    case Mode::Cwl:  return "CWL";
    case Mode::Cwu:  return "CWU";
    case Mode::Digu: return "DIGU";
    case Mode::Digl: return "DIGL";
    default:         return "?";
    }
}

struct SourceCase {
    const char* name;
    TxAudioSource source;
    TxStripFacts strip;
    bool voice;   // gets the radio's stages in a voice mode
};

const SourceCase kSources[] = {
    {"microphone through the strip", TxAudioSource::Microphone, {true, 0, 0}, true},
    {"TCI/DAX audio", TxAudioSource::ClientLeveled, {}, true},
    {"modem, QSO playback or voice keyer (past the strip)", TxAudioSource::Microphone, {}, false},
    {"engine audio (WSPR, tune)", TxAudioSource::EngineGenerated, {}, false},
};

struct Rig {
    TxTestAuthority authority;
    Hl2TxDsp tx;
    std::vector<float> block = std::vector<float>(256, 0.01f);

    Rig(const Stages& wanted, Mode mode)
    {
        Hl2TxDsp::Config cfg;
        cfg.mode = mode;
        const auto [lo, hi] = Hl2TxDsp::txaPassband(mode, 300.0, 2700.0);
        cfg.filterLowHz = lo;
        cfg.filterHighHz = hi;
        cfg.txStages = wanted;
        std::string err;
        check(tx.configure(cfg, &err), std::string("configure ") + modeName(mode) + ": " + err);
    }
};

// ---- T-ROUTE-1 / T-ROUTE-2 ----------------------------------------------------

void routing()
{
    const Mode voiceModes[] = {Mode::Lsb, Mode::Usb, Mode::Dsb, Mode::Am, Mode::Fm};
    const Mode bypassModes[] = {Mode::Digu, Mode::Digl, Mode::Cwl, Mode::Cwu};
    for (Mode mode : voiceModes) {
        Rig r(allWanted(), mode);
        for (const SourceCase& c : kSources) {
            r.tx.processAudioBlock(r.block, c.source, r.authority.context, c.strip);
            const Stages* applied = r.tx.appliedTxVoiceStages();
            const std::string what = std::string("T-ROUTE-1: ") + modeName(mode) + ", " + c.name;
            if (c.voice) {
                check(allOn(applied), what + " gets every wanted stage");
                check(applied->compressor.cessb, what + ": CESSB behind the radio's compressor");
            } else {
                check(noneOn(applied), what + " gets none");
            }
            r.tx.reset();
        }
    }
    for (Mode mode : bypassModes) {
        Rig r(allWanted(), mode);
        for (const SourceCase& c : kSources) {
            r.tx.processAudioBlock(r.block, c.source, r.authority.context, c.strip);
            const std::string what = std::string("T-ROUTE-2: ") + modeName(mode) + ", " + c.name;
            check(noneOn(r.tx.appliedTxVoiceStages()), what + " bypasses every stage");
            bool anyRadio = false;
            for (const TxFunctionDecision& d : r.tx.txVoiceDecision()) {
                anyRadio = anyRadio || d.owner == TxFunctionOwner::Radio
                    || d.target == TxFunctionOwner::Radio;
            }
            check(!anyRadio, what + ": no function owned or targeted by the radio");
            check(r.tx.radioHeldFunctions() == 0, what + ": the strip is told to skip nothing");
            r.tx.reset();
        }
    }
}

// ---- T-SHIP-1 / T-SHIP-2 ------------------------------------------------------

void shipsOff()
{
    check(!TxProcessingSettings{}.phaseRotator.wanted && !TxProcessingSettings{}.eq.wanted
              && !TxProcessingSettings{}.leveler.wanted && !TxProcessingSettings{}.cfc.wanted
              && !TxProcessingSettings{}.compressor.wanted && !TxProcessingSettings{}.cessb.wanted,
          "T-SHIP-1: every TxProcessing default is off");
    check(!Stages{}.anyEnabled() && !Hl2TxDsp::Config{}.txStages.anyEnabled(),
          "T-SHIP-1: the modulator's default stage request is empty");

    const QString family = QStringLiteral("hl2");
    const RadioSettingsScope self(family, QStringLiteral("00:1C:C0:00:00:01"));
    const RadioSettingsScope other(family, QStringLiteral("00:1C:C0:00:00:02"));
    const RadioSettingsScope familyWide(family, QString());
    TxProcessingSettings::LoadStatus status = TxProcessingSettings::LoadStatus::Loaded;
    check(!hl2::hl2TxVoiceStagesFrom(TxProcessingSettings::load(self, &status)).anyEnabled()
              && status == TxProcessingSettings::LoadStatus::Missing,
          "T-SHIP-1: a fresh install has no row, and requests nothing");

    TxProcessingSettings everything;
    everything.phaseRotator.wanted = true;
    everything.eq.wanted = true;
    everything.leveler.wanted = true;
    everything.cfc.wanted = true;
    everything.compressor.wanted = true;
    everything.cessb.wanted = true;
    check(TxProcessingSettings::save(other, everything) == TxProcessingSettings::SaveResult::Saved,
          "T-SHIP-2: another radio's row with everything on");
    QJsonObject doc;
    TxProcessingSettings::mergeInto(doc, everything);
    check(familyWide.setFeature(QLatin1String(TxProcessingSettings::kFeature),
                                TxProcessingSettings::kSchemaVersion, doc),
          "T-SHIP-2: a family-wide row with everything on");
    const Stages request = hl2::hl2TxVoiceStagesFrom(TxProcessingSettings::load(self, &status));
    check(!request.anyEnabled() && status == TxProcessingSettings::LoadStatus::Missing,
          "T-SHIP-2: after an update this radio still requests nothing");

    TxStripFacts stripAll{true, 0, 0};
    for (F f : kStages) {
        stripAll.markRan(f);
    }
    Rig r(request, Mode::Usb);
    const TxStripFacts facts[] = {stripAll, TxStripFacts{true, 0, 0}, TxStripFacts{}};
    const TxAudioSource sources[] = {TxAudioSource::Microphone, TxAudioSource::Microphone,
                                     TxAudioSource::ClientLeveled};
    for (int i = 0; i < 3; ++i) {
        r.tx.processAudioBlock(r.block, sources[i], r.authority.context, facts[i]);
        bool radio = false;
        for (const TxFunctionDecision& d : r.tx.txVoiceDecision()) {
            radio = radio || d.owner == TxFunctionOwner::Radio;
        }
        check(noneOn(r.tx.appliedTxVoiceStages()) && !radio && r.tx.radioHeldFunctions() == 0
                  && r.tx.txVoiceStageFailures() == 0 && !r.tx.txVoiceCompressorBypassed(),
              "T-SHIP-2: nothing requested, block " + std::to_string(i)
                  + ": no radio stage, nothing held from the strip, nothing pushed");
        r.tx.reset();
    }
    check(familyWide.removeFeature(QLatin1String(TxProcessingSettings::kFeature)),
          "family row removed");
}

// ---- T-SHIP-3 -----------------------------------------------------------------

constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kChunk = 240;
constexpr std::size_t kChunks = 120;

std::vector<float> chunkAt(std::size_t k)
{
    std::vector<float> x(kChunk);
    for (std::size_t i = 0; i < kChunk; ++i) {
        const double t = static_cast<double>(k * kChunk + i) / 24000.0;
        x[i] = static_cast<float>(0.3 * std::sin(2.0 * kPi * 700.0 * t)
                                  + 0.3 * std::sin(2.0 * kPi * 1900.0 * t));
    }
    return x;
}

// 0 when the worker dropped a block (the stream shifts; the caller retries).
std::uint64_t iqHash(bool withFacts, const TxStripFacts& facts, TxAudioSource source)
{
    TxTestAuthority authority;
    Hl2TxDsp tx;
    Hl2TxDsp::Config cfg;
    const auto [lo, hi] = Hl2TxDsp::txaPassband(Mode::Usb, 300.0, 2700.0);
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
    for (std::size_t k = 0; k < kChunks; ++k) {
        if (withFacts) {
            tx.processAudioBlock(chunkAt(k), source, authority.context, facts);
        } else {
            tx.processAudioBlock(chunkAt(k), source, authority.context);
        }
        std::this_thread::sleep_for(std::chrono::duration<double>(
            static_cast<double>(kChunk) / cfg.inputSampleRateHz));
    }
    return tx.modulatorFaultBlocks() == 0 ? hash : 0;
}

std::uint64_t iqHashRetried(bool withFacts, const TxStripFacts& facts, TxAudioSource source)
{
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (const std::uint64_t h = iqHash(withFacts, facts, source); h != 0) {
            return h;
        }
    }
    return 0;
}

void identity()
{
    TxStripFacts stripAll{true, 0, 0};
    for (F f : kStages) {
        stripAll.markRan(f);
    }
    const std::uint64_t before = iqHashRetried(false, {}, TxAudioSource::Microphone);
    const std::uint64_t after = iqHashRetried(true, stripAll, TxAudioSource::Microphone);
    check(before != 0 && before == after,
          "T-SHIP-3: nothing wanted, microphone with every strip stage running: IQ identical "
          "to the three-argument call");
    const std::uint64_t tciBefore = iqHashRetried(false, {}, TxAudioSource::ClientLeveled);
    const std::uint64_t tciAfter = iqHashRetried(true, {}, TxAudioSource::ClientLeveled);
    check(tciBefore != 0 && tciBefore == tciAfter,
          "T-SHIP-3: nothing wanted, TCI voice: IQ identical to the three-argument call");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2_tx_voice_routing_test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    routing();
    shipsOff();
    identity();

    std::fprintf(stderr, "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
