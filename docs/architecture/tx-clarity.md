# TX clarity stage

`ClientClarity` (`src/core/ClientClarity.h`) makes SSB speech easier to
understand at equal peak power. Its signal path is `ClarityEngine`
(`src/core/dsp/ClarityEngine.h`). The operator sees it as **AetherVoice**, a row
in AetherTX.

## In the transmit chain

- `TxVoiceProcessor` runs it after the ordered chain and ahead of PC mic gain,
  Quindar and the final limiter. It is off by default; off, the audio and
  `latencyFrames()` are those of a strip without it.
- It is called on every block. When it must not run, `bypass` fades it out, so
  it never resumes with audio from before.
- It owns three `TxVoiceFunction`s at once (`kTxClarityFunctions`): the phase
  rotator, the compressor and CESSB. While it runs, `ClientComp`'s rotator is
  skipped and the strip's facts name all three, so an HL2 leaves its own out for
  the microphone. While the radio holds any of them (`setRadioHeldFunctions()`),
  the stage stays out until the over ends. `ClientComp`'s compression may still
  run ahead of it: that is the operator's compressor, not a second peak control.
- Outside a voice mode (`setVoiceMode()`, from the transmit slice) it steps
  aside. DAX, TCI and RADE audio never reach this processor.
- A Flex's own speech processor runs after the client chain whatever AetherTX
  does. The page warns while it is on, with a button that
  switches it off; nothing else touches it.
- Settings: `ClientClarityTx`, `{"enabled", "mode", "amounts"}` with `mode`
  `contest` (also when absent), `dx` or `ragchew`, an amount from 0 to 1 for each
  mode in `amounts` (a lone `amount` from before the modes is Contest's), and
  the same object as `clarity` in an AetherTX profile. The
  amounts start at 0.75, 0.60 and 0.20.
- Weights: `resources/clarity/tx-clarity.bin`, loaded once by `AudioEngine`'s
  constructor, never on the audio thread. Replacing that one file, in the format
  below, changes the network. If it is missing or damaged the stage stays out of
  the audio, the row is locked and the page says why; the operator's switch is
  kept.

## Signal path and delay

It works at 16 kHz and sends any band up to 6 kHz, chosen while it runs. Shapes
come from the weight file; the numbers are for `W` 384, `H` 128, `look` 1 and 3
passes. Samples are 48 kHz.

| Step | Delay |
|---|---|
| Down to 16 kHz, 61-tap linear phase | 30 |
| One-sided input band-pass, 161 taps at 16 kHz | 240 |
| Windowed FFT, band gains, overlap-add: `W + look * H` | 1536 |
| Phase rotator, drive | none counted |
| Clip the envelope at 1, then the 161-tap output band-pass, `passes` times | 720 |
| Up to 48 kHz, 121-tap linear phase | 60 |
| Look-ahead envelope limiter | 96 |
| **Total, `latencyFrames()`** | **2682 (55.9 ms)** |

The rotator is a causal all-pass cascade: its delay falls with frequency, from
about 5.6 ms at the lowest frequencies, and `latencyFrames()` leaves it out.

Each hop runs in one call, so one 8 ms hop's work lands in one audio block.

## Band and transmit filter

`setRadioFilter()` takes the radio's transmit filter in audio Hz, from any thread
but the audio thread and while running (`AudioEngine::setTxAudioPassband()`, from
`TransmitModel::txFilterCutoffChanged`, on every radio). `outputBand()` is what
the stage sends: `bandInside()` the filter, which is its low edge plus 115 Hz and
its high edge less 80 Hz, but never narrower than the file's reference band (215
to 2820 Hz) and never above 6000 Hz. An unknown filter gives the reference. The
edges are where the last band-pass is 6 dB down. The page, the frequency scale
and the texts take them from there.

| Radio filter | Sent |
|---|---|
| 100–2900, 300–2700, unknown | 215–2820 |
| 50–3300 | 165–3220 |
| 100–4000 | 215–3920 |
| 50–6000 | 165–5920 |

