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
//   T-OWN-5  a source change inside one transmission re-asserts nothing (a
//            request waits for a new TX context); changes mid-over only stop
//            stages; the radio keeps a stage it holds to the end of the over,
//            whether the strip skipped it or ran it anyway
//   T-OWN-6  never two owners: hl2TxVoiceOwnerStep over every combination of
//            prior radio set x prior source x request x strip facts (none / ran
//            / suppressed per function) x source x mode x over running
//   T-OWN-7  the hold reaches the strip: Hl2TxDsp publishes what the radio owns
//            in the over (0 at reset), TxVoiceProcessor skips it, byte for byte
//            as if the operator had it off, and marks it suppressed
//   T-OWN-8  a mid-over release: EQ and rotator stop by their flags and the
//            compressor is bypassed at once; the leveler and CFC ramp to neutral
//            in txStageReleaseRampBlocks blocks; flags and bypass go at reset()
//   T-OWN-9  no hand-off mid-over: on a block the strip compressed while the
//            radio holds compression, the channel's compressor is neither
//            bypassed nor stopped, and TX:COMPPEAK keeps one writer (the radio)
//   T-OWN-10 ClientComp's switches are read once per block and processed with
//            that snapshot, so a toggle between the reads cannot split them;
//            TxVoiceProcessor passes its one snapshot, never a second read
//   T-OWN-11 no TX filter-loss pair for a window in which a radio stage ran on any
//            block, nor for the window after it (a release mid-window)
//   T-OWN-14 hand-offs only between overs: an owner change while keyed, either
//            way, applies at the next over; no compressor or CESSB run flag
//            (a bp1/bp2 redesign) flips mid-over; the strip starts or resumes
//            no radio twin mid-over (no gap, no latency jump), live as before
//            on a radio without them
// Offline and socket-free: Hl2TxDsp, TxVoiceProcessor and AudioEngine on a
// private settings profile, no radio.

#include "core/AudioEngine.h"
#include "core/ClientCessb.h"
#include "core/ClientCfc.h"
#include "core/ClientComp.h"
#include "core/ClientEq.h"
#include "core/ClientLeveler.h"
#include "core/TxVoiceProcessor.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/Hl2TxVoiceOwners.h"
#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

