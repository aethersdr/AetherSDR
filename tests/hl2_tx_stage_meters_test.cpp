// The radio's voice-stage meters (#7524 condition 3), offline and socket-free:
//
//   T-MTR-1  Hl2TxDsp::txStageMeterReadings, pure: a stage that does not run
//            reports nothing, a flushed meter reports nothing, the leveler's
//            gain is turned the way an operator reads it, and compression is
//            how far the input peak, raised by the compressor's gain, goes
//            over its clip, from the last running stage's meter in front of it
//   T-MTR-2  on the compiled WDSP: with every stage wanted, a voice over
//            publishes the EQ, leveler, CFC and compressor meters beside
//            micPeak; the compressor driven 10 dB into its clip reads
//            compression; nothing wanted, or DIGU, publishes none of them
//   T-MTR-3  Hl2Backend: the stage meters are defined only for wanted stages,
//            below the per-receiver band, and each Hl2TxDsp signal reaches
//            meterUpdate under its name (the compressor as TX:COMPPEAK)

#include "core/AppSettings.h"
#include "core/backends/MeterDef.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QSet>
#include <QSignalSpy>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace AetherSDR::hl2 {

struct Hl2TxStageMeterTestAccess {
    static void setWanted(Hl2Backend& b, const WdspChannel::TxVoiceStages& s) { b.m_txStagesWanted = s; }
    static void defineMeters(Hl2Backend& b) { b.defineMeters(); }
    static Hl2TxDsp* txDsp(Hl2Backend& b) { return b.m_txDsp; }
    static int sliceLevelMeterBase() { return Hl2Backend::kSliceLevelMeterBase; }
};

}  // namespace AetherSDR::hl2

using namespace AetherSDR;
using AetherSDR::hl2::Hl2Backend;
using AetherSDR::hl2::Hl2TxDsp;
using Access = AetherSDR::hl2::Hl2TxStageMeterTestAccess;
using M = WdspChannel::TxMeter;
using Mode = WdspChannel::Mode;
using Stages = WdspChannel::TxVoiceStages;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what)
{
    std::fprintf(stderr, "%s: %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) {
        ++g_failures;
    }
}

bool near(std::optional<float> v, double want, double tol = 1e-4)
{
    return v && std::fabs(static_cast<double>(*v) - want) <= tol;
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
    s.compressor = {true, 6.0, false};
    return s;
}

// ---- T-MTR-1 ------------------------------------------------------------------

void pureReadings()
{
    std::map<M, double> meters{
        {M::MicPeak, -10.0}, {M::EqPeak, -8.0}, {M::LevelerPeak, -4.0},
        {M::LevelerGain, -5.0}, {M::CfcPeak, -3.0}, {M::CfcGain, 1.5}};
    const auto read = [&meters](M m) {
        const auto it = meters.find(m);
        return it == meters.end() ? WdspChannel::kTxMeterFlushedDb : it->second;
    };

    const auto none = Hl2TxDsp::txStageMeterReadings(Stages{}, read);
    check(!none.eqPeakDbfs && !none.levelerGainDb && !none.cfcGainDb && !none.compressionDb,
          "T-MTR-1: nothing running, nothing reported");
    check(!Hl2TxDsp::txStageMeterReadings(allWanted(), {}).compressionDb,
          "T-MTR-1: no reader, nothing reported");

    Stages rot;
    rot.phaseRotator = {true, 338.0, 8};
    const auto r0 = Hl2TxDsp::txStageMeterReadings(rot, read);
    check(!r0.eqPeakDbfs && !r0.levelerGainDb && !r0.cfcGainDb && !r0.compressionDb,
          "T-MTR-1: the phase rotator alone reports nothing (no meter exists)");

    const auto all = Hl2TxDsp::txStageMeterReadings(allWanted(), read);
    check(near(all.eqPeakDbfs, -8.0), "T-MTR-1: EQ peak as TXA_EQ_PK");
    check(near(all.levelerGainDb, 5.0), "T-MTR-1: leveler gain turned: WDSP -5 is a 5 dB boost");
    check(near(all.cfcGainDb, 1.5), "T-MTR-1: CFC gain as TXA_CFC_GAIN");
    // CFC in front: -3 + 6 = 3 dB over the clip.
    check(near(all.compressionDb, 3.0), "T-MTR-1: compression from the CFC's peak raised by +6 dB");

    Stages lc;
    lc.leveler = {true, 5.0, 1, 500};
    lc.compressor = {true, 6.0, false};
    check(near(Hl2TxDsp::txStageMeterReadings(lc, read).compressionDb, 2.0),
          "T-MTR-1: without the CFC, the leveler's peak is the input (-4 + 6)");
    Stages ec;
    ec.eq = allWanted().eq;
    ec.compressor = {true, 6.0, false};
    check(near(Hl2TxDsp::txStageMeterReadings(ec, read).compressionDb, 0.0),
          "T-MTR-1: EQ's peak as input; -8 + 6 = -2 is under the clip: 0 (no compression)");
    Stages c;
    c.compressor = {true, 20.0, false};
    check(near(Hl2TxDsp::txStageMeterReadings(c, read).compressionDb, 10.0),
          "T-MTR-1: compressor alone reads from the mic meter (-10 + 20)");
    meters[M::MicPeak] = 10.0;
    check(near(Hl2TxDsp::txStageMeterReadings(c, read).compressionDb, 25.0),
          "T-MTR-1: ... clamped at 25 (10 + 20)");
    meters[M::MicPeak] = -10.0;

    meters[M::EqPeak] = WdspChannel::kTxMeterFlushedDb;
    meters[M::CfcGain] = -800.0;   // a running CFC before its first frame
    meters[M::LevelerGain] = WdspChannel::kTxMeterFlushedDb;
    meters[M::CfcPeak] = WdspChannel::kTxMeterFlushedDb;
    const auto flushed = Hl2TxDsp::txStageMeterReadings(allWanted(), read);
    check(!flushed.eqPeakDbfs && !flushed.levelerGainDb && !flushed.cfcGainDb
              && !flushed.compressionDb,
          "T-MTR-1: flushed meters (-400, a CFC's -800) report nothing");
    meters[M::MicPeak] = WdspChannel::kTxMeterFlushedDb;
    check(!Hl2TxDsp::txStageMeterReadings(c, read).compressionDb,
          "T-MTR-1: a flushed input meter gives no compression reading");
}

