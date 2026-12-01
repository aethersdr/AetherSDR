// The HL2 maxi owner policy wired to the TXA voice stages: per function exactly
// one of off, the radio (WDSP stage) or the AetherTX strip processes the voice.
//
//   T-OWN-1  strip EQ running on strip audio -> radio EQ off; strip EQ off ->
//            radio EQ on when wanted
//   T-OWN-2  TCI voice (USB) gets the radio's stages, TCI in DIGU none, FT8 sent
//            over TCI in USB is indistinguishable from TCI voice and gets them
//   T-OWN-3  AX.25 and QSO playback (Microphone past the strip): none; and the
//            engine tags them so (AudioEngine::sendModemTxAudio)
//   T-OWN-4  BYPASS is a one-shot disable: the strip's rotator keeps running, so
//            the radio's rotator stays off while its EQ and compressor run
//   T-OWN-5  a source change while keyed is an over boundary: the new set only
//            through a modulator reset; other changes mid-over only stop stages;
//            the strip told of the hold keeps the radio's stage to the end of
//            the over, a strip that ran it anyway releases it
//   T-OWN-6  never two owners: hl2TxVoiceOwnerStep over every combination of
//            prior radio set x prior source x request x strip facts (none / ran
//            / suppressed per function) x source x mode x over running
//   T-OWN-7  the hold reaches the strip: Hl2TxDsp publishes what the radio owns
//            in the over (0 at reset), TxVoiceProcessor skips it, byte for byte
//            as if the operator had it off, and marks it suppressed
//   T-OWN-8  a mid-over release ramps: the run flag stays on, the gains fall
//            monotonically to neutral in txStageReleaseRampBlocks blocks, the
//            flag drops at reset(); with nothing wanted nothing moves
// Offline and socket-free: Hl2TxDsp, TxVoiceProcessor and AudioEngine on a
// private settings profile, no radio.

#include "core/AudioEngine.h"
#include "core/ClientComp.h"
#include "core/ClientEq.h"
#include "core/TxVoiceProcessor.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/Hl2TxVoiceOwners.h"
#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <string>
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

// Every radio stage wanted, valid parameters; CESSB asked for too (it must
// never reach the channel).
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

TxStripFacts stripRan(std::initializer_list<F> fs)
{
    TxStripFacts f{true, 0};
    for (F x : fs) {
        f.markRan(x);
    }
    return f;
}

bool on(const Stages* s, F f)
{
    return s != nullptr && hl2::txStageEnabled(*s, f);
}

constexpr F kFunctions[] = {F::PhaseRotator, F::Eq, F::Leveler, F::Cfc, F::Compressor, F::Cessb};

// ---- T-OWN-6: the pure step, exhaustively -------------------------------------