// Every radio stage wanted, valid parameters, CESSB too.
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
                       unwanted = 0, cessbAlone = 0, missed = 0, idle = 0, heldDropped = 0,
                       badRelease = 0, badOwnedMask = 0, midOverYield = 0;
    const auto bit = [](unsigned mask, F f) { return (mask >> txIndex(f) & 1u) != 0; };
    for (unsigned prior = 0; prior < 64; ++prior) {           // radio ran f before
        // The radio never ran CESSB without its compressor.
        if (bit(prior, F::Cessb) && !bit(prior, F::Compressor))
            continue;
        Stages applied = params;
        for (int i = 0; i < 6; ++i) {
            hl2::setTxStageEnabled(applied, kFunctions[i], prior >> i & 1u);
        }
        for (TxAudioSource priorSource : sources) {
            for (unsigned want = 0; want < 64; ++want) {
                Stages wanted = params;
                for (int i = 0; i < 6; ++i) {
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
                                for (int i = 0; i < 6; ++i) {
                                    state.owners[txIndex(kFunctions[i])] =
                                        (prior >> i & 1u) ? TxFunctionOwner::Radio
                                                          : TxFunctionOwner::Off;
                                }
                                const auto step = hl2::hl2TxVoiceOwnerStep(
                                    state, wanted, applied, mode, source, facts, running);
                                ++cases;
                                const bool voice = step.transmission.voiceAllowed;
                                // A source change inside a running over is the same
                                // over (#7747 review 4): only !running starts one.
                                const bool newOver = !running;
                                for (F f : kFunctions) {
                                    const bool radio = hl2::txStageEnabled(step.stages, f);
                                    // The strip runs no function the radio
                                    // ran on the over's previous block
                                    // (TxVoiceProcessor::setRadioTwinFunctions):
                                    // such facts mid-over are not reachable.
                                    const bool reachable = newOver
                                        || !hl2::txStageEnabled(applied, f) || !facts.ran(f);
                                    if (radio && facts.ran(f) && reachable)
                                        ++twoOwners;
                                    // Hand-offs only between overs: mid-over,
                                    // with the gate open, the radio yields
                                    // nothing it ran, whatever the strip did.
                                    if (!newOver && voice && hl2::txStageEnabled(applied, f) && !radio)
                                        ++midOverYield;
                                    if (radio && !voice)
                                        ++gateLeaks;
                                    if (radio && !newOver && !hl2::txStageEnabled(applied, f))
                                        ++midOverStarts;
                                    if (radio && newOver && !hl2::txStageEnabled(wanted, f))
                                        ++unwanted;
                                    if (f == F::Cessb && radio
                                        && !hl2::txStageEnabled(step.stages, F::Compressor))
                                        ++cessbAlone;
                                    // CESSB is valid only behind the radio's own
                                    // compressor: where that is not the radio's,
                                    // CESSB is not either.
                                    const bool compElsewhere = f == F::Cessb
                                        && !hl2::txStageEnabled(step.stages, F::Compressor);
                                    // Liveness: wanted, voice, the strip did not run
                                    // it, an over starts -> the radio runs it.
                                    if (newOver && voice && !compElsewhere
                                        && hl2::txStageEnabled(wanted, f) && !facts.wouldRun(f)
                                        && !radio)
                                        ++missed;
                                    // The policy's own rule: the strip skipped it
                                    // (suppressed), so the radio keeps it to the
                                    // end of the over.
                                    if (!newOver && voice && !compElsewhere
                                        && hl2::txStageEnabled(applied, f)
                                        && facts.suppressed(f) && !radio)
                                        ++heldDropped;
                                    // Released mid-over = owned before, not now,
                                    // the over going on; never at an over start.
                                    const bool rel = (step.releasedMidOver & hl2::txFunctionBit(f)) != 0;
                                    const bool shouldRel = !newOver
                                        && hl2::txStageEnabled(applied, f) && !radio;
                                    if (rel != shouldRel)
                                        ++badRelease;
                                    if (((step.radioOwned & hl2::txFunctionBit(f)) != 0) != radio)
                                        ++badOwnedMask;
                                    if (radio != (step.decision[txIndex(f)].owner
                                                  == TxFunctionOwner::Radio))
                                        ++missed;
                                }
                                if (want == 0 && prior == 0
                                    && !(step.stages == Stages{} || !step.stages.anyEnabled())) {
                                    ++idle;
                                }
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
    check(cessbAlone == 0, "T-OWN-6: CESSB reaches the channel only behind the radio's compressor (" + std::to_string(cessbAlone) + ")");
    check(missed == 0, "T-OWN-6: a wanted voice stage the strip did not run starts with the over (" + std::to_string(missed) + ")");
    check(idle == 0, "T-OWN-6: nothing wanted and nothing running stays all off, no reset (" + std::to_string(idle) + ")");
    check(heldDropped == 0, "T-OWN-6: a function the strip skipped for the radio stays the radio's to the end of the over (" + std::to_string(heldDropped) + ")");
    check(badRelease == 0, "T-OWN-6: releasedMidOver is exactly what the radio lost mid-over (" + std::to_string(badRelease) + ")");
    check(badOwnedMask == 0, "T-OWN-6: radioOwned is exactly the radio's set (" + std::to_string(badOwnedMask) + ")");
    check(midOverYield == 0, "T-OWN-6: mid-over, with the gate open, the radio yields no stage to the strip (" + std::to_string(midOverYield) + ")");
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
    check(on(r.applied(), F::Compressor) && on(r.applied(), F::Cessb)
              && r.owner(F::Cessb) == TxFunctionOwner::Radio,
          "T-OWN-1: CESSB wanted with the radio's compressor -> the radio runs both");
    r.tx.reset();
}

// CESSB follows the compressor's owner: on behind the radio's compressor, off
// when the strip compresses; mid-over the radio keeps both to the end of the over.
void ownCessb()
{
    Stages wanted;
    wanted.compressor = {true, 6.0, true};
    Rig r(wanted);
    r.feed(TxAudioSource::Microphone, stripRan({}));
    check(on(r.applied(), F::Compressor) && r.applied() && r.applied()->compressor.cessb,
          "T-OWN-12: CESSB wanted, strip compresses nothing -> radio COMP + CESSB");
    check(r.owner(F::Cessb) == TxFunctionOwner::Radio, "T-OWN-12: CESSB's owner is the radio");
    r.tx.reset();
    r.feed(TxAudioSource::Microphone, stripRan({F::Compressor}));
    check(!on(r.applied(), F::Compressor) && r.applied() && !r.applied()->compressor.cessb,
          "T-OWN-12: the strip compresses -> neither radio COMP nor CESSB");
    check(r.owner(F::Cessb) == TxFunctionOwner::Off, "T-OWN-12: CESSB's owner is Off, not AetherTX");
    r.tx.reset();
    Stages comp = wanted;
    comp.compressor.cessb = false;
    check(r.tx.setTxVoiceStages(comp), "T-OWN-12: CESSB no longer wanted accepted");
    r.feed(TxAudioSource::Microphone, stripRan({}));
    check(on(r.applied(), F::Compressor) && !r.applied()->compressor.cessb,
          "T-OWN-12: CESSB not wanted -> radio COMP alone");
    r.tx.reset();
    check(r.tx.setTxVoiceStages(wanted), "T-OWN-12: CESSB wanted again accepted");

    // Mid-over: the radio holds both; a block the strip compressed anyway
    // changes nothing until the over ends.
    for (int i = 0; i < 4; ++i) r.feedPaced(stripRan({}));
    check(r.applied() && r.applied()->compressor.cessb, "T-OWN-12: over starts with radio CESSB");
    r.feedPaced(stripRan({F::Compressor}));
    const Stages* mid = r.applied();
    check(mid && mid->compressor.enabled && !mid->compressor.bypassed && mid->compressor.cessb,
          "T-OWN-12: strip compressed mid-over -> radio COMP and CESSB run on, not bypassed");
    check(r.owned() && r.owned()->compressor.enabled && r.owned()->compressor.cessb,
          "T-OWN-12: ...and the radio owns both to the end of the over");
    r.tx.reset();
    r.feed(TxAudioSource::Microphone, stripRan({F::Compressor}));
    check(r.applied() && !r.applied()->compressor.enabled && !r.applied()->compressor.cessb,
          "T-OWN-12: the next over starts with neither");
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

    // And AudioEngine tags it so: sendModemTxAudio and feedTciTxAudio emit
    // blocks that did not pass the strip.
    std::vector<std::pair<TxAudioSource, TxStripFacts>> seen;
    const auto c = QObject::connect(&audio, &AudioEngine::txTransportPcmReady,
                     [&](const QByteArray&, TxAudioSource s, const TxCoordinator::Context&,
                         const TxStripFacts& f) { seen.emplace_back(s, f); });
    audio.setHostModulation(true);
    const QByteArray pcm(64 * 2 * sizeof(float), '\0');
    audio.sendModemTxAudio(pcm, authority.context);
    audio.feedTciTxAudio(pcm, authority.context);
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
    check(on(r.applied(), F::Eq) && r.tx.txVoiceLatched(), "T-OWN-5: a microphone over with the radio's EQ, latched");
    // Parameters requested while keyed wait for the next transmission.
    Stages hotter = eqAndComp();
    hotter.compressor.gainDb = 12.0;
    check(r.tx.setTxVoiceStages(hotter), "T-OWN-5: a request while keyed accepted");
    check(r.applied()->compressor.gainDb == 6.0, "T-OWN-5: while keyed the compressor keeps 6 dB");
    // TCI voice joins the same transmission (same TX context): the same over.
    // Nothing is re-asserted: the 12 dB request still waits (#7747 review 4).
    r.feed(TxAudioSource::ClientLeveled, TxStripFacts{});
    check(on(r.owned(), F::Eq) && on(r.owned(), F::Compressor)
              && r.applied()->compressor.gainDb == 6.0 && !r.applied()->compressor.bypassed,
          "T-OWN-5: microphone -> TCI voice in one transmission: the stages run on at 6 dB, not 12");
    // The engine joins: its audio may not be processed; the stages leave the
    // audio before its block (EQ and rotator by their flags, the compressor
    // bypassed), without a modulator reset.
    r.feed(TxAudioSource::EngineGenerated, TxStripFacts{});
    check(!r.owned()->anyEnabled() && !on(r.applied(), F::Eq) && !on(r.applied(), F::PhaseRotator)
              && r.applied()->compressor.enabled && r.applied()->compressor.bypassed
              && r.tx.txVoiceLatched(),
          "T-OWN-5: microphone -> engine mid-transmission: every stage released, compressor bypassed, no reset");
    // TCI voice again, same transmission: nothing starts again.
    r.feed(TxAudioSource::ClientLeveled, TxStripFacts{});
    check(!r.owned()->anyEnabled() && r.applied()->compressor.bypassed,
          "T-OWN-5: engine -> TCI voice in the same transmission re-asserts nothing");
    r.feed(TxAudioSource::Microphone, stripRan({}));
    check(!r.owned()->anyEnabled(), "T-OWN-5: ... nor back to the microphone");
    check(r.tx.txVoiceStageFailures() == 0, "T-OWN-5: no apply was refused");

    // The real transition: a new TX context is a new transmission. Its first
    // block applies the held request.
    TxTestAuthority next;
    r.tx.processAudioBlock(r.block, TxAudioSource::Microphone, next.context, stripRan({}));
    check(on(r.owned(), F::Eq) && r.applied()->compressor.gainDb == 12.0
              && !r.applied()->compressor.bypassed,
          "T-OWN-5: a new TX context (a new transmission) applies the held 12 dB");
    // The strip switches its EQ on mid-over, told the radio holds it: it skips
    // it (suppressed) and the radio keeps the EQ to the end of the over.
    check(r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Eq), "T-OWN-5: the radio holds its EQ");
    TxStripFacts skipped{true, 0, 0};
    skipped.markSuppressed(F::Eq);
    r.tx.processAudioBlock(r.block, TxAudioSource::Microphone, next.context, skipped);
    check(on(r.owned(), F::Eq) && on(r.owned(), F::Compressor) && r.tx.txVoiceReleasingFunctions() == 0,
          "T-OWN-5: strip EQ on mid-over, skipped for the radio -> radio EQ kept");
    // A block the strip ran it on anyway: the radio still keeps its EQ to the
    // end of the over (hand-offs only between overs), and the strip is told
    // to skip it.
    r.tx.processAudioBlock(r.block, TxAudioSource::Microphone, next.context, stripRan({F::Eq}));
    check(on(r.owned(), F::Eq) && on(r.owned(), F::Compressor) && on(r.applied(), F::Eq)
              && r.tx.txVoiceReleasingFunctions() == 0,
          "T-OWN-5: strip ran EQ mid-over -> radio EQ kept, nothing released");
    check((r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Eq)) != 0,
          "T-OWN-5: ... and the strip is still told to skip it");
    r.tx.processAudioBlock(r.block, TxAudioSource::Microphone, next.context, stripRan({}));
    check(on(r.owned(), F::Eq), "T-OWN-5: strip EQ off again mid-over: the radio keeps its EQ");
    // Mode change while keyed: a closed gate releases the stages at once.
    r.tx.setMode(Mode::Digu);
    check(!r.owned()->anyEnabled(), "T-OWN-5: USB -> DIGU while keyed releases every radio stage at once");
    check(!on(r.applied(), F::PhaseRotator), "T-OWN-5: ... the phase rotator by its flag");
    check(r.applied()->compressor.enabled && r.applied()->compressor.bypassed,
          "T-OWN-5: ... the compressor bypassed, its run flag (and bp1) kept");
    check(r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Compressor),
          "T-OWN-5: ... and the strip stays suppressed for them until the next over");
    r.tx.setMode(Mode::Usb);
    check(!r.owned()->anyEnabled(), "T-OWN-5: DIGU -> USB while keyed starts nothing mid-over");
    r.tx.reset();
    check(r.tx.txVoiceReleasingFunctions() == 0 && r.tx.radioHeldFunctions() == 0
              && !r.tx.txVoiceCompressorBypassed() && !r.tx.txVoiceLatched(),
          "T-OWN-5: at reset nothing is releasing, bypassed, held or latched");
    check(on(r.applied(), F::Eq) && on(r.applied(), F::Compressor) && !r.applied()->compressor.bypassed,
          "T-OWN-5: at reset the wanted stages are back, the compressor not bypassed");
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
            | hl2::txFunctionBit(F::Compressor) | hl2::txFunctionBit(F::Cessb);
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
        int stageMeters = 0;
        QObject::connect(&r.tx, &Hl2TxDsp::levelerGain, &r.tx, [&](float) { ++stageMeters; });
        QObject::connect(&r.tx, &Hl2TxDsp::cfcGain, &r.tx, [&](float) { ++stageMeters; });
        for (int i = 0; i < 3; ++i) r.feedPaced();
        check(r.applied()->compressor.gainDb == 10.0 && stageMeters > 0,
              "T-OWN-8: an over with the compressor at 10 dB; the leveler and CFC meters publish");
        r.tx.setMode(Mode::Digu);
        stageMeters = 0;
        // At once, before any further block: EQ off by its flag, compressor
        // bypassed at its own gain, the leveler and CFC still at full gain.
        const Stages* a0 = r.applied();
        check(!a0->eq.enabled && a0->eq.bands[1].gainDb == 6.0,
              "T-OWN-8: released mid-over, the EQ stops by its run flag at once (its curve is not redesigned)");
        check(a0->compressor.enabled && a0->compressor.bypassed && a0->compressor.gainDb == 10.0,
              "T-OWN-8: ... the compressor is bypassed at once: no gain, no clip, run flag and bp1 kept");
        std::vector<double> lvl, cfc;
        bool flagsOn = true, bypassed = true, eqOff = true;
        for (int i = 0; i < 10; ++i) {
            r.feedPaced();
            const Stages* a = r.applied();
            flagsOn = flagsOn && a->leveler.enabled && a->cfc.enabled && a->compressor.enabled;
            bypassed = bypassed && a->compressor.bypassed;
            eqOff = eqOff && !a->eq.enabled;
            lvl.push_back(a->leveler.maxGainDb);
            cfc.push_back(a->cfc.precompDb + a->cfc.points[1].compressDb);
        }
        check(flagsOn && bypassed && eqOff,
              "T-OWN-8: to the end of the over the leveler, CFC and compressor keep their flags, the compressor stays bypassed, the EQ off");
        check(!r.owned()->anyEnabled(), "T-OWN-8: ... while the radio owns none of them");
        check(stageMeters == 0,
              "T-OWN-8: ... and the ramping leveler and CFC, no longer the radio's, publish no meter ("
                  + std::to_string(stageMeters) + ")");
        const auto monotoneToZero = [](const std::vector<double>& v, double start) {
            bool down = v.front() <= start, between = false;
            for (std::size_t i = 1; i < v.size(); ++i) down = down && v[i] <= v[i - 1];
            for (double x : v) between = between || (x > 0.0 && x < start);
            return down && between && v.back() == 0.0;
        };
        check(monotoneToZero(lvl, 5.0), "T-OWN-8: leveler maximum gain falls in steps to 0 dB, never up");
        check(monotoneToZero(cfc, 12.0), "T-OWN-8: CFC precompression and compression fall in steps to 0 dB, never up");
        std::size_t steps = 0;
        for (std::size_t i = 0; i < lvl.size() && lvl[i] > 0.0; ++i) ++steps;
        check(steps >= 3 && steps <= 6,
              "T-OWN-8: the ramp takes about txStageReleaseRampBlocks (4) blocks (" + std::to_string(steps) + " blocks above 0 dB)");
        r.tx.reset();
        check(!r.applied()->anyEnabled() && r.tx.txVoiceReleasingFunctions() == 0
                  && !r.tx.txVoiceCompressorBypassed(),
              "T-OWN-8: reset() (the over boundary) drops the run flags and the bypass");
        r.tx.setMode(Mode::Usb);
        check(r.applied()->compressor.enabled && r.applied()->compressor.gainDb == 10.0
                  && !r.applied()->compressor.bypassed,
              "T-OWN-8: the next over has the full parameters again");
        check(r.tx.txVoiceStageFailures() == 0, "T-OWN-8: no ramp step refused");
    }
    {
        Rig r(w, Mode::Usb, 0);
        r.feedPaced();
        r.tx.setMode(Mode::Digu);
        check(r.applied()->leveler.enabled && r.applied()->leveler.maxGainDb == 0.0,
              "T-OWN-8: ramp 0 blocks: the leveler is neutral in one push, run flag still on");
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

// ---- T-OWN-9: the hand-off, at the stage and on the meter ----------------------

void ownHandOff()
{
    Stages w;
    w.compressor = {true, 10.0, false};
    // 937.5 Hz at -6 dBFS, whole cycles per block: 10 dB of gain is about 4 dB
    // of compression (T-MTR-2), so a released compressor's reading is not 0.
    std::vector<float> tone(256);
    for (std::size_t n = 0; n < tone.size(); ++n)
        tone[n] = 0.5f * static_cast<float>(std::sin(2.0 * M_PI * 10.0 * static_cast<double>(n) / 256.0));
    Rig r(w);
    r.block = tone;
    std::vector<float> comp;
    QObject::connect(&r.tx, &Hl2TxDsp::compression, &r.tx, [&](float v) { comp.push_back(v); });
    for (int i = 0; i < 6; ++i) r.feedPaced();
    check(!comp.empty() && r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Compressor),
          "T-OWN-9: the radio's compressor runs, holds compression and writes TX:COMPPEAK");
    // A block the strip compressed anyway (it never should while the radio
    // holds compression): no hand-off mid-over. The WDSP compressor runs on,
    // not bypassed, at every exchange, and the radio stays the one writer.
    bool gated = false, runningAtExchange = true;
    r.tx.setOutputReadyProbeForTest([&](bool ready) {
        const Stages* a = r.tx.appliedTxVoiceStages();
        gated = true;
        runningAtExchange = runningAtExchange && a && a->compressor.enabled && !a->compressor.bypassed
            && !r.tx.pureSignalChannel()->config().txStages.compressor.bypassed;
        return ready;
    });
    comp.clear();
    for (int i = 0; i < 5; ++i) r.feedPaced(stripRan({F::Compressor}));
    r.tx.setOutputReadyProbeForTest({});
    check(gated && runningAtExchange,
          "T-OWN-9: on blocks the strip compressed mid-over, the channel's compressor still runs, not bypassed, at every exchange");
    check(on(r.owned(), F::Compressor) && (r.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Compressor)) != 0,
          "T-OWN-9: ... the radio owns and holds compression to the end of the over");
    check(!comp.empty(), "T-OWN-9: ... and the radio still writes TX:COMPPEAK: one writer");
    r.tx.reset();

    // The gate closes mid-over instead: the radio keeps holding compression,
    // so it stays the gauge's only writer, and a bypassed compressor
    // compresses nothing: 0 dB.
    Rig g(w);
    g.block = tone;
    std::vector<float> gc;
    QObject::connect(&g.tx, &Hl2TxDsp::compression, &g.tx, [&](float v) { gc.push_back(v); });
    for (int i = 0; i < 6; ++i) g.feedPaced();
    g.tx.setMode(Mode::Digu);
    gc.clear();
    for (int i = 0; i < 4; ++i) g.feedPaced();
    bool zeros = !gc.empty();
    for (float v : gc) zeros = zeros && v == 0.0f;
    check(zeros && (g.tx.radioHeldFunctions() & hl2::txFunctionBit(F::Compressor)) != 0,
          "T-OWN-9: gate closed mid-over: still held, so the radio alone writes TX:COMPPEAK, and writes 0");
    g.tx.reset();
    check(g.tx.txVoiceStageFailures() == 0 && r.tx.txVoiceStageFailures() == 0
              && g.tx.modulatorFaultBlocks() == 0,
          "T-OWN-9: no push refused, no fault block");

    // A racing control operation refuses the release's push (the gate closes
    // mid-over: engine audio): it is retried at that block's exchange, before
    // the block is processed.
    Rig f(w);
    f.block = tone;
    for (int i = 0; i < 4; ++i) f.feedPaced();
    f.tx.pureSignalChannel()->refuseControlOperationsForTest(1);
    f.feed(TxAudioSource::EngineGenerated, TxStripFacts::assumedFor(TxAudioSource::EngineGenerated));
    std::this_thread::sleep_for(std::chrono::milliseconds(12));
    QCoreApplication::processEvents();
    check(f.tx.txVoiceStageFailures() == 1 && f.applied()->compressor.bypassed
              && f.tx.pureSignalChannel()->config().txStages.compressor.bypassed,
          "T-OWN-9: a refused release push is retried before the block is exchanged");
    f.tx.reset();
}

