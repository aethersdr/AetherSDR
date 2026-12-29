# WDSP 2.2.0 vendor snapshot

This directory contains the WDSP sources used by AetherSDR's engine-side radio
DSP path. It is deliberately isolated behind `aether::wdsp`; no GUI target or
public AetherSDR header includes WDSP headers.

## Provenance

- Upstream: <https://github.com/TAPR/OpenHPSDR-wdsp>
- Upstream revision: `92e842f90aa903f56f48a5df9a9375cdb1db7c38`
- Upstream commit subject: `Release Version 2.2.0`
- Imported path: `wdsp 2.2.0/Source/*.[ch]` and `Source/win/fftw3.h`,
  normalized to LF line endings. Every imported file matched the release's
  `MD5SUMS.txt` before normalization.
- License: GPL-2.0-or-later; see `LICENSE`

The revision is also recorded in `COMMIT`. The upstream PDF guide, the Visual
Studio project files, the prebuilt FFTW binaries and the runtime
`Source/calculus` binary table are intentionally omitted: AetherSDR's
source-only contribution gate rejects binary additions. `emnr.c` reads
`calculus` from the working directory only if it is there and falls back to the
copy compiled into `calculus.c`, so no file has to ship.

## Local boundary

`upstream/` matches that source snapshot except for the local changes recorded
in `AETHERSDR-PATCHES.md`. 2.2.0 fixed upstream most of what 2.11 needed patched
(channel run-state races, flush teardown, worker exit, the TX bandpass lock,
the analyzer hand-offs and the PureSignal thread handles), so the registry now
lists far fewer live changes than it did. The ones that remain are AetherSDR
features or contracts WDSP does not offer: the standalone NNR surface, the WFM
reception extensions and prepared exchange depth, explicit TX discard, the
non-blocking output-ready query, the FM squelch gate, the compressor bypass and
the lazy minimum-phase design.

2.2.0 carries its own platform layer: `wdsp_platform.h` maps WDSP's Win32
vocabulary to native primitives, and `wdsp_platform_posix.c` implements it with
pthreads on Linux and macOS. AetherSDR uses it unchanged. What stays outside
`upstream/`:

- `port/include/wdsp_alloc_guard.h` is force-included into every WDSP file on
  every platform. It routes `_aligned_malloc()` and `_aligned_free()` through
  AetherSDR's counted allocator, so the real-time allocation checks see every
  WDSP allocation, and on POSIX it claims `wdsp_align.h`'s include guard so
  upstream's own inline allocator cannot take over.
- `port/wdsp_port.c` implements that allocator and the test-only timing hooks.
  It also includes `include/aether_wdsp.h` next to upstream's headers, so a
  facade declaration that drifts from the vendored definition fails to compile.
- `include/aether_wdsp.h` is the only C API AetherSDR code may include.
- `CMakeLists.txt` builds a position-independent static archive, suppresses
  warnings only for vendored code, and compiles with the floating-point and
  aliasing settings upstream requires (`-fno-strict-aliasing`, or
  `/fp:precise` on MSVC). `wdsp_platform.h` refuses fast-math.

## Neural Noise Reduction model data

`upstream/nnr_model_0.c` through `upstream/nnr_model_3.c` are 57 MB of generated
C holding the four trained NNR networks: Standard and Premium speech models
(slots 0 and 1, 2,098,944 and 4,682,240 bytes) and Standard and Premium CW
models (slots 2 and 3, 2,135,072 and 2,196,704 bytes). They are
`const unsigned char` blobs, which `nnio_parse()` expands into `double` tensors
at load. Every `create_nnr()` builds all four slots, each with its own STFT and
FFTW plans, whether or not the host ever selects it. The CW models carry a
training band; inside RXA, `nnrbypass` routes audio outside that band
around NNR, and the standalone block AetherSDR runs has no such bypass.
They are vendored exactly as upstream ships them, which keeps the snapshot
verifiable and means no model file has to be packaged alongside the executable.

Every NNR construction looks for `wdsp_nnr_0.bin` through `wdsp_nnr_7.bin` **in
the process's working directory** and prefers each over the built-in copy for that
slot. 2.2.0 added slots 4 to 7, which have no built-in model: they stay empty
unless such a file is present, and AetherSDR's selector offers only the two
speech slots, 0 and 1. The working directory, not the executable's: `nnet.c` holds those names as
bare relative paths and `nnio_open()` hands them straight to `fopen()`, and
upstream's own fallback message says "in the working directory" even though the
Guide describes it as the directory containing the executable. That is how an
experimental model reaches a tester without a rebuild, and AetherSDR keeps that
behaviour deliberately (RFC #5684 §8). Know what it costs, measured against a
standalone NNR on 2.10:

| File present as `wdsp_nnr_0.bin` | Result |
|---|---|
| none | built-in loads; noise attenuation −28.15 dB |
| malformed | rejected, falls back to the built-in; −28.15 dB |
| another valid model | **loads it** — slot 0 ran the Premium network while the selector still read "Standard" |
| valid, different dimensions | **"passing audio through"** — NNR silently does nothing; −5.46 dB, which is only the resampling band limit |

2.11 and later read each slot's transform geometry from the model and validate every
slot independently, so the last row may behave differently now; it has not been
re-measured. On 2.10 it was the one that would be mistaken for a bug: a well-formed model from
a different WDSP release, left in a launch directory, disables NNR entirely. The
only trace is WDSP's own `dprintf`, which reaches `stderr` here — so a terminal
launch shows it and a desktop launch discards it. `SetNNRModelPathSlot(slot, "")`
skips the lookup for that slot and pins it to the built-in, if a host ever wants
to close it off.

Do not patch `upstream/` casually. Every unavoidable source change must be
recorded in `AETHERSDR-PATCHES.md` with the upstream revision, rationale, and
refresh instructions.

## Refresh procedure

1. Resolve the intended upstream revision to a full 40-character commit SHA.
2. Replace only `upstream/*.[ch]` from the matching release directory.
3. Normalize line endings to LF, then reapply or retire every change in
   `AETHERSDR-PATCHES.md` with a three-way merge (base: the old release's
   pristine sources; ours: `upstream/`; theirs: the new release).
4. Update `COMMIT`, this file, `THIRD_PARTY_LICENSES`, and the version gate in
   `WdspChannel` (`GetWDSPVersion()`).
5. Build on macOS, Windows, and Linux and run `wdsp_channel_test`.
6. Confirm the audio callback allocation assertion and lifecycle leak checks.