void exhaustive()
{
    const Stages params = allWanted();
    const Mode modes[] = {Mode::Usb, Mode::Am, Mode::Digu, Mode::Sam};
    const TxAudioSource sources[] = {TxAudioSource::Microphone, TxAudioSource::ClientLeveled,
                                     TxAudioSource::EngineGenerated};
    unsigned long long cases = 0, twoOwners = 0, midOverStarts = 0, gateLeaks = 0,
                       unwanted = 0, cessb = 0, missed = 0, idle = 0, heldDropped = 0,
                       badRelease = 0, badOwnedMask = 0;
    for (unsigned prior = 0; prior < 32; ++prior) {           // radio ran f before
        Stages applied = params;
        for (int i = 0; i < 5; ++i) {
            hl2::setTxStageEnabled(applied, kFunctions[i], prior >> i & 1u);
        }
        applied.compressor.cessb = false;
        for (TxAudioSource priorSource : sources) {
            for (unsigned want = 0; want < 32; ++want) {
                Stages wanted = params;
                for (int i = 0; i < 5; ++i) {
                    hl2::setTxStageEnabled(wanted, kFunctions[i], want >> i & 1u);
                }
                for (unsigned strip = 0; strip < 2 * 729; ++strip) {   // passes x 3^6
                    TxStripFacts facts{strip >= 729, 0, 0};
                    for (unsigned t = strip % 729, i = 0; i < 6; ++i, t /= 3) {
                        if (t % 3 == 1)
                            facts.markRan(kFunctions[i]);
                        else if (t % 3 == 2)
                            facts.markSuppressed(kFunctions[i]);
                    }
                    for (TxAudioSource source : sources) {
                        for (Mode mode : modes) {
                            for (bool running : {false, true}) {
                                TxProcessingState state;
                                state.source = priorSource;
                                for (int i = 0; i < 5; ++i) {
                                    state.owners[txIndex(kFunctions[i])] =
                                        (prior >> i & 1u) ? TxFunctionOwner::Radio
                                                          : TxFunctionOwner::Off;
                                }
                                const auto step = hl2::hl2TxVoiceOwnerStep(
                                    state, wanted, applied, mode, source, facts, running);
                                ++cases;
                                const bool voice = step.transmission.voiceAllowed;
                                const bool newOver = !running || step.overBoundary;
                                for (F f : kFunctions) {
                                    const bool radio = hl2::txStageEnabled(step.stages, f);
                                    if (radio && facts.ran(f))
                                        ++twoOwners;
                                    if (radio && !voice)
                                        ++gateLeaks;
                                    if (radio && !newOver && !hl2::txStageEnabled(applied, f))
                                        ++midOverStarts;
                                    if (radio && newOver && !hl2::txStageEnabled(wanted, f))
                                        ++unwanted;
                                    if (f == F::Cessb && radio)
                                        ++cessb;
                                    // Liveness: wanted, voice, the strip did not run
                                    // it, an over starts -> the radio runs it.
                                    if (f != F::Cessb && newOver && voice
                                        && hl2::txStageEnabled(wanted, f) && !facts.wouldRun(f)
                                        && !radio)
                                        ++missed;
                                    // The policy's own rule: the strip skipped it
                                    // (suppressed), so the radio keeps it to the
                                    // end of the over.
                                    if (f != F::Cessb && !newOver && voice
                                        && hl2::txStageEnabled(applied, f)
                                        && facts.suppressed(f) && !radio)
                                        ++heldDropped;
                                    // Released mid-over = owned before, not now,
                                    // the over going on; never at an over start.
                                    const bool rel = (step.releasedMidOver & hl2::txFunctionBit(f)) != 0;
                                    const bool shouldRel = f != F::Cessb && !newOver
                                        && hl2::txStageEnabled(applied, f) && !radio;
                                    if (rel != shouldRel)
                                        ++badRelease;
                                    if (f != F::Cessb
                                        && ((step.radioOwned & hl2::txFunctionBit(f)) != 0) != radio)
                                        ++badOwnedMask;
                                    if (radio != (step.decision[txIndex(f)].owner
                                                  == TxFunctionOwner::Radio)
                                        && f != F::Cessb)
                                        ++missed;
                                }
                                if (want == 0 && prior == 0
                                    && !(step.stages == Stages{} || !step.stages.anyEnabled())) {
                                    ++idle;
                                }
                                if (want == 0 && prior == 0 && step.overBoundary)
                                    ++idle;
                            }
                        }
                    }
                }
            }
        }
    }
    std::fprintf(stderr, "INFO: T-OWN-6 %llu steps\n", cases);
    check(twoOwners == 0, "T-OWN-6: never radio and strip on one block (" + std::to_string(twoOwners) + ")");
    check(gateLeaks == 0, "T-OWN-6: no radio stage with the voice gate closed (" + std::to_string(gateLeaks) + ")");
    check(midOverStarts == 0, "T-OWN-6: no radio stage starts mid-over without a reset (" + std::to_string(midOverStarts) + ")");
    check(unwanted == 0, "T-OWN-6: an over starts only with wanted stages (" + std::to_string(unwanted) + ")");
    check(cessb == 0, "T-OWN-6: CESSB never reaches the channel (" + std::to_string(cessb) + ")");
    check(missed == 0, "T-OWN-6: a wanted voice stage the strip did not run starts with the over (" + std::to_string(missed) + ")");
    check(idle == 0, "T-OWN-6: nothing wanted and nothing running stays all off, no reset (" + std::to_string(idle) + ")");
    check(heldDropped == 0, "T-OWN-6: a function the strip skipped for the radio stays the radio's to the end of the over (" + std::to_string(heldDropped) + ")");
    check(badRelease == 0, "T-OWN-6: releasedMidOver is exactly what the radio lost mid-over (" + std::to_string(badRelease) + ")");
    check(badOwnedMask == 0, "T-OWN-6: radioOwned is exactly the radio's set (" + std::to_string(badOwnedMask) + ")");
}

