# Vendoring: RADE V2 (rade_c)

- **Upstream:** https://github.com/freedv/rade_c  — **the repo MOVED**; see below
- **Branch:** `main`
- **Tag/Commit:** `v2.0.0` = `9d7a950dd6139d3a054a57a98aa19fae52471f6c` (2026-12-17)
- **API version:** 2.5 (`rade_version()` 2, `rade_version_minor()` 5)
- **Licence:** BSD-2-Clause (see `LICENSE`)
- **API guide:** `RadeAPIUse.md`, shipped by upstream.

Originally vendored 2026-07-28 from `drowe67/radae_nopy@dr-radev2` for RFC
`docs/architecture/rade-v2-waveform-design.md` stage 6. **Re-vendored
2026-10-10** (`c8a3dc15`), **2026-12-13** (`79e3374f`) and **2026-12-20**
(`v2.0.0`).

> **The 2026-12-13 re-vendor left this header saying `c8a3dc15` while `COMMIT`
> said `79e3374f`.** The control script compares file *contents* and never reads
> either, so it passed with the header a pin out of date. Anyone diffing against
> the recorded commit would have diffed against the wrong tree. Fixed here, and
> worth remembering: the control proves the vendored content is right, not that
> the prose describing it is.

## The upstream repo moved (2026-07-13)

The C port is now **`freedv/rade_c`** under the FreeDV organisation.
`drowe67/radae_nopy` is dormant — its `dr-radev2` branch is frozen at `5374c520`,
which is exactly what we had vendored, and that commit is also `rade_c`'s history
seed. So the move is continuous: no re-baselining was needed, only a content
refresh. `drowe67/radae`'s README now points at `rade_c` for "deployment and
distribution".

**`c8a3dc15` is the commit FreeDV's own test builds compile** — freedv-backend's
`cmake/BuildRADE.cmake` tracks `rade_c` `main`. Matching it is what makes us
interoperable with the beta freedv-gui 3.0 used by the RADE V2 test campaign.
Model weights are unchanged since 2026-05-02 and were verified byte-identical
across this re-vendor, so interop is preserved at the model level.

### What the v2.0.0 re-vendor brought in (18 upstream commits, 2026-12-20)

`79e3374f` is a direct ancestor of the `v2.0.0` tag -- `compare` reports 18
ahead, 0 behind -- so this was a fast-forward, not a divergent re-base.

- **`struct rade` is now opaque.** `rade_api.h` declares `struct rade;` and no
  longer defines its fields, nor includes `rade_tx.h` / `rade_rx.h` /
  `rade_tx_v2.h` / `rade_rx_v2.h`. Checked before relying on it: nothing in
  `src/`, `tests/` or `tools/` dereferences the context or takes its size, so
  this cost us nothing. A test that reaches into receiver state
  (`tests/rade_phase_renorm_test.cpp`) includes `rade_rx.h` directly and builds
  against the **V1** tree, so it is unaffected.
- **`rade_speech.h`, a public speech API (new in API 2.5).** Speech to features
  and back, plus 16 -> 48 kHz widening, without the caller touching Opus.
  `RADEV2Engine` moved onto it; see below.
- **The public API is otherwise purely additive**: 12 functions added, all in
  `rade_speech.h`, and **nothing removed or re-signatured**.
- **`src/rade.map` and `src/public_headers_check/`**, upstream's export list and
  its compile-test. Neither retires our export delta -- see the delta-set notes.
