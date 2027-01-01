// TxProcessingPolicy: one owner per transmit voice function, as full tables:
//   targets  all 2^12 (strip running, radio wanted) x mode x source x path
//   latch    every valid owner set x every target set x gate x over running
//   steps    every owner set x source of the last over x inputs x next over
// The expected values are restated here, not read back from the policy.

#include "core/TxProcessingPolicy.h"
#include "core/backends/hl2/Hl2ModeVocabulary.h"

#include <cstdio>
#include <vector>

using namespace AetherSDR;

namespace {
constexpr auto kOff = TxFunctionOwner::Off;
constexpr auto kRadio = TxFunctionOwner::Radio;
constexpr auto kAether = TxFunctionOwner::AetherTx;
constexpr std::size_t kComp = txIndex(TxVoiceFunction::Compressor);
constexpr std::size_t kCessb = txIndex(TxVoiceFunction::Cessb);

unsigned long long g_failures = 0;

void fail(const char* what, unsigned long long a, unsigned long long b)
{
    if (++g_failures <= 20)
        std::printf("[FAIL] %s (case %llu/%llu)\n", what, a, b);
}
void check(bool ok, const char* what)
{
    if (!ok)
        fail(what, 0, 0);
}

constexpr unsigned kInputSets = 1u << (2 * kTxVoiceFunctionCount);

TxProcessingInputs inputsFor(unsigned bits)
{
    TxProcessingInputs in{};
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        in[i].aetherTxRunning = bits >> (2 * i) & 1u;
        in[i].radioWanted = bits >> (2 * i) & 2u;
    }
    return in;
}

// The rule as a lookup: [strip running | radio wanted<<1], per path and gate.
constexpr TxFunctionOwner kStripOpen[4] = {kOff, kAether, kRadio, kAether};
constexpr TxFunctionOwner kStripClosed[4] = {kOff, kAether, kOff, kAether};
constexpr TxFunctionOwner kPastOpen[4] = {kOff, kOff, kRadio, kRadio};
constexpr TxFunctionOwner kPastClosed[4] = {kOff, kOff, kOff, kOff};

const QStringList kRxOnly{"SAM", "WBFM", "WFM", "DRM"};

void expectedTargets(unsigned bits, bool passes, bool open,
                     TxFunctionOwner (&want)[kTxVoiceFunctionCount])
{
    const auto& table = passes ? (open ? kStripOpen : kStripClosed)
                               : (open ? kPastOpen : kPastClosed);
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i)
        want[i] = table[bits >> (2 * i) & 3u];
    if (want[kCessb] != want[kComp])
        want[kCessb] = kOff;
}

void targetsTable(unsigned long long& cases)
{
    QStringList modes = hl2::knownModeStrings();
    modes << "" << "RTTY" << "FT8" << "FT4" << "PSK31" << "FDVU" << "AME" << "CWR" << "usb";
    const QStringList voice{"LSB", "USB", "DSB", "AM", "FM", "NFM", "usb"};
    for (const QString& mode : std::as_const(modes)) {
        for (int s : {0, 1, 2, 99}) {
            for (bool claimed : {false, true}) {
                const auto source = static_cast<TxAudioSource>(s);
                const TxTransmission tx = txTransmission(mode, source, claimed, false,
                                                         hl2::knownModeStrings(), kRxOnly);
                const bool mic = s == 0;
                const bool tci = s == 1;
                const bool passes = claimed && (mic || tci);
                const bool open = voice.contains(mode) && (tci || (mic && claimed));
                check(tx.source == source && tx.sourcePassesStrip == passes
                          && tx.voiceAllowed == open, "transmission");
                for (unsigned bits = 0; bits < kInputSets; ++bits, ++cases) {
                    const TxProcessingOwners got = txProcessingTargets(inputsFor(bits), tx);
                    TxFunctionOwner want[kTxVoiceFunctionCount];
                    expectedTargets(bits, passes, open, want);
                    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
                        if (got[i] != want[i])
                            fail("target", bits, i);
                    }
                }
            }
        }
    }
}

std::vector<TxProcessingOwners> validOwnerSets()
{
    std::vector<TxProcessingOwners> out;
    for (unsigned n = 0; n < 729; ++n) {
        TxProcessingOwners o{};
        unsigned v = n;
        for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i, v /= 3)
            o[i] = static_cast<TxFunctionOwner>(v % 3);
        if (o[kCessb] == kOff || o[kCessb] == o[kComp])
            out.push_back(o);
    }
    return out;
}