// ---- Hl2TxDsp -----------------------------------------------------------------

struct Rig {
    TxTestAuthority authority;
    Hl2TxDsp tx;
    std::vector<float> block = std::vector<float>(256, 0.01f);

    explicit Rig(const Stages& wanted, Mode mode = Mode::Usb, int rampBlocks = 4)
    {
        Hl2TxDsp::Config cfg;
        cfg.mode = mode;
        cfg.txStages = wanted;
        cfg.txStageReleaseRampBlocks = rampBlocks;
        std::string err;
        check(tx.configure(cfg, &err), "configure: " + err);
    }
    void feed(TxAudioSource source, const TxStripFacts& strip)
    {
        tx.processAudioBlock(block, source, authority.context, strip);
    }
    // One block at real time, so the channel exchanges it (and a release
    // ramp moves one step) before the next.
    void feedPaced(const TxStripFacts& strip = TxStripFacts{true, 0, 0})
    {
        feed(TxAudioSource::Microphone, strip);
        std::this_thread::sleep_for(std::chrono::milliseconds(12));
        QCoreApplication::processEvents();
    }
    const Stages* applied() const { return tx.appliedTxVoiceStages(); }
    const Stages* owned() const { return tx.radioOwnedTxVoiceStages(); }
    TxFunctionOwner owner(F f) const { return tx.txVoiceDecision()[txIndex(f)].owner; }
};

Stages eqAndComp()
{
    Stages s;
    s.phaseRotator = {true, 338.0, 8};
    s.eq.enabled = true;
    s.eq.bands = {{0.0, 0.0}, {1000.0, 3.0}, {8000.0, 0.0}, {24000.0, 0.0}};
    s.compressor = {true, 6.0, true};
    return s;
}

void ownEq()
{
    Rig r(eqAndComp());
    r.feed(TxAudioSource::Microphone, stripRan({F::Eq}));
    check(!on(r.applied(), F::Eq), "T-OWN-1: strip EQ ran on strip audio -> WDSP EQ off");
    check(r.owner(F::Eq) == TxFunctionOwner::AetherTx, "T-OWN-1: the EQ's owner is AetherTX");
    check(on(r.applied(), F::Compressor) && on(r.applied(), F::PhaseRotator),
          "T-OWN-1: the other wanted stages run on the radio");
    r.tx.reset();
    r.feed(TxAudioSource::Microphone, stripRan({}));
    check(on(r.applied(), F::Eq), "T-OWN-1: strip EQ off -> WDSP EQ on (wanted)");
    check(r.owner(F::Eq) == TxFunctionOwner::Radio, "T-OWN-1: the EQ's owner is the radio");
    r.tx.reset();
    Stages none = eqAndComp();
    none.eq.enabled = false;
    check(r.tx.setTxVoiceStages(none), "T-OWN-1: EQ no longer wanted accepted");
    r.feed(TxAudioSource::Microphone, stripRan({}));
    check(!on(r.applied(), F::Eq) && r.owner(F::Eq) == TxFunctionOwner::Off,
          "T-OWN-1: strip EQ off and radio EQ not wanted -> nobody");
    check(!on(r.applied(), F::Cessb), "T-OWN-1: CESSB requested but not offered: off");
    r.tx.reset();
}