// ---- T-OWN-10: one ClientComp snapshot per block ---------------------------------

void ownSnapshot()
{
    // The strip reads ClientComp's switches once per block (blockControls) and
    // processes with that snapshot: a switch flipped after the read cannot
    // make the block's processing differ from what its facts say.
    const auto tone = [] {
        std::vector<float> x(2 * 480);
        for (int i = 0; i < 480; ++i) x[2 * i] = x[2 * i + 1] = 0.7f * std::sin(i * 0.3f);
        return x;
    };
    ClientComp flipped, off;
    for (ClientComp* c : {&flipped, &off}) {
        c->prepare(24000.0);
        c->setEnabled(false);
        c->setDriveDb(0.0f);
        c->setLimiterEnabled(false);
        c->setThresholdDb(-30.0f);
        c->setRatio(8.0f);
    }
    const ClientComp::BlockControls snap = flipped.blockControls();
    flipped.setEnabled(true);   // the UI, between the read and the processing
    std::vector<float> a = tone(), b = tone();
    flipped.process(a.data(), 480, 2, snap, false, false);
    off.process(b.data(), 480, 2, off.blockControls(), false, false);
    check(!snap.enabled && a == b,
          "T-OWN-10: a compressor switched on after the block's snapshot does not compress that block");
    std::vector<float> c = tone();
    flipped.process(c.data(), 480, 2, flipped.blockControls(), false, false);
    check(c != b, "T-OWN-10: ... and compresses the next one, read afresh");

    // TxVoiceProcessor passes that one snapshot (#7747 blocker 3): the UI
    // switches the compressor on right after the strip's read. A strip that
    // read ClientComp again at the call site would compress a block whose
    // facts say it did not.
    ClientComp stripComp, stripOff;
    for (ClientComp* comp : {&stripComp, &stripOff}) {
        comp->setEnabled(false);
        comp->setDriveDb(0.0f);
        comp->setPhaseRotatorStages(0);
        comp->setLimiterEnabled(true);  // enters the stage; the tone stays under its ceiling
        comp->setThresholdDb(-30.0f);
        comp->setRatio(8.0f);
    }
    TxVoiceProcessor strip, plain;
    TxVoiceProcessor::Processors ps, pp;
    ps.comp = &stripComp;
    pp.comp = &stripOff;
    strip.setProcessors(ps);
    plain.setProcessors(pp);
    check(strip.prepare(24000, 4096) && plain.prepare(24000, 4096), "T-OWN-10: strips prepared");
    strip.setStageOrder(static_cast<uint64_t>(TxVoiceProcessor::Stage::Comp));
    plain.setStageOrder(static_cast<uint64_t>(TxVoiceProcessor::Stage::Comp));
    int reads = 0;
    stripComp.setBlockControlsHookForTest(
        [](void* context, ClientComp& comp) {
            ++*static_cast<int*>(context);
            comp.setEnabled(true);  // the UI, between the strip's read and its processing
        },
        &reads);
    const auto block = [] {
        QByteArray pcm(480 * 2 * static_cast<int>(sizeof(qint16)), '\0');
        auto* x = reinterpret_cast<qint16*>(pcm.data());
        for (int i = 0; i < 480; ++i) {
            x[2 * i] = x[2 * i + 1] = static_cast<qint16>(8000.0 * std::sin(i * 0.2));
        }
        return pcm;
    };
    QByteArray flippedBlock = block(), offBlock = block();
    strip.processCapturedInt16(flippedBlock);
    plain.processCapturedInt16(offBlock);
    check(reads == 1, "T-OWN-10: the strip reads ClientComp's switches once for the block");
    check(flippedBlock == offBlock && !strip.lastStripFacts().ran(F::Compressor),
          "T-OWN-10: TxVoiceProcessor processes with its snapshot: switched on after the "
          "read, the block is not compressed and its facts say so");
    stripComp.setBlockControlsHookForTest(nullptr, nullptr);
    QByteArray nextBlock = block(), nextOff = block();
    strip.processCapturedInt16(nextBlock);
    plain.processCapturedInt16(nextOff);
    check(nextBlock != nextOff && strip.lastStripFacts().ran(F::Compressor),
          "T-OWN-10: ... and the next block compresses, and its facts say so");
}

