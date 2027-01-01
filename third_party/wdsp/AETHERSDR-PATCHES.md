# AetherSDR patches to WDSP 2.2.0

The source snapshot is pinned to TAPR/OpenHPSDR-wdsp commit
`92e842f90aa903f56f48a5df9a9375cdb1db7c38` (`Release Version 2.2.0`).
`upstream/` holds that release's `Source/*.[ch]` and `Source/win/fftw3.h`,
normalized to LF, with the local changes below. Every other file is byte-identical
to the release; "Verifying the snapshot" at the end lists the files that differ.

Patch numbers are stable. Code comments and tests cite them, so a retired patch
keeps its heading and a new patch takes the next free number. Most edited sites
carry an `// AetherSDR patch N` comment, so `grep -rn "AetherSDR patch"
third_party/wdsp/upstream/` finds them. The exceptions are named in each entry.

Statements about locking and atomics below refer to 2.2.0's own platform layer
(`upstream/wdsp_platform.h`, `upstream/wdsp_platform_posix.c`): a
`CRITICAL_SECTION` is a recursive mutex, and the `Interlocked*` operations are
sequentially consistent `__atomic` built-ins. `InterlockedAnd(&x, ~0L)` is the
atomic-load idiom used throughout.

## Patch 1 — retired in 2.2.0

`destroy_notchdb()` (`nbp.c`) now frees the `notchdb` object after its members.

## Patch 2 — retired in 2.2.0

`destroy_nurbs()` (`nurbs.c`) now frees the `nurbs` object after its members.

## Patch 3 — retired since 2.11