void ownTci()
{
    Rig r(eqAndComp());
    r.feed(TxAudioSource::ClientLeveled, TxStripFacts{});
    check(on(r.applied(), F::Eq) && on(r.applied(), F::Compressor),
          "T-OWN-2: TCI voice in USB (past the strip) gets the radio's stages");
    r.tx.reset();
    r.tx.setMode(Mode::Digu);
    r.feed(TxAudioSource::ClientLeveled, TxStripFacts{});
    check(r.applied() != nullptr && !r.applied()->anyEnabled(), "T-OWN-2: TCI in DIGU gets none");
    r.tx.reset();
    r.tx.setMode(Mode::Usb);
    // FT8 from WSJT-X with the rig in USB: the same source and mode as TCI
    // voice, so the same answer. What the plan records; nothing can tell them apart.
    r.feed(TxAudioSource::ClientLeveled, TxStripFacts{});
    check(on(r.applied(), F::Compressor),
          "T-OWN-2: FT8 over TCI in USB looks like TCI voice and gets the stages (documented)");
    r.tx.reset();
    r.feed(TxAudioSource::EngineGenerated, TxStripFacts{});
    check(!r.applied()->anyEnabled(), "T-OWN-2: the WSPR pump (engine) gets none");
    r.tx.reset();
}

void ownModemTagged(AudioEngine& audio, const TxTestAuthority& authority)
{
    Rig r(eqAndComp());
    r.feed(TxAudioSource::Microphone, TxStripFacts{});
    check(!r.applied()->anyEnabled(),
          "T-OWN-3: microphone-tagged audio past the strip (AX.25, QSO playback) gets none");
    r.tx.reset();

    // And AudioEngine tags it so: sendModemTxAudio and feedDaxTxAudio emit
    // blocks that did not pass the strip.
    std::vector<std::pair<TxAudioSource, TxStripFacts>> seen;
    const auto c = QObject::connect(&audio, &AudioEngine::txTransportPcmReady,
                     [&](const QByteArray&, TxAudioSource s, const TxCoordinator::Context&,
                         const TxStripFacts& f) { seen.emplace_back(s, f); });
    audio.setHostModulation(true);
    const QByteArray pcm(64 * 2 * sizeof(float), '\0');
    audio.sendModemTxAudio(pcm, authority.context);
    audio.feedDaxTxAudio(pcm, authority.context);
    QObject::disconnect(c);
    check(seen.size() == 2, "T-OWN-3: both blocks reached the transport seam");
    if (seen.size() == 2) {
        check(seen[0].first == TxAudioSource::Microphone && !seen[0].second.passesStrip,
              "T-OWN-3: the modem block is Microphone and past the strip");
        check(seen[1].first == TxAudioSource::ClientLeveled && !seen[1].second.passesStrip,
              "T-OWN-3: the TCI/DAX block is ClientLeveled and past the strip");
        Rig m(eqAndComp());
        m.feed(seen[0].first, seen[0].second);
        check(!m.applied()->anyEnabled(), "T-OWN-3: the engine's modem block gets no radio stage");
        m.tx.reset();
    }
}