// ---- T-OWN-11: the filter-loss pair around a mid-over release --------------------

void ownFilterWindow()
{
    // 256-sample calls; a 100 ms window is 2400 samples, so windows end at
    // calls 10, 20, 30, 40 of the over. The radio's EQ runs from call 1 and is
    // released (its flag drops: the gate closes) at call 15, inside the window
    // 11..20.
    Stages w;
    w.eq.enabled = true;
    w.eq.bands = {{0.0, 0.0}, {1000.0, 6.0}, {8000.0, 0.0}, {24000.0, 0.0}};
    Rig r(w);
    for (std::size_t n = 0; n < r.block.size(); ++n)
        r.block[n] = 0.3f * static_cast<float>(std::sin(2.0 * M_PI * 10.0 * static_cast<double>(n) / 256.0));
    std::vector<int> emitted;
    int call = 0;
    QObject::connect(&r.tx, &Hl2TxDsp::filterLevels, &r.tx, [&](float, float) { emitted.push_back(call); });
    for (call = 1; call <= 45; ++call) {
        if (call == 15)
            r.tx.setMode(Mode::Digu);
        r.feedPaced();
    }
    check(!on(r.applied(), F::Eq), "T-OWN-11: the EQ was released mid-over (flag off)");
    int first = 0;
    for (int c : emitted) {
        if (first == 0) first = c;
    }
    check(first == 40,
          "T-OWN-11: no pair for a window in which the EQ ran on any block, nor for the next; the first at call 40 (got "
              + std::to_string(first) + ")");
    check(r.tx.modulatorFaultBlocks() == 0, "T-OWN-11: no fault block");
    r.tx.reset();
}

