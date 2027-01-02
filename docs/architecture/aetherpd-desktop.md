# Desktop AetherPD • RFC [8438](https://github.com/aethersdr/AetherSDR/issues/8438)

## January 1, 2027 continuation of the AetherPD session primer

Offline engineering only. No installation, connection, station change or RF permission.
The original native trees and evidence remain independent. Use an out-of-tree Linux
Release build with GCC, Ninja, Qt6 and FFTW3.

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
python3 "$T/archive.py" 654937ffc
cmake -B "$B/main" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$B/main" --target aethercore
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
6b5fba6cc and 654937ffc agree within 0.000001 dB/Hz per reported field.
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
