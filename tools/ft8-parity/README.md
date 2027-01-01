# FT8 decoder comparison

Compares WSJT-X releases as the FT8/FT4 window uses them. Each recording fills one UTC slot in real time and goes through
`Ft8ReceiveModel`'s live path, so `jt9` decodes it in the same early passes as a signal off the air. Decoding a file
directly with `jt9` doesn't exercise those passes.

Run it when a WSJT-X version is added to the supported list (`Ft8Jt9Version::supported()`), and quote the result in that PR.
It isn't part of the default build or of CI.

**Needs**
- The `jt9` of each release, with its version beside it: an installed WSJT-X, or a build folder with `wsjtx_app_version`.
- FT8 recordings, 15 s each, 16-bit mono at 12 kHz, named `yyMMdd_hhmmss.wav`. Two are in `tests/fixtures/ft8_offair`.

**Run**

```sh
cmake --build build --target ft8_live_decode
python3 tools/ft8-parity/compare.py --driver build/ft8_live_decode --wav tests/fixtures/ft8_offair \
    3.0.2=/path/to/3.0.2/jt9 3.0.0=/Applications/wsjtx.app/Contents/MacOS/jt9
```

It takes as long as the recordings do, once for each release after the first. Run nothing else meanwhile. It exits 1 when two
releases give different messages; look at what differs before drawing a conclusion. `jt9` limits its work by the clock, so
a slower build can miss a decode or read an SNR differently.

**Results, 2026-12-22 (Apple M2).** WSJT-X's own macOS build of 3.0.0; 3.0.1 and 3.0.2 built from their tags.
- Ten busy 20 m slots: each release gave the same 435 messages.
- The two slots in `tests/fixtures/ft8_offair`: 3.0.2 gave 95 messages and 3.0.0 gave 94 of them, in two runs. That 3.0.0
  build takes two to four times as long per pass as the other two.
