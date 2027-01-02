# Desktop AetherPD • RFC [8438](https://github.com/aethersdr/AetherSDR/issues/8438)

## Status, January 2, 2027

Desktop AetherPD is in the app, for a FlexRadio on the local network and for
Linux builds. It was measured on one FLEX-8600 at a 5 W setting into a dummy
load, without an amplifier. **The product's own controls have not been on the
air**: the RF runs used the bench program `aetherpd_station` with the same worker
and corrector. The sections after this one are the record of how it got here.

### How it works

| Part | File | Does |
| --- | --- | --- |
| Corrector | `src/core/aetherpd/DesktopPd` over December's C core | SSB modulator with the operator's transmit filter, speech limiter, delay search, equalizer, curve fits, fade to uncorrected |
| Worker | `src/core/backends/flex/FlexPdWorker` | One thread with the socket: answers the radio every 5.3 ms, and demodulates the receive side |
| Session | `src/core/backends/flex/FlexDesktopPd` | Registers the RAW waveform (mode `AEPD`), hides that mode from the app, follows the interlock status on the connection's own thread |
| Seam | `core/backends/Predistortion.h`, `capabilities().desktopPredistortion` | Typed requests and one status signal. No wire text above it |
| Rules | `src/models/AetherPDModel` | When it may run, what ends it, what it forgets. Nothing is stored: it is off after every start and every connection |
| Feedback | `TxLinearityModel::holdForPredistortion` | The sampler receiver of the TX Linearity check, shared with it. Closing the window leaves it running |

It never keys. It answers between the radio's `TRANSMITTING` and
`UNKEY_REQUESTED` of this client's own transmissions, and not for a tune carrier.

It refuses to start, and goes off, while the radio's APD is on, a `RAD2` or
native `PD` slice is open, the microphone is not the PC's, or the mode is not USB
or LSB. It never changes the APD setting. A change of frequency, power, antenna,
amplifier or tuner state drops what was learned. Lost, late or overloaded
feedback fades to uncorrected audio in 5 ms and starts over. Turned off during a
transmission, it finishes that one uncorrected first.

### Measured on a FLEX-8600 (firmware 4.3.19.42208)

7.15 MHz, 5 W setting, dummy load, sampler on RX_A, 192 kHz I/Q, amplifier in
standby. 710 and 1900 Hz tones, dBc per tone, lower / upper. The wattmeter showed
2.8 to 3.1 W and an SWR up to 1.07; whether it shows average or peak is not
established.

| Case | IMD3 | IMD5 | IMD7 | IMD9 |
|---|---|---|---|---|
| USB uncorrected | −29.0 / −28.1 | −42.9 / −43.3 | −56 / −58 | −73 / −72 |
| USB, learned in that key | −50.4 / −48.9 | −60.6 / −50.4 | −65 / −66 | **−56 / −58.5** |
| USB, next key of 3 s | −47.9 / −48.2 | −64.4 / −51.6 | −62 / −65 | **−57 / −60** |
| LSB uncorrected | −28.4 / −28.9 | −43.8 / −43.4 | | −73 / −71 |
| LSB, learned in that key | −49.5 / −48.8 | −50.7 / −60.5 | | **−60 / −57.5** |
| LSB, next key of 3 s | −49.2 / −46.5 | −51.6 / −64.1 | | |

- IMD3 is 17.6 to 21.4 dB better. December's on-radio version gained 16 to 27 dB at the same setting.
- **IMD9 got 12 to 17 dB worse.** A likely cause, not a shown one: the bench drove
  the peaks up to the drive ceiling, so the corrected peaks were clipped. A limiter
  now stops 0.8 dB lower. The simulation does not measure IMD9, and its IMD7 still
  ends up to 14 dB above the uncorrected −75 dBc. Nothing newer was measured on
  the radio.
- The corrected tones were 0.3 to 0.4 dB stronger, which adds to the change.
- The delay was 98.6, 100.5 and 99.1 ms in three sessions. The worst answer took
  0.13 ms, and the longest gap between two requests was 8.5 ms.
- The radio ended a transmission by its own 3 s limit at 3.004 s. After an unkey
  the interlock was READY in about 40 ms.
- The RAW path passes the drive within about 3 dB out to 6 kHz on both sides.
  The radio's transmit filter is not in it. That answers the RFC's upper edge.
- **Speech is inconclusive.** The sampler's noise, about −40 dBc in 3 kHz, hid the
  spill, and there was only one fit in 8.5 s.
- That the curve of the key before was in use is shown by the figures of the 3 s
  keys only; the status was read after the key had ended.

Receive only, through the app's own models (`aetherpd_product`): turning it on,
bypass, a new filter, USB to LSB, a new frequency, AM ending it, off, and a
disconnect while it is on. Each time the radio went back to its own mode, antenna
and full duplex. In RAW the radio ignores `filt`, so the worker applies the
slice's filter: the level is within 0.6 dB of the radio's own USB.