void ownBypass(AudioEngine& audio)
{
    ClientEq* eq = audio.clientEqTx();
    ClientComp* comp = audio.clientCompTx();
    eq->setEnabled(true);
    comp->setEnabled(true);
    comp->setPhaseRotatorStages(4);
    comp->setDriveDb(0.0f);
    audio.setTxBypassed(true);
    check(!eq->isEnabled() && !comp->isEnabled(), "T-OWN-4: BYPASS cleared the strip's enables");
    check(comp->phaseRotatorStages() == 4, "T-OWN-4: BYPASS left ClientComp's rotator on");

    // The strip as AudioEngine builds it, on these processors.
    TxVoiceProcessor proc;
    TxVoiceProcessor::Processors p;
    p.eq = eq;
    p.comp = comp;
    proc.setProcessors(p);
    check(proc.prepare(24000, 4096), "T-OWN-4: strip prepared");
    proc.setStageOrder(audio.txChainPackedForTest());
    QByteArray pcm(480 * 2 * static_cast<int>(sizeof(qint16)), '\0');
    auto* s = reinterpret_cast<qint16*>(pcm.data());
    for (int i = 0; i < 480; ++i) {
        s[2 * i] = s[2 * i + 1] = static_cast<qint16>(3000.0 * std::sin(i * 0.2));
    }
    proc.processCapturedInt16(pcm);
    const TxStripFacts facts = proc.lastStripFacts();
    check(facts.passesStrip && facts.ran(F::PhaseRotator) && !facts.ran(F::Eq)
              && !facts.ran(F::Compressor),
          "T-OWN-4: under BYPASS the strip really ran its rotator only");

    Rig r(eqAndComp());
    r.feed(TxAudioSource::Microphone, facts);
    check(!on(r.applied(), F::PhaseRotator), "T-OWN-4: the radio's rotator stays off (the strip's runs)");
    check(on(r.applied(), F::Eq) && on(r.applied(), F::Compressor),
          "T-OWN-4: the radio's EQ and compressor run (the strip's are bypassed)");
    r.tx.reset();

    // Drive into the limiter is compression although the compressor is off.
    comp->setLimiterEnabled(true);
    comp->setDriveDb(6.0f);
    proc.processCapturedInt16(pcm);
    check(proc.lastStripFacts().ran(F::Compressor), "T-OWN-4: drive + limiter counts as compression");
    comp->setDriveDb(0.0f);
    comp->setPhaseRotatorStages(0);
    audio.setTxBypassed(false);
}

