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
  does. The page warns while it is on; nothing switches it.
- Settings: `ClientClarityTx`, `{"enabled", "amount"}` with `amount` 0 to 1, and
  the same object as `clarity` in an AetherTX profile. The first time it is
  switched on the amount is 0.75.
- Weights: `resources/clarity/tx-clarity.bin`, loaded once by `AudioEngine`'s
  constructor, never on the audio thread. Replacing that one file, in the format
  below, changes the network. If it is missing or damaged the stage stays out of
  the audio, the row is locked and the page says why; the operator's switch is
  kept.

## Signal path and delay

Two architectures share the path. The **narrow** one works at 8 kHz and sends
one band, fixed in its file. The **wide** one works at 16 kHz and sends any band
up to 6 kHz, chosen while it runs; its frames, hops and frequency bins are the
narrow one's. Shapes come from the weight file; the numbers are for `W` 192,
`H` 64 (wide: 384, 128), `look` 1 and 3 passes. Samples are 48 kHz.

| Step | Narrow | Wide |
|---|---|---|
| Down, linear phase: 121 taps to 8 kHz, 61 to 16 kHz | 60 | 30 |
| One-sided input band-pass, 81 taps at 8 kHz, 161 at 16 kHz | 240 | 240 |
| Windowed FFT, band gains, overlap-add: `W + look * H` | 1536 | 1536 |
| Phase rotator, drive | none counted | none counted |
| Clip the envelope at 1, then the output band-pass, `passes` times | 720 | 720 |
| Up to 48 kHz, 121-tap linear phase | 60 | 60 |
| Look-ahead envelope limiter | 96 | 96 |
| **Total, `latencyFrames()`** | **2712 (56.5 ms)** | **2682 (55.9 ms)** |

The rotator is a causal all-pass cascade: its delay falls with frequency, from
about 5.6 ms at the lowest frequencies, and `latencyFrames()` leaves it out.

Each hop runs in one call, so one 8 ms hop's work lands in one audio block.

## Band and transmit filter

`setRadioFilter()` takes the radio's transmit filter in audio Hz, from any thread
but the audio thread and while running (`AudioEngine::setTxAudioPassband()`, from
`TransmitModel::txFilterCutoffChanged`, on every radio). `outputBand()` is what
the stage sends; its edges are where the last band-pass is 6 dB down. The page,
the frequency scale and the texts take them from there.

- **Narrow** weights send the one band of their file (measured from its taps, to
  5 Hz), whatever the filter.
- **Wide** weights send `bandInside()` the filter: its low edge plus 115 Hz, its
  high edge less 80 Hz, but never narrower than the file's reference band (215
  to 2820 Hz) and never above 6000 Hz. An unknown filter gives the reference.

| Radio filter | Sent |
|---|---|
| 100–2900, 300–2700, unknown | 215–2820 |
| 50–3300 | 165–3220 |
| 100–4000 | 215–3920 |
| 50–6000 | 165–5920 |

Without the margins, the filter cuts components the clip loop balanced and
peaks grow back. Measured on 16 voices at 100 %, through a filter with the
radio's edges: with these margins 0.01 dB on average and 0.03 dB at most; with
the edges on top of each other 0.1 to 0.2 dB. A filter narrower than the band
costs far more, 1.9 dB on average and up to 3.2 dB for 300–2700 Hz, so the page
warns.

A filter top more than 500 Hz (`kPassbandMarginHz`) above the highest the weights
can send (6000 Hz wide, the band's top narrow) keeps the stage out, as outside a
voice mode, so it never narrows an eSSB signal. The page says so, also while the
stage is off.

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
after an AM filter of 50 to 3000 Hz. An FM transmitter's 6 dB per octave of
pre-emphasis comes later: peak to average goes from 8.9 to 14.2 dB, against
25.6 dB for the same voices without the stage. The network and the drive were
tuned for SSB only.

## Releasing PTT

The last word is still inside the stage when the operator releases PTT. The phone
TX off delay in `TransmitModel::requestPttOff()` holds the unkey for it; there is
no second mechanism. `AudioEngine::clientClarityTxTailMs()` gives the stage's own
delay in whole 10 ms (60), and 0 unless microphone audio is going through it
right now. At each release of the operator's PTT (`Mox`, `Footswitch`; not TCI,
DAX, CAT or WSPR) with the PC mic in a voice mode, the hold becomes

`max(off delay, min(off delay, 300 ms) + tail)`

capped at 200 ms of tail. The mic is silent once the operator's own part is over,
at once when there is none: `AudioEngine::setTxMicHeld()` zeroes the captured
audio ahead of the chain, which flushes the stage. A Quindar outro follows the
hold. A second press drops the hold and gives the mic back; the radio never
unkeyed.

Every local stop cancels the hold and unkeys in the same call
(`cancelPttRelease()`). A radio that reports receive, a transmit inhibit, or a
change of transmit slice, mode or band ends it on the next turn of the event loop
(`expireTxOffDelayNow()`), without an outro. This holds for the operator's own
delay too. The timer can only complete a release; it cannot key.

