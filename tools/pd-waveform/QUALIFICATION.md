# AetherPD qualification and evidence

## Scope

This experimental candidate targets the FLEX-8600. The historical bench
configuration used firmware 4.3.16.42034, USB on 40 m, local DAX IQ and FDX off.
The standalone service, owner-key UI, removal and restart controls extend
the November RC1 scope. The shipping catalogue has no qualified packages.

The December integration combines controls commit `3309687fd` and
AetherSDR `88e780da3`. The complete merge is `bb24435ba`. The candidate
keeps source, tests, fixtures and licenses separate from raw captures
and development records.

## Offline checks

The x86-64 Linux desktop and standalone host tests were built with Qt 6.12
and GCC. The LOWESS test checked 108 endpoint and confidence comparisons
against per-point nearest-window expansion. The mutex test injected eight
pthread failures and checked recursive priority inheritance.
The standalone waveform self-test also passed synthetic DAX IQ, DAX audio,
local recovery and six warm starts. The status self-test uses the same
8 KiB JSON capacity as both runtime status paths.

The two November aligned captures were replayed through the November and
integrated native cores. Both builds accepted correction with zero final
fit flags on both captures. The counts of completed fits differed with
worker timing. The residuals below measure the equalizer fit, not RF IMD.

| Archived capture | Aligned pairs | EQ residual in both builds |
| --- | ---: | ---: |
| LOWESS-MANAGED | 114,995 | −28.561212442 dB |
| PHASE-TRACKER-REPLAY | 134,899 | −29.636309316 dB |

Each input is the SHA-256-checked `lab-aligned.f32le` member of the
corresponding `*-EVIDENCE.json.gz` record. The host replay uses 24 kHz,
512-sample blocks, a 31-tap equalizer trained on 24,064 pairs from index
12,019 and a peak of 0.7. It starts calibration after training. This
approximates the recorded window. It does not reproduce live acquisition
timing. A separate 63-tap, 0.4-second run from sample zero rejected the
LOWESS-MANAGED fit on both builds.

## Remaining checks

Verify signed package delivery and the complete installation, update,
restart, removal and recovery lifecycle on the exact candidate. Recheck
sustained correction, cold-start bypass, alignment slips and independent
release under faults. Whole-radio software reboot recovery remains open.
No live RF, reboot, ARM or FLEX-6000 qualification is implied by host replay.

## Evidence archive

Historical report filenames in the design notes refer to the maintainer's
local archive. All 4,737 archived files (213,191,280 bytes) were compared
individually with the SHA-256 manifest. The same files remain on
`fix/aetherpd-waveforms-controls` at `3309687fdec707501d1e0b34e9c305735aa32cdf`.

- Archive directory `~/agent-worktrees/aetherpd-evidence-20261229/`
- Files `evidence.tar.gz` and `manifest.json`
- Archive SHA-256 `69a6aba10ed6b28e4a64c00bdbb25fb9ccb1c76c96e58b7c381f2f817db66583`

The archive directory also contains the offline capture driver
`replay-window.c` and `replay-candidate.py`. Run the Python script from
the candidate repository root with the preserved November commit available.
It builds both cores with GCC and checks the equalizer residuals, correction
state and fit flags without opening a radio connection.

Paths inside the archive are repository-relative. To read a report from
the preserved local history, use
`git show 3309687fd:tools/pd-waveform/PROGRESS.json`. That ledger predates
the final November changes. The original RC1 scope and archive record are
available at `342050350:tools/pd-waveform/QUALIFICATION.md`.