void ownSourceChange()
{
    Rig r(eqAndComp());
    r.feed(TxAudioSource::Microphone, stripRan({}));
    check(on(r.applied(), F::Eq), "T-OWN-5: a microphone over with the radio's EQ");
    // Parameters requested while keyed wait for the next over.
    Stages hotter = eqAndComp();
    hotter.compressor.gainDb = 12.0;
    check(r.tx.setTxVoiceStages(hotter), "T-OWN-5: a request while keyed accepted");
    check(r.applied()->compressor.gainDb == 6.0, "T-OWN-5: while keyed the compressor keeps 6 dB");
    // The engine joins mid-over: a different over, nothing may run on it.
    r.feed(TxAudioSource::EngineGenerated, TxStripFacts{});
    check(r.tx.txVoiceOverBoundaries() == 1, "T-OWN-5: microphone -> engine mid-over resets the modulator");
    check(!r.applied()->anyEnabled(), "T-OWN-5: the engine's over runs without stages");
    // TCI voice joins: the stages start, but only through another reset.
    r.feed(TxAudioSource::ClientLeveled, TxStripFacts{});
    check(r.tx.txVoiceOverBoundaries() == 2, "T-OWN-5: engine -> TCI voice resets again");
    check(on(r.applied(), F::Eq) && r.applied()->compressor.gainDb == 12.0,
          "T-OWN-5: after that reset the held request applies");
    // Back to the microphone with the same set: no reset needed, none made.
    r.feed(TxAudioSource::Microphone, stripRan({}));
    check(r.tx.txVoiceOverBoundaries() == 2, "T-OWN-5: a source change that changes nothing does not reset");
    // The strip switches its EQ on mid-over, told the radio holds it: it skips
    // it (suppressed) and the radio keeps the EQ to the end of the over.
    check(r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Eq), "T-OWN-5: the radio holds its EQ");
    TxStripFacts skipped{true, 0, 0};
    skipped.markSuppressed(F::Eq);
    r.feed(TxAudioSource::Microphone, skipped);
    check(on(r.owned(), F::Eq) && on(r.owned(), F::Compressor) && r.tx.txVoiceReleasingFunctions() == 0,
          "T-OWN-5: strip EQ on mid-over, skipped for the radio -> radio EQ kept");
    // The race: the strip ran it before it heard the hold. The radio lets go
    // (one owner), and the channel ramps its EQ out with the run flag on.
    r.feed(TxAudioSource::Microphone, stripRan({F::Eq}));
    check(!on(r.owned(), F::Eq) && on(r.owned(), F::Compressor),
          "T-OWN-5: strip ran EQ mid-over -> radio EQ released at once, the rest held");
    check(on(r.applied(), F::Eq) && r.tx.txVoiceReleasingFunctions() == hl2::txFunctionBit(F::Eq),
          "T-OWN-5: ... the channel keeps the released EQ running (ramp to neutral)");
    check((r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Eq)) == 0,
          "T-OWN-5: ... and the strip, which runs it now, is no longer told to skip it");
    r.feed(TxAudioSource::Microphone, stripRan({}));
    check(!on(r.owned(), F::Eq), "T-OWN-5: strip EQ off again mid-over: the radio's waits for the next over");
    // Mode change while keyed: a closed gate releases the stages at once.
    r.tx.setMode(Mode::Digu);
    check(!r.owned()->anyEnabled(), "T-OWN-5: USB -> DIGU while keyed releases every radio stage at once");
    check(!on(r.applied(), F::PhaseRotator), "T-OWN-5: ... the phase rotator (no neutral) by its flag");
    check(on(r.applied(), F::Compressor) && on(r.applied(), F::Eq),
          "T-OWN-5: ... the others keep running in the channel while they ramp");
    check(r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Compressor),
          "T-OWN-5: ... and the strip stays suppressed for them until the next over");
    r.tx.setMode(Mode::Usb);
    check(!r.owned()->anyEnabled(), "T-OWN-5: DIGU -> USB while keyed starts nothing mid-over");
    r.tx.reset();
    check(r.tx.txVoiceReleasingFunctions() == 0 && r.tx.radioHeldFunctions() == 0,
          "T-OWN-5: at reset nothing is releasing and nothing held");
    check(on(r.applied(), F::Eq) && on(r.applied(), F::Compressor),
          "T-OWN-5: at reset the wanted stages are back");
    check(r.tx.txVoiceStageFailures() == 0, "T-OWN-5: no apply was refused");
}

// ---- T-OWN-7: the hold reaches the strip ---------------------------------------