That is the Contest mode. `setMode()` puts the low edge at 100 Hz (DX) or 50 Hz
(Rag Chew) whatever the filter's is; the network was trained with low edges from 50 to
300 Hz. Measured on 16 voices at 75 %, peak growth in the filter, average and worst,
and speech level from 300 to 2700 Hz against the peak:

| Filter low cut | Contest | DX | Rag Chew |
|---|---|---|---|
| 50 Hz | 0.01, 0.02 dB; -8.24 dB | 0.02, 0.03 dB; -8.17 dB | 0.06, 0.09 dB; -8.16 dB |
| 100 Hz | 0.01, 0.02 dB; -8.29 dB | 0.04, 0.09 dB; -8.20 dB | 0.16, 0.28 dB; -8.26 dB |
| 200 Hz | 0.05, 0.08 dB; -8.33 dB | 0.47, 0.77 dB; -8.63 dB | 0.69, 1.05 dB; -8.79 dB |

Words were not scored for the two lower modes on these 16 voices. The network itself holds the low
bands down as the amount rises: at 75 %, 150 to 215 Hz is about 14 dB weaker
against speech than at 0 % in Rag Chew (the eight deepest of the voices).

Without the margins, the filter cuts components the clip loop balanced and
peaks grow back. Measured on 16 voices at 100 %, through a filter with the
radio's edges: with these margins 0.01 dB on average and 0.03 dB at most; with
the edges on top of each other 0.1 to 0.2 dB. A filter narrower than the band
costs more, 1.7 dB on average and up to 2.9 dB for 300–2700 Hz, and the page
mentions it. Do not narrow the band to match: through that filter, words measured
1.9 dB (1.3 to 3.0) worse with 300–2620 Hz than with 215–2820 Hz, and 5.6 dB worse
with 380–2620 Hz, so losing the low bands costs more than the peaks do.

A filter top more than 500 Hz (`kPassbandMarginHz`) above that 6000 Hz keeps the
stage out, as outside a voice mode, so it never narrows a wider signal. The page
says so, also while the stage is off.

### Changing the passband

A passband decides both band-passes (Kaiser, beta 5, 161 taps: `lo` to `hi` in
the clip loop, `max(20, lo - 100)` to `hi + 100` at the input), which bands the
network works on, and two of its inputs, `(lo - 215) / 200` and
`(hi - 2820) / 3150`. Bands from 60 Hz below `lo` to 90 Hz above `hi` are active,
and always the top four; the others are 0 at the input and take the gain of the
nearest active one. The topmost active band counts 7.13 dB less in the level.

`ClarityModel::passbandFor()` designs it on the calling thread. It reaches the
audio thread through three preallocated slots, one of them swapped atomically: no
lock, no wait, nothing freed. The next hop fades every filter from the old taps
to the new; the network, the level and all filter histories go on.

## AM and FM

The stage bounds the envelope, which is what SSB's peak power follows. AM and FM
follow the real waveform. That is one component of the bounded envelope, so it
stays under the same ceiling: 16 voices at 100 % peak within 0.02 dB of it, also
after an AM filter of 50 to 3000 Hz. What the transmitter does afterwards is not
covered. FM pre-emphasis brings peaks back: in a model of it (6 dB per octave
from 300 Hz; no radio was measured) peak to average goes from 9.0 to 14.3 dB,
against 25.6 dB for the same voices without the stage. The network and the drive
were tuned for SSB only.

## Pressing PTT

The strip also runs on receive, so the stage holds what was said before the
key-down. `AudioEngine` marks the rising edge of its transmit state
(`TxVoiceProcessor::noteKeyDown()`), and after its own taps (monitor, recorder,
scope) it silences everything captured earlier in what goes to the radio
(`muteBeforeKeyDown()`): for the whole delay of the strip, then a 5 ms fade. Like
the strip's other input it works in blocks, so the block that the press falls
into counts as after it. Quindar tones are not muted.

- The CFC is cleared at the key-down as well (`ClientCfc::reset()`): its frames
  smear what they hold past the moment the mute opens. The operator's own taps are
  silent for its delay, too.