- **Upstream moved to Opus 1.6.1** and replaced `src/opus-nnet.{c,h}.diff` with
  `cmake/PatchOpus.cmake`. **We followed on 2026-12-22**: the same release, with
  the same SHA-256, vendored in `third_party/opus-rade` because upstream's
  `BuildOpus.cmake` downloads it (local delta 4). It does not change the audio:
  the FARGAN and pitch-estimator data files differ from our old `940d4e5a`
  snapshot only by unused float copies that 1.6.1 dropped (they sat behind
  `DISABLE_DEBUG_FLOAT`, which Opus's CMake build defines). Eight recordings
  decoded to byte-identical features and speech with both versions.
  `PatchOpusForV2.cmake` stays; what it borrowed from upstream is the
  *matching*, a regex over the whole `#define`.
- **`rade_speech.c` needs Opus's `kiss_fft.h` forced in.** 1.6.1's `dnn/freq.h`
  uses `kiss_fft_state`, which only Opus's `kiss_fft.h` declares, and rade_c's
  header of the same name is found first. The top-level `CMakeLists.txt`
  force-includes the right one for that file. No vendored source is changed.
- **Interop is preserved, which is the property this file opens with.**
  freedv-backend's `radev2-dev` pins `v2.0.0` as of `31f8227f`, so we again
  compile what FreeDV's own builds compile.

#### RADEV2Engine moved off Opus's private headers

`lpcnet.h` and `fargan.h` are gone from `RADEV2Engine.cpp`; it uses
`rade_speech.h`. freedv-backend made the same move in `a02ea1bf` ("Use rade_c's
speech API instead of Opus's internals"), so this is the sanctioned path and not
an invention of ours.

Two things about that migration are worth keeping:

- **The FARGAN warm-up was deleted, and it is not a behaviour change.** Our code
  called `fargan_cont()` on two all-zero buffers; `rade_speech_dec_open()` ends
  in `rade_speech_dec_prime()`, which is `fargan_init()` then `fargan_cont()` on
  two all-zero buffers. The sizes were checked in the vendored Opus headers
  rather than assumed to match: `FARGAN_CONT_SAMPLES` is 320 and
  `LPCNET_FRAME_SIZE` 160, `NB_TOTAL_FEATURES` is 36 and our warm-up was 5
  frames, against upstream's `5 * NB_TOTAL_FEATURES`. Same calls, same
  arguments; priming simply moved from the first frame to `open()`.
- **The encoder's `arch` argument changed, and this one IS a real change.** We
  passed `arch=0`, pinning Opus's scalar reference path.
  `rade_speech_enc_frame()` passes what `opus_select_arch()` chose, so feature
  extraction now runs the same SIMD path as upstream and freedv-gui. That is the
  point -- it is what the library is tested with -- but it can move feature
  values in the low bits, so it is recorded here rather than left to be
  discovered.

### What the 2026-10-10 refresh brought in (47 upstream commits, 14 files)

- **Rx input AGC, on by default** (`989770e7`, refined to an IIR power estimate in
  `3ec7453b`). This supersedes our own `src/core/RadeV2RxAgc.h`, which reproduced
  the *memoryless* shape upstream replaced; that header is deleted. Disable with
  `rade_rx_set_agc(r, 0)` — which the Level 1 loopback now does explicitly, so the
  verification report's "no AGC in the path" declaration is enforced rather than
  merely asserted.
- **Tx SSB BPF 300–2700 Hz, on by default**, applied to data and EOO through one
  persistent filter (`d5da802c`). The model was trained under this filter. Opt out
  with the new `RADE_NO_TX_BPF` flag.
- **`timing_adj` was never enabled** in the version we had vendored — dead code
  (`f1d3a684`, upstream issue #15). It is now on, which is also the fix for
  upstream #8 (loss varying with where sync lands in the frame).
- **`limit_pitch` clamp** added to the V2 decoder feature path (`00d03329`, #16).
- **BPF and V1 rx phase renormalisation** (`5cb24369`, `a2d77e85`, #14) — the
  long-run magnitude drift that made SNR read −18…−20 dB while still in sync.
  This tree gets the fix for free; `third_party/radae` (V1) needs it applied
  separately.
- **`rade_get_stats()`** — per-step sync/timing/frequency-offset/**AGC gain**/SNR.
- **`RADE_INT16_SCALE`**, and EOO comments corrected: `rade_tx_eoo()` and
  `rade_n_tx_eoo_out()` are documented "V1 and V2" (they always worked for V2 —
  our own reading of `rade_api.c` had established that before upstream fixed the
  comment).

The API delta is **purely additive**: nothing removed, no signature changed, and
no source files added or removed (64 at both commits). Our `RADE_V2_SOURCES` list
in the top-level `CMakeLists.txt` therefore needed no edit — **the risk in this
refresh is entirely behavioural, which is the kind that does not fail to compile.**

## Why this is a SEPARATE tree from `third_party/radae`

`third_party/radae` holds RADE **V1** and is a shipped, working codec. It was
**not** replaced, for a reason that was checked rather than assumed:
`dr-radev2` does not contain the files V1's callsign feature depends on.

    rade_text.c / rade_text.h      absent upstream
    ldpc_codes.*, gp_interleaver.*, mpdecode_core.*, HRA_56_56.*   absent upstream

`RADEEngine` decodes the far-end callsign through
`rade_text_set_rx_callback()` (`src/core/RADEEngine.cpp:129`), which is part of
that subsystem. A straight re-vendor would have deleted it and broken
OTA-confirmed V1 behaviour with no compile error at the call site until link
time — and the RFC's own principle is that **V1 is never touched**; it is
removed later as a clean subtraction, not as a side effect of adding V2.

Upstream also dropped two public functions this project had been using the
shape of (`rade_tx_set_eoo_callsign` / `rade_rx_get_eoo_callsign`, upstream
commit `e57958f`) — in V2 the aux text channel is inline BPSK via
`rade_tx_set_data_symbol()` / `rade_rx_get_data_symbol()` instead.

### Re-checked at v2.0.0: `rade_c` still has NO `rade_text` implementation

v2.0.0's `src/` gained `rade_v1_text_test.c` and `rade_v2_text_test.c`, which
look as though the text channel had moved into `rade_c`. **It has not.** Both
files include only `rade_api.h` (V1's also `rade_dsp.h` / `rade_ofdm.h`), and
`rade_v2_text_test.c` exercises `rade_tx_set_data_symbol()` /
`rade_rx_get_data_symbol()` with a throwaway inline framer -- a cycling
+/-1 BPSK stream and a sliding-window search. There is no `rade_text.c` or
`rade_text.h` anywhere in the tree. Those tests cover the raw symbol
*transport*; they are not a framer.

So `third_party/radae_v2_text` (freedv/freedv-backend) is still required: it is
what turns the raw symbol stream into callsign text (LDPC + CRC). Its pin was
**not** refreshed in this re-vendor, on purpose -- the tree includes no `rade_c`
header at all, so the opaque-struct change cannot reach it, and bundling an
unrelated 20-commit third-party bump into a codec re-vendor would make both
harder to audit. A refresh is worth doing separately: `baaf792c` is a real fix
("fix raw BER reference; correct confirm latency").

#### The V1/V2 symbol clash, measured

Six `rade_text_*` symbols are defined by **both** `third_party/radae/src/rade_text.c`
(V1, C) and `third_party/radae_v2_text/pipeline/rade_text.cpp` (V2, C++ but
`extern "C"`, so unmangled and genuinely colliding):

    rade_text_create            rade_text_destroy
    rade_text_enable_stats_output   rade_text_generate_tx_string
    rade_text_ldpc_decode       rade_text_set_rx_callback

Beyond those the two APIs diverge rather than overlap: V1 has `rade_text_rx`,
V2 has `rade_text_rx_symbol` / `rade_text_rx_reset` / `rade_text_tx_next_symbol`.
So this is not one library in two versions that could be de-duplicated by
picking the newer -- it is two different framers with six names in common. Any
build that wants V1 and V2 at once has to rename or namespace one side.

## The two trees cannot be linked together

Both define `rade_open`, `rade_tx`, `rade_rx`, … so linking both into one
binary is a duplicate-symbol error. They are therefore **mutually exclusive at
link time**: `ENABLE_RADE_V2=ON` builds this tree instead of V1's. That is
acceptable on the development branch and disappears when V1 is deleted.

## Local deltas from upstream

Kept deliberately minimal. Anything here must be re-applied on the next
re-vendor.

> **The set below was MEASURED, not recalled.** Reproduce it with:
>
> ```
> python -I scripts/setup/rade-v2-vendor-delta.py \
>     third_party/radae_v2 <extracted rade_c tarball>
> ```
>
> Run it twice on a re-vendor: against the OLD pin, which gives your true local
> deltas, and against the NEW pin, which should equal that set once the
> re-vendor is complete. It is the only thing that proves a delta was not
> silently dropped, because a dropped delta is invisible -- the build still
> succeeds and the tests still pass.
>
> **At `c8a3dc15` (measured 2026-10-10, re-derived 2026-12-13 by the script
> above, identical both times): `src/` 10 deleted, 0 added, exactly 1 modified
> (`rade_api.h`).**
>
> The `rade_api.h` delta does **not** textually collide with upstream's changes
> -- ours sits at lines ~39-67, and the only hunk between `c8a3dc15` and
> `79e3374f` is `@@ -171,13 +171,30 @@` -- so re-applying it stays mechanical
> rather than a merge.
>
> ### The 2026-10-10 control was `src/`-only, and that hid two deltas
>
> The re-derivation found `cmake/` carries **1 deleted + 1 added** that the
> recorded control never covered: `toolchain-mingw64.cmake` dropped (MinGW
> retired 2026-10-17) and `PatchOpusForV2.cmake` added (the second Opus patch,
> see below). Neither was at risk of being lost, but neither was under control
> either. The script now checks `src/`, `cmake/` and the three verbatim root
> files (`LICENSE`, `RadeAPIUse.md`, `CMakeLists.upstream.txt`).
>
> ### Measured at `v2.0.0` (`9d7a950d`), 2026-12-20 -- CURRENT
>
> | scope | deleted | added | modified |
> |---|---|---|---|
> | `src/` | **16** | 0 | **2** (`rade_api.h`, `rade_speech.h`) |
> | `cmake/` | 1 | 1 | 0 |
> | root files | 0 | 0 | 0 |
>
> Both legs were run: against `79e3374f` before the copy, reproducing the
> recorded set below exactly, and against `9d7a950d` after it, giving the table
> above. **`added` is 0, which is the load-bearing number** -- upstream deleted
> `src/opus-nnet.c.diff` and `src/opus-nnet.h.diff` at v2.0.0, and had the
> re-vendor merely copied files over the top, our stale copies would have become
> a silent local ADDED delta. The script that does the copy removes anything
> upstream no longer ships, for exactly that reason.
>
> **`src/` 12 -> 16:** upstream added `rade_speech_test.c` and the
> `public_headers_check/` directory (3 files), both test infrastructure, both
> dropped with the other test programs.
>
> **`src/` modified 1 -> 2: the export delta now applies to TWO headers.**
> v2.0.0 splits the public API into `rade_api.h` and the new `rade_speech.h`,
> and `rade_speech.h` carries a byte-identical copy of the same unconditional
> `_WIN32` block. Re-applying the delta to `rade_api.h` alone would have left
> every `rade_speech_*` symbol declared `__declspec(dllimport) __stdcall` --
> which does not fail until the MSVC link step.
>
> ### Normalise line endings on the way in -- the control cannot see them
>
> Upstream ships `src/rade_ofdm.c` and `src/rade_ofdm.h` with **CRLF**; every
> other file in the tarball is LF, and this tree is committed as LF with
> `core.autocrlf=false`. Copying the tarball verbatim therefore produced a
> 1142-line diff on `rade_ofdm.c` and a 328-line diff on `rade_ofdm.h` -- which
> is 571 x 2 and 164 x 2, every line of both files -- while upstream had not
> changed either one byte between `79e3374f` and `v2.0.0`.
>
> **The delta script cannot catch this.** It compares CRLF-normalised content on
> purpose, so a file that differs only in line endings reads as identical. The
> control stayed green while the commit grew 1470 lines of pure churn that would
> have buried the real changes in review. Convert CRLF to LF on every copied
> text file, then confirm with `git diff --stat` that only files upstream
> actually changed appear.
>
> ### The export delta was evaluated for retirement at v2.0.0, and KEPT
>
> v2.0.0 adds `src/rade.map`, which looks like it might make the delta
> unnecessary. It does not. `rade.map` is a GNU ld version script, applied only
> on the `elseif(NOT WIN32)` branch of upstream's `src/CMakeLists.txt`; its own
> comment there reads *"Windows needs nothing here"*. It controls which symbols
> leave a shared object on ELF. It says nothing about `dllimport`, nothing about
> the calling convention, and nothing about a static link, which is what
> AetherSDR does. The delta stays, and now applies twice. Recorded here because
> the next person to see `rade.map` will have the same idea.
>
> ### Superseded: expected set at `79e3374f`
>
> `79e3374f` is `main` as of 2026-11-30 and is **what freedv-backend pins**
> (`cmake/BuildRADE.cmake`, `RADE_C_GIT_TAG`, its CI green 2026-12-03), so
> moving there preserves the interop property this file opens with.
>
> | scope | deleted | added | modified |
> |---|---|---|---|
> | `src/` | **12** | 0 | 1 (`rade_api.h`) |
> | `cmake/` | 1 | 1 | 0 |
> | root files | 0 | 0 | 0 |
>
> `src/` goes from 10 to 12 because PR #37 renamed the two demo programs we
> vendor but never compile -- `radae_rx.c`/`radae_tx.c` became
> `rade_rx_iq.c`/`rade_tx_iq.c` -- and they should be dropped with the rest of
> the tool programs rather than carried under new names. `RADE_SOURCES` in the
> top-level `CMakeLists.txt` is enumerated by hand and has never included them.
>
> Upstream also added a `test/` directory (11 files) at `79e3374f`. It is **not
> vendored**: the ctests need a `radae` Python checkout pinned at `RADAE_REF`.
>
> Note `src/CMakeLists.txt` is vendored but **never used** -- we do not
> `add_subdirectory()` it, exactly as with `CMakeLists.upstream.txt`. It will
> show as MODIFIED against any newer upstream and that is expected drift, not a
> local delta.

1. **Upstream test/tool programs removed** — not built by AetherSDR:
   `rade_ber_test.c`, `rade_bpf_test.c`, `rade_dec_v2_test.c`,
   `rade_enc_v2_test.c`, `rade_v1_text_test.c`, `rade_v2_text_test.c`,
   `rade_tx_wav.c`, `rade_rx_wav.c`, `real2iq.c`, `lpcnet_demo.c`.
   (V1's vendoring does not build `lpcnet_demo.c` either.)
   At `79e3374f` this list gains `rade_rx_iq.c` and `rade_tx_iq.c` — PR #37's
   renames of `radae_rx.c`/`radae_tx.c`, which we currently vendor and never
   compile — for 12 in total.
2. **Upstream `CMakeLists.txt` kept as `CMakeLists.upstream.txt`** — reference
   only; AetherSDR drives the build from its own top-level `CMakeLists.txt`,
   as it does for V1.
3. **`RADE_EXPORT` on Win32** — see below. This one is load-bearing.
4. **Upstream `cmake/BuildOpus.cmake` is NOT used.** It fetches Opus over the
   network at configure time. AetherSDR builds the same release from a vendored
   copy of its tarball
   (`third_party/opus-rade`, via `third_party/radae/cmake/BuildOpus.cmake`) so
   builds stay offline and reproducible. The V2 build reuses that same script —
   Opus is one shared dependency, not one per codec version. Upstream's copy is
   retained here for reference only.
   > The prediction here was that a mismatch would "fail loudly at link time."
   > **That was wrong, and the real failure is worse — see below.**

## RESOLVED: V2 needs a SECOND Opus patch that V1 never did

**Status: FIXED via a post-extract PATCH_COMMAND. `rade_v2_codec_test` now
passes end to end — 226 frames synced, 113 decoded, SNR 24.5 dB on loopback.**

Before the fix, `rade_v2_codec_test` got as far as modulating and then aborted:

```
Fatal (internal) error in .../build_opus/dnn/nnet.c, line 128:
assertion failed: layer->nb_inputs <= MAX_CONV_INPUTS_ALL
```

The cause was not the Opus *version*. AetherSDR's vendored snapshot was then
commit `940d4e5a`, byte-identical to the commit upstream's `BuildOpus.cmake`
pins — that hypothesis was checked and disproved.

The cause was that upstream applied **two** patches to Opus and AetherSDR
applied only one. `third_party/radae/src/` carries `opus-nnet.h.diff`;
`third_party/radae_v2/src/` carries that **and** `opus-nnet.c.diff`, which says
exactly what it is for:

```diff
-#define MAX_CONV_INPUTS_ALL DRED_MAX_CONV_INPUTS
+/* Raised from DRED_MAX_CONV_INPUTS (1536) to support RADE V2 decoder
+   conv layers which need up to 1792 inputs (896 channels * kernel_size 2). */
+#define MAX_CONV_INPUTS_ALL 2048
```

V2's decoder has conv layers wider than V1's, so V1's Opus build was correct
for V1 and is simply too small for V2. This is a genuine new requirement, not
drift.

**Why it presents at runtime rather than at link.** `MAX_CONV_INPUTS_ALL` sizes
a stack buffer and guards it with an assertion; nothing about it is visible to
the linker. A release build with `NDEBUG` would skip the assertion and **write
past the buffer instead** — so this must be fixed, not configured around.

**Fix as applied.** The vendored archive is left as upstream ships it, and the
change is applied **post-extract** through a new `OPUS_EXTRA_PATCH_COMMAND`
hook on `ExternalProject_Add`. The hook is empty by default — an empty
`PATCH_COMMAND` is a no-op — so **the V1 build is unchanged**; only the
`ENABLE_RADE_V2` path sets it, to `cmake/PatchOpusForV2.cmake`.

That script does a guarded string replacement rather than shelling out to
`patch`: upstream's `sh -c "patch ..."` needs a POSIX shell and a `patch`
binary, neither dependable on Windows, and a missing one fails in a way that
looks nothing like its cause. It is idempotent, and it **hard-errors if the
anchor text moves** rather than silently doing nothing — a no-op replace would
leave the build looking healthy right up to the runtime abort.

**TEMPORARY BRIDGE, by design.** The permanent fix is to re-bake the tarball
with both of upstream's nnet patches, which is best done when V1 is removed and
the snapshot has exactly one consumer. Raising the bound is V1-safe — a larger
ceiling changes no V1 behaviour — so one snapshot can then serve everything and
this hook plus `PatchOpusForV2.cmake` can be deleted outright.

### The Win32 export macro

Upstream declares, unconditionally on Win32:

```c
#if _WIN32
#define RADE_EXPORT __declspec(dllexport) __stdcall     // building
#define RADE_EXPORT __declspec(dllimport) __stdcall     // consuming
#endif
```

AetherSDR links RADE **statically**, where both `dllimport` and `__stdcall`
are wrong: the first makes the linker look for a DLL that does not exist, the
second changes the calling convention out from under a static call. V1's
vendored copy already carries the fix, gated on `RADE_BUILD_DLL`, and the same
shape is applied here.

This is the kind of difference that does not show up until the MinGW link step
and reads as a mysterious missing symbol, so it is recorded rather than
rediscovered.

## The sources include `config.h` unconditionally, so Opus's build dir must be on the path

All 16 V2 `rade_c` sources open with a bare `#include "config.h"` — `rade_api.c`,
`rade_tx.c`, `rade_rx.c`, `rade_enc*.c`, `rade_dec*.c`, `rade_sync*.c`,
`rade_speech.c` and the `_v2` variants. **V1's equivalents wrap it in
`#ifdef HAVE_CONFIG_H`**, which nothing in this project defines, so V1 never
asks for the file at all and is immune to everything below.

`BuildOpus.cmake` puts only Opus's **source** directories on the include path,
never its **binary** directory, and the generated `config.h` lives in the binary
directory. So until `807dca465` that include resolved to the first `config.h`
anywhere on the path, which was `third_party/mosquitto/src/config.h`.

Measured, not inferred:

```
ninja -t deps CMakeFiles/aethercore.dir/third_party/radae_v2/src/rade_speech.c.obj
  -> third_party/mosquitto/src/config.h          <-- wrong file
  -> build_opus-prefix/.../celt/cpu_support.h
  (zero hits for build_opus-build, where Opus's real config.h lives)
```

Two silent consequences, both fixed in `807dca465`:

1. **Everything ran scalar.** Without `OPUS_HAVE_RTCD`, `celt/cpu_support.h`
   takes its fallback `static OPUS_INLINE int opus_select_arch(void)
   { return 0; }`, so `tx->arch`, `rx->arch` and `enc->arch` were all 0 — the
   core NN encoder, the core NN decoder and lpcnet feature extraction, on every
   platform. libopus itself was built with full dispatch all along (183 of its
   objects carry `-DOPUS_HAVE_RTCD`, and `nnet_avx2.c` / `nnet_sse4_1.c` are
   compiled), which is why a probe calling `opus_select_arch()` **linked against
   libopus** reported AVX2 and looked like confirmation. It was measuring the
   library's copy, not these call sites.
2. **The build only worked because mosquitto was there.** With
   `ENABLE_MQTT=OFF` or `USE_SYSTEM_LIBMOSQUITTO=ON` nothing supplies a
   `config.h` and `rade_speech.c` fails to compile — MSVC with
   `fatal error C1083: Cannot open include file: 'config.h'`, GCC 16.2 with
   `rade_speech.c:38:10: fatal error: config.h: No such file or directory`.
   Both were measured at `7bcd07d46` with `-DENABLE_MQTT=OFF`: MSVC as a
   single-file compile, GCC as a full CMake configuration.

### How to check it, and what does *not* check it

The discriminating measurement is the **symbol kind**, because
`opus_select_arch` changes from a locally-defined fallback to an external
reference resolved from libopus. `dumpbin /symbols` on Windows, `nm`
elsewhere. **Print the lines — do not count matches**, and expect a different
"before" on each toolchain:

| | before the fix | after the fix |
|---|---|---|
| MSVC 2022, `dumpbin /symbols` | `SECT4 ... Static` | `UNDEF ... External` |
| GCC 16.2, `nm -C` | *no symbol at all* | `U opus_select_arch` |

On MSVC the local `return 0` copy survives as a static definition and both
states produce exactly one match for the name, so a count shows no difference
and reads as "the fix did nothing". On GCC the count does differ — 0 against
1 — but it reads the wrong way round, as a *missing* symbol rather than a
constant that was folded in. GCC at `-O2` inlines the fallback and leaves
nothing behind; MSVC keeps the local definition. **Neither "one match" nor "no
match" is the pass condition**, and a check written against one toolchain's
before-state will mis-read the other's.

**The portable question is whether an undefined external reference is
present.** Before the fix there is none — the fallback is either defined
locally (MSVC) or gone entirely (GCC). After the fix there is one, on both
toolchains. That is the only form of the question that travels.

Do not infer the inlining from the absent symbol either; that is the same
mistake one layer down. Preprocess the control's exact compile command
(`-E -dD`) and look for the definition. On GCC 16.2 at `7bcd07d46` that prints
`static inline int opus_select_arch(void) { return 0; }` together with
`enc->arch = opus_select_arch();`, in a translation unit carrying no
`OPUS_HAVE_RTCD` and no `OPUS_X86_*` define — which is the actual evidence that
the arch was a compile-time zero rather than an unresolved call.

**The loopback figure does not discriminate and must not be cited here.** It
reads `225 synced, 113 decoded, SNR 24.3 dB` both before and after. Two integer
counts and an SNR rounded to a tenth of a dB cannot resolve low-order numeric
differences in a neural decoder. An expectation that it would move was written
down, and it was wrong.

**Test wall time does not corroborate either, and the attempt is recorded here
so that nobody repeats it.** A post-fix run initially showed codec 0.88s to
0.17s and seam 3.32s to 0.86s in one build directory, which was read as a SIMD
effect and written down as confirmation. It is not. Re-measured immediately
afterwards, three consecutive runs in each of two build directories -- both
carrying the defines, both with `opus_select_arch` resolving externally -- gave
the same times:

```
AetherBuild-MSVC-radev2      codec 0.67 / 0.70 / 0.66   seam 3.04 / 2.99 / 2.98
AetherBuild-MSVC-rv2timing   codec 0.68 / 0.71 / 0.65   seam 3.20 / 3.08 / 3.11
```

The fast figures did not reproduce. The two directories differ only in
`ENABLE_RADE_V2_TAP*`, which writes WAV files and would make the tapped build
*slower*, so that does not explain them either; the cause was never identified.
ctest wall time here is dominated by process start, Qt DLL loading and paging in
62 MB of weight arrays, and is not a usable signal for this change in either
direction. Use the symbol kind.

### Verified on both toolchains, with controls

The fix was measured on Windows at `807dca465` and re-measured end to end on
Linux at `c001e675e`, each time against a `7bcd07d46` control built with the
same flags. Both runs agree.

| | MSVC 2022 / Windows | GCC 16.2 / Debian 13 |
|---|---|---|
| `config.h` resolved, control | `third_party/mosquitto/src/config.h` | `third_party/mosquitto/src/config.h` |
| `config.h` resolved, fixed | `build_opus-build/config.h` + `celt/x86/x86cpu.h` | `build_opus-build/config.h` + `celt/x86/x86cpu.h` |
| `opus_select_arch`, control | `SECT4 ... Static` | *absent (inlined)* |
| `opus_select_arch`, fixed | `UNDEF ... External` | `U opus_select_arch` |
| `ENABLE_MQTT=OFF`, control | `C1083` | `fatal error: config.h` |
| `ENABLE_MQTT=OFF`, fixed | builds, codec test 6/6 | builds, codec test 6/6 |
| Drift guard | silent | silent |
| Tests | 5 V2 tests + boundary test pass | 18/18 pass |

`ninja -t deps` reports no mosquitto line on any of `rade_tx`, `rade_rx` or
`rade_speech` after the fix, on either toolchain.

**The drift guard's silence was made checkable before it was trusted.** A silent
guard is ambiguous on its own, because `file(STRINGS ... REGEX)` returning
nothing matches neither the `=ON$` nor the `=OFF$` branch — so "no warning"
could mean agreement or could mean the cache entry is absent and the comparison
never ran. The Linux run therefore printed the entries rather than relying on
the silence: all four of `OPUS_X86_MAY_HAVE_{SSE,SSE2,SSE4_1,AVX2}` were present
and `ON`, so the guard did compare all four and its silence is a real agree.
If you re-run this, print the cache entries. An absent `RADE V2:` line proves
nothing by itself.

**What is still inference.** A standalone probe linked against this machine's
`libopus.a` returns 4 (the AVX2 tier), so the three RADE call sites should now
select 4 — but the call sites themselves were not instrumented, so that last
step is reasoning, not measurement. It is the same shape as the pre-fix probe
that reported AVX2 and was measuring the library's own copy. Whether FARGAN
picks up SIMD through `fargan_init()` inside libopus was not checked separately
on either platform.

Measurement timings are deliberately absent; see the wall-time retraction above.
The Linux run reported none for that reason.

### ARM compiles these sources scalar, and that is unmeasured

The macro list is filled only for x86 processors, so **arm64 and aarch64 get no
dispatch macros and still take the `return 0` fallback.** Apple Silicon and
Linux aarch64 therefore run the RADE sources on Opus's scalar reference kernels.
This is unchanged from before the fix rather than a regression, but it is also
unimproved and has never been measured on an ARM target.

Doing it properly needs more than a pattern swap. `cpu_support.h` takes the ARM
branch on `defined(OPUS_HAVE_RTCD) && (defined(OPUS_ARM_ASM) ||
defined(OPUS_ARM_MAY_HAVE_NEON_INTR))`, making `NEON_INTR` the load-bearing
flag, while `OPUS_ARM_ASM` is a separate switch with **no `MAY_HAVE`/`PRESUME`
pair at all**. The feature set is `{EDSP, MEDIA, NEON, NEON_INTR, DOTPROD}`,
with `PRESUME` lacking `NEON_INTR`.

The drift guard in `CMakeLists.txt` already reads the ARM names from Opus's
cache, so it will start reporting as soon as an ARM list exists.

### macOS universal is refused, not unimplemented

`ENABLE_RADE_V2` with `BUILD_OSX_UNIVERSAL` now stops at configure with an
explanatory `FATAL_ERROR`. A universal build compiles each source **once** with
two `-arch` flags and **one** include path, while the two per-architecture Opus
builds generate two different `config.h` files with different arch macros. No
single directory serves both, so this needs per-architecture compilation of the
RADE sources rather than a wider include path.

It is unreachable in any supported configuration — `ENABLE_RADE_V2` forces
`ENABLE_RADE=OFF`, `BUILD_OSX_UNIVERSAL` is set only inside the V1 block, and
`macos-dmg.yml` builds each architecture on its own native runner — so only a
hand-passed `-DBUILD_OSX_UNIVERSAL=ON` reaches it. Before the guard existed that
combination configured and built quietly against mosquitto's `config.h` with
`arch = 0`.

## Clean-room note

This is BSD-2 and is **linked**, not read-for-protocol. It is unrelated to the
GPL-3.0 `third_party/smartsdr-dsp` posture described in RFC §11, which remains
read-only protocol authority and is never linked.