// ---- T-MTR-2 ------------------------------------------------------------------

struct Published {
    int micPeak = 0;
    std::optional<float> eqMax, levelerMax, cfcMax, compressionMax;
    int eq = 0, leveler = 0, cfc = 0, compression = 0;
};

Published runOver(const Stages& wanted, Mode mode, double amplitude, double seconds)
{
    TxTestAuthority authority;
    Hl2TxDsp tx;
    Hl2TxDsp::Config cfg;
    cfg.mode = mode;
    const auto [lo, hi] = Hl2TxDsp::txaPassband(mode, 300.0, 2700.0);
    cfg.filterLowHz = lo;
    cfg.filterHighHz = hi;
    cfg.txStages = wanted;
    std::string err;
    check(tx.configure(cfg, &err), "T-MTR-2: configure: " + err);
    tx.setMicGain(1.0);

    Published p;
    const auto keepMax = [](std::optional<float>& slot, float v) {
        if (!slot || v > *slot) {
            slot = v;
        }
    };
    QObject::connect(&tx, &Hl2TxDsp::micPeak, &tx, [&p](float) { ++p.micPeak; });
    QObject::connect(&tx, &Hl2TxDsp::eqPeak, &tx, [&](float v) { ++p.eq; keepMax(p.eqMax, v); });
    QObject::connect(&tx, &Hl2TxDsp::levelerGain, &tx,
                     [&](float v) { ++p.leveler; keepMax(p.levelerMax, v); });
    QObject::connect(&tx, &Hl2TxDsp::cfcGain, &tx, [&](float v) { ++p.cfc; keepMax(p.cfcMax, v); });
    QObject::connect(&tx, &Hl2TxDsp::compression, &tx,
                     [&](float v) { ++p.compression; keepMax(p.compressionMax, v); });

    constexpr std::size_t kChunk = 256;
    const double rate = cfg.inputSampleRateHz;
    const auto chunks = static_cast<std::size_t>(seconds * rate / kChunk);
    std::vector<float> block(kChunk);
    std::size_t n = 0;
    constexpr double kPi = 3.14159265358979323846;
    for (std::size_t k = 0; k < chunks; ++k) {
        for (float& x : block) {
            x = static_cast<float>(amplitude * std::sin(2.0 * kPi * 1000.0 * static_cast<double>(n++) / rate));
        }
        // Microphone audio through the strip with nothing on: voice.
        tx.processAudioBlock(block, TxAudioSource::Microphone, authority.context,
                             TxStripFacts{true, 0, 0});
        std::this_thread::sleep_for(std::chrono::duration<double>(kChunk / rate));
    }
    tx.reset();
    return p;
}