void latchTable(unsigned long long& cases)
{
    const std::vector<TxProcessingOwners> sets = validOwnerSets();
    check(sets.size() == 405, "405 valid owner sets");
    for (std::size_t c = 0; c < sets.size(); ++c) {
        for (std::size_t t = 0; t < sets.size(); ++t) {
            for (int k = 0; k < 4; ++k, ++cases) {
                const bool gate = k & 1;
                const bool over = k & 2;
                const TxProcessingOwners& cur = sets[c];
                const TxProcessingDecision d = txProcessingLatch(cur, sets[t], gate, over);
                for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
                    TxFunctionOwner target = sets[t][i];
                    if (target == kRadio && !gate)
                        target = kOff;
                    // A closed gate takes the compressor, so CESSB's follows it.
                    if (d[i].target != target)
                        fail("latched target", c, t);
                    if (d[i].deferredUntilUnkey() && !over)
                        fail("deferred with no over running", c, t);
                    if (d[i].owner == kRadio && !gate)
                        fail("radio runs with the voice gate closed", c, t);
                    if (!over && d[i].owner != target)
                        fail("over start applies the target", c, t);
                    if (over && d[i].owner == kRadio && cur[i] != kRadio)
                        fail("a radio stage started during an over", c, t);
                    if (over && gate && cur[i] == kRadio && d[i].owner != kRadio)
                        fail("a radio stage stopped during an over", c, t);
                    if (over && d[i].owner == kAether && target != kAether)
                        fail("the strip owns a stage it was not asked to run", c, t);
                    // The strip's own toggles stay live while keyed.
                    if (over && i != kCessb && cur[i] != kRadio && target != kRadio
                        && d[i].owner != target)
                        fail("a strip toggle was held although no radio stage is involved", c, t);
                    // One owner: with the strip's stage on, exactly one of
                    // "strip runs" and "strip suppressed" is true, and the
                    // radio runs only when the strip does not.
                    const TxFunctionInputs on{true, true};
                    const TxTransmission strip{TxAudioSource::Microphone, true, gate, over};
                    const bool stripRuns = !aetherTxSuppressed(on, strip, d[i]);
                    if (stripRuns && d[i].owner != kAether)
                        fail("the strip would run beside another owner", c, t);
                    if (stripRuns && d[i].owner == kRadio)
                        fail("two owners", c, t);
                }
                if (d[kCessb].owner != kOff && d[kCessb].owner != d[kComp].owner)
                    fail("CESSB without its compressor", c, t);
                if (d[kCessb].target != kOff && d[kCessb].target != d[kComp].target)
                    fail("CESSB target without its compressor", c, t);
                // Applying the decision again changes nothing (no oscillation),
                // and the next over start reaches the target.
                TxProcessingOwners now{};
                for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i)
                    now[i] = d[i].owner;
                if (txProcessingLatch(now, sets[t], gate, over) != d)
                    fail("not idempotent", c, t);
                const TxProcessingDecision next = txProcessingLatch(now, sets[t], gate, false);
                for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i)
                    if (next[i].owner != d[i].target)
                        fail("the deferred change is not applied at the next over", c, t);
            }
        }
    }
}