`SetRXAFMNCde()` (`fmd.c`) and `SetTXAFMEmphNC()` (`emph.c`) keep the pointer
`build_fcimp()` returns (TAPR/OpenHPSDR-wdsp#2).

## Patch 4 — retired in 2.2.0

`pre_main_destroy()` (`channel.c`) waits up to 1 s on the worker's own
`Evt_MainExited`, which `wdspmain()` (`main.c`) sets as its last act, and
re-posts `Sem_BuffReady` on every pass so a token drained by a flush cannot
strand the worker. `start_thread()` sets that event itself when `_beginthread()`
fails. The per-channel `main_alive` flag records whether the worker is running.

## Patch 5 — standalone Neural Noise Reduction control surface

Files: `upstream/nnr.c`, `upstream/nnr.h`.

AetherSDR runs NNR outside any RXA channel (`NnrFilter`), the way
`create_anbEXT()`/`xanbEXT()` already run the impulse blanker standalone.
`create_nnr()`, `xnnr()` and `destroy_nnr()` touch neither `ch[]` nor `rxa[]`,
but every NNR setting is reachable only as a `SetRXANNR*` property that indexes
`rxa[channel]`, and `nnr->nets[]` and the `NNR_ALL_MODELS` macro are private to
`nnr.c`.

The patch:

- adds `setRun_nnr`, `setPosition_nnr`, `setCmode_nnr`, `setMaskFloor_nnr`,
  `setTestMode_nnr`, `setAlpha_nnr`, `setAlphaKnee_nnr`, `setTau_nnr`,
  `setMaxGain_nnr` and `setSmooth_nnr`. Each is the body of its RXA property
  without `unit_open()` and the `csDSP` section: the same finite-value checks,
  the same mask-floor clamp, and the same `has_*` records that `calc_nnr()`
  re-applies to every model it loads, so a setting survives
  `setSize_nnr()`/`setSamplerate_nnr()`;
- removes `static` from upstream's `setModel_nnr()` and `getModel_nnr()`, so the
  host can select among the slots (2.2.0 has eight, `NNET_NSLOTS`, of which
  0 to 3 carry built-in models) and read back which one loaded;
- declares all twelve in `nnr.h`.

Locking is the caller's, because a standalone block has no channel whose
critical section to take; `NnrFilter` serializes its calls. Every RXA property
is unchanged. The `nnr.h` declarations carry no `AetherSDR patch` marker; the
block comment in `nnr.c` names the patch.

Covered by `nnr_filter_test` (real audio through `NnrFilter`, including the
model selector and the strength control that drives `setMaskFloor_nnr`) and
`nnr_controls_test`.

Drop any function a future release provides itself, and restore `static` if
upstream exports an equivalent model selector.

## Patch 6 — retired since 2.11

`setAlpha_nnet()` and `setKnee_nnet()` check `n->df` themselves
(TAPR/OpenHPSDR-wdsp#4).

## Patch 7 — a start ends and flushes a turn-off the host has not clocked out

Files: `upstream/channel.c`.

`SetChannelState()` case 1 calls a new `end_pending_turnoff()` before
upstream's `wait_turnoff()`. Only while `iob.pc->slew.downflag` is still set,
and under `csDSP` then `csEXCH` (the locks `flushChannel()` takes, in its
order), it clears `exchange`, flushes the rings (`flush_iobuffs()`, which also
resets the slews), sets `exec_bypass`, flushes the DSP chain (`flush_main()`)
and clears `ch[].flushflag`. That is the flush 2.2.0's timeout does, done at
once on the calling thread.

A stop (case 0) sets `downflag` and `flushflag`. The down-ramp advances only
when the host clocks `fexchange*`, and only its completion releases `Sem_Flush`
to the `flushChannel` thread, which is what clears `flushflag`. `WdspChannel`
stops with `dmode 0` and refuses `processIq()` for the length of each control
operation, so a start inside the same operation always finds the ramp pending.
Upstream's `wait_turnoff()` then waits 100 ms for a `flushflag` nothing can
clear, and force-completes the ramp and flushes at the timeout. Ending it here
instead is safe: nothing released `Sem_Flush` for a ramp that did not complete,
so the flush thread is idle and clearing `flushflag` strands no thread.
Flushing, rather than only resetting the ramp, keeps what 2.2.0 fixed over
2.1.1 (Appendix G §16.1.4): no audio from before the stop plays after the start.

The contract: no `fexchange*` call may be in progress or start during the call.
`flush_iobuffs()` recreates `Sem_OutReady`, and in blocking mode a concurrent
`fexchange*` waiting on it hangs. TAPR/OpenHPSDR-wdsp #14 measured that hang
for the same flush with a second thread clocking. `WdspChannel` meets the
contract with its control fence: `beginControlOperation()` refuses while a
`processIq()` is in flight, `processIq()` returns Busy while a control
operation holds the fence, and `WdspChannel` is the only caller of
`SetChannelState()`.

Where AetherSDR reaches it: `WdspChannel::setFilterTaps()` on a running receive
channel stops, calls `RXASetNC()` and starts again. `Hl2RxDsp::applyFilterTaps()`
does that on a mode change between CW and a voice mode and, in CW, when the
filter width crosses 100 Hz or the first notch is added or the last removed.
`reconfigure()` of a stopped channel reaches it too, but has no caller in the
backends. Receive channels are otherwise stopped only ahead of a destroy or a
swap, and the HL2 receive mute feeds zeros rather than stopping. The HL2
transmit channel is never stopped with `SetChannelState()`: unkey calls
`DiscardTXAChannelData()` (patch 11), which flushes without setting `downflag`.

`wdsp_channel_restart_remnant_test` feeds a tone, makes the transition, then
feeds silence (blocking output, 256-sample blocks). With no transition the
channel's own tail is audible for 11 blocks. After a `setFilterTaps()` edit and
after `setRunning(false)` then `setRunning(true)` on either direction, nothing
plays. With the ramp only reset (no flush), the edit played 3 blocks of the
audio received before it and the stop/start an 11-block remnant, each first
block at full level, and those rows fail.

Covered by `wdsp_channel_test`'s `runRestartDuringRampTest` (restarts inside and
past the three-block ramp, then requires audio). It also requires a restart
with the down-ramp still pending to take less than 50 ms, best of three trials,
and to allocate nothing. Without this patch 2.2.0 recovers only after
`wait_turnoff()`'s 100 ms timeout, and that check fails (measured 101 ms).

Reported upstream as TAPR/OpenHPSDR-wdsp #14, which asks for the same flush as
an opt-in `dmode = 2`, so that the manual's §3.2 Example 3 keeps its meaning.
Drop this if upstream's case 1 ends a pending ramp without the timeout, or if
`dmode = 2` lands: `WdspChannel` would then pass it on its starts.

## Patch 8 — a start waits out a flush a completed ramp requested

Files: `upstream/channel.c` (the case 1 comment and call order only).

2.2.0's case 1 already calls `wait_turnoff()`, which waits on `Evt_Flushed` for
`flushChannel` to finish a flush that a completed ramp released. That is the
wait this patch used to add. What remains local is the order: patch 7 runs
first, so by the time `wait_turnoff()` runs, `flushflag` set means a ramp that
has completed and whose flush needs only the flush thread. The wait therefore
ends on its own and never reaches its 100 ms timeout. Without that wait, the
flush thread could set `exec_bypass` after case 1 cleared it, and a channel
whose `state` reads 1 would produce nothing (and in blocking mode park the host
in `fexchange2`).

There is no line that belongs to this patch alone; the shared comment in case 1
names patches 7 and 8. Covered by `runRestartDuringRampTest`'s rows at and past
ramp completion.

Retire the number when patch 7 is dropped.

## Patch 9 — retired in 2.2.0

`pre_main_destroy()` (`channel.c`) now stops the `flushChannel` thread before
`destroy_main()`: when `flush_running` is set it sets `flush_bypass`, releases
`Sem_Flush` and waits on `Evt_FlushExited`, so no flush walks the RXA/TXA chain
while it is destroyed.

## Patch 10 — the minimum-phase workspace is not built at plan time

Files: `upstream/firmin.c`.

`plan_fircore()` sets `a->pminphase = 0` instead of calling
`create_minphase()`. A new `ensure_minphase()` builds the workspace on demand
at the core's current `nc`/`pfactor`, `calc_fircore()` calls it in its `if
(a->mp)` branch, and `deplan_fircore()` frees the workspace only if one exists.
`setMp_fircore()` can therefore still turn minimum phase on at any time.
Patch 14 frees the workspace after each design, so between them no core holds
one outside `calc_fircore()`.

Why: upstream builds the workspace for every fircore, but only the `mp` branch
of `calc_fircore()` reads it. `create_minphase()` (`fir.c`) allocates seven
buffers of `nc * pfactor` elements (104 bytes per element) and four FFTW plans.
An RX channel builds 13 fircores, all but the equalizer `eqp` at `mp == 0`
unless the owner selects minimum phase. Counted on 2.10 at
`Hl2RxDsp::kRxFilterTaps` = 8192, the unused workspaces held about 67 MB per RX
channel, and every backend that opens a `WdspChannel` paid it.

`ensure_minphase()` can plan FFTW transforms from a control call. 2.2.0's
`wdsp_plan_dft_1d()` serializes WDSP's own planning under its internal planner
lock. `WdspChannel` still makes every call that reaches `calc_fircore()` under
`g_setupMutex`, which also excludes FFTW planning by host code outside WDSP.

The sites are marked `// AetherSDR` (some without a number, some as patches 10
and 14). Covered by `wdsp_channel_test`'s `runMinimumPhaseWorkspaceTest`, which
counts the allocations each open makes at linear and minimum phase and fails
with this patch reverted, and by `wdsp_minphase_workspace_test`.