void ownHold(AudioEngine& audio)
{
    {
        Rig r(eqAndComp());
        std::vector<unsigned> seen;
        QObject::connect(&r.tx, &Hl2TxDsp::radioHeldFunctionsChanged, &r.tx,
                         [&](quint8 m) { seen.push_back(m); });
        check(r.tx.radioHeldFunctions() == 0, "T-OWN-7: nothing held before an over");
        r.feed(TxAudioSource::Microphone, stripRan({}));
        const unsigned want = hl2::txFunctionBit(F::PhaseRotator) | hl2::txFunctionBit(F::Eq)
            | hl2::txFunctionBit(F::Compressor);
        check(r.tx.radioHeldFunctions() == want && !seen.empty() && seen.back() == want,
              "T-OWN-7: the over's first block publishes what the radio owns");
        r.tx.reset();
        check(r.tx.radioHeldFunctions() == 0 && seen.back() == 0, "T-OWN-7: reset() clears the hold");
        // The strip ran the EQ at the over's start: it is the strip's, not held.
        r.feed(TxAudioSource::Microphone, stripRan({F::Eq}));
        check((r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Eq)) == 0 && !on(r.owned(), F::Eq),
              "T-OWN-7: a function the strip runs at the over start is neither the radio's nor held");
        r.tx.reset();
    }

    // TxVoiceProcessor: held functions are skipped exactly as if they were off.
    const auto makeEq = [](ClientEq& eq, bool enabled) {
        eq.prepare(48000.0);
        ClientEq::BandParams b;
        b.freqHz = 1500.0f; b.gainDb = 6.0f; b.q = 1.0f; b.type = ClientEq::FilterType::Peak;
        eq.setBand(0, b);
        eq.setActiveBandCount(1);
        eq.setEnabled(enabled);
    };
    ClientEq eqHeld, eqOff;
    makeEq(eqHeld, true);
    makeEq(eqOff, false);
    ClientComp compHeld, compOff;
    compHeld.prepare(48000.0);
    compOff.prepare(48000.0);
    compHeld.setEnabled(true);
    compHeld.setPhaseRotatorStages(4);
    compHeld.setDriveDb(6.0f);
    compHeld.setLimiterEnabled(true);
    compOff.setEnabled(false);
    compOff.setPhaseRotatorStages(0);
    compOff.setDriveDb(0.0f);
    compOff.setLimiterEnabled(true);
    TxVoiceProcessor held, plain;
    TxVoiceProcessor::Processors ph, pp;
    ph.eq = &eqHeld; ph.comp = &compHeld;
    pp.eq = &eqOff;  pp.comp = &compOff;
    held.setProcessors(ph);
    plain.setProcessors(pp);
    check(held.prepare(24000, 4096) && plain.prepare(24000, 4096), "T-OWN-7: strips prepared");
    held.setStageOrder(audio.txChainPackedForTest());
    plain.setStageOrder(audio.txChainPackedForTest());
    held.setRadioHeldFunctions(hl2::txFunctionBit(F::Eq) | hl2::txFunctionBit(F::PhaseRotator)
                               | hl2::txFunctionBit(F::Compressor));
    bool same = true;
    for (int blk = 0; blk < 8; ++blk) {
        QByteArray a(480 * 2 * static_cast<int>(sizeof(qint16)), '\0');
        auto* x = reinterpret_cast<qint16*>(a.data());
        for (int i = 0; i < 480; ++i) {
            const double t = (blk * 480 + i) / 24000.0;
            x[2 * i] = x[2 * i + 1] = static_cast<qint16>(12000.0 * std::sin(2.0 * M_PI * 900.0 * t));
        }
        QByteArray b = a;
        held.processCapturedInt16(a);
        plain.processCapturedInt16(b);
        same = same && a == b;
    }
    check(same, "T-OWN-7: a strip told to skip EQ, rotator and compression sounds byte for byte as with them off");
    const TxStripFacts f = held.lastStripFacts();
    check(f.passesStrip && f.suppressed(F::Eq) && f.suppressed(F::PhaseRotator)
              && f.suppressed(F::Compressor) && !f.ran(F::Eq) && !f.ran(F::PhaseRotator)
              && !f.ran(F::Compressor),
          "T-OWN-7: ... and its facts say suppressed, not ran");
    held.setRadioHeldFunctions(0);
    QByteArray c(480 * 2 * static_cast<int>(sizeof(qint16)), '\0');
    held.processCapturedInt16(c);
    check(held.lastStripFacts().ran(F::Eq) && held.lastStripFacts().ran(F::Compressor),
          "T-OWN-7: hold cleared -> the strip runs them again");
}

// ---- T-OWN-8: a mid-over release ramps ------------------------------------------

