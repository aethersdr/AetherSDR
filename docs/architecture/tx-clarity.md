# TX clarity stage

`ClientClarity` (`src/core/ClientClarity.h`) makes SSB speech easier to
understand at equal peak power. Its signal path is `ClarityEngine`
(`src/core/dsp/ClarityEngine.h`). It would take Peak control's place, just
ahead of Final Output. Today only `tools/tx_papr_harness.cpp` runs it: it is
not in `TxVoiceProcessor`, the settings or the GUI.

## Signal path and delay

Shapes come from the weight file; the numbers are for `W` 192, `H` 64, `look` 1
and 3 passes. Samples are 48 kHz.

| Step | Delay | Samples |
|---|---|---|
| Down to 8 kHz, 121-tap linear phase | 1.25 ms | 60 |
| One-sided band-pass, 100–2950 Hz, 81 taps at 8 kHz | 5 ms | 240 |
| Windowed FFT, band gains, overlap-add: `W + look * H` at 8 kHz | 32 ms | 1536 |
| Phase rotator, drive | none counted | 0 |
| Clip the envelope at 1, then 200–2850 Hz band-pass, `passes` times | 15 ms | 720 |
| Up to 48 kHz, 121-tap linear phase | 1.25 ms | 60 |
| Look-ahead envelope limiter | 2 ms | 96 |
| **Total, `latencyFrames()`** | **56.5 ms** | **2712** |

The rotator is a causal all-pass cascade: its delay falls with frequency, from
about 5.6 ms at the lowest frequencies, and `latencyFrames()` leaves it out.

Each hop runs in one call, so one 8 ms hop's work lands in one audio block.

The band-passes are fixed, so the radio's TX filter must pass 200–2850 Hz, or
it reshapes the envelope this stage has bounded.

## Prototype

The stage repeats an offline Python prototype. Two things differ:

- The prototype has the whole file. The stage's hop grid starts where the
  filters ahead of it put the first sample, so both cut the signal into the
  same hops. At each end of a file the prototype drops what its filters ring
  past the edge; a stream does not.
- The last band-pass rings above the clip level (1.3 dB on trained weights), which the
  prototype leaves in. The limiter holds it, and nothing else, at the ceiling.

`tests/fixtures/clarity/` is a small untrained network and the prototype's
output for the synthetic voice in `tx_clarity_test`, from `random --hid 12
--seed 3 --bands 16`, then `export`, then `reference --stride 5`, with the
`model.py` whose SHA-256 is
`47a496c928c93ad69273b4867f994e2de89deba1c671e6c954073735ee145645`.
The 8 kHz values come straight from the prototype. The prototype has no 48 kHz
output, so the script up-samples them with SciPy and applies its own copy of the
limiter. To check real weights:

```bash
C="--look 1 --drive 10 --passes 3"
tools/clarity_weights.py export net.pt net.bin $C
tools/clarity_weights.py reference net.pt net.ref $C --model model.py --input voice-48k.wav
build/tx_clarity_test --parity net.bin net.ref
```

## Weight file

Little-endian throughout.

| Offset | Type | Content |
|---|---|---|
| 0 | 8 bytes | `AECLARTY` |
| 8 | uint32 | format version, 1 |
| 12 | uint32 | header size, 128 |
| 16 | 32 bytes | SHA-256 of everything from offset 48 to the end |
| 48 | 11 × uint32 | architecture (1), sample rate (8000), `W`, `H`, bands, hidden, look, passes, rotator stages, input band-pass taps, clip band-pass taps |
| 92 | 2 × float32 | rotator frequency in Hz, drive in dB |
| 100 | 28 bytes | zero |
| 128 | float32 | window `[W]`; band synthesis and band analysis `[W/2+1][bands]`; base gain `[bands]`; input and clip taps `[taps][re, im]`; input layer weight, bias; GRU input weight, hidden weight, input bias, hidden bias; output layer weight, bias. Matrices are row-major, GRU gates in PyTorch's order (reset, update, new) |

The size must match the dimensions exactly. A change to the gain law or the
network's structure takes a new architecture number, because its constants are
in `ClarityEngine.cpp`.

`loadWeights()` takes a file or a Qt resource path. Weights that ship belong in
`resources/resources.qrc`, as `cty.dat` and the waveform packages do, and as the
DFNR model does through its own generated `.qrc`: one file inside the binary on every platform, with no install path to
resolve. Generated source would add about 70,000 literals to the compile and
hide the file its checksum describes.