Drop this if upstream stops building the workspace for cores that never design
at minimum phase.

## Patch 11 — explicit transmit-buffer discard (#5747)

Files: `upstream/channel.c`.

`DiscardTXAChannelData(channel)`, declared only in the host-facing
`include/aether_wdsp.h`, serves a host that stops clocking audio on unkey.
`SetChannelState(ch, 0, 0)` cannot flush such a channel at the unkey: its
down-ramp needs further `fexchange*` calls, and only the next start flushes it
(patch 7). The discard empties the channel at the unkey itself.

It takes `csDSP` then `csEXCH`, as `flushChannel()` does, clears `exchange`,
sets `exec_bypass`, sets `state` to 0, flushes the rings (`flush_iobuffs()`)
and the TX chain (`flush_main()`), and leaves the channel stopped with plans and
configuration kept. It refuses an RX channel and a channel whose `flushflag` is
already set, because that flush thread would race a later restart. It returns 1
when it discarded and 0 when it refused. The caller excludes concurrent
exchange and control calls. `flush_iobuffs()` recreates `Sem_OutReady`, so this
is not an allocation-free audio-path call; it adds no lock, thread, sleep or
FFTW planning.

Covered by `hl2_txdsp_test` (every post-reset sample after immediate and 500 ms
restarts, repeated reset, tone recovery) and `wdsp_channel_test` (stopped state,
repeatable discard, RX and pending-flush refusal, leaks).

Keep this unless upstream supplies a synchronous discard with the same locking
and refusal contract.

## Patch 12 — `create_minphase()` plans with `FFTW_ESTIMATE` (#5498)

Files: `upstream/fir.c`.

`create_minphase()` plans its four transforms with `FFTW_ESTIMATE` (plus
`FFTW_UNALIGNED`, patch 14) instead of `FFTW_PATIENT`, through upstream's
`wdsp_plan_dft_1d()`. Those plans run only in `mp_imp_exec()`, once per filter
design, never per sample, so a measured plan buys nothing, and measuring one is
expensive: `nc * pfactor` is 131072 points for the bandpass cores at 8192 taps.

Measured on 2.10, x86_64, empty wisdom cache: one 8192-tap RX
`WdspChannel::create()` took 36.4 s linear and 103.9 s minimum phase, and a cold
`setMinimumPhase(true)` took 69.3 s; with this patch, 10.9 s, 10.9 s and 27 ms.
The designed taps differ from a measured plan's at rounding level only.

Keep this unless upstream stops planning these transforms with a measuring flag.

## Patch 13 — retired in 2.2.0

`dexchange()` (`iobuffs.c`) copies its input slot out of `r1` before it
releases `Sem_OutReady`, so a host released by that semaphore can no longer
overwrite the slot the worker is still reading. The test-only pause that pinned
this ordering (`wdspPortHandoffPauseForTest()`) remains, under patch 20.

## Patch 14 — the minimum-phase design workspace is freed after each design (#5954)

Files: `upstream/firmin.c`, `upstream/fir.c`.

`calc_fircore()` calls `destroy_minphase()` straight after `mp_imp_exec()` has
used the workspace, and `ensure_minphase()` (patch 10) rebuilds it for the next
design. In `fir.c`, `create_minphase()`'s four plans add `FFTW_UNALIGNED` to
patch 12's `FFTW_ESTIMATE`.

Why: the HL2 runs its bandpass cores at minimum phase in every mode but CW, and
upstream holds the workspace for the life of the core: six cores, three of them
at 131072 points, for every non-CW HL2 receiver. Measured on an earlier release
for one 8192-tap RX channel, heap in use fell from 86.7 MB to 31.3 MB at minimum
phase (37.8 MB to 31.3 MB linear, since `eqp` releases its workspace too). The
cost is a rebuild on every design, about +5 ms per passband change at 8192 taps,
on the control path. Tuning can pay it: `setShift()` and
`setNotchTuneFrequency()` reach `calc_nbp_lightweight()`, which redesigns the
mask when a notch is or was in the passband.

`FFTW_UNALIGNED` because `FFTW_ESTIMATE` still uses matching wisdom: re-planning
on every design let an aligned request pick up wisdom another plan had recorded
in between, so two identical channels designed the same filter with different
FFT algorithms and differed at rounding level. No other plan in the process is
unaligned, so these plans never match the DSP plans' wisdom.

Every caller of `calc_fircore()` is a control function (`Set*`/`RXA*Set*`, the
notch-database edits in `nbp.c`, `RXAbpsnbaCheck`), none reached from the
per-block exchange.

Covered by `wdsp_minphase_workspace_test`: a minimum-phase channel must hold the
same live WDSP allocations as a linear one after opening, after a filter change
and after twenty more; tuning through an active notch must build and release
scratch; teardown must return the counter to its start. Removing the free fails
it.

Keep this unless upstream stops holding the workspace between designs.

## Patch 15 — a non-blocking host can ask whether an output block is ready

Files: `upstream/iobuffs.c`, `upstream/iobuffs.h`.