### What ends it, injected offline

Status lines were fed to the app's models while AetherPD was on, idle and during a
transmission, 18 cases. The radio's APD switched on elsewhere and a change to the
radio's own microphone release it at once. A new `RAD2` or `PD` slice and another
mode release it at the next status, 0.1 s later. Another power, antenna or frequency
drops what was learned, and another transmit filter moves it. An amplifier or tuner
change was not injected. The radio's APD was not switched for this.

### Simulated after the limiter

`aetherpd_bench live`, strongest product of any order: −34.0 dBc uncorrected,
−48 to −53 dBc corrected over cold, next key, a gap and an unnoticed slip, and
unchanged after the path changed.

Seven of eight runs on January 2 first failed: the next key started uncorrected.
The December code drops the curve in use after three rejected fits in a row, and
steady tones give it little to fit the phase with. A rejected fit says nothing
against the curve in use. It now starts the averages over and keeps the curve
once; three more rejections without a good fit, or the collapse guard, still drop
it. Eight of eight runs passed after that. This is the one change in `calcc.c`
that alters its behavior. The December replay still gives identical curves,
but it has no such streak and so does not test the change. The RF runs above are older than this change.

### Qualification matrix

| | Simulated | Replay of radio I/Q | Receive only | Exciter RF | Amplifier RF |
|---|---|---|---|---|---|
| FLEX-8600, USB and LSB | yes | yes | yes | bench program, 5 W | no |
| FLEX-8600, speech | yes | no | | inconclusive | no |
| Product controls, FLEX-8600 | session scenario | | yes | no | no |
| FLEX-6300 | no | no | kit only | no | no |
| Other models | no | no | no | no | no |

Only the 8600 is marked `measured` in the capability. On any other model the app
says that it was not measured.

### What is missing

1. RF through the product's controls: keyed by the operator, with a real
   microphone, the borrowed receiver and its antenna switch at each key.
2. IMD9 on the radio with the new limiter, and speech with a quieter sampler.
3. An amplifier. Its output has to be measured independently first.
4. ANT2 with RX_B, other bands, other models, 10 W and above.
5. A new delay on a later key of the same session was not provoked on the air.
6. macOS and Windows. The fitting thread uses POSIX calls; the capability says
   that those builds do not contain it.
7. The radio's own voice recordings (DVK) do not pass through the computer.
   Playing one is refused while AetherPD is on.

### Running the checks

```sh
cmake --build "$B" --target desktop_pd_test pd_bench_exposure_test aetherpd_product aetherpd_station
"$B/aetherpd_bench" live       # keys one after another, gaps, slips, a changed path
"$B/aetherpd_bench" worker     # the thread and its socket on this computer
"$B/aetherpd_bench" session    # status lines in, commands and answers out
AETHER_SETTINGS_DIR=<empty dir> "$B/aetherpd_product" <radio> <MHz> <sampler>   # receive only, real radio
```

`aetherpd_station` reads a plan and listens. It transmits only with `--transmit`,
at the plan's station and until the plan's expiry, and journals its exposure. It
is written for one station's antenna switch and wattmeter and is no general tool.

## January 1, 2027 continuation of the AetherPD session primer