## Live view

`process()` ends by storing the newest hop's band centers, gains and levels
(`ClarityLive`) in atomics behind a sequence count: no lock, no allocation, no
signal. `readLive()` retries a few times and otherwise reports no reading.
`AetherVoiceDial` polls it at most every 33 ms while it is visible, the stage
runs and there is speech, every 200 ms without speech, and not at all otherwise.
Only the active bands are in it. The gains are the network's, scaled by the amount; the slower matching of the
microphone's level is left out. Above 48 bands the view stays at rest; the audio
does not depend on it.

## Level tracker

The gains are relative to a tracked speech level. A hop above `gate` times the
level moves it: up by `attack`, down by `release`, per hop. After `hold` hops
below that, the level leaks down, never under the floor, so a loud noise cannot
leave it stuck above speech. After half a second at full scale, speech 30 dB
down is back to its usual output level within 4 s.

## Prototype

The stage repeats an offline Python prototype. Three things differ:

- The prototype has the whole file. The stage's hop grid starts where the
  filters ahead of it put the first sample, so both cut the signal into the
  same hops. At each end of a file the prototype drops what its filters ring
  past the edge; a stream does not.
- The last band-pass rings above the clip level (1.3 dB on trained weights), which the
  prototype leaves in. The limiter holds it, and nothing else, at the ceiling.
- The up-sampler keeps the prototype's length with a deeper stop band, so the
  images of the 8 kHz signal, from 5.1 kHz, stay below -90 dBc.

`tests/fixtures/clarity/small.*` is a small untrained network and the prototype's
output for the synthetic voice in `tx_clarity_test`, from `random --hid 12
--seed 3 --bands 16`, then `export`, then `reference --stride 7`, with the
model file whose SHA-256 is
`18ef9594d4a9e44f0510d853eca4eed454f24bc810062f953a048e0f1c4bc3d1`.
`wide.*` is the same for the wide prototype, `random --hid 12 --seed 3` with the
model file whose SHA-256 is
`efa84d5553b5a96a1ebd32b890d462fbadc21d291e3e33beb8e6048d3a2ec0c7`, and
`reference --seconds 0.8 --stride 7 --passband 215 2820 --change 0.4 100 6000`.
The prototype has one passband a run; the script steps through it hop by hop for
a change, after checking that without one it gets the prototype's output.
The 8 and 16 kHz values come straight from the prototype. The prototype has no 48 kHz
output, so the script up-samples them with SciPy and applies its own copy of the
limiter. To check real weights:

```bash
CHAIN="--model model2.py --look 1 --drive 10 --passes 3"
tools/clarity_weights.py export net.pt net.bin $CHAIN
tools/clarity_weights.py verify net.pt net.bin $CHAIN --input voice-48k.wav
```

The model file decides the architecture. With the wide one, a narrow checkpoint
is widened first, and `verify` runs 215–2820, 100–4000 and 100–6000 Hz and a
change each way in mid-stream.

A checkpoint does not hold the look, drive, passes or model file it was trained
with. Give `verify` those values from the training run: it cannot find a wrong
value that `export` was given too.

## Weight file

Little-endian throughout.

| Offset | Type | Content |
|---|---|---|
| 0 | 8 bytes | `AECLARTY` |
| 8 | uint32 | format version, 2; no other is read |
| 12 | uint32 | header size, 128 narrow, 180 wide |
| 16 | 32 bytes | SHA-256 of everything from offset 48 to the end |
| 48 | 11 × uint32 | architecture (1 narrow, 2 wide), sample rate (8000, 16000), `W`, `H`, bands, hidden, look, passes, rotator stages, input band-pass taps, clip band-pass taps |
| 92 | 2 × float32 | rotator frequency in Hz, drive in dB |
| 100 | 7 × float32 | level tracker: start level, gate, attack, release, hold in hops, leak in dB/s, floor in dB |
| 128 | 13 × float32 | wide only: reference low and high in Hz, scales of the two edge inputs, highest passband edge, the top band's reduction in dB, reach of the active bands below and above, bands below the top one that are always active, input band-pass margin and lowest edge, Kaiser beta, divisor of the band power |
| 128 or 180 | float32 | window `[W]`; band synthesis and band analysis `[W/2+1][bands]`; base gain `[bands]`; narrow: input and clip taps `[taps][re, im]`, wide: band centers in Hz `[bands]`; input layer weight, bias; GRU input weight, hidden weight, input bias, hidden bias; output layer weight, bias. Matrices are row-major, GRU gates in PyTorch's order (reset, update, new) |

The size must match the dimensions exactly. A change to the gain law or the
network's structure takes a new architecture number, because its constants are
in `ClarityEngine.cpp`.

`loadWeights()` takes a file or a Qt resource path. The shipped weights are in
`resources/resources.qrc`, as `cty.dat` and the waveform packages do, and as the
DFNR model does through its own generated `.qrc`: one file inside the binary on every platform, with no install path to
resolve. Generated source would add about 70,000 literals to the compile and
hide the file its checksum describes.