`GetChannelOutputReady(channel)` returns 1 when `r2_havesamps >= out_size`,
that is, when the next `fexchange*` finds a whole output block. It reads under
`r2_ControlSection`, the lock `fexchange*` takes for the same count, and
returns 0 for a closed channel. It is also declared in `include/aether_wdsp.h`.

Why: every production channel here is opened with `bfo = 0`, so a host cannot
wait inside `fexchange*`. `Hl2TxDsp` receives capture audio in the backend's
delivery quantum; Qt's macOS `QAudioSource` delivers 1024 frames whatever the
rate, which at 24 kHz (a Bluetooth headset) is two TXA blocks. Exchanged
back-to-back, the second underruns, and from then on the two-slot output ring is
read out of step with the worker: on the simulator, a phase splice at every
block boundary. A time-based spacing failed under load; the worker's own count
is the only reliable signal. 2.2.0's `dexchange()` already copies into `r2`
before it counts, so "ready" means the block is in the ring.

`Hl2TxDsp` and `Hl2RxDsp::processIqBlock` call it through
`WdspChannel::outputReady()`. Covered by `hl2_txdsp_capture_burst_test` (a
24 kHz capture delivered as Qt delivers it: zero faults and a phase-continuous
tone) and `hl2_rx_output_ready_test` (with the worker held, a burst waits
instead of underrunning, and no block repeats).

Keep this unless upstream adds an equivalent query.

## Patch 16 — retired in 2.2.0

`SetTXABandpassFreqs()` (`TXA.c`) holds `ch[].csDSP` around
`TXASetupBPFilters()`, so a filter change during transmit can no longer pass a
block with the post-compressor bandpass bypassed.

## Patch 17 — retired in 2.2.0

The analyzer (`analyzer.c`) runs each frame's FFTs and `stitch()` in its
dispatcher thread, with `IQout_index` advanced under `BufferControlSection` and
`end_dispatcher` accessed through `Interlocked*`, so the dispatcher hand-offs
this patch synchronized no longer exist.

## Patch 18 — retired in 2.2.0

`destroy_calcc()` (`calcc.c`) closes the five `SemsPSCorr` semaphores and
`hCorrChangeExited` once the correction thread's exit was seen, and only then.

## Patch 19 — WFM decoder: discriminator correction, lock-free stereo indicator, complete flush (RFC #5468)

Files: `upstream/wbfm.c`, `upstream/wdsp.h`.

2.2.0 applies `SetRXAWBFMdmph()` to both live de-emphasis filters and runs a
separate DC blocker on L and R after the matrix; neither is patched any more.
What remains local:

- **Opt-in discriminator correction.** `SetRXAWBFMDiscriminatorCompensation()`
  (default off; enabled only for a 192 kHz decoder) runs a 13-tap linear-phase
  inverse-sinc FIR on the discriminator output. Adjacent-sample phase
  differences average the instantaneous frequency over one sample, giving
  sinc(ω/2) droop across the multiplex; at 38 kHz in the 192 kHz decoder that
  limited separation to about 29 dB (measured on 2.10). The coefficients are the
  polynomial sum for k = 0..6 of `C(2k,k)/(4^k(2k+1)) * ((2-z-z^-1)/4)^k`: unity
  DC gain, six samples of delay, under 0.005 dB residual error through 53 kHz,
  maximum gain 1.356 (up to 2.65 dB more high-frequency noise). While it runs,
  `xwbfm()` divides out `magComp_fil23_53`, upstream's scalar 38 kHz L−R
  compensation, which the FIR replaces. Only `WdspChannel::WbfmReceive` enables
  it; every other owner keeps upstream's response.
- **Lock-free stereo indicator.** `xwbfm()` publishes `stereo` into
  `stereoPublished` after each completed block, and
  `GetRXAWBFMStereoIndicator()` reads it atomically instead of taking `csDSP`,
  because the RTL acquisition path must not wait on the DSP worker. The value is
  the latest completed block's, not a timestamp for audio already queued.
- **Complete flush.** `flush_wbfm()` also clears the correction FIR's history,
  resets both squelch methods to a closed gate (gain, state, noise-power
  biquads, and the carrier-to-noise estimator's `cnr_*` statistics), and resets
  the reception snapshot (patch 21), so a new station cannot inherit the old
  one's pilot or squelch state.

The `wdsp.h` declaration of `SetRXAWBFMDiscriminatorCompensation` carries no
marker.

Covered by `wdsp_wbfm_test` (RF selection, headroom, de-emphasis response,
separation at low, mid and high audio frequencies, pilot acquisition and loss,
mono fallback, restart, per-channel isolation, allocation-free processing).
These are synthetic DSP vectors, not on-air measurements.

Keep the FIR opt-in unless an upstream equivalent preserves the same response,
and never restore a DSP lock to the stereo getter. Regenerate the FIR from its
polynomial if the decoder rate changes.

## Patch 20 — prepared WFM exchange depth and its test hooks (RFC #5468)

Files: `upstream/channel.c`, `upstream/channel.h`, `upstream/iobuffs.c`.

`struct _ch` gains `exchangeDepth`. `OpenChannel()` becomes a wrapper over a
static `open_channel()` that passes `DSP_MULT` (2), so a slot reused after a
deeper channel never keeps that depth; the new
`OpenChannelWithExchangeDepth()` refuses depths outside 2..8 before changing
anything and otherwise has `OpenChannel()`'s contract. `check_config()` takes
the depth, and every size and rate rebuild passes the channel's stored depth.
`create_iobuffs()` sizes both rings from it, and creation and
`flush_iobuffs()` seed the same output prefix,
`r2_active_buffsize - r2_size`.

Why: only `WdspChannel`'s non-blocking `WbfmReceive` recipe (384 kHz / 2048 IQ
in, 192 kHz / 1024 DSP, 48 kHz / 256 out) selects 8. A continuous 8192-sample
RTL extraction callback delivers up to seven IQ exchanges at the lowest
approved capture rates (225001 and 250000 Hz); at depth 2 the second exchange
underran. At this geometry depth 8 costs 216 KiB more ring memory per channel
(288 KiB against 72 KiB) and 1536 frames (32 ms) more exchange delay than
depth 2. Every other channel keeps depth 2. `DSP_MULT` itself is not changed.

