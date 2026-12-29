# Fixed-rate receive decoder PCM

`DecoderPcmAdapter` converts typed producer frames into mono float32 at 24,000
samples per second. Each consumer owns an independent adapter. Producer and
speaker-device rates remain independent; no producer configuration changes here.

## Samples and continuity

- Mono24 passes through exactly. Stereo becomes `L / 2 + R / 2`, including at
  24 kHz; this avoids overflowing the addition of two finite floats.
- Non-finite samples are rejected before decoder input; converter-created
  non-finite output produces an immediate discontinuity instead of poisoning
  detector history.
- Input at 48 kHz uses the existing continuous `Resampler`, staged in fixed
  256-frame input batches. There is no finite-tail flush, padding or reuse of
  recording state.
- An accepted empty block still carries a source-end position and can require
  a reset. Filter overflow produces an immediate empty discontinuity; subsequent
  valid audio starts fresh.
- Gaps, explicit discontinuities, format/session/receiver changes and selection
  changes discard filter/staging history. Reset preserves replay cursors and
  live-source pins. A competing live producer cannot replace the selected source.
- Native routes validate slice purpose and ID. A DAX route validates Auxiliary
  purpose; its caller checks the separately supplied channel. Retired receivers
  cannot return through a still-live old producer. Source pins are bounded at 32.
- A `PcmEpochLease` retains only immutable metadata and an atomic revocation
  witness. Converted blocks and queued decoder results check that witness again
  when consumed; they do not retain the original PCM buffer.

## Receive selection

`DecoderAudioModel` binds the selected live slice to its native pre-monitor PCM
or its assigned DAX channel. It acquires a distinct central DAX consumer hold.
Speaker mix, gain and mute do not affect this route. Selection, tuning, mode,
channel, removal and connection changes retire pending input and detector context.
The model has at most 65,536 pending frames in 256 blocks and one scheduled drain.
Overflow discards the backlog and resets the decoder before remaining audio.

On Flex, assigning a DAX RX channel (1–8) to the selected slice decodes that
slice alone: the central hold requests the radio stream, and speaker mix, gain
and mute do not reach it. It does not require the operating-system DAX audio
bridge or PC-audio monitoring.

With no channel assigned, CW (both GGMorse and DeepFist), RTTY and AX.25 fall back to
the radio's shared receive stream — the pre-A5 decoder input. That stream mixes
every audible slice and follows speaker gain and mute, so other slices can
interfere and muting stops decoding; the panel discloses it as `RX: shared
audio` with the reason and the remedy on the accessible description. The
fallback is a route lane of its own: it admits Speaker-purpose frames only, and
an assigned DAX route refuses it, so the two can never both feed one decoder.

An assigned channel whose transport cannot be acquired stays fail-closed with
`RX: unavailable` and a warning on the transition, because the shared stream
rides the same transport and would carry nothing either. Successful binding
clears the hint. A bound route reports a subscription, not proof that PCM is
arriving. There is no automatic DAX assignment.

RTTY uses this model and keeps its existing decoder worker. Its ring, filters,
bit timing and Baudot shift state reset together. Generation and epoch checks
prevent old queued text or statistics from publishing after reset, stop or source
revocation. Worker teardown joins before destroying decoder state.

AetherClock binds an operator-selected slice through its existing engine and DAX
hold provider, over the same 1–8 channel range as the decoder route. Its production callbacks carry a selection generation; disconnecting
a Qt signal alone would leave previously posted calls deliverable. Converter,
detector, frame/vote/lock and diagnostics history reset together.
Stopped Clock diagnostics return an empty snapshot.

CW receive uses the same selected-source model. After route/epoch/replay admission,
`nativePcmReady` publishes the original `PcmFrame` and `pcmReady` publishes the
converted `DecoderPcmBlock`. `CwRxModel` sends only the matching input to its
selected backend: GGMorse receives mono24 blocks, while DeepFist keeps native
24/48 kHz mono/stereo frames and performs its own worker-side 3.2 kHz conversion.
The shared adapter also supplies admission/discontinuity detection on the native
path; its converted samples are unused by DeepFist. No new producer relabels
converted samples, and both paths retain the original revocation witness.