// Every state a running session can be in, against every next input: the
// sources change between overs (and mid-stream), the strip routing and the mode
// change inside one. By induction nothing ever runs twice.
void stepsTable(unsigned long long& cases)
{
    constexpr TxAudioSource sources[] = {TxAudioSource::Microphone,
                                         TxAudioSource::ClientLeveled,
                                         TxAudioSource::EngineGenerated};
    std::vector<TxTransmission> next;
    for (const char* mode : {"USB", "DIGU"})
        for (TxAudioSource s : sources)
            for (bool passes : {false, true})
                for (bool running : {false, true})
                    next.push_back(txTransmission(mode, s, passes, running,
                                                  hl2::knownModeStrings(), kRxOnly));
    for (const TxProcessingOwners& owners : validOwnerSets()) {
        for (TxAudioSource last : sources) {
            for (const TxTransmission& tx : next) {
                for (unsigned bits = 0; bits < kInputSets; ++bits, ++cases) {
                    const TxProcessingInputs in = inputsFor(bits);
                    TxProcessingState state{owners, last};
                    const TxProcessingDecision d = txProcessingStep(state, in, tx);
                    // The over is the transmission: a source change while it
                    // runs is the same over (#7747 review 4).
                    const bool sameOver = tx.running;
                    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
                        const bool radioRuns = d[i].owner == kRadio;
                        const bool stripRuns = in[i].aetherTxRunning && tx.sourcePassesStrip
                            && !aetherTxSuppressed(in[i], tx, d[i]);
                        if (radioRuns && stripRuns)
                            fail("runs twice", bits, i);
                        if ((d[i].owner == kAether) != stripRuns)
                            fail("the strip runs iff it is the owner", bits, i);
                        if (radioRuns && !tx.voiceAllowed)
                            fail("radio runs with the voice gate closed", bits, i);
                        if (d[i].owner == kAether && !tx.sourcePassesStrip)
                            fail("the strip owns audio it never sees", bits, i);
                        if (d[i].deferredUntilUnkey() && !sameOver)
                            fail("a change was held across an over boundary", bits, i);
                        if (sameOver && radioRuns && owners[i] != kRadio)
                            fail("a radio stage started during an over", bits, i);
                        if (sameOver && tx.voiceAllowed && owners[i] == kRadio && !radioRuns)
                            fail("a radio stage stopped during an over", bits, i);
                        if (state.owners[i] != d[i].owner)
                            fail("the state does not record the owner in effect", bits, i);
                        // Closed gate: the strip's own business, as today.
                        if (!tx.voiceAllowed && tx.sourcePassesStrip && i != kCessb
                            && (d[i].owner == kAether) != in[i].aetherTxRunning)
                            fail("a closed gate touched the strip", bits, i);
                    }
                    TxFunctionOwner want[kTxVoiceFunctionCount];
                    expectedTargets(bits, tx.sourcePassesStrip, tx.voiceAllowed, want);
                    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i)
                        if (d[i].target != want[i])
                            fail("step target", bits, i);
                    if (d[kCessb].owner != kOff && d[kCessb].owner != d[kComp].owner)
                        fail("CESSB without its compressor", bits, 0);
                    if (state.source != tx.source)
                        fail("the state does not record the source", bits, 0);
                }
            }
        }
    }
}

// With nothing wanted from the radio the strip runs exactly what it runs today,
// for any source, path, mode and sequence of two overs.
void defaultsTable(unsigned long long& cases)
{
    for (unsigned bits = 0; bits < kInputSets; ++bits) {
        TxProcessingInputs in = inputsFor(bits);
        for (TxFunctionInputs& f : in)
            f.radioWanted = false;
        in[kCessb] = {};   // the strip has no CESSB stage
        for (int k = 0; k < 64; ++k, ++cases) {
            TxProcessingState state;
            for (int shift : {0, 3}) {
                const TxTransmission tx = txTransmission(
                    k >> shift & 1 ? "USB" : "DIGU",
                    k >> shift & 2 ? TxAudioSource::ClientLeveled : TxAudioSource::Microphone,
                    k >> shift & 4, true, hl2::knownModeStrings(), kRxOnly);
                const TxProcessingDecision d = txProcessingStep(state, in, tx);
                for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
                    if (aetherTxSuppressed(in[i], tx, d[i]) || d[i].deferredUntilUnkey()
                        || d[i].owner == kRadio
                        || (d[i].owner == kAether)
                            != (in[i].aetherTxRunning && tx.sourcePassesStrip))
                        fail("defaults change the strip", bits, i);
                }
            }
        }
    }
}