// ---- T-OWN-14: hand-offs only between overs --------------------------------------

void ownBetweenOvers(AudioEngine& audio)
{
    // The radio side: COMP + CESSB wanted, an over the radio starts with both.
    Stages w;
    w.compressor = {true, 6.0, true};
    {
        Rig r(w);
        for (int i = 0; i < 4; ++i) r.feedPaced(stripRan({}));
        WdspChannel* ch = r.tx.pureSignalChannel();
        check(ch && on(r.applied(), F::Compressor) && on(r.applied(), F::Cessb),
              "T-OWN-14: the over starts with radio COMP + CESSB");
        const std::uint64_t redesigns = ch->txBandpassRedesignsForTest();
        bool intact = true;
        int exchanges = 0;
        r.tx.setOutputReadyProbeForTest([&](bool ready) {
            const auto& c = ch->config().txStages.compressor;
            intact = intact && c.enabled && c.cessb && !c.bypassed;
            ++exchanges;
            return ready;
        });
        // Strip -> radio's twin, while keyed: the operator switches Peak
        // control (compression + CESSB) on and the strip's blocks say so
        // late; and the radio's own COMP is switched off in TX proc.
        for (int i = 0; i < 3; ++i) r.feedPaced(stripRan({F::Compressor, F::Cessb}));
        Stages off = w;
        off.compressor.enabled = false;
        check(r.tx.setTxVoiceStages(off), "T-OWN-14: TX proc COMP off while keyed accepted");
        for (int i = 0; i < 3; ++i) r.feedPaced(stripRan({F::Compressor, F::Cessb}));
        r.tx.setOutputReadyProbeForTest({});
        check(exchanges >= 6 && intact,
              "T-OWN-14: changes while keyed: COMP and CESSB run on, not bypassed, at every exchange ("
                  + std::to_string(exchanges) + ")");
        check(ch->txBandpassRedesignsForTest() == redesigns,
              "T-OWN-14: ... no compressor or CESSB run flag flips mid-over (no bp1/bp2 redesign)");
        check(r.owner(F::Compressor) == TxFunctionOwner::Radio && r.owner(F::Cessb) == TxFunctionOwner::Radio,
              "T-OWN-14: ... and the radio owns both to the end of the over");
        r.tx.reset();
        check(r.tx.setTxVoiceStages(w), "T-OWN-14: TX proc COMP on again (unkeyed)");
        r.feed(TxAudioSource::Microphone, stripRan({F::Compressor, F::Cessb}));
        check(!on(r.applied(), F::Compressor) && !on(r.applied(), F::Cessb)
                  && r.owner(F::Compressor) == TxFunctionOwner::AetherTx,
              "T-OWN-14: the next over applies the hand-off: Peak control's, the radio's off");
        // Radio's twin -> strip, while keyed: the strip stops compressing; the
        // radio does not start until the next over.
        for (int i = 0; i < 3; ++i) r.feedPaced(stripRan({F::Compressor, F::Cessb}));
        const std::uint64_t before = ch->txBandpassRedesignsForTest();
        for (int i = 0; i < 3; ++i) r.feedPaced(stripRan({}));
        check(!on(r.applied(), F::Compressor) && !on(r.applied(), F::Cessb)
                  && ch->txBandpassRedesignsForTest() == before,
              "T-OWN-14: strip compression off while keyed: the radio's COMP and CESSB wait (no run flag flips)");
        r.tx.reset();
        r.feed(TxAudioSource::Microphone, stripRan({}));
        check(on(r.applied(), F::Compressor) && on(r.applied(), F::Cessb),
              "T-OWN-14: ... and start with the next over");
        r.tx.reset();
    }

    // The strip side: switched on mid-over, a radio twin waits for the next
    // over, the hold not yet delivered; and a released hold resumes nothing.
    const auto makeEq = [](ClientEq& eq, bool enabled) {
        eq.prepare(48000.0);
        ClientEq::BandParams b;
        b.freqHz = 1500.0f; b.gainDb = 6.0f; b.q = 1.0f; b.type = ClientEq::FilterType::Peak;
        eq.setBand(0, b);
        eq.setActiveBandCount(1);
        eq.setEnabled(enabled);
    };
    const auto tone = [](int blk) {
        QByteArray a(480 * 2 * static_cast<int>(sizeof(qint16)), '\0');
        auto* x = reinterpret_cast<qint16*>(a.data());
        for (int i = 0; i < 480; ++i) {
            const double t = (blk * 480 + i) / 24000.0;
            x[2 * i] = x[2 * i + 1] = static_cast<qint16>(12000.0 * std::sin(2.0 * M_PI * 900.0 * t));
        }
        return a;
    };
    const unsigned eqBit = hl2::txFunctionBit(F::Eq);
    for (const bool twin : {true, false}) {
        ClientEq eqLate, eqOff;
        makeEq(eqLate, false);
        makeEq(eqOff, false);
        TxVoiceProcessor late, plain;
        TxVoiceProcessor::Processors pl, pp;
        pl.eq = &eqLate;
        pp.eq = &eqOff;
        late.setProcessors(pl);
        plain.setProcessors(pp);
        check(late.prepare(24000, 4096) && plain.prepare(24000, 4096), "T-OWN-14: strips prepared");
        late.setStageOrder(audio.txChainPackedForTest());
        plain.setStageOrder(audio.txChainPackedForTest());
        late.setRadioTwinFunctions(twin ? static_cast<std::uint8_t>(eqBit) : 0);
        bool same = true, suppressed = true, ranLive = true;
        for (int blk = 0; blk < 8; ++blk) {
            if (blk == 4)
                eqLate.setEnabled(true);   // the operator, mid-over
            QByteArray a = tone(blk), b = a;
            late.processCapturedInt16(a);
            plain.processCapturedInt16(b);
            if (blk >= 4) {
                same = same && a == b;
                suppressed = suppressed && late.lastStripFacts().suppressed(F::Eq);
                ranLive = ranLive && late.lastStripFacts().ran(F::Eq);
            }
        }
        if (twin) {
            check(same && suppressed,
                  "T-OWN-14: strip EQ switched on mid-over, a radio twin: skipped to the end of the over, byte for byte as off, marked suppressed");
            late.reset();
            QByteArray a = tone(8);
            late.processCapturedInt16(a);
            check(late.lastStripFacts().ran(F::Eq), "T-OWN-14: ... and it runs from the next over");
            // The radio held it from the over's start, then the hold is
            // released mid-over: the strip does not resume it.
            late.reset();
            late.setRadioHeldFunctions(static_cast<std::uint8_t>(eqBit));
            for (int blk = 0; blk < 3; ++blk) {
                QByteArray c = tone(blk);
                late.processCapturedInt16(c);
            }
            late.setRadioHeldFunctions(0);
            QByteArray c = tone(3);
            late.processCapturedInt16(c);
            check(late.lastStripFacts().suppressed(F::Eq) && !late.lastStripFacts().ran(F::Eq),
                  "T-OWN-14: a hold released mid-over resumes nothing in the strip until the next over");
        } else {
            check(ranLive && !same,
                  "T-OWN-14: on a radio without twins, strip EQ switched on mid-over runs at once (live, as before)");
        }
    }
}

}  // namespace

