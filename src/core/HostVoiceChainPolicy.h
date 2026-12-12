#pragma once

// When the Flex-shaped voice controls (PROC, 8-band graphic EQ) may write the
// SHARED ClientComp / ClientEq objects the Aetherial strip also edits (#4609).
// `chainOwned`: has such a control written them in this process, so they hold
// OUR layout? Pure so tests exercise what MainWindow uses.

// A graphic EQ restored from settings (EqualizerModel::State) is not ownership:
// nothing is written until a host-modulating connect re-pushes it. The strip
// persists ClientEq/ClientComp under its own keys, which the graphic EQ never
// writes; PROC state does not persist.

namespace AetherSDR {

// May a connection edge re-push the operator's PROC and graphic-EQ state onto
// the shared objects?
//
// Only onto a backend that modulates on this host — a Flex reaches its own DSP
// through the command plane and would then be equalized twice — and only when
// the operator has put something there. Without the last term this fires on
// every connect and writes EqualizerModel's all-zero default over the operator's
// persisted ClientEq bands, for someone who has never opened the applet.
constexpr bool hostVoiceChainRepushAllowed(bool connected, bool hostModulates,
                                           bool chainOwned) noexcept
{
    return connected && hostModulates && chainOwned;
}

// Must this connection edge take our layout out of circuit? Case: a graphic EQ
// written on an HL2 in this process, moved or re-pushed from settings, then a
// Flex connects; ClientEq would hold the eight filters on top of the radio's EQ.
// `chainOwned` limits it to that: plain Flex connects/disconnects must not disable
// the Aetherial RX/TX EQ and compressor, family-agnostic by design
// (docs/architecture/radio-capabilities-map.md).
constexpr bool hostVoiceChainUnwindRequired(bool connected, bool hostModulates,
                                            bool usesFlexCommandPlane,
                                            bool chainOwned) noexcept
{
    // Still on a host-modulating backend: nothing to unwind, the mapping is
    // exactly where it belongs.
    if (connected && hostModulates)
        return false;
    return chainOwned && usesFlexCommandPlane;
}

// Does a graphic EQ restored from settings hold a layout the next
// host-modulating connect should re-push? Only when it holds something: any band
// off 0 dB, or either enable on. An all-default restore is an operator who never
// used the applet, and their strip layout must not be re-pushed over.
constexpr bool restoredGraphicEqHoldsLayout(bool anyBandNonZero,
                                               bool anyEnabled) noexcept
{
    return anyBandNonZero || anyEnabled;
}

// May the graphic EQ's state be written to settings now? Only while it is the
// client's to keep: connected to a backend that modulates on this host, and the
// model not holding a radio's EQ. `modelFromRadio`: a Flex has written its EQ
// status into EqualizerModel since the saved layout was last loaded into it.
constexpr bool graphicEqPersistAllowed(bool connected, bool hostModulates,
                                       bool modelFromRadio) noexcept
{
    return connected && hostModulates && !modelFromRadio;
}

// Must this connection edge load the saved layout back into the model? On a
// host-modulating connect after a radio wrote the model, before any edit can
// save the radio's values over the operator's saved layout.
constexpr bool graphicEqReloadRequired(bool connected, bool hostModulates,
                                       bool modelFromRadio) noexcept
{
    return connected && hostModulates && modelFromRadio;
}

// May the shared ClientEq enables be mirrored back onto the graphic EQ, so its
// ON buttons follow an EQ toggled in the strip, the chain tiles or the CEQ
// applet? Only on a backend that modulates on this host, and only while the
// graphic EQ owns those bands: a strip the graphic EQ never wrote must not light
// the applet's ON button.
constexpr bool graphicEqMirrorAllowed(bool hostModulates, bool chainOwned) noexcept
{
    return hostModulates && chainOwned;
}

// PROC's NOR / DX / DX+ level, bounded to the three presets below.
constexpr int procPresetIndex(int level) noexcept
{
    return level < 0 ? 0 : (level > 2 ? 2 : level);
}

// The settings a PROC level writes onto the shared compressor. Makeup rises
// with the level so "more processing" also sounds louder; the modulator's ALC
// downstream only reduces level. Attack and release catch a syllable without
// pumping on speech.
struct ProcCompressorPreset {
    float thresholdDb;
    float ratio;
    float makeupDb;
    float attackMs;
    float releaseMs;
    float kneeDb;
};

constexpr ProcCompressorPreset procCompressorPreset(int level) noexcept
{
    constexpr ProcCompressorPreset kPresets[3] = {
        { -18.0f, 2.5f,  4.0f, 5.0f, 120.0f, 6.0f },   // NOR
        { -24.0f, 4.0f,  8.0f, 5.0f, 120.0f, 6.0f },   // DX
        { -30.0f, 6.0f, 12.0f, 5.0f, 120.0f, 6.0f },   // DX+
    };
    return kPresets[procPresetIndex(level)];
}

// One pass of PROC onto the shared compressor, which the Aetherial strip also
// edits. `operatorIntent`: speechProcessorCommandIssued, the operator moving
// PROC; anything else is micStateChanged, including the 20 Hz mirror reporting
// a strip-originated enable. `appliedLevel`: the level the compressor is taken
// to hold, written only by operator intent and the connect edge, because
// TransmitModel emits micStateChanged BEFORE the command for the same move.
struct ProcCompressorStep {
    bool enable;        // the compressor's enable after this pass
    bool writePreset;   // write procCompressorPreset(level) over the strip's settings
    int  appliedLevel;  // the cache to keep for the next pass
};

constexpr ProcCompressorStep procCompressorStep(bool operatorIntent, bool procOn,
                                                int level, bool compressorOn,
                                                int appliedLevel) noexcept
{
    const int index = procPresetIndex(level);
    // Only the operator switches the compressor: PROC does not persist and its
    // enable does, so an observed PROC may not be mirrored yet (#7711).
    const bool enable = operatorIntent ? procOn : compressorOn;
    // A level picked with PROC off stays owed until PROC goes on; PROC off -> on
    // at the level already applied keeps the strip's settings.
    const bool writePreset = operatorIntent && procOn && index != appliedLevel;
    return { enable, writePreset, writePreset ? index : appliedLevel };
}

// A host-modulating connect edge: does PROC re-push onto the compressor, and
// what level is it then taken to hold? The compressor object outlives the
// connection, so only an operator PROC move made with no radio connected
// (`procMovedWhileAway`; a Flex or Icom runs PROC itself) is owed; re-pushing the model's last mirrored
// PROC would switch a strip compressor the operator turned off meanwhile.
struct ProcConnectStep {
    bool repush;
    int  appliedLevel;
};

constexpr ProcConnectStep procOnConnect(bool connected, bool hostModulates,
                                        bool chainOwned, bool procMovedWhileAway,
                                        int level, int appliedLevel) noexcept
{
    const bool repush = hostVoiceChainRepushAllowed(connected, hostModulates, chainOwned)
                        && procMovedWhileAway;
    // An unset cache takes the level PROC shows now: the compressor holds the
    // strip's settings, and a level left by another radio is no choice. A set
    // one is kept, so a level chosen with PROC off stays owed over a reconnect.
    return { repush, (repush || appliedLevel >= 0) ? appliedLevel
                                                   : procPresetIndex(level) };
}

// A connect that is not host-modulating (a Flex, an Icom: a radio that runs
// PROC itself and reports its own level) unsets the cache, so the next
// host-modulating connect seeds it from what PROC shows then (procOnConnect).
constexpr int procAppliedLevelOnOtherConnect(bool connected, bool hostModulates,
                                             int appliedLevel) noexcept
{
    return (connected && !hostModulates) ? -1 : appliedLevel;
}

}  // namespace AetherSDR