Test-only hooks, all inert unless a test arms them, implemented in
`port/wdsp_port.c` and declared in `include/aether_wdsp.h`:

- `wdspPortOutputCopyHoldForTest()`, called in `dexchange()` just before the
  output `memcpy` into `r2`;
- `wdspPortHandoffPauseForTest()`, called as `dexchange()`'s last statement,
  after the `Sem_OutReady` release (it also carries the handoff hold);
- `GetChannelOutputSamplesForTest()`, which reads `r2_havesamps` under `csEXCH`
  then `r2_ControlSection`, so it also covers a flush;
- `SynchronizeChannelWorkerForTest()`, which enters and leaves `csDSP`.

Production calls none of them. The pause is the hook `runWorkerHandoffTest`
uses to pin `dexchange()`'s input-before-release order (see patch 13); keep it
as the last statement of `dexchange()`, or that test stops pinning anything.

Covered by `wdsp_wbfm_test` (output against the blocking reference through a
warm eight-exchange held burst, wraparound and release; repeated preparation,
clocked flush, legacy slot reuse, depth refusal; seven seeded calls succeed and
the eighth underruns while the copy is held) and `rtl_wfm_pipeline_test` (the
ninth call's underrun, one typed first fault, receiver withdrawal, a fresh
repair epoch).

Keep the legacy depth reset, the stored depth on every rebuild and the matching
create/flush prefix unless upstream supplies the same semantics. Do not raise
the global `DSP_MULT`.

## Patch 21 — selected WFM mono and a bounded pilot-reception snapshot

Files: `upstream/wbfm.c`, `upstream/wdsp.h`.

`SetRXAWBFMForceMono()` selects the L+R-only matrix branch (`mx()` receives
`stereo && !force_mono`) while pilot detection and squelch keep running. The
default is Auto Stereo. RTL sets it only while preparing a receiver recipe;
other owners keep the default.

`GetRXAWBFMReception()` returns one coherent latest-completed-block
`AetherWdspWbfmObservation` (`include/aether_wbfm_observation.h`, which both
`wbfm.c` and `wdsp.h` include). The worker publishes a sequence word plus 17
payload words in `receptionPublished[]` with `InterlockedExchange`; each double
is split across two words. A reader makes at most four attempts and returns 0
on a collision or a closed channel. No lock, wait or allocation reaches the
acquisition path. The snapshot carries the pilot magnitude (INDY's filtered
19 kHz amplitude before pilot AGC, in discriminator units, not RF power or SNR),
INDY's thresholds, its consecutive high/low block counters and on/off delays,
and lock, observation and stable durations with loss and reacquisition counts,
all computed from processed samples and saturating at `INT32_MAX`. Creation,
flush, and rate and size rebuilds reset it.

The `wdsp.h` declarations and include carry no marker.

Covered by `wdsp_wbfm_test` (identical-channel mono output with the pilot still
reported, Auto Stereo restoration, hysteresis, loss and reacquisition, flush
reset) and `rtl_wfm_pipeline_test`.

Keep this unless upstream offers equivalent typed, bounded, race-free
semantics. INDY is not a PLL; do not label it one.

## Patch 22 — `destroy_calcc()` waits for the correction thread once the worker is gone (#6179)

Files: `upstream/calcc.c`.

2.2.0's `destroy_calcc()` waits up to 5 s for `hCorrChangeExited`, clearing
iqc's `busy` bit on each 10 ms pass, and frees `a` and its members afterwards
whether or not the thread exited. The patch removes the time limit once
`ch[a->channel].main_alive` is clear, keeps upstream's 5 s bound only while the
DSP worker may still be running, and ends the wait on `WAIT_FAILED` (an exit
event that was never created) instead of spinning.

Why: `doPSCorrChange()` reads `a`, the `util` splines, `txa[].iqc` and
`txa[].calcc.cs_update`, all freed right after the wait, so a thread still in
`calc()` or correction-file I/O past the bound uses freed memory. The bound is
needed only while the worker may hold `csDSP`, which the thread's iqc setters
take; once the worker has exited, `csDSP` is free and the thread is certain to
finish. If `pre_main_destroy()`'s 1 s wait fell through, `main_alive` is still
set and the 5 s bound stands. What can still stall teardown is the thread's own
work: `calc()` is bounded, correction-file I/O is not. AetherSDR calls neither
`PSSaveCorr` nor `PSRestoreCorr` in production.

Covered by `wdsp_calcc_teardown_test` (POSIX only): it holds the thread in
`PSRestoreCorr()` on a FIFO with no writer and requires `CloseChannel()` still
to be waiting 5.5 s later, past upstream's 5 s bound. With the patch reverted
the teardown frees the CALCC under the blocked thread and the test crashes.