// ---- T-OWN-13: the strip's CFC, LVLR and Peak control are radio twins -------
//
// ClientCfc is the radio's CFC, ClientLeveler its leveler, and Peak control
// (ClientCessb) its compressor, and CESSB while Peak's overshoot control is
// on. One owner per function: whichever runs, the other side's twin does not,
// so two clippers never run on one block.

struct TwinStrip {
    ClientComp comp;
    ClientCfc cfc;
    ClientLeveler lev;
    ClientCessb peak;
    TxVoiceProcessor proc;
    TwinStrip(AudioEngine& audio, bool on, bool overshoot = true)
    {
        comp.setEnabled(false);          // the strip's compressor off throughout
        comp.setPhaseRotatorStages(0);
        comp.setDriveDb(0.0f);
        cfc.setEnabled(on);
        lev.setEnabled(on);
        lev.setMaxGainDb(10.0f);
        peak.setEnabled(on);
        peak.setOvershootControl(overshoot);
        TxVoiceProcessor::Processors p;
        p.comp = &comp;
        p.cfc = &cfc;
        p.leveler = &lev;
        p.cessb = &peak;
        proc.setProcessors(p);
        check(proc.prepare(24000, 4096), "T-OWN-13: strip prepared");
        proc.setStageOrder(audio.txChainPackedForTest());
    }
    // One 20 ms block of a 900 Hz tone; the int16 transport out.
    QByteArray block(int n)
    {
        QByteArray a(480 * 2 * static_cast<int>(sizeof(qint16)), '\0');
        auto* x = reinterpret_cast<qint16*>(a.data());
        for (int i = 0; i < 480; ++i) {
            const double t = (n * 480 + i) / 24000.0;
            x[2 * i] = x[2 * i + 1] = static_cast<qint16>(12000.0 * std::sin(2.0 * M_PI * 900.0 * t));
        }
        proc.processCapturedInt16(a);
        return a;
    }
};