- Without a stage that holds audio back, nothing is changed.
- When the radio's VOX keyed (`RadioModel::txKeyedByVox()`), nothing is muted: the
  words before the key-down are what keyed it.
- A second press inside the hold is no key-down: the last word goes on, and the
  microphone was silent in between.
- With a PTT switch wired to a FLEX, AetherSDR learns of the key-down only from the
  radio's status. Until then the radio gets the stream as before.
- On a host-modulated radio the strip is also reset at each key-down
  (`setHostMicrophoneContext()`).

## Releasing PTT

The last word is still inside the stage, and the CFC's, when the operator releases PTT. The phone
TX off delay in `TransmitModel::requestPttOff()` holds the unkey for it; there is
no second mechanism. `AudioEngine::txVoiceTailMs()` sums the delays of the two
stages that run (`TxVoiceProcessor::voiceStageDelayFrames()`): 55.9 ms for
AetherVoice and the CFC's FFT size, 42.7 ms at 2048. The sum is rounded up to
10 ms once, so 60, 50 and 100 for both. It is 0 unless microphone audio is going
through them right now, and leaves out a CFC that the radio holds. At each release of the operator's PTT (`Mox`, `Footswitch`; not TCI,
DAX, CAT or WSPR) with the PC mic in a voice mode, the hold becomes

`max(off delay, min(off delay, 300 ms) + tail)`

capped at 400 ms of tail, which the largest CFC FFT (16384) with AetherVoice
just reaches. The tail covers these two stages only. On a Hermes-Lite 2 the
backend's own microphone-to-EP2 delay (about 96 ms, measured against hpsdrsim) is
not held for, with the stages on or off; the user guide tells operators to set a
100 ms off delay when the last word is cut.

The mic is silent once the operator's own part is over, at once when there is
none: `AudioEngine::setTxMicHeld()` zeroes the captured audio ahead of the
chain, which flushes the stage. A Quindar outro follows the hold. A second press
drops the hold and gives the mic back; the radio never unkeyed.

Every local stop cancels the hold and unkeys in the same call
(`cancelPttRelease()`). The rest of this holds only for a hold that carries a
tail, which `requestPttOff()` records (`m_tailRelease`):

- Before a command that moves the transmitter (frequency, mode, transmit slice,
  band, memory, profile, XIT, repeater offset, transmit antenna, slice removal,
  transmit inhibit), RadioModel calls `finishVoiceTailBefore()`. The unkey is
  sent inside that call, so it precedes the command. Tuning within the band
  counts; a slice that does not transmit does not.
- TUNE, ATU and any key-down but the operator's own do the same first.
- When the radio reports receive or another target, the hold ends on the next
  turn of the event loop.
- None of these plays a Quindar outro.

The operator's own delay without a tail does none of this: only the radio
reporting receive ends it, and the outro follows. The timer can only complete a
release; it cannot key.

## Live view

`process()` ends by storing the newest hop's band centers, gains and levels
(`ClarityLive`) in atomics behind a sequence count: no lock, no allocation, no
signal. `readLive()` retries a few times and otherwise reports no reading.
`AetherVoiceDial` polls it at most every 33 ms while it is visible, the stage
runs and there is speech, every 200 ms without speech, and not at all otherwise.
Only the active bands are in it. The gains are the network's, scaled by the
amount; the slower matching of the microphone's level is left out. Above 48 bands the view stays at rest; the audio
does not depend on it.

## Level tracker

The gains are relative to a tracked speech level. A hop above `gate` times the
level moves it: up by `attack`, down by `release`, per hop. After `hold` hops
below that, the level leaks down, never under the floor, so a loud noise cannot
leave it stuck above speech. After half a second at full scale, speech 30 dB
down is back to its usual output level within 4 s.

## Room noise in pauses

The gains follow the level, so the stage lifts what is left when nobody speaks.
With a voice at -22 dBFS and steady noise at
-60 dBFS, 7 s into a pause the noise comes out at -28 dBFS in Contest (75 %),
-35 in DX (60 %) and -54 in Rag Chew (20 %). With RN2 ahead of the stage it is
below -85 dBFS in all three, and the voice level is the same. The stage has no gate
of its own.