Keep this unless upstream's `destroy_calcc()` joins the correction thread
before freeing.

## Patch 23 — an already-off `SetChannelState(ch, 0, 1)` waits only for a completed ramp

Files: `upstream/channel.c`.

Upstream's `else if (state == 0 && dmode)` branch calls `wait_turnoff()`
whenever the channel is already off. The patch calls it only when `exchange`
is clear, that is, when the turn-off ramp has completed and its flush needs only
the flush thread. A ramp still pending leaves `exchange` set; the branch then
returns at once, without waiting or flushing, and leaves the ramp for the next
start to end and flush (patch 7).

Why: `WdspChannel` stops with `dmode 0` and then refuses `processIq()` for the
length of the control operation, so a ramp it has just started is still pending
when WDSP's own `RXASetNC` (from `setFilterTaps()`) or `WdspChannel::close()`
(which calls `SetChannelState(ch, 0, 1)` before `CloseChannel()`, as upstream
recommends) reach this branch. Nothing can clock the channel during either, so
upstream's wait could only run to its 100 ms timeout and then flush, every time.
For `RXASetNC` that happened under `g_setupMutex` (#5424). `close()` reaches it
after every receive stop, because the `Hl2RxDsp` and `AnanRxDsp` destructors
and channel swaps stop the outgoing channel before destroying it.

What it changes: the manual's §3.2 Example 3 stops several receivers with
`dmode 0`, then waits for each with `dmode 1` while the host keeps clocking
them. Under this patch that second call returns at once while a ramp is still
being clocked, so a host relying on it would close or rebuild before the ramp
finished. No AetherSDR code relies on it. `WdspChannel` is the only caller of
`SetChannelState()`, and every call it makes runs inside its control fence
(`beginControlOperation()` refuses while a `processIq()` is in flight, and
`processIq()` returns Busy while a control operation holds it). The destructor
takes the fence and drains in-flight callbacks before `close()`. No caller
stops several channels and then waits for their ramps, and AetherSDR calls none
of `channel.c`'s rebuild setters (`SetDSPBuffsize`, `SetAllRates` and the rest).
The rest of the `(0, 1)` calls it sees are `RXASetNC` and `TXASetNC` inside
`open()`, before the channel is first started. There `exchange` is clear and
`flushflag` was cleared by `pre_main_build`, so the wait returns at once, as
upstream's does.

Covered by `wdsp_channel_test`'s close-latency check, which fails with "closing
a STOPPED channel still paid WDSP's stop-and-flush wait" when upstream's branch
is restored.

Reported upstream as TAPR/OpenHPSDR-wdsp #14, which keeps Example 3 and asks
for an opt-in `dmode = 2` instead. Drop this if that lands (`WdspChannel` would
pass `dmode = 2` before `RXASetNC` and in `close()`), if upstream narrows the
condition itself, or if `WdspChannel` ever clocks a stopping channel's ramp out
before handing control to WDSP. Restore upstream's branch before any AetherSDR
code stops channels and waits for their ramps while another thread clocks them.

## Patch 24 — the FM squelch publishes whether its gate is open (#6552)

Files: `upstream/fmsq.c`, `upstream/fmsq.h`, `upstream/wdsp.h`.

`fmsq` keeps its gate in `a->state` and exposes no getter, and reading `state`
from another thread would be a data race. The patch adds `long gatePublished`
to the `fmsq` struct (in `fmsq.c`). `xfmsq()` stores `state != MUTED` into it
with `InterlockedExchange` once per processed block; `flush_fmsq()` stores 0.
`GetRXAFMSQGateOpen(channel)` (declared in `fmsq.h`, `wdsp.h` and
`include/aether_wdsp.h`) reads it atomically and takes no lock. INCREASE,
UNMUTED, TAIL and DECREASE all pass audio and count as open. A stage that is not
running does not update the value, so the caller reads it only while the stage
runs; `create_fmsq()` allocates with `malloc0`, so a new stage reads 0.

Covered by `wdsp_channel_test`'s FM squelch gate checks: noise alone reads
closed at level 40 at every filter width from ±1500 to ±8000 Hz, and a quieting
carrier reads open.

Drop this if upstream adds an equivalent getter.

## Patch 25 — the TX compressor can be bypassed without stopping it (#7747)

Files: `upstream/compress.c`, `upstream/compress.h`, `upstream/wdsp.h`.

`SetTXACompressorRun(ch, 0)` is upstream's only way to take the compressor out
of the audio, and it calls `TXASetupBPFilters()`, which takes `bp1` out of the
chain too and redesigns `bp0`. Mid-stream that removes `bp1`'s delay from the
signal and splatters. At 0 dB gain the compressor is not out of the audio
either: `xcompressor()` still clips every sample above magnitude 1.0.

The patch adds `int bypass` to the `compressor` struct (in `compress.c`). With
`bypass` set, `xcompressor()` does what it does at unity gain below its clip
level: it keeps the real part and zeroes Q, which `bp1` restores to the analytic
signal. So there is no gain and no clip, `run` stays 1 and `bp1` keeps running:
the chain's delay, passband and level do not change.
`SetTXACompressorBypass(channel, bypass)` (declared in `compress.h`, `wdsp.h`
and `include/aether_wdsp.h`) assigns it under `csDSP` and redesigns nothing.
`create_compressor()` allocates with `malloc0`, so a new compressor is not
bypassed.

`Hl2TxDsp` uses it when the owner policy takes compression from the radio while
an over runs: the compressor is bypassed before the block that released it is
processed, and its run flag drops at the next over.

Covered by `wdsp_tx_stages_test` T-COMP-5 (bypassed at 12 dB matches the
compressor at 0 dB below its clip sample for sample, keeps `bp1`'s delay, passes
a hot input unclipped, and switched on mid-stream changes no sample) and
`hl2_tx_voice_owners_test` T-OWN-9.

Drop this if upstream adds an equivalent, or if the HL2 stops releasing a
compressor mid-over.

## Patch 26 — the equalizer design tolerates two points at one frequency

Files: `upstream/eq.c`.

In `eq_impulse()`, both `deg == 0` interpolation branches compute
`frac = (fp[j + 1] > fp[j]) ? (f - fp[j]) / (fp[j + 1] - fp[j]) : 1.0;`
instead of dividing unconditionally.

Why: 2.2.0's `SetTXAEQProfile` feeds the minimum-phase equalizer (`eqp`).
WDSP fixes `fp[0] = 0`, and AetherSDR always sends a 0 Hz band point, so the
first segment has zero width. At `i = 0`, `f = 0`, upstream computed 0/0 = NaN,
and the whole TX EQ impulse came out NaN (16384 non-finite taps), silencing or
corrupting every transmission with the EQ on. Taking the upper point of a
zero-width segment is the limit the interpolation approaches.

Covered by `wdsp_tx_stages_test` (T-EQ-1 flat response, T-EQ-2 and the finite
output checks) and `hl2_tx_stage_meters_test`, which runs a profile with a 0 Hz
band.

Drop this if upstream guards the zero-width segment itself.

## Patch 27 — the ANR and ANF step normalization includes the current sample

Files: `upstream/anr.c`, `upstream/anf.c`.

`xanr()` and `xanf()` compute
`inv_sigp = 1.0 / (sigma + d[in_idx] * d[in_idx] + 1e-30);` instead of 2.2.0's
`1.0 / (sigma + 1e-30)`: the sample being predicted joins the delay line's
energy in the normalization.

Why: behind a minimum-phase bandpass (the HL2's voice-mode receive filter, 8192
taps), the filter's output starts abruptly. For the first samples the delay line
holds values at FFT-rounding level while `d[in_idx]` is already at full scale,
so with the 1e-30 floor alone one update drives the weights far out and the
leakage takes tens of seconds to bring them back. In
`hl2_rxdsp_channel_nr_anf_test`, 2.2.0's form leaves NR raising the noise by
15.1 dB and ANF adding 17.4 dB of its own error. With the current sample
included, the step is bounded relative to the signal while the weights are
still near zero, at any level. In steady state the extra term is one sample
against 64 taps' worth of energy, so the normalization is practically
unchanged. ANF takes the tone down by 60.8 dB, and NR lowers the noise by 6.8 dB
for a +6.6 dB SNR gain.

The patch used to restore 2.11's absolute floor, `sigma + 1e-10`. That fixed
the divergence but brought back the slow weak-signal adaptation 2.2.0 removed
(Appendix G §16.1.5): ANR and ANF sit ahead of the AGC (RXA position 0), and
AetherSDR feeds WDSP the radio's normalized IQ with no gain ahead of them. With
64 taps, 1e-10 slows the step once the I-rail RMS falls below about 1.25e-6:
when the whole passband, noise included, reads below about −115 dBFS on WDSP's
S-meter. The receivers that run RXA ANR/ANF are the HL2 (NR and ANF), the ANAN
(NR only) and the RTL (NR and ANF); KiwiSDR audio does not pass through WDSP.
Where S1 (−121 dBm) lands:

- HL2: full scale is +3 dBm less the LNA gain (−12 to +48 dB), so S1 reads
  −104 dBFS at the default +20 dB, where the floor costs nothing measurable
  (the readings at −100 dBFS match the fix's). It crosses −115 dBFS at an LNA
  gain of about +9 dB and reads −136 dBFS at −12 dB;
- ANAN: −121 dBFS at 0 dB attenuation. That uses the backend's dBFS-to-dBm
  offset of 0, an uncalibrated placeholder, so it is what AetherSDR's S-meter
  shows as S1, not a measured mapping;
- RTL: far above the floor. By arithmetic, not measurement, 8-bit quantization
  noise alone in a 2.4 kHz slice of a 2.4 MHz capture keeps the delay line's
  energy about 3,000 times above 1e-10.

At −121 dBFS, 1e-10 cut the step about fivefold. Two seconds after ANF was
turned on, it had taken the carrier down only 9.9 dB (44.4 dB with this form),
and NR still held the carrier 5.1 dB under for the first 1.5 s. The fix is
level-independent: from −90 to −130 dBFS its readings are identical.

Covered by `hl2_rxdsp_channel_nr_anf_test`. With 2.2.0's 1e-30 the
strong-signal NR, ANF-noise and rebuild checks fail. With 1e-10 the -121 dBFS
checks fail.

Reported upstream as TAPR/OpenHPSDR-wdsp #12, which proposes this change. Drop
this when upstream bounds the step during a minimum-phase onset without an
absolute floor; re-run the test's −121 dBFS checks against whatever it chooses.

## Patch 28 — standalone CFC control surface (RFC #4836)

Files: `upstream/cfcomp.c`, `upstream/cfcomp.h`.

AetherSDR runs the Continuous Frequency Compressor outside any TXA channel
(`port/aether_cfc.c`, `ClientCfc`), with its own FFT size. `create_cfcomp()`,
`xcfcomp()` and `flush_cfcomp()` touch neither `ch[]` nor `txa[]`, but 2.2.0
made the `cfcomp` struct private to `cfcomp.c` and `calc_compG()`/
`calc_compE()` static, and every CFC setting is reachable only as a
`SetTXACFCOMP*` property that indexes `txa[channel]`.

The patch adds `setProfile_cfcomp`, `setPrecomp_cfcomp`, `setPeqRun_cfcomp`
and `setPrePeq_cfcomp`. Each body is its TXA property's body
(`SetTXACFCOMPprofile`, `SetTXACFCOMPPrecomp`, `SetTXACFCOMPPeqRun`,
`SetTXACFCOMPPrePeq`) without `unit_open()`, the `txa[channel].cfcomp.p`
lookup and the `csDSP` section, statement for statement: the same
finite-value checks, the same ±60 dB clamps, the same recalculation.
`setProfile_cfcomp` returns nothing, like its twin, so
`aether_cfc_set_profile()` checks the count (1..256) and the values first and
reports a refusal itself. The patch also adds `getMsize_cfcomp`,
`getCompression_cfcomp`, which writes the compression
`GetTXACFCOMPDisplayCompression` computes, in dB, for every bin rather than
1025 display points, so a standalone block of any FFT size can draw it, and
`getInput_cfcomp`, the last frame's input power per bin. All seven are declared in `cfcomp.h` under an `AetherSDR patch 28` marker.

Locking is the caller's, because a standalone block has no channel whose
critical section to take; `ClientCfc` calls them on the thread that processes
the block. Every TXA property is unchanged.

Two checks keep the setters in step with their twins:

- `tools/check_wdsp_patch_twins.py` (ctest `wdsp_patch_twins_check`) compares
  each setter's body with its twin's and fails on any difference beyond the
  three removed above. After a refresh, port whatever changed in a twin into
  its setter.
- `wdsp_patch_parity_test` gives a TXA channel's CFC and a `ClientCfc` the
  same profile, pre-compression and tones, and requires their gain reduction
  (`GetTXACFCOMPDisplayCompression` against `getCompression_cfcomp`) to agree
  within 0.75 dB. It also requires that applying a profile, pre-compression and
  post-EQ on the audio thread allocates nothing in WDSP.

The getters have no twin. The parity test covers them, as does
`client_cfc_test` (real audio through `ClientCfc`: profile, pre-compression,
post-EQ, the gain-reduction readout and the input level).

Drop any function a future release provides itself.

## Host portability and allocation accounting

2.2.0 ships its own platform layer (`upstream/wdsp_platform.h`,
`upstream/wdsp_platform_posix.c`, `upstream/wdsp_align.h`), and AetherSDR uses
it unchanged. The host adds two files outside `upstream/`, neither of which is
a patch to the snapshot:

- `port/include/wdsp_alloc_guard.h`, force-included into every WDSP translation
  unit by `CMakeLists.txt` (`-include`, or `/FI` on MSVC). It maps
  `_aligned_malloc()`/`_aligned_free()` to `wdspAlignedAllocate()`/
  `wdspAlignedFree()`. On POSIX it defines `_wdsp_align_h`, claiming
  `wdsp_align.h`'s include guard so upstream's inline `posix_memalign()` pair is
  never defined; on Windows it includes `<malloc.h>` first so the macros replace
  every later use of the CRT pair.
- `port/wdsp_port.c`, which implements the counted allocator: process-wide
  `wdspPortAllocationSequence()` and `wdspPortOutstandingAllocations()`, and the
  per-thread `wdspPortThreadAllocationSequence()`. `WdspChannel::processIq()`
  compares the calling thread's counter, so preparing a channel on another
  thread is not reported as an audio-callback allocation. Successful
  allocations advance both counters; failed ones advance neither. It also holds
  patch 20's test hooks and includes `include/aether_wdsp.h` beside upstream's
  headers, so a facade declaration that drifts from the vendored definition
  fails to compile.

`wdsp_allocation_scope_test` pins local detection and foreign-thread isolation.

## Verifying the snapshot

Check out `Source/` at `92e842f90aa903f56f48a5df9a9375cdb1db7c38`, normalize
line endings to LF, and compare it with `upstream/` file by file, recursing into
`win/`:

```sh
diff -rq "$PRISTINE_2_2_0_SOURCE" third_party/wdsp/upstream
```

Exactly these 20 files should differ, and no file should be present on only one
side:

`anf.c`, `anr.c`, `calcc.c`, `cfcomp.c`, `cfcomp.h`, `channel.c`, `channel.h`,
`compress.c`, `compress.h`, `eq.c`, `fir.c`, `firmin.c`, `fmsq.c`, `fmsq.h`,
`iobuffs.c`, `iobuffs.h`, `nnr.c`, `nnr.h`, `wbfm.c`, `wdsp.h`.

The object-scoped setters of patch 28 must also still match the
`SetTXA*` properties they copy, as its entry describes:

```sh
python3 tools/check_wdsp_patch_twins.py
```

It runs as the ctest `wdsp_patch_twins_check` (with `ENABLE_TESTS` and
Python 3). A finding names the setter and the first point where it and its
twin differ: port the twin's change into the setter, then rerun
`wdsp_patch_parity_test`.

`win/fftw3.h` is identical. The release's PDF guide, Visual Studio projects,
prebuilt FFTW binaries and `calculus` table are not imported (see `README.md`);
they are omissions, not patches. Any other difference is an unrecorded change:
record it here or revert it.