void onWdsp()
{
    const Published all = runOver(allWanted(), Mode::Usb, 0.3, 0.8);
    check(all.micPeak > 0, "T-MTR-2: micPeak published (the reference)");
    check(all.eq > 0 && all.eqMax && *all.eqMax > -60.0f && *all.eqMax <= 3.0f,
          "T-MTR-2: every stage wanted: EQ peak published, a level in dBFS");
    check(all.leveler > 0 && all.levelerMax && *all.levelerMax >= -0.5f && *all.levelerMax <= 5.5f,
          "T-MTR-2: leveler gain published, within 0..Top (5 dB)");
    check(all.cfc > 0, "T-MTR-2: CFC gain published");
    check(all.compression > 0 && all.compressionMax && *all.compressionMax >= 0.0f
              && *all.compressionMax <= 25.0f,
          "T-MTR-2: compression published, within 0..25 dB");

    // Compressor alone, 10 dB of gain on a -6 dBFS tone: about 4 dB over the clip.
    Stages comp;
    comp.compressor = {true, 10.0, false};
    const Published c = runOver(comp, Mode::Usb, 0.5, 0.8);
    check(c.compression > 0 && c.compressionMax && *c.compressionMax > 3.0f
              && *c.compressionMax < 5.0f,
          "T-MTR-2: the compressor 10 dB into a -6 dBFS tone reads about 4 dB of compression ("
              + std::to_string(c.compressionMax ? *c.compressionMax : -1.0f) + " dB)");
    check(c.eq == 0 && c.leveler == 0 && c.cfc == 0,
          "T-MTR-2: ... and only the compressor publishes");

    const Published off = runOver(Stages{}, Mode::Usb, 0.3, 0.3);
    check(off.micPeak > 0 && off.eq == 0 && off.leveler == 0 && off.cfc == 0 && off.compression == 0,
          "T-MTR-2: nothing wanted (ships off): no stage meter at all");
    const Published digu = runOver(allWanted(), Mode::Digu, 0.3, 0.3);
    check(digu.micPeak > 0 && digu.eq == 0 && digu.leveler == 0 && digu.cfc == 0
              && digu.compression == 0,
          "T-MTR-2: every stage wanted, DIGU: no stage runs, no stage meter");
}

// ---- T-MTR-3 ------------------------------------------------------------------

QStringList definedNames(Hl2Backend& b, QList<int>* indices = nullptr)
{
    QSignalSpy defs(&b, &IRadioBackend::meterDefined);
    Access::defineMeters(b);
    QStringList names;
    for (const auto& args : defs) {
        const auto d = args.at(0).value<MeterDef>();
        names << d.source + QLatin1Char(':') + d.name;
        if (indices) {
            indices->append(d.index);
        }
    }
    return names;
}

void backend()
{
    Hl2Backend b;
    const QStringList none = definedNames(b);
    check(none.contains(QStringLiteral("TX:COMPPEAK")), "T-MTR-3: TX:COMPPEAK is always defined");
    check(!none.contains(QStringLiteral("TX:EQPEAK")) && !none.contains(QStringLiteral("TX:LEVELERGAIN"))
              && !none.contains(QStringLiteral("TX:CFCGAIN")),
          "T-MTR-3: nothing wanted: no stage meter is defined");

    Stages eqOnly;
    eqOnly.eq = allWanted().eq;
    Access::setWanted(b, eqOnly);
    const QStringList eq = definedNames(b);
    check(eq.contains(QStringLiteral("TX:EQPEAK")) && !eq.contains(QStringLiteral("TX:LEVELERGAIN"))
              && !eq.contains(QStringLiteral("TX:CFCGAIN")),
          "T-MTR-3: EQ wanted: TX:EQPEAK alone");

    Access::setWanted(b, allWanted());
    QList<int> indices;
    const QStringList all = definedNames(b, &indices);
    check(all.contains(QStringLiteral("TX:EQPEAK")) && all.contains(QStringLiteral("TX:LEVELERGAIN"))
              && all.contains(QStringLiteral("TX:CFCGAIN")),
          "T-MTR-3: every stage wanted: all three defined");
    bool belowBand = !indices.isEmpty();
    for (int i : indices) {
        belowBand = belowBand && i >= 1 && i < Access::sliceLevelMeterBase();
    }
    check(belowBand && QSet<int>(indices.cbegin(), indices.cend()).size() == indices.size(),
          "T-MTR-3: indices unique and below the per-receiver band");

    QSignalSpy updates(&b, &IRadioBackend::meterUpdate);
    Hl2TxDsp* dsp = Access::txDsp(b);
    check(dsp != nullptr, "T-MTR-3: the backend has a modulator");
    if (dsp == nullptr) {
        return;
    }
    emit dsp->eqPeak(-7.5f);
    emit dsp->levelerGain(4.0f);
    emit dsp->cfcGain(1.25f);
    emit dsp->compression(3.5f);
    QCoreApplication::processEvents();
    std::map<QString, float> got;
    for (const auto& args : updates) {
        got[args.at(0).toString()] = args.at(1).toFloat();
    }
    check(got.count(QStringLiteral("TX:EQPEAK")) && got[QStringLiteral("TX:EQPEAK")] == -7.5f,
          "T-MTR-3: eqPeak reaches TX:EQPEAK");
    check(got.count(QStringLiteral("TX:LEVELERGAIN")) && got[QStringLiteral("TX:LEVELERGAIN")] == 4.0f,
          "T-MTR-3: levelerGain reaches TX:LEVELERGAIN");
    check(got.count(QStringLiteral("TX:CFCGAIN")) && got[QStringLiteral("TX:CFCGAIN")] == 1.25f,
          "T-MTR-3: cfcGain reaches TX:CFCGAIN");
    check(got.count(QStringLiteral("TX:COMPPEAK")) && got[QStringLiteral("TX:COMPPEAK")] == 3.5f,
          "T-MTR-3: the radio's compression reaches TX:COMPPEAK");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-tx-stage-meters-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "FAIL: no private settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    qRegisterMetaType<MeterDef>();
    pureReadings();
    onWdsp();
    backend();
    std::fprintf(stderr, "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