void ownStripTwins(AudioEngine& audio)
{
    {
        // The engine's own answer for TX proc's chips: Peak control counts as
        // compression (and CESSB) with the strip's compressor off.
        const bool cfcWas = audio.clientCfcTx()->isEnabled();
        const bool levWas = audio.clientLevelerTx()->isEnabled();
        const bool peakWas = audio.clientCessbTx()->isEnabled();
        const bool compWas = audio.clientCompTx()->isEnabled();
        audio.clientCompTx()->setEnabled(false);
        audio.clientCfcTx()->setEnabled(true);
        audio.clientLevelerTx()->setEnabled(true);
        audio.clientCessbTx()->setEnabled(true);
        audio.clientCessbTx()->setOvershootControl(true);
        const unsigned m = audio.txStripRunningMask();
        const unsigned want = hl2::txFunctionBit(F::Cfc) | hl2::txFunctionBit(F::Leveler)
            | hl2::txFunctionBit(F::Compressor) | hl2::txFunctionBit(F::Cessb);
        check((m & want) == want, "T-OWN-13: the engine reports CFC, LVLR and Peak control as their radio twins");
        audio.clientCfcTx()->setEnabled(cfcWas);
        audio.clientLevelerTx()->setEnabled(levWas);
        audio.clientCessbTx()->setEnabled(peakWas);
        audio.clientCompTx()->setEnabled(compWas);
    }
    {
        TwinStrip twin(audio, true);
        for (int n = 0; n < 4; ++n) twin.block(n);
        const TxStripFacts f = twin.proc.lastStripFacts();
        check(f.ran(F::Cfc) && f.ran(F::Leveler),
              "T-OWN-13: the strip's CFC and LVLR on -> it runs the CFC and leveler functions");
        check(f.ran(F::Compressor) && f.ran(F::Cessb) && !f.ran(F::PhaseRotator),
              "T-OWN-13: Peak control on, the strip compressor off -> it runs compression and CESSB");

        // Those facts at an over start: none of the four twins runs on the radio.
        Stages all = allWanted();
        all.compressor.cessb = true;
        Rig r(all);
        r.feed(TxAudioSource::Microphone, f);
        check(!on(r.applied(), F::Cfc) && !on(r.applied(), F::Leveler)
                  && !on(r.applied(), F::Compressor) && !r.applied()->compressor.cessb,
              "T-OWN-13: ... so the radio runs neither CFC, leveler, compressor nor CESSB");
        check(r.owner(F::Cfc) == TxFunctionOwner::AetherTx && r.owner(F::Leveler) == TxFunctionOwner::AetherTx
                  && r.owner(F::Compressor) == TxFunctionOwner::AetherTx
                  && r.owner(F::Cessb) == TxFunctionOwner::AetherTx,
              "T-OWN-13: ... and AetherTX owns all four");
        check(on(r.applied(), F::Eq) && on(r.applied(), F::PhaseRotator),
              "T-OWN-13: ... while the radio keeps the functions the strip does not run");
        r.tx.reset();
    }
    {
        TwinStrip clipOnly(audio, true, false);
        for (int n = 0; n < 4; ++n) clipOnly.block(n);
        const TxStripFacts f = clipOnly.proc.lastStripFacts();
        check(f.ran(F::Compressor) && !f.wouldRun(F::Cessb),
              "T-OWN-13: Peak control without its overshoot control is compression alone");
        Stages comp;
        comp.compressor = {true, 6.0, true};
        Rig r(comp);
        r.feed(TxAudioSource::Microphone, f);
        check(!on(r.applied(), F::Compressor) && !r.applied()->compressor.cessb
                  && r.owner(F::Cessb) != TxFunctionOwner::Radio,
              "T-OWN-13: ... and still keeps the radio's compressor and CESSB off");
        r.tx.reset();
    }

    // Held by the radio: the strip skips all three, sounds exactly as with them
    // off, reports them suppressed, and leaves their delay out of its latency.
    TwinStrip held(audio, true), off(audio, false);
    held.proc.setRadioHeldFunctions(hl2::txFunctionBit(F::Cfc) | hl2::txFunctionBit(F::Leveler)
                                    | hl2::txFunctionBit(F::Compressor) | hl2::txFunctionBit(F::Cessb));
    bool same = true;
    for (int n = 0; n < 8; ++n) same = same && held.block(n) == off.block(n);
    check(same, "T-OWN-13: a strip told to skip CFC, LVLR and Peak control sounds byte for byte as with them off");
    const TxStripFacts h = held.proc.lastStripFacts();
    check(h.suppressed(F::Cfc) && h.suppressed(F::Leveler) && h.suppressed(F::Compressor)
              && h.suppressed(F::Cessb) && !h.ran(F::Cfc) && !h.ran(F::Leveler)
              && !h.ran(F::Compressor) && !h.ran(F::Cessb),
          "T-OWN-13: ... and its facts say suppressed, not ran");
    check(held.proc.latencyFrames() == off.proc.latencyFrames(),
          "T-OWN-13: ... and their delay is not in the latency it reports");

    // Never Peak control beside the radio's CESSB: over by over through the
    // modulator, the strip told what the radio holds after every block.
    Stages wanted;
    wanted.compressor = {true, 6.0, true};
    Rig r(wanted);
    TwinStrip strip(audio, false);
    strip.peak.setEnabled(true);
    strip.peak.setOvershootControl(true);
    int together = 0, blocks = 0;
    bool radioRan = false;
    const auto step = [&](int n) {
        strip.block(n);
        const TxStripFacts f = strip.proc.lastStripFacts();
        r.feedPaced(f);
        const bool radioCessb = r.applied() && r.applied()->compressor.enabled
            && !r.applied()->compressor.bypassed && r.applied()->compressor.cessb;
        radioRan = radioRan || radioCessb;
        if (radioCessb && (f.ran(F::Compressor) || f.ran(F::Cessb)))
            ++together;
        ++blocks;
        strip.proc.setRadioHeldFunctions(r.tx.radioHeldFunctions());
    };
    // Over 1: Peak control is off at its start, so the radio takes COMP and
    // CESSB; switched on mid-over, it waits for the over to end.
    strip.peak.setEnabled(false);
    step(0);
    strip.peak.setEnabled(true);
    for (int n = 1; n < 6; ++n) step(n);
    check(radioRan, "T-OWN-13: over 1 starts with the radio's COMP and CESSB");
    check(strip.proc.lastStripFacts().suppressed(F::Cessb),
          "T-OWN-13: ... Peak control switched on mid-over steps aside, suppressed");
    r.tx.reset();
    strip.proc.setRadioHeldFunctions(r.tx.radioHeldFunctions());
    strip.proc.reset();
    // Over 2: Peak control is on from the start: it runs, the radio's do not.
    radioRan = false;
    for (int n = 6; n < 12; ++n) step(n);
    check(!radioRan && strip.proc.lastStripFacts().ran(F::Cessb),
          "T-OWN-13: over 2: Peak control runs and the radio's CESSB does not");
    check(together == 0, "T-OWN-13: Peak control and the radio's CESSB never ran on one block ("
                             + std::to_string(together) + " of " + std::to_string(blocks) + ")");
    r.tx.reset();
}