void ownRamp()
{
    Stages w;
    w.eq.enabled = true;
    w.eq.bands = {{0.0, 0.0}, {1000.0, 6.0}, {8000.0, 0.0}, {24000.0, 0.0}};
    w.leveler = {true, 5.0, 1, 500};
    w.cfc.enabled = true;
    w.cfc.precompDb = 6.0;
    w.cfc.points = {{200.0, 4.0, 0.0}, {1000.0, 6.0, 0.0}, {3000.0, 4.0, 0.0}};
    w.compressor = {true, 10.0, false};
    {
        Rig r(w);
        for (int i = 0; i < 3; ++i) r.feedPaced();
        check(r.applied()->compressor.gainDb == 10.0, "T-OWN-8: an over with the compressor at 10 dB");
        r.tx.setMode(Mode::Digu);
        std::vector<double> comp, lvl, eq, cfc;
        bool flagsOn = true;
        for (int i = 0; i < 10; ++i) {
            r.feedPaced();
            const Stages* a = r.applied();
            flagsOn = flagsOn && a->eq.enabled && a->leveler.enabled && a->cfc.enabled && a->compressor.enabled;
            comp.push_back(a->compressor.gainDb);
            lvl.push_back(a->leveler.maxGainDb);
            eq.push_back(a->eq.bands[1].gainDb);
            cfc.push_back(a->cfc.precompDb + a->cfc.points[1].compressDb);
        }
        check(flagsOn, "T-OWN-8: released mid-over, every rampable stage keeps its run flag on");
        check(!r.owned()->anyEnabled(), "T-OWN-8: ... while the radio owns none of them");
        const auto monotoneToZero = [](const std::vector<double>& v, double start) {
            bool down = v.front() <= start, between = false;
            for (std::size_t i = 1; i < v.size(); ++i) down = down && v[i] <= v[i - 1];
            for (double x : v) between = between || (x > 0.0 && x < start);
            return down && between && v.back() == 0.0;
        };
        check(monotoneToZero(comp, 10.0), "T-OWN-8: compressor gain falls in steps to 0 dB, never up");
        check(monotoneToZero(lvl, 5.0), "T-OWN-8: leveler maximum gain falls in steps to 0 dB, never up");
        check(monotoneToZero(eq, 6.0), "T-OWN-8: EQ band gain falls in steps to flat, never up");
        check(monotoneToZero(cfc, 12.0), "T-OWN-8: CFC precompression and compression fall in steps to 0 dB, never up");
        std::size_t steps = 0;
        for (std::size_t i = 0; i < comp.size() && comp[i] > 0.0; ++i) ++steps;
        check(steps >= 3 && steps <= 6,
              "T-OWN-8: the ramp takes about txStageReleaseRampBlocks (4) blocks (" + std::to_string(steps) + " blocks above 0 dB)");
        r.tx.reset();
        check(!r.applied()->anyEnabled() && r.tx.txVoiceReleasingFunctions() == 0,
              "T-OWN-8: reset() (the over boundary) drops the run flags");
        r.tx.setMode(Mode::Usb);
        check(r.applied()->compressor.enabled && r.applied()->compressor.gainDb == 10.0,
              "T-OWN-8: the next over has the full parameters again");
        check(r.tx.txVoiceStageFailures() == 0, "T-OWN-8: no ramp step refused");
    }
    {
        Rig r(w, Mode::Usb, 0);
        r.feedPaced();
        r.tx.setMode(Mode::Digu);
        check(r.applied()->compressor.enabled && r.applied()->compressor.gainDb == 0.0,
              "T-OWN-8: ramp 0 blocks: neutral in one push, run flag still on");
        r.tx.reset();
    }
    {
        Rig r(Stages{});
        r.feedPaced();
        r.tx.setMode(Mode::Digu);
        for (int i = 0; i < 3; ++i) r.feedPaced();
        check(r.applied() && !r.applied()->anyEnabled() && r.tx.txVoiceReleasingFunctions() == 0
                  && r.tx.radioHeldFunctions() == 0 && r.tx.txVoiceStageFailures() == 0,
              "T-OWN-8: nothing wanted: nothing released, held or pushed");
        r.tx.reset();
    }
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2_tx_voice_owners_test"));
    TxTestAuthority authority;
    QCoreApplication app(argc, argv);

    exhaustive();
    ownEq();
    ownTci();
    ownSourceChange();
    ownRamp();
    {
        AudioEngine audio;
        ownModemTagged(audio, authority);
        ownBypass(audio);
        ownHold(audio);
    }

    std::fprintf(stderr, "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
