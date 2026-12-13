// Hl2TxDsp's gate on the TXA voice stages: voice modes (SSB, AM, DSB, FM; not
// the receive-only SAM) and voice audio only (strip-processed microphone, TCI
// voice; TxProcessingPolicy.h), a start or parameter change while keyed held
// until reset(), a closed gate stopping them at once, and no rebuild for a
// change. CESSB is never applied (not offered on the HL2, pending ON8ST).
// Read back through the channel's own config (appliedTxVoiceStages()). One
// block starts an over; nothing is paced because nothing here reads the IQ.

#include "core/backends/hl2/Hl2TxDsp.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>

#include <cstdio>
#include <string>
#include <vector>

using namespace AetherSDR::hl2;
using AetherSDR::TxAudioSource;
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

bool applied(const Hl2TxDsp& tx, const Stages& expected)
{
    const Stages* now = tx.appliedTxVoiceStages();
    return now != nullptr && *now == expected;
}

bool appliedNone(const Hl2TxDsp& tx)
{
    const Stages* now = tx.appliedTxVoiceStages();
    return now != nullptr && !now->anyEnabled() && !now->compressor.cessb;
}

Stages withoutCessb(Stages s)
{
    s.compressor.cessb = false;
    return s;
}

}  // namespace

int main(int argc, char** argv)
{
    TxTestAuthority authority;
    QCoreApplication app(argc, argv);

    Stages voice;
    voice.leveler.enabled = true;
    voice.compressor = {true, 6.0, true};

    // The pure gate.
    const auto none = [](const Stages& s) { return !s.anyEnabled() && !s.compressor.cessb; };
    for (const Mode m : {Mode::Digu, Mode::Digl, Mode::Cwl, Mode::Cwu, Mode::Spec, Mode::Drm,
                         Mode::Sam, Mode::Wbfm}) {
        check(none(Hl2TxDsp::effectiveTxVoiceStages(voice, m, TxAudioSource::Microphone)),
              "T-GATE-1: mode " + std::to_string(static_cast<int>(m)) + " gets every stage off");
    }
    for (const Mode m : {Mode::Usb, Mode::Lsb, Mode::Am, Mode::Dsb, Mode::Fm}) {
        check(Hl2TxDsp::effectiveTxVoiceStages(voice, m, TxAudioSource::Microphone)
                  == withoutCessb(voice),
              "T-GATE-1: voice mode " + std::to_string(static_cast<int>(m))
                  + " keeps the request, CESSB off");
    }
    check(none(Hl2TxDsp::effectiveTxVoiceStages(voice, Mode::Usb, TxAudioSource::EngineGenerated)),
          "T-GATE-1: engine audio gets every stage off");
    check(Hl2TxDsp::effectiveTxVoiceStages(voice, Mode::Usb, TxAudioSource::ClientLeveled)
              == withoutCessb(voice),
          "T-GATE-1: TCI voice in USB gets the request (it bypasses the strip)");
    check(none(Hl2TxDsp::effectiveTxVoiceStages(voice, Mode::Usb, TxAudioSource::Microphone,
                                                AetherSDR::TxStripFacts{})),
          "T-GATE-1: microphone audio past the strip (AX.25, playback) gets every stage off");

    Hl2TxDsp tx;
    Hl2TxDsp::Config cfg;
    cfg.txStages = voice;
    std::string err;
    check(tx.configure(cfg, &err), "configure with stages: " + err);
    check(applied(tx, withoutCessb(voice)), "T-GATE-1: opened in USB with the request");
    const unsigned long long generation = tx.modulatorGeneration();

    tx.setMode(Mode::Digu);
    check(appliedNone(tx), "T-GATE-1: unkeyed DIGU turns the stages off at once");
    tx.setMode(Mode::Usb);
    check(applied(tx, withoutCessb(voice)), "T-GATE-1: back to USB restores them");

    const std::vector<float> block(static_cast<std::size_t>(cfg.dspBlockSize), 0.01f);

    // Keyed: a request is held until reset().
    tx.processAudioBlock(block, TxAudioSource::Microphone, authority.context);
    check(applied(tx, withoutCessb(voice)), "T-GATE-1: a microphone over keeps the stages");
    Stages other = voice;
    other.compressor.gainDb = 12.0;
    check(tx.setTxVoiceStages(other), "T-GATE-1: request while keyed accepted");
    check(applied(tx, withoutCessb(voice)), "T-GATE-1: while keyed the channel keeps the old stages");
    // TxProcessingPolicy.h: a closed voice gate releases the radio at once. The
    // channel keeps the released stages running while they ramp to neutral
    // (no run flag flips mid-over) and drops them at reset().
    tx.setMode(Mode::Digu);
    {
        const Stages* owned = tx.radioOwnedTxVoiceStages();
        check(owned != nullptr && !owned->anyEnabled(),
              "T-GATE-1: a mode change to DIGU while keyed releases them at once");
        const Stages* ch = tx.appliedTxVoiceStages();
        check(ch != nullptr && ch->leveler.enabled && ch->compressor.enabled && !ch->compressor.cessb,
              "T-GATE-1: ... and the channel keeps them running mid-over (ramp to neutral)");
        check(tx.txVoiceReleasingFunctions() != 0, "T-GATE-1: ... marked releasing");
    }
    tx.reset();
    check(appliedNone(tx), "T-GATE-1: reset() in DIGU drops them");
    check(tx.txVoiceReleasingFunctions() == 0, "T-GATE-1: nothing releasing after reset()");
    tx.setMode(Mode::Usb);
    check(applied(tx, withoutCessb(other)), "T-GATE-1: unkeyed USB applies the held request");

    // Source gate at the start of an over.
    tx.processAudioBlock(block, TxAudioSource::EngineGenerated, authority.context);
    check(appliedNone(tx), "T-GATE-1: an engine over runs without stages");
    tx.reset();
    tx.processAudioBlock(block, TxAudioSource::ClientLeveled, authority.context);
    check(applied(tx, withoutCessb(other)), "T-GATE-1: a TCI voice over runs with them");
    tx.reset();
    tx.processAudioBlock(block, TxAudioSource::Microphone, authority.context);
    check(applied(tx, withoutCessb(other)), "T-GATE-1: the next microphone over has them again");
    tx.reset();

    check(tx.modulatorGeneration() == generation, "T-GATE-1: no change rebuilt the channel");
    check(tx.txVoiceStageFailures() == 0, "T-GATE-1: no apply was refused");

    Stages invalid;
    invalid.leveler = {true, 99.0, 1, 500};
    check(!tx.setTxVoiceStages(invalid), "T-GATE-1: an invalid request is refused");
    check(applied(tx, withoutCessb(other)), "T-GATE-1: a refused request changes nothing");

    std::fprintf(stderr, "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
