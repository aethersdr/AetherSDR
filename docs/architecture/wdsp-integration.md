# WDSP 2.2.0 integration boundary

**Status:** Foundation implemented; Hermes-Lite 2 backend integration remains a
separate phase. This boundary is engine-only and introduces no radio behavior.

## Decision

AetherSDR uses WDSP as a **whole-channel DSP engine** for raw-IQ radio backends.
It does not select individual WDSP stages and interleave them with
`AudioEngine`. For Hermes-Lite 2, one RX `WdspChannel` will own the complete
IQ-to-audio receive chain; a separate TX `WdspChannel` will later own the
complete audio-to-IQ transmit chain. A spectrum tap may observe the raw IQ, but
must not participate in or mutate the audio DSP chain.

This makes the ownership line testable:

```text
Metis UDP RX -> bounded IQ queue -> HL2 DSP worker -> WDSP RX channel -> PCM outlet
                                      |
                                      +-> read-only FFT/spectrum tap

PCM TX source -> bounded audio queue -> HL2 DSP worker -> WDSP TX channel -> Metis EP2
```

No GUI target, `AudioEngine`, or backend-neutral model may include a WDSP
header. `src/core/dsp/WdspChannel` is the only C++ entry point, and the C API in
`third_party/wdsp/include/aether_wdsp.h` is private to `aethercore`.

## Reproducible source and build

The snapshot is pinned to TAPR/OpenHPSDR-wdsp commit
`92e842f90aa903f56f48a5df9a9375cdb1db7c38`, whose subject is
`Release Version 2.2.0`. `third_party/wdsp/COMMIT` is the machine-readable pin.
The upstream PDF and binary calculus lookup table are not vendored. The latter
is optional in WDSP and its source fallback remains active. SpectralNR embeds
the same release's calculus values in `src/core/Nr2GammaTables.inc`.

`third_party/wdsp/CMakeLists.txt` produces the position-independent static
target `aether::wdsp`. Only `aethercore` links it, privately. WDSP's FFTW and
thread dependencies, source include directory, warning policy, and platform
definitions do not become public AetherSDR usage requirements. On every
platform it force-includes `port/include/wdsp_alloc_guard.h`, which routes
WDSP's aligned allocations through AetherSDR's counted allocator, and it
compiles with the floating-point and aliasing settings upstream requires
(`-fno-strict-aliasing`, or `/fp:precise` on MSVC).

`WdspChannel::create()` refuses to build a channel unless `GetWDSPVersion()`
reports exactly this snapshot's version. A refresh therefore fails loudly at the
first channel open rather than drifting, and updating that constant is part of
the refresh.

Standalone NNR uses the eight-argument `create_nnr` API (2.11 and later): network rate,
transform size, hop and lookahead come from each model's metadata. The port
compiles the private facade together with upstream's NNR declarations so an
incompatible signature fails the build before it can reach `NnrFilter`.

The source snapshot's local changes are documented in
`third_party/wdsp/AETHERSDR-PATCHES.md`; refreshes must either find the
changes upstream or reapply and retest them explicitly.

## Portability layer

WDSP 2.2.0 carries its own platform layer, used unchanged: `wdsp_platform.h`
maps WDSP's Win32 vocabulary (critical sections, semaphores, events, waits,
worker starts, export annotations) to native primitives, and
`wdsp_platform_posix.c` implements it with pthreads on macOS and Linux.

What AetherSDR adds stays under `third_party/wdsp/port/`:

- aligned allocation is routed through one shim on every platform; counters
  make callback allocation and teardown leaks test-visible.
- `wdsp_port.c` compiles the private facade next to upstream's headers, so a
  facade declaration that drifts from the vendored definition fails the build.

The port adds nothing a pinned-snapshot call site does not need.

## Lifetime and real-time contract

`WdspChannel` owns one numeric slot in WDSP's process-global channel table.
Construction acquires a unique slot; destruction closes the channel and returns
the slot. Copy and move are disabled so a slot has exactly one C++ owner.

WDSP setup is serialized because its FFTW planner and channel tables are global.
`OpenChannel`, `CloseChannel`, rate changes, mode changes, and filter changes are
control-thread operations. `processIq` is the only real-time operation:

- input and output buffers have fixed, validated sizes;
- no FFT plan or WDSP object is created or destroyed;
- allocation sequence changes are reported as `AllocationViolation`;
- nonblocking starvation is reported as `Underrun`;
- control/callback overlap is rejected as `Busy`.

The current `reconfigure` API requires the caller to stop the feed. For a live
HL2, do not close and rebuild the active channel on the DSP worker. Prepare a
second `WdspChannel` completely on a control thread, then swap owners at a block
boundary and retire the old instance off the real-time path. This also makes
48/96/192/384 kHz changes bounded and rollback-safe.

## HL2 staging and safety

Phase 1 is one receiver and no transmission:

1. packet parsing and loss accounting feed a bounded SPSC IQ queue;
2. a fixed-block DSP worker owns one preplanned RX `WdspChannel`;
3. queue starvation inserts a timestamped zero-IQ gap and increments an
   underrun counter rather than blocking the UDP thread;
4. demodulated PCM and spectrum frames leave through backend-owned outlets;
5. `canTransmit` remains false and no MOX-bearing packet is generated.

Phase 2 adds a distinct TX channel only after live RX is stable. TX construction
does not imply authorization to key: the operator-intent/arbiter gate must pass
before the backend sets MOX or emits a nonzero TX IQ sample. Teardown clears MOX
first, stops EP2 production second, then destroys the TX channel.

## Verification and future performance matrix

`wdsp_channel_test` currently covers:

- reproducible RX complex-tone to audio and TX audio-tone to IQ vectors;
- allocation-free processing;
- explicit nonblocking underruns;
- rate/block reconfiguration outside the callback;
- unique concurrent channel IDs and leak-free repeated teardown.

Captured Metis frames and packet-gap fixtures belong in the future HL2 backend
test, not in this generic WDSP test.

Performance work starts only after the live RX path is correct. Record p50/p95/
p99 block time, CPU, peak resident memory, underruns, and queue high-water mark
for 1, 2, 4, and the supported maximum receiver count at 48/96/192/384 kHz on
macOS ARM, Windows x64, and Linux x64. A run passes only when p99 remains below
the block deadline with zero steady-state allocations and zero underruns after
warm-up.
