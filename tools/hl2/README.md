# tools/hl2/ — bare-metal Hermes-Lite 2 probes

Standalone Python probes that speak HPSDR Protocol 1 ("Metis") directly over
UDP:1024, with no AetherSDR process involved. They remain useful as independent
wire-level probes that share none of the app's code.

| Script | What it answers |
|---|---|
| `discover.py` | Is an HL2 reachable, and what board/gateware does it report? |
| `stream.py` | Does EP6 IQ ingest frame correctly, and at what loss rate? |
| `tune.py` | Does an EP2 C&C frame move the RX1 NCO where we asked? |
| `spectrum.py` | FFT of the raw IQ — where does a known carrier actually land? |
| `hpsdr.py` | Shared frame encode/decode helpers imported by the other four. |

Run them from the repo root; the sibling `import hpsdr` resolves because Python
puts the script's own directory on `sys.path`:

```bash
python3 tools/hl2/discover.py
```

```bash
python3 tools/hl2/spectrum.py --host 192.168.1.21 --freq 10000000
```

`spectrum.py` needs `numpy` for its FFT (its `capture()` does not); the other
three are standard library only.

`spectrum.py` draws signals above the tuned frequency on the `+` side. The wire
carries the conjugate of that, and `hpsdr.analytic()` is where the conversion
lives. A carrier at exactly the tuned frequency looks the same either way, so
check the side off-centre: `--freq 9995000` must show WWV at +5 kHz (#4265).
