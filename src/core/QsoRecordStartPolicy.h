#pragma once

// QsoRecordStartPolicy — may a QSO recording start? (#4629)
// A radio-supplied mix requires PC Audio for client recording. An
// independent Line Out request does not waive this operator choice.

namespace AetherSDR {

enum class RecordStartDecision {
    Allow,
    // A separate Line Out request does not authorize client recording.
    BlockedPcAudioDisabled,
    // The operator selected RADIO-SIDE recording, so the radio is the recorder
    // and QsoRecorder — which only ever writes a LOCAL file — has no business
    // running. See the note below on why this is a separate decision.
    BlockedRecordingModeIsRadio,
};

// Which recorder does REC/PLAY reach? The one routing decision every surface
// shares (VFO flag, AetherRX, MIDI, this recorder's own start policy).
// Radio-Side recording is `slice set <n> record=/play=` on the command plane;
// a radio without one (HL2, ANAN, Icom, RTL) has no radio-side recorder, so
// there the setting falls back to the client recorder.
//
// `clientSideSetting`            AppSettings "RecordingMode" == "Client".
// `radioSideRecordingReachable`  RadioModel::radioSideRecordingReachable().
constexpr bool recordsOnClient(bool clientSideSetting,
                               bool radioSideRecordingReachable)
{
    return clientSideSetting || !radioSideRecordingReachable;
}

// Radio-side routing takes priority. The local recorder requires PC Audio
// unless its feed is independent, as with an in-process demodulator.
constexpr RecordStartDecision evaluateRecordStart(bool clientSideMode,
                                                  bool pcAudioEnabled,
                                                  bool independentOfPcAudio)
{
    // Wrong recorder for the operator's chosen mode — the radio is recording,
    // or should be. Checked first: it is a routing error, not an audio one, and
    // the audio questions below are meaningless in this mode.
    if (!clientSideMode)
        return RecordStartDecision::BlockedRecordingModeIsRadio;

    if (independentOfPcAudio)
        return RecordStartDecision::Allow;

    if (!pcAudioEnabled)
        return RecordStartDecision::BlockedPcAudioDisabled;

    return RecordStartDecision::Allow;
}

} // namespace AetherSDR