GGMorse owns its engine on the worker and replaces its detector state on input
reset, discontinuity, source change or typed RX ring overflow. The ring and each
queued result carry an input generation; publication and estimate getters reject
retired sources. Existing parameter snapshots and locked values survive worker resets.
A stopped GGMorse backend retains its operator locks across neural selection;
only the selected backend runs. Closing the panel releases the CW DAX hold.
TX sidetone remains a separate fixed24 GGMorse instance. Both decoders' legacy
byte inputs retain the existing trim-oldest backlog behavior on overflow; typed
RX overflow retires detector state instead.

## AX.25 receive worker

`Ax25ReceiveModel` binds the same selected-source policy with its own AX.25 DAX
hold and owns the existing modem worker previously hosted by the dialog. Native
RTL FM at 48 kHz is converted continuously to mono24 before the unchanged modem
rate guard. HL2/Icom mono24 conversion and Flex DAX/shared fallback retain their
existing producer contracts. No sound device or PC-audio monitoring is required
for a native or assigned-DAX route. Receive squelch remains upstream of the tap.
A producer-declared gap or discontinuity still resets decoding, including one
associated with a capture revision during monitor-control changes; this does not
promise uninterrupted packet recovery across such a boundary.

The worker inbox is bounded to 65,536 mono samples and 256 blocks; the owner
outbox is bounded to 256 output blocks, with one pending drain event for each queue.
Overflow retires the generation, drops the backlog and resets detector state.
Input/configuration/reset operations and output publication share generation
retirement. Results retain the original source lease and generation through
worker callbacks; they cannot acquire a newer context after decoding.

`Ax25ReceiveContext::current()` is checked before every result and each dialog
fanout operation, including display, MQTT, KISS and existing packet consumers.
A synchronous listener that disables, rebinds or destroys the model makes the
remaining consumers reject that result. Identical configuration and diagnostics
logging changes preserve receive continuity. Changed configuration, reset,
selection, disconnect and revoked sources retire queued PCM and decoded results.
The receive model owns no transmit API or external service; existing packet/TX
policy is unchanged. Closing it releases only its own DAX hold and joins its worker.

The focused model test covers exact independent AX.25/FCS recovery from 24/48 kHz
mono/stereo, awkward chunk boundaries, route isolation, DAX coexistence and
retirement after worker decode but before owner delivery. The RTL test injects
independently generated CU8 FM into real device callbacks and traverses the
production RTL worker, native 48 kHz selected-slice seam, converter and modem.
Both are offline receive proofs, not hardware, antenna or on-air qualification.

## Clock time mapping

Decoder sample indices always count local 24 kHz mono frames. Let `O` be the
first input sample of the current segment, `E` the original producer frame's
exclusive end, `R` its rate, `D` the converter's group delay in input frames,
and `H` the host arrival time captured before conversion. Decoder sample `s`
maps to:

```text
hostMilliseconds(s) = H - (E - O + D) * 1000 / R + s * 1000 / 24000
```

Subtract integer positions before converting to floating point, and retain
fractional milliseconds until output rounding. Using the original end accounts
for staged input; subtracting the measured converter delay keeps acoustic content
aligned. WWV/WWVB's existing detector-delay compensation remains separate.

Producer frames carry positions and the time they were handed over, not capture UTC.
This preserves an arrival-based estimate and cannot establish radio, device, network
or RF latency.

### Capture time of a block

`DecoderPcmBlock::captureMs` is the UTC time at which the block's first output sample
was heard, for decoders that work in UTC slots. AetherClock does not use it.

- Each frame's hand-over time minus its position gives an offset. Delivery can only make
  it larger, so the adapter takes the smallest offset of the last 5 s of audio.
- A frame that is late, or a stall that catches up within 5 s of audio, does not move it.
- Audio that is lost without a discontinuity, as Flex DAX packets are, dates the blocks
  after it early by the lost time, until 5 s of audio have passed. A sample clock that
  runs slow is followed the same way.
- Offsets are taken on the steady clock. A wall clock that is set takes effect with the
  next frame.
- A discontinuity starts over.

## Evidence boundary

The converter, routing, RTTY and clock tests feed real production components with
constructed PCM and injected model state. They bind no synthetic firmware peer,
open no sound device and perform no radio/TX operation. Their rate, lifecycle and
timing assertions do not qualify hardware convergence or whole-track acceptance.