// The named stories behind the tables.
void stories()
{
    const auto over = [](TxAudioSource s, bool passes, bool running, const char* mode = "USB") {
        return txTransmission(mode, s, passes, running, hl2::knownModeStrings(), kRxOnly);
    };
    constexpr auto kMic = TxAudioSource::Microphone;
    constexpr auto kTci = TxAudioSource::ClientLeveled;
    TxProcessingInputs in{};
    in[kComp] = {true, true};
    TxProcessingState st;
    const auto step = [&st, &in](const TxTransmission& tx) {
        return txProcessingStep(st, in, tx)[kComp];
    };
    check(step(over(kMic, true, false)).owner == kAether, "mic: the strip owns COMP");
    in[kComp].aetherTxRunning = false;   // BYPASS pressed mid-over
    TxFunctionDecision d = step(over(kMic, true, true));
    check(d.owner == kOff && d.target == kRadio && d.deferredUntilUnkey(),
          "BYPASS mid-over: the strip is out now, the radio waits for unkey");
    check(step(over(kMic, true, false)).owner == kRadio, "and takes over at the next over");
    in[kComp].aetherTxRunning = true;    // released, or switched on during BYPASS
    d = step(over(kMic, true, true));
    check(d.owner == kRadio && d.target == kAether
              && aetherTxSuppressed(in[kComp], over(kMic, true, true), d),
          "a stage switched on mid-over stays silent until unkey");
    d = step(over(kMic, true, true, "DIGU"));
    check(d.owner == kAether && !d.deferredUntilUnkey(),
          "a closed gate releases the radio's stage at once");
    check(step(over(kMic, true, true)).owner == kAether,
          "and a reopened gate does not bring it back mid-over");

    // TCI joins this microphone transmission: the same over, so the radio's
    // stage, not running, does not start (no re-assertion).
    d = step(over(kTci, false, true));
    check(d.owner == kOff && d.target == kRadio && d.deferredUntilUnkey(),
          "TCI voice joining the transmission: nobody till unkey, nothing re-asserted");
    // TCI voice does not pass the strip: in its own transmission the radio
    // processes it although the strip's stage is on.
    d = step(over(kTci, false, false));
    check(d.owner == kRadio && !d.deferredUntilUnkey()
              && !aetherTxSuppressed(in[kComp], over(kTci, false, false), d),
          "TCI voice past the strip: the radio, from its first block");
    check(step(over(kMic, true, true)).owner == kRadio,
          "the microphone joins that transmission: the radio keeps it to unkey");
    check(step(over(kMic, true, false)).owner == kAether, "the next mic over: the strip again");
    check(step(over(kTci, true, true)).owner == kAether, "TCI routed through the strip: the strip");
    // The routing toggled inside an over, both ways.
    d = step(over(kTci, false, true));
    check(d.owner == kOff && d.target == kRadio, "routed past the strip mid-over: nobody till unkey");
    check(step(over(kTci, false, false)).owner == kRadio, "then the radio");
    d = step(over(kTci, true, true));
    check(d.owner == kRadio && aetherTxSuppressed(in[kComp], over(kTci, true, true), d),
          "routed into the strip mid-over: the radio keeps it, the strip is silent");
    // A modem or a recording tagged Microphone, entering after the strip.
    st = {};
    check(step(over(kMic, false, true, "FM")).owner == kOff, "AX.25 in FM: nobody");
    check(step(over(TxAudioSource::EngineGenerated, true, true)).owner == kOff, "WSPR: nobody");

    // CESSB follows its compressor to another owner, never alone.
    TxProcessingInputs c{};
    const TxTransmission usb = over(kMic, true, false);
    c[kComp] = {false, true};
    c[kCessb] = {false, true};
    check(txProcessingTargets(c, usb)[kCessb] == kRadio, "CESSB with the radio's compressor");
    c[kComp].aetherTxRunning = true;
    check(txProcessingTargets(c, usb)[kCessb] == kOff, "no CESSB behind the strip's compressor");
    c[kComp] = {};
    check(txProcessingTargets(c, usb)[kCessb] == kOff, "no CESSB without a compressor");

    // What "running" means inside ClientComp, whose enable is not the whole of it.
    using Comp = AetherTxCompSwitches;
    check(!Comp{.enabled = true}.rotatorRuns()
              && Comp{.enabled = true, .phaseRotatorStages = 1}.rotatorRuns(),
          "the rotator runs by its count");
    check(Comp{.enabled = true, .ratio = 3.0f}.compressionRuns(), "the curve compresses");
    check(!Comp{.ratio = 3.0f, .driveDb = 6.0f, .limiter = true, .phaseRotatorStages = 4}.compressionRuns()
              && !Comp{.driveDb = 6.0f, .limiter = true, .phaseRotatorStages = 4}.rotatorRuns(),
          "off, nothing of the compressor runs");
    check(Comp{.enabled = true, .driveDb = 6.0f, .limiter = true}.compressionRuns()
              && Comp{.enabled = true, .makeupDb = 6.0f, .limiter = true}.compressionRuns(),
          "at 1:1, gain into the limiter is compression");
    check(!Comp{.enabled = true, .makeupDb = 6.0f}.compressionRuns(), "gain alone is not");
    check(!Comp{.enabled = true, .limiter = true, .phaseRotatorStages = 4}.compressionRuns(),
          "nor is the limiter alone, so the radio's compressor stays");
}
}  // namespace

int main()
{
    unsigned long long targets = 0, latch = 0, steps = 0, defaults = 0;
    targetsTable(targets);
    latchTable(latch);
    stepsTable(steps);
    defaultsTable(defaults);
    stories();
    std::printf("targets %llu, latch %llu, steps %llu, defaults %llu cases; %llu failures\n",
                targets, latch, steps, defaults, g_failures);
    return g_failures == 0 ? 0 : 1;
}
