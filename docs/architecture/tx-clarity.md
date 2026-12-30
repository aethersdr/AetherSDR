# TX clarity stage

`ClientClarity` (`src/core/ClientClarity.h`) makes SSB speech easier to
understand at equal peak power. Its signal path is `ClarityEngine`
(`src/core/dsp/ClarityEngine.h`). The operator sees it as **Readability**, a row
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

Shapes come from the weight file; the numbers are for `W` 192, `H` 64, `look` 1
and 3 passes. Samples are 48 kHz.

| Step | Delay | Samples |
|---|---|---|
| Down to 8 kHz, 121-tap linear phase | 1.25 ms | 60 |
| One-sided band-pass, 100–2950 Hz, 81 taps at 8 kHz | 5 ms | 240 |
| Windowed FFT, band gains, overlap-add: `W + look * H` at 8 kHz | 32 ms | 1536 |
| Phase rotator, drive | none counted | 0 |
| Clip the envelope at 1, then the output band-pass, `passes` times | 15 ms | 720 |
| Up to 48 kHz, 121-tap linear phase | 1.25 ms | 60 |
| Look-ahead envelope limiter | 2 ms | 96 |
| **Total, `latencyFrames()`** | **56.5 ms** | **2712** |

The rotator is a causal all-pass cascade: its delay falls with frequency, from
about 5.6 ms at the lowest frequencies, and `latencyFrames()` leaves it out.

Each hop runs in one call, so one 8 ms hop's work lands in one audio block.

## Band and transmit filter

The band-passes are fixed by the weight file. `outputBand()` is where the clip
band-pass is 6 dB down, to 5 Hz: the page, the frequency scale and the texts
take the edges from there, so another weight file changes them all.

`setPassband()` takes the radio's transmit filter in audio Hz, from any thread
and while running (`AudioEngine::setTxAudioPassband()`, from
`TransmitModel::txFilterCutoffChanged`, on every radio).

- Filter narrower than the band: the stage runs and the page warns, because the
  filter reshapes the envelope the stage has bounded.
- Filter top more than 500 Hz (`kPassbandMarginHz`) above the band's: the stage
  stays out, as outside a voice mode, so it never narrows an eSSB signal. The
  page says so, also while the stage is off. Within the margin, which takes in
  ordinary SSB filters up to 3.3 kHz, it runs and the page names both widths.

## Live view

`process()` ends by storing the newest hop's band centers, gains and levels
(`ClarityLive`) in atomics behind a sequence count: no lock, no allocation, no
signal. `readLive()` retries a few times and otherwise reports no reading.
`ReadabilityDial` polls it at most every 33 ms while it is visible, the stage
runs and there is speech, every 200 ms without speech, and not at all otherwise.
The gains are the network's, scaled by the amount; the slower matching of the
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

`tests/fixtures/clarity/` is a small untrained network and the prototype's
output for the synthetic voice in `tx_clarity_test`, from `random --hid 12
--seed 3 --bands 16`, then `export`, then `reference --stride 7`, with the
model file whose SHA-256 is
`18ef9594d4a9e44f0510d853eca4eed454f24bc810062f953a048e0f1c4bc3d1`.
The 8 kHz values come straight from the prototype. The prototype has no 48 kHz
output, so the script up-samples them with SciPy and applies its own copy of the
limiter. To check real weights:

```bash
CHAIN="--model model2.py --look 1 --drive 10 --passes 3"
tools/clarity_weights.py export net.pt net.bin $CHAIN
tools/clarity_weights.py verify net.pt net.bin $CHAIN --input voice-48k.wav
```

A checkpoint does not hold the look, drive, passes or model file it was trained
with. Give `verify` those values from the training run: it cannot find a wrong
value that `export` was given too.

## Weight file

Little-endian throughout.

| Offset | Type | Content |
|---|---|---|
| 0 | 8 bytes | `AECLARTY` |
| 8 | uint32 | format version, 2; no other is read |
| 12 | uint32 | header size, 128 |
| 16 | 32 bytes | SHA-256 of everything from offset 48 to the end |
| 48 | 11 × uint32 | architecture (1), sample rate (8000), `W`, `H`, bands, hidden, look, passes, rotator stages, input band-pass taps, clip band-pass taps |
| 92 | 2 × float32 | rotator frequency in Hz, drive in dB |
| 100 | 7 × float32 | level tracker: start level, gate, attack, release, hold in hops, leak in dB/s, floor in dB |
| 128 | float32 | window `[W]`; band synthesis and band analysis `[W/2+1][bands]`; base gain `[bands]`; input and clip taps `[taps][re, im]`; input layer weight, bias; GRU input weight, hidden weight, input bias, hidden bias; output layer weight, bias. Matrices are row-major, GRU gates in PyTorch's order (reset, update, new) |

The size must match the dimensions exactly. A change to the gain law or the
network's structure takes a new architecture number, because its constants are
in `ClarityEngine.cpp`.

`loadWeights()` takes a file or a Qt resource path. The shipped weights are in
`resources/resources.qrc`, as `cty.dat` and the waveform packages do, and as the
DFNR model does through its own generated `.qrc`: one file inside the binary on every platform, with no install path to
resolve. Generated source would add about 70,000 literals to the compile and
hide the file its checksum describes.