// T-OWN-14 for the twins with a delay: CFC, LVLR and Peak control switched on
// mid-over, the radio wanting them and the hold not yet delivered, wait for
// the next over: no gap, no jump in the latency the strip reports.
void ownStripTwinsBetweenOvers(AudioEngine& audio)
{
    const std::uint8_t twins = static_cast<std::uint8_t>(
        hl2::txFunctionBit(F::Cfc) | hl2::txFunctionBit(F::Leveler)
        | hl2::txFunctionBit(F::Compressor) | hl2::txFunctionBit(F::Cessb));
    TwinStrip late(audio, false), off(audio, false);
    late.proc.setRadioTwinFunctions(twins);
    const auto longestSilence = [](const QByteArray& a) {
        const auto* x = reinterpret_cast<const qint16*>(a.constData());
        const int n = a.size() / static_cast<int>(sizeof(qint16));
        int run = 0, best = 0;
        for (int i = 0; i < n; i += 2) {
            run = std::abs(x[i]) < 16 ? run + 1 : 0;
            best = std::max(best, run);
        }
        return best;
    };
    for (int n = 0; n < 4; ++n) {
        late.block(n);
        off.block(n);
    }
    const int latency = late.proc.latencyFrames();
    late.cfc.setEnabled(true);    // the operator, mid-over
    late.lev.setEnabled(true);
    late.peak.setEnabled(true);
    bool same = true, steady = true;
    int silence = 0;
    for (int n = 4; n < 12; ++n) {
        const QByteArray a = late.block(n);
        same = same && a == off.block(n);
        silence = std::max(silence, longestSilence(a));
        steady = steady && late.proc.latencyFrames() == latency;
    }
    const TxStripFacts f = late.proc.lastStripFacts();
    check(same && f.suppressed(F::Cfc) && f.suppressed(F::Leveler) && f.suppressed(F::Compressor)
              && !f.ran(F::Cfc) && !f.ran(F::Leveler) && !f.ran(F::Compressor),
          "T-OWN-14: CFC, LVLR and Peak control switched on mid-over wait for the next over, byte for byte as off");
    check(silence < 24,
          "T-OWN-14: ... no gap in the strip's output mid-over (longest silence "
              + std::to_string(silence) + " samples at 24 kHz)");
    check(steady, "T-OWN-14: ... and the latency it reports does not jump mid-over");
    late.proc.reset();
    late.block(12);
    const TxStripFacts g = late.proc.lastStripFacts();
    check(g.ran(F::Cfc) && g.ran(F::Leveler) && g.ran(F::Compressor) && g.ran(F::Cessb)
              && late.proc.latencyFrames() > latency,
          "T-OWN-14: ... and run, with their delay, from the next over");
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2_tx_voice_owners_test"));
    TxTestAuthority authority;
    QCoreApplication app(argc, argv);

    exhaustive();
    ownEq();
    ownCessb();
    ownTci();
    ownSourceChange();
    ownRamp();
    ownHandOff();
    ownSnapshot();
    ownFilterWindow();
    {
        AudioEngine audio;
        ownModemTagged(audio, authority);
        ownBypass(audio);
        ownHold(audio);
        ownStripTwins(audio);
        ownBetweenOvers(audio);
        ownStripTwinsBetweenOvers(audio);
    }

    std::fprintf(stderr, "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