The [maintainer decision](https://github.com/aethersdr/AetherSDR/issues/8438#issuecomment-8300750997)
authorizes autonomous implementation, integration, testing and PR preparation.
Run replay, bench development and product integration in parallel. Record stable
FLEX-8600 correction over LAN as qualification evidence. No maintainer checkpoint
is needed to advance development. Use a PC microphone through AetherTX over LAN
for the first version. Keep radio mic and SmartLink outside this first version.

Keep the original native trees and evidence independent. Reproduce the offline
results with an out-of-tree Linux Release build using GCC, Ninja, Qt6 and FFTW3.

| Reuse point | Evidence | Risk and disposition |
| --- | --- | --- |
| Native integration aefb55479 from bb24435ba, controls 3309687fd and main 88e780da3 | 68 selected tests passed in 47.10 s, host selftest recovered four injected faults and six warm starts | Keep service, owner, installation and restart UI out of the desktop. The cf909d21a orientation, 8f9a919ce recovery work and pdctrl01 restart d1d82d1fb precede integration. Service restart cannot establish RF cessation. |
| pd_core, vendor calcc/iqc, pd_align, pd_eq, pd_acquire and pd_calibration at aefb55479 | Original replay driver against desktop library, both windows accepted | Keep candidate fit fencing, PI locks and worker. Prefix channel globals and WDSP entry points to isolate TXA and HL2. Link common WDSP 2.2 from 654937ffc. Linux only pending semaphore, complex C and scheduling portability. Use on a dedicated processing thread because the IQC swap takes a lock. |
| pd_waveform and packet guards at aefb55479 | Native synthetic mic and 48 kHz IQ, delay 648.52 vs 648.50 samples | Port the analytic filter, mixer and final drive reference. Separate Flex framing. A forced 20.65 ms pause reproduced a 128-sample slip. Natural cause unknown per ALIGNMENT-EVIDENCE-RECONCILIATION.json. |
| FlexWaveformProvider, Stream and Transport at 654937ffc and [SDK vita.c](https://github.com/flexradio/waveform-sdk/blob/7c717b034c7c60c883e6c48fb33934c5b7fb776d/src/vita.c) | [RAD2 measurements](rade-v2-waveform-design.md), SDK TX callback and inbound ID | The mono return duplicates both slots. RAW needs distinct I/Q. Confirm type 1 candidate vs type 3 RAD2 ingress, payload, mic source, processing, filter sweep, sideband and latency before enabling any live route. |
| TX Linearity e31350297, 2a106b74b, e79e1f594, d139dd72f | Four-window comparison below | Preserve separate sampler audio and conditional restoration. AetherPDCaptureSource and AetherPDMeasurementModel use a different completion contract. Share the lease, stop before analysis and never run both key controllers. |
| HL2 PureSignal and WDSP at 654937ffc | HL2 regression selection | HL2 owns its TXA and gain. Do not share that transmitter or assume a Flex drive scale. |

## Reproduction

Set C to the clean aefb55479 worktree, E to the preserved aetherpd-evidence-20261229 directory,
B to an external scratch directory. From the desktop checkout run

```sh
T=tools/aetherpd-offline
cmake -S "$C" -B "$B/base" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$B/base" --target $(cat "$T/candidate-tests.txt")
QT_QPA_PLATFORM=offscreen ctest --test-dir "$B/base" -j4 --tests-from-file "$PWD/$T/candidate-tests.txt"
(cd "$C" && python3 "$E/replay-candidate.py")
python3 "$T/native.py"
python3 "$T/archive.py" b9f6c65e6
cmake -B "$B/main" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$B/main" --target desktop_pd_test pd_bench_exposure_test
python3 -B "$T/replay.py" "$B/main" "$E/replay-window.c"
```

The archive SHA-256 69a6aba10ed6b28e4a64c00bdbb25fb9ccb1c76c96e58b7c381f2f817db66583
and 4,737 extracted member hashes matched manifest.json. The scripts use the same Git
objects at 3309687fd. Private socket restrictions caused selftest abort and integration
timeouts in sandbox runs. Use an isolated host allowing local IPC. No station needed.

LOWESS-MANAGED and PHASE-TRACKER-REPLAY contained 114,995 and 134,899 aligned
little-endian float TX I/Q, RX I/Q pairs at 24 kHz. Train 31 taps from pair 12,019
for 24,064 pairs then process blocks of 512 at peak 0.7. EQ residuals matched
−28.561212442 and −29.636309316 dB at printed precision. Fits were 4/6 on
3309687fd, 5/6 on candidate and 5/6 on desktop. Fit counts depend on scheduling.
All ended correcting with zero flags and finite output. This does not compare
sample-identical output or measure acquisition. Preserve the failed 63-tap
start-at-zero trial separately.

## Historical FLEX-8600 RF

The campaign records firmware 4.3.16.42034, USB waveform (PD), FDX off, 7.15 MHz,
48 kHz local DAX IQ. Power is the setting only. Capture records lack full scale.
Use the original source_binding, source_stream, timestamps, limitations and adjacent
event logs in the paths printed by archive.py. No calibrated headroom or watts.
Four non-overlapping 16,384-pair Blackman-Harris 7 frames, 710/1900 Hz.
6b5fba6cc and b9f6c65e6 agree within 0.000001 dB/Hz per reported field.
Columns give lower / upper dBc per tone.

| Setting and case | IMD3 | IMD5 | IMD7 |
|---|---|---|---|
| 5 W 01 bypass | −28.1 / −27.6 | −41.6 / −41.9 | −53.0 / −53.2 |
| corrected | −47.6 / −47.9 | −56.9 / −62.3 | −67.7 / −70.6 |
| 5 W 02 bypass | −28.1 / −27.5 | −41.6 / −41.9 | −53.1 / −53.2 |
| corrected | −44.5 / −54.6 | −56.5 / −63.5 | −76.1 / −63.9 |
| 10 W 01 bypass | −27.3 / −26.8 | −39.2 / −39.4 | −48.7 / −48.7 |
| corrected | −45.0 / −50.0 | −54.1 / −60.2 | −65.3 / −62.8 |

Corrected fundamentals were 0.31–0.35 dB higher. Lower-side gains of 19.47,
16.44 and 17.68 dB missed 20 dB. The native pd_sim ideal bandwidth run with
0.35 sample fractional delay and 0.05 Hz offset improved IMD3 44.3 dB.
Both ±2900 and ±1800 Hz simulations rejected fits (0x4000), gained 0 dB IMD3
and worsened IMD7 by 0.4 dB. No claim of RAW filter transparency.

## Desktop loop, historical synthetic packet input before PC routing

GCC 16.2.1, Qt 6.12.0. Build desktop_pd_test and pd_bench_exposure_test with
the same Ninja configuration. Run `ctest --test-dir "$B/main" -V -R '^(desktop_pd|pd_bench_exposure)_test$'`.
For a shorter diagnostic use `"$B/main/aetherpd_bench" short`. Timings vary
with worker scheduling. The 25 tests selected by the adjacent regression list
passed on the host before integration. Three failed under sandbox restrictions
(tx_operation_integration, flex_waveform_session and rade_v2_controller).

Seed 7 drives a varying envelope of filtered pseudo-random audio, then equal
710/1900 Hz tones. One 128-frame synthetic mic packet clocks one float32
complex return. The PA is Rapp p=2 with AM/PM and 0.01 times the previous
complex cubic sample. The sampler uses 32-tap interpolation, a 1,234-sample
delay at 48 kHz, gain 0.6 and −999.95 Hz translation. The pan is 1 kHz high.
The expected 24 kHz delay including both filters is 663.5 samples (±2).
The receiver guard checks DAX time continuity within half a sample. Four
16,384-sample windows measure PA output independently at 24 kHz.
Tests check tone frequency, >50 dB image rejection, level change <0.25 dB,
both IMD3 gains ≥15 dB and each higher product within 1 dB of bypass or better.
These are regression tolerances, not acceptance for operation.

| Simulated case | IMD3 | IMD5 | IMD7 |
|---|---|---|---|
| USB bypass | −32.37 / −32.55 | −48.71 / −48.71 | −70.05 / −70.05 |
| USB learned | −60.25 / −53.39 | −69.69 / −66.97 | −82.70 / −80.50 |
| LSB bypass | −32.08 / −32.45 | −48.71 / −48.72 | −70.05 / −70.05 |
| LSB learned | −59.45 / −53.29 | −71.69 / −68.57 | −80.38 / −78.19 |

Third consecutive passing run, both 25 fits, zero flags, 663.51 samples,
fundamentals ~0.16 dB lower. The long test spans 19.80 simulated seconds and
must never drive hardware. An exploratory 9.664 s simulation with 5 ms worker
yields gave USB gains 21.17/27.18 and LSB 23.74/32.20 dB but LSB upper IMD7
worsened by 0.54 dB. No shutdown margin is established by this test.

Failed trials matter. Linear sampler interpolation, 1 ms yields and short
settling improved USB IMD3 24.68/26.94 dB but worsened IMD7 13.57/13.45 dB.
Extending the tone lead to 450 packets still failed. The wide noise preamble
alone gave only 14.63/13.84 dB IMD3 gain. With sinc interpolation and short
settling the preamble gave 11.10/12.48 dB. One-tap EQ still raised IMD7.
Keep 31 taps. Convergence depends on the training signal and available fits.
Do not treat correcting status as evidence of spectral quality.

The bench model has no TX callback. It journals pending exposure before
admission, requires observed cessation, accounts aborted intervals and blocks
on missing or unfinished history. Polling uses injected monotonic milliseconds.
The stop verdict still needs an independent watchdog and verified radio timeout.
Energy covers observed samples only. The synthetic trip thresholds in the test
have no standing on the bench. Never substitute configured power for a bound.

## Receiver, safety and hardware matrix

The offline PdFeedback fixture requires an unoccupied channel, proven simultaneous
receive, 48 kHz support, an available receiver or a session lease
that covers borrowing it, and a sample after any amplifier. It rejects SmartSignal, native PD and
waveform contention. A view consumes copies through PdMonitorReader into the
existing IQ capture, LiveMonitor and optional recording. The worker cannot wait
for that view. Closing it leaves correction running. Restore only after cessation
and only fields still equal to the requested state of the same receiver and channel.
These tests exercise proposed state transitions. TxLinearityModel remains the
sole live owner. Before integration, arbitrate its lease and crash recovery with
this session and fence pan, slice and client generations including same-ID reuse.

As of January 1; the matrix at the top is newer. Every desktop RF cell is unqualified. Unknown includes firmware, waveform mic and
RAW support, simultaneous TX sampling, available receivers, rate, FDX, input and
recovery unless specifically recorded. M variants need their own measurements.

| Model | Recorded evidence | Desktop RX / exciter / amplifier |
| --- | --- | --- |
| 6300 | RAD2 precedent only. [Receive-only kit](../../tools/aetherpd-offline/flex6300/README.md). Verify XVTR and single-SCU borrowing. | pending / pending / pending |
| 6400, 6400M | No AetherPD hardware data | pending / pending / pending |
| 6500 | No AetherPD hardware data | pending / pending / pending |
| 6600, 6600M | Verify independent receiver availability | pending / pending / pending |
| 6700 | RAD2 precedent only | pending / pending / pending |
| 8400, 8400M | No AetherPD hardware data | pending / pending / pending |
| 8600 | Historical native 4.3.16.42034 and receive-only LAN 4.3.19.42208 | RAW and DAX IQ observed / pending / pending |
| 8600M | No AetherPD hardware data | pending / pending / pending |

Do not use model names to grant capabilities. Simulation of single and dual SCU
resources qualifies neither radio family. Recheck all resources on every session.
Historical DSP API-loss release demonstrated unkey but failed desktop completion.
The later receive-only release check cannot establish keyed completion.

### Autonomous bench campaign

The operator's explicit instruction to execute the AetherPD goal starts one
finite campaign on the local FLEX-8600. Plan and log the frequency, mode,
route, limits, key count, duty, cooling and abort criteria. The agent can
prepare the station, run the planned tests and restore state without prompts
between stages or keys. Keep bench control separate from product correction.
Opening the app, reading this RFC, restarting or reconnecting cannot start RF.

Check slice 0 and other clients before and after the campaign. Verify the AG
input and exclusive Port 5 dummy-load route, PGXL standby or bypass for initial
testing, TGXL and automation state, receiver protection, gain and attenuation.
Check ANT1→RX_A and ANT2→RX_B separately, including sampler behavior in bypass.
The Port 1 LP-100A cannot be presumed to measure Port 5. AntennaGeniusModel,
PgxlConnection, TgxlConnection and LpMeterConnection are potential sources.
Verify readings apply to the active route. Never tune or switch under power.

Use only the verified cold DXE-DL1500U on Port 5, ≤54 MHz, with independent
shutdown, verified radio timeout, a credible power bound and station-specific
trip limits. Use the initial 5 W setting, 10 W comparison, 15 W absolute
initial bound, ≤10 s including shutdown, ≥30 s after confirmed cessation and
≤60 s total per batch. Establish cooling from verified thermal evidence before
another batch. Never infer temperature from elapsed time or joules alone.
For amplifier tests, verify downstream power measurement, drive and output
limits, cooling, protection and shutdown before enabling the PGXL.

Unknown route, telemetry, feedback or interlock, unsafe heat or operator abort
must stop output and request unkey. No automatic retry or restoration while RF
is possible. Record any missing evidence and continue independent work.

### Outstanding integration

(January 1. The status at the top replaces this list.) There is no live TX producer or radio registration in this milestone. RAW uses
the candidate type-1 offline fixture, not a demonstrated network profile. A
20.652852 ms simulated stall initially returned stale output. The regression
now closes the stream at one missed 128/24000 s slot. Validate real arrival,
dispatch and timestamp behavior before wiring a transport. The return format,
upstream microphone processing, stop semantics, drift, latency distribution,
speech quality, independent shutdown and hardware routing remain open. Never
fall back to duplicated audio for complex output. If measured RAW is filtered,
compare its passband against the needed cancellation products. Retain analysis
only for unsupported paths. Native operation remains on its separate branch.

## Differential and fault checks before PC routing

Run `python3 -B tools/aetherpd-offline/compare.py "$B/base" "$B/main" "$E/replay-window.c"`.
This instruments a disposable copy of the archived driver after the original
window. A 512-point rotating amplitude ramp from 0 to 0.7 compares the two
final IQ curves. Relative RMS difference must be ≤2% and the change from
bypass >0.1%. First run matched exactly with 5 and 6 fits respectively and
7.53% and 7.43% change from bypass. Scheduling may select different final fits.

The ordinary desktop test now slips feedback content by 128 drive samples while
keeping indices continuous, and separately removes all feedback energy. The
first trial incorrectly kept returning corrected output after the first bad
512-sample window. Loss of coherence while correcting now invalidates the fit
and latches a fault. It does not diagnose the original natural stall.

`"$B/main/aetherpd_bench" stress` adds deterministic ±200 µs arrival jitter,
noise seed 29, 0.25 ppm interpolation drift over the fixture, a 0.04 rad phase
step and a 2% feedback gain reduction. USB gained 26.32/20.11 dB IMD3,
LSB 27.63/20.77 dB. Peak mic decode through return encoding was 57.64 µs,
zero measured slot misses in that run. The measurement excludes acquisition,
feedback handling, sockets, UI and scheduling. It is not a real-time guarantee.

`"$B/main/aetherpd_bench" resources/demo_voice.wav` follows the same training
and tones with the repository's 24 kHz mono speech fixture. LiveAnalyzer used
a separate seeded noise baseline and measured 2425.78 Hz occupied bandwidth
both ways. Average power fell about 0.32 dB. USB lower and LSB upper were marked
contaminated. On the other sides USB shoulder changed −42.91 to −43.97 dB,
adjacent −47.23 to −47.03 dB. LSB shoulder changed −43.74 to −43.91 dB,
adjacent −47.34 to −47.01 dB. No general speech improvement or intelligibility
claim. These synthetic tests use no radio and never emit a datagram.


## Standalone bench and provenance

Only tests/tests.cmake registers the bench. Since January 2 aethercore contains
the corrector, the worker and the session on Linux. The fixture drives the existing
TxVoiceProcessor once per PC capture block, using 24 kHz duplicated mono
float input, its 48 kHz processing island and 24 kHz stereo int16 output.
Unity mic gain and no optional processors are selected for the reference.
PCM is prepared before packet dispatch. Only the clock comes from a waveform
fixture. The output is bounded at 0.7 normalized peak and 1.2 times clean
amplitude, independent of any station-specific power limit. With PC input the
first USB IMD3 gains were 26.41/20.24 dB and LSB 25.61/19.96 dB, 28 fits each.
The old synthetic mic numbers above are retained for comparison.

- [December source](https://github.com/aethersdr/AetherSDR/tree/aefb554797209f207d6c3f95edf1e9d6c83e4972/tools/pd-waveform)
  supplies pd_core, alignment, equalization, acquisition, guards, calibration,
  the adapted pd_waveform filters and simulation ideas. AetherSDR GPLv3,
  see [LICENSE](../../LICENSE). No radio installer or service is included.
- Candidate vendor/calcc.c and iqc.c retain Warren Pratt NR0V notices,
  GPL-2.0-or-later. Common [WDSP 2.2](../../third_party/wdsp/README.md)
  upstream 92e842f90aa903f56f48a5df9a9375cdb1db7c38, GPL-2.0-or-later.
- Existing AetherSDR TxVoiceProcessor, TX Linearity and FlexWaveformStream
  constants use the project license. No SDK source is imported. The optional
  public-domain Harvard speech fixture is the existing resources/demo_voice.wav.

## PC proof reproduction and limits

Use Python 3.10+ and the Linux build above. The default test uses no sockets.
Only the explicit loopback mode opens two ephemeral IPv4 localhost ports.
The fixture checks every received byte and the sending endpoint. Live radio
addresses, device audio, discovery, PTT and registration are unavailable.

```sh
cat "$T/main-tests.txt" > "$B/selection"
printf '%s\n' desktop_pd_test pd_bench_exposure_test >> "$B/selection"
cmake --build "$B/main" --target AetherSDR aetherd $(cat "$B/selection")
QT_QPA_PLATFORM=offscreen ctest --test-dir "$B/main" --tests-from-file "$B/selection" -j4 -V
python3 -B "$T/passband.py"
"$B/main/aetherpd_bench" short
"$B/main/aetherpd_bench" stress
"$B/main/aetherpd_bench" resources/demo_voice.wav
"$B/main/aetherpd_bench" loopback
# Diagnostic with known intermittent higher-order failures. Preserve its exit status.
"$B/main/aetherpd_bench" late
```

The original bench printed gains without enforcing every product. The PC bench
now rejects floor-limited products and fails on either side of any order outside
the tolerances above. In a 9.664 s simulation, switching to tones at packet 725
gave 32.06/29.89 dB USB IMD3 improvement but degraded IMD7 by 9.66/9.85 dB.
Another run lost 10.61/10.85 dB on LSB. The late diagnostic can vary with worker
timing. Moving the transition to packet 650 gave 400 ms more tone settling
at the same duration. Three consecutive short runs passed. A further run
gave USB 28.99/21.63 dB and LSB 27.10/20.51 dB IMD3 improvement, 13 fits
each. This is a synthetic regression fixture. It leaves no demonstrated
RF shutdown margin and establishes no safe calibration schedule.

On the PC speech replay, uncontaminated adjacent power changed from −47.55
to −47.28 dB on USB upper and −47.70 to −47.26 dB on LSB lower. The opposite
sides were contaminated. Average power dropped about 0.27 dB. The exit code
covers tone quality only. Resolve speech regrowth and check intelligibility
separately. With the stress fixture USB IMD3 gains were 24.78/19.40 dB and
LSB 25.13/19.49 dB. Both upper products missed the 20 dB target.

One loopback run delivered 59,392 datagrams with no measured dispatch misses.
The largest individual transfer took 2.051 ms. Dispatch covers the clock
check through complex return, including outgoing UDP in loopback mode.
Cycle timing also includes clock delivery, simulated PA and feedback.
Both omit PC audio preparation, artificial worker yields and a real scheduler
pacing packets. The synthetic clock tests slot rejection independently.
Measure network loss, packet ages, tail latency and reacquisition per key
on the actual LAN before drawing a transport conclusion.

A stale sampler packet retires feedback for the session. In simulated ordinary
use the last bounded complex gain fades to unity over 120 samples. Path changes,
incoherence, silence during active drive and normalized sampler overload also
disable adaptation. Strict bench mode aborts. A conflicting APD, native PD
or RAD2 observation stops the fixture. The overload scale is synthetic.
Audio continuity at a real microphone and hardware trip levels remain open.

The two PC curve probes differed from candidate by 0.0050% and 0.0030%
relative RMS. For the upper edge, passband.py estimates cross-power divided by
drive power on 47 non-overlapping Hann windows of 512 pairs, relative to 1 kHz.
It masks drive below −25 dBr or magnitude-squared coherence below 0.95.
At −480, +3090, +4280 and +5470 Hz both historical windows were within
0.51 dB of reference. At +7500 Hz the responses were +0.32 and +0.37 dB.
At +7750 Hz both were unresolved. This includes the entire archived aligned
loop. It cannot locate the TX filter edge or establish desktop cancellation
bandwidth. Compare drive and feedback at matched output through the actual
RAW return with independent analysis to quantify correction bandwidth.

The exposure journal retains the first stop observation, operator abort flag
and request time separately from confirmed cessation and the last trusted
power sample. It writes this record only after confirmed cessation. Simulated
death before that leaves a pending record requiring recovery. These tests
cannot prove an independent watchdog, radio timeout or RF cessation.

## January 1 receive-only LAN observations

A temporary, separate receive client observed a FLEX-8600 running 4.3.19.42208
with API 1.4.0.0, two SCUs, four slice and four panadapter resources. No existing
slice was observed before setup. The radio advertised ANT1, ANT2, RX_A, RX_B,
XVTA and XVTB. APD reported enabled with an active deployed solution. Its
ANT1 and ANT2 sampler selections were RX_A and RX_B. Keep the bench inhibited
for enabled or unknown APD. Explicitly unsupported hardware is a separate case.

The non-GUI panadapter request failed. With GUI registration and startup
persistence off, a temporary panadapter acquired a USB slice. TX assignment
on that slice did not indicate transmission. During creation the radio reported
READY and transient NOT_READY with OUT_OF_PA_RANGE and OUT_OF_BAND. The
initial attempts stopped on unexpected state. The separate DAX client attempt
stopped on an AMP:PG-XL reason. Post-disconnect observations matched the
initial resource counts, APD status and RECEIVE with zero TX owner.
The PGXL reported IDLE, which does not prove standby. The interlock reported
20,000 ms, exceeding the project key limit. No transmitter was keyed, no
waveform was registered and no APD, amplifier or route setting was written.

The radio reported an active DAX IQ stream on channel 1 at 48 kHz. No datagrams
for that stream reached the receiving socket in the observation windows.
Ordinary display and remote RX audio reached the same client with the LAN
keepalive. Root cause remains open. The audio stream produced 1,501 packets
in eight seconds with consecutive modulo-16 counts, 1,052 bytes each,
class 0x534c03e3 and type 3. This does not establish a type-1 RAW clock.
User-space receive intervals ranged from 2.590 to 7.957 ms, median 5.333 ms,
p95 5.753 ms and p99 6.360 ms. A sequence check cannot exclude losses that
are multiples of 16. These times include host scheduling.

Replay the 1,500 inter-arrival times, in nanoseconds, from the repository root.
The fixture contains only timing, with no addresses, client IDs or audio.

```sh
"$B/main/aetherpd_bench" cadence tools/aetherpd-offline/rx-intervals-ns.txt
```

The bench repeats the interval sequence on a monotonic clock for the full
synthetic run. It counts wakeup plus processing beyond 5.333 ms as a miss.
All four legs had zero misses on the first host run. Both learned legs gave
34 fits, zero flags and 663.51 samples of delay. USB IMD3 improved 24.86/19.44 dB
and LSB 24.46/19.27 dB. Only arrival timing came from the radio. The signal,
return, PA and sampler remain simulated. Actual DAX IQ delivery and fresh
alignment across two network paths are prerequisites to a desktop RF proof.

## January 1 follow-up • FLEX-8600 receive transport

The operator authorized station preparation. With zero TX owner and the radio
in RECEIVE, the radio accepted a PGXL standby request. A fresh subscription
confirmed STANDBY. The separate DAX client saw READY with AMP:TG and could
not confirm a settled interlock. No tuning or tuner control was requested.
Native APD was disabled by an explicit operator-authorized setup command
outside the bench. No bench code changes APD. The same single-client
48 kHz receive test delivered zero IQ packets with APD on and off.

The desktop Ethernet receive volume in three-second windows rose from
0.26 MB at baseline to 1.48, 2.68 and 5.13 MB at 48, 96 and 192 kHz,
then 1.51 MB at 48 kHz and 0.26 MB after removal. These are interface totals.
Local UFW logs showed blocked 1,468-byte IP datagrams from the radio on
UDP source port 50001. An operator-authenticated temporary inbound rule
limited to one interface, source and destination addresses and port pair
allowed DAX IQ to arrive. The script removed the rule. No application
firewall changes or datagrams to radio port 50001 are needed for this test.
Treat the ports as observed on this system only.

The first working 48 kHz capture contained 3,274 packets in 12.001 seconds
between first and last arrivals, with no sequence or timestamp discontinuity.
The VITA header was 0x1c600168 excluding the count nibble, class 0x534c02e4.
Each 1,440-byte datagram contained 176 little-endian float pairs and a trailer.
The median, p99 and maximum host intervals were 3.665, 4.338 and 5.699 ms.
Peak magnitude was 639.4 in uncalibrated units. Do not feed that directly
to the normalized simulation, infer ADC headroom or use it as a power bound.

Replay only a local file with one unsigned big-endian 64-bit host monotonic
nanosecond timestamp, one unsigned big-endian 32-bit byte length, then the
complete UDP payload per record. Use the following command from the root.

```sh
"$B/main/aetherpd_bench" iq "$CAPTURE"
```

Validate the original datagram before dividing it into 128-pair DSP blocks.
A block spanning packets retains the first arrival for the age check. Never
pad the final incomplete block or carry it into another session. The first
capture produced 576,224 pairs, 4,501 complete blocks and 96 residual pairs.
An independent extraction of the complete pairs matched the decoded output
SHA-256 43965bd603742ae58c09b94c82ec51e1b7af2693742a2ecee4682a1bb31de283.
Deleting a packet, repeating one, truncating a record or delaying completion
of a partial block beyond 25 ms each failed replay.

A separate receive-only registration with underlying_mode=RAW returned six
stream IDs. Matching the owned slice to its panadapter allowed a temporary
USB → PDRX → USB transition. The client observed 938 rx_stream_in_id packets,
all on UDP source port 4993, class 0x534c03e3, type 1 and 1,052 bytes.
The host median, p99 and maximum intervals were 5.325, 6.099 and 7.260 ms.
There were no count gaps. Radio timestamps varied by more than half a
24 kHz sample on 530 of 937 intervals. The DAX IQ half-sample rule cannot
be used as a waveform arrival test. The client restored USB, removed its
panadapter and registration and confirmed the initial receive resource counts.
This proves only RX ingress. It does not establish TX timing, complex return
acceptance, TX filter bandwidth or RF safety.

## Simultaneous LAN capture and paired timing replay

A second operator-authenticated temporary rule on the same socket allowed
11.995 s of overlapping RX. The rule was removed. During the common capture
there were 2,250 RAW RX frames and 3,273 DAX IQ packets. Neither stream
had a count discontinuity. All IQ radio timestamps were continuous to half
a sample. Host intervals in milliseconds were as follows.

| RX stream | Minimum | Median | p95 | p99 | Maximum |
| --- | ---: | ---: | ---: | ---: | ---: |
| RAW | 1.999 | 5.332 | 5.697 | 6.172 | 8.753 |
| DAX IQ | 0.006 | 3.659 | 4.078 | 4.339 | 7.792 |

Of 2,249 intervals between waveform arrivals, 1,226 contained one IQ packet,
1,021 contained two, one contained three and one contained none. A receiver
cannot assume two feedback datagrams per waveform clock. The IQ file yielded
4,500 full blocks and 48 remaining pairs. The owned slice returned to USB
and both the stream and the RAW registration were removed. A new subscription
reported RECEIVE with no TX owner, four available slices and panadapters,
all 16 IQ capacity units available, APD disabled and PGXL in standby.

```sh
"$B/main/aetherpd_bench" paired tools/aetherpd-offline/paired-intervals-ns.txt
```

The timing file contains the two successive series in the order above.
Each begins with its first arrival relative to the first RAW arrival, then
the intervals between successive packets, all in nanoseconds. No absolute
clock, device identifier or RF samples are included. The short synthetic
test uses the first 1,812 clocks. It paces RAW by the host clock, groups
feedback arriving before the next clock and passes each packet its modeled
arrival time. IQ delivery is shifted by two nominal waveform slots so the
synthetic PA can produce samples first. This choice is a simulation input.
It does not measure the desktop-to-radio path or prove alignment under TX.

The first paired simulation processed 2,634 IQ datagrams per leg and used
at most 752 of 1,024 queued pairs. Each stop discarded 288 pending pairs.
USB IMD3 improved 26.44/20.39 dB and LSB 27.08/20.50 dB. Both learned legs
had 13 fits, zero flags and 663.51 samples of synthetic delay. No cycle
misses were measured including wakeup. Both orders above IMD3 improved on
both sides. Neither simulated regression limits nor the recorded RX levels
are RF trip limits. No physical TX or amplifier correction has been tested.