## Prototype

The stage repeats an offline Python prototype, `tools/clarity/model3.py`. Its
README has the training runs. Three things differ:

- The prototype has the whole file. The stage's hop grid starts where the
  filters ahead of it put the first sample, so both cut the signal into the
  same hops. At each end of a file the prototype drops what its filters ring
  past the edge; a stream does not.
- The last band-pass rings above the clip level (1.1 dB on trained weights),
  which the prototype leaves in. The limiter holds it, and nothing else, at the ceiling.
- The up-sampler is longer than the prototype's, so the images of the 16 kHz
  signal, from 9.8 kHz, stay below -90 dBc.

`tests/fixtures/clarity/small.*` is a small untrained network and the prototype's
output for the synthetic voice in `tx_clarity_test`, from `random --hid 12
--seed 3`, then `export`, then `reference --seconds 0.8 --stride 7
--passband 215 2820 --change 0.4 100 6000`, with the model file whose SHA-256 is
`efa84d5553b5a96a1ebd32b890d462fbadc21d291e3e33beb8e6048d3a2ec0c7`. The prototype
has one passband a run; the script steps through it hop by hop for a change,
after checking that without one it gets the prototype's output. The 16 kHz values
come straight from the prototype. It has no 48 kHz output, so the script
up-samples them with SciPy and applies its own copy of the limiter. To check real
weights:

```bash
CHAIN="--model tools/clarity/model3.py --look 1 --drive 10 --passes 3"
tools/clarity_weights.py export net.pt net.bin $CHAIN
tools/clarity_weights.py verify net.pt net.bin $CHAIN --input voice-48k.wav
```

`verify` runs 215–2820, 100–4000 and 100–6000 Hz and a change each way in
mid-stream. Over three recordings the shipped file stays within 1.1e-4 of full
scale of the prototype (7e-6 RMS); the prototype in 32 bits is about as far from
itself in 64.

A checkpoint does not hold the look, drive, passes or model file it was trained
with. Give `verify` those values from the training run: it cannot find a wrong
value that `export` was given too.

## Weight file

Little-endian throughout.

| Offset | Type | Content |
|---|---|---|
| 0 | 8 bytes | `AECLARTY` |
| 8 | uint32 | format version, 2; no other is read |
| 12 | uint32 | header size, 180 |
| 16 | 32 bytes | SHA-256 of everything from offset 48 to the end |
| 48 | 11 × uint32 | architecture, 2, sample rate, 16000, `W`, `H`, bands, hidden, look, passes, rotator stages, input band-pass taps, clip band-pass taps |
| 92 | 2 × float32 | rotator frequency in Hz, drive in dB |
| 100 | 7 × float32 | level tracker: start level, gate, attack, release, hold in hops, leak in dB/s, floor in dB |
| 128 | 13 × float32 | reference low and high in Hz, scales of the two edge inputs, highest passband edge, the top band's reduction in dB, reach of the active bands below and above, bands below the top one that are always active, input band-pass margin and lowest edge, Kaiser beta, divisor of the band power |
| 180 | float32 | window `[W]`; band synthesis and band analysis `[W/2+1][bands]`; base gain `[bands]`; band centers in Hz `[bands]`; input layer weight, bias; GRU input weight, hidden weight, input bias, hidden bias; output layer weight, bias. Matrices are row-major, GRU gates in PyTorch's order (reset, update, new) |

The size must match the dimensions exactly. A change to the gain law or the
network's structure takes a new architecture number, because its constants are
in `ClarityEngine.cpp`.

`loadWeights()` takes a file or a Qt resource path. The shipped weights are in
`resources/resources.qrc`, as `cty.dat` and the waveform packages do, and as the
DFNR model does through its own generated `.qrc`: one file inside the binary on every platform, with no install path to
resolve. Generated source would add about 70,000 literals to the compile and
hide the file its checksum describes.
