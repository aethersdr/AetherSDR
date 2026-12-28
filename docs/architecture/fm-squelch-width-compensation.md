# FM squelch: width compensation and gate readback

Decided on RFC #6552 (options A and C). Applies to every receive channel whose FM
squelch is WDSP's `fmsq` through `WdspChannel::setSquelch()`. Today that is the
Hermes-Lite 2. The ANAN backend wires no squelch, and RTL-SDR uses its own
`RtlSquelchGate`, so neither is affected.

## What `fmsq` gates on

`fmsq` is a noise squelch, not a level gate. It averages the demodulator's output
above about 5 kHz over 1 ms (`avnoise`). The gate closes when that average is above
`tail_thresh` for the length of the tail, and opens when it falls below
`unmute_thresh = 0.9 · tail_thresh` (`third_party/wdsp/upstream/fmsq.c`). A
carrier that quiets the discriminator opens it.

The slider level L (0..100) maps to `tail_thresh = 10^(−2·L_eff/100)`, where
`L_eff` is L plus a width offset (below). Level 0 does not run the stage.

## A: width compensation

With noise alone at the input, `avnoise` grows as the receive filter narrows, so
without compensation one slider position closes on noise at ±8000 Hz and stays open
on noise at ±2500 Hz. The offset aims to move the level so that noise alone reaches its
50 % duty point (closed half the time) at the same slider position at every width.
It narrows the spread rather than removing it: `wdsp_channel_test` pins that at
level 15 the gate is open in at most half the blocks at every width from ±1500 to
±6000 Hz, and a narrower filter still needs a few more levels than a wide one.

`W` is the filter half-width, `(high − low) / 2`. With `u = log10(W / 3000 Hz)`, the
uncompensated level at which noise alone has 50 % duty on WDSP 2.2.0 is

    N(W) = 44.01 − 103.21·u + 34.80·u²

fitted over 1500..8000 Hz (max residual 1.9 levels, rms 1.0). The offset is
`N(W) − (−0.3)`: it moves noise-alone's 50 % point to level −0.3 at every width,
which is where WDSP 2.11 put it at ±6000 Hz, and where noise held the gate closed
from level 1. The offset is +6.7 at ±8000, +16.4 at ±6000, +23.1 at ±5000, +52.7 at
±2500 and +78.5 at ±1500. `L_eff = L + offset` is not clamped to 100, so the slider
keeps its full travel above the noise point at a narrow filter.

**How the fit was made.** WDSP 2.2.0's FM PLL no longer delays its phase update by
a sample (`fmd.c`), so the demodulator reads less noise above 5 kHz and every
width's noise point rose by about 17 to 22 levels against 2.11. The first fit
(2.11, over 1500..6000 Hz) was made on the full HL2 receive chain: 20 s of noise
per level after a 2 s settle, a 2 ms window counted as not muted when its audio was
at least 1 % (−40 dB) of the same noise with the squelch off, median of 8 seeds.
The 2.2.0 points are that data moved by a measured shift: one probe, run on 2.11
and 2.2.0, read the 50 % point from `fmSquelchGateOpen()` per 256-sample block,
6 s of noise after a 0.5 s settle, median of 8 seeds, at the channel settings of
`wdsp_channel_test`. That probe reads 1 to 9 levels above the original method,
most at narrow filters, which is why the shift and not its raw reading was used.
Above ±5500 Hz, where 2.11 was already closed from level 1, the shift is taken as
the 2.2.0 reading less ±5500's probe bias. With the compensation applied the probe
reads the same per-width 50 % point on 2.2.0 as on 2.11 (±1500: 10.3 against 9.6,
±2500: 4.6 against 4.9, in the probe's own scale), and noise holds the gate closed
from level 1 at ±7000 and ±8000 in 8 of 8 seeds.

**Outside the fitted range the half-width is held at the nearer end, not
extrapolated.**

- **Above ±8000 Hz** the offset stays at +6.7.
- **Below ±1500 Hz** the offset stays at +78.5. Noise alone then reaches 50 % duty
  above the common position, about 30 levels higher at ±1000 Hz.

Constants: `WdspChannel::kFmSquelchFitMinHalfWidthHz`,
`kFmSquelchFitMaxHalfWidthHz`, `fmSquelchNoiseLevelForHalfWidth()`,
`fmSquelchWidthOffsetLevels()`, `fmSquelchThresholdFor()`. The threshold is
re-applied on every filter change in FM, on a mode change and on a channel rebuild.

The fit was made at the RX detector's 5000 Hz deviation (`Config::fmDeviationHz`),
which scales `fmsq`'s input (`fmd.c`: `audio = again · …`, `again = rate /
(deviation · 2π)`). The HL2 receive chain never changes it. A backend that does
would move the noise point down by `50 · log10(5000 / deviation)` levels (inferred
from the source, not measured). The FM limiter
(`SetRXAFMLimRun`) acts on `fmd`'s output after the de-emphasis and audio filters,
not on the `audio` buffer `fmsq` reads, so it does not change the gate.

**What it does not address.**

- **Modulation depth.** A modulated signal raises `avnoise` too, and at a filter
  that is narrow for the deviation it closes the gate at lower levels than an
  unmodulated carrier of the same strength. The compensation is fitted to noise
  alone and does not correct this.
- **The chatter band.** Between the level where noise alone always opens and the
  level where it always closes, the gate chatters. That band is wider at narrow
  filters (about 6 levels at ±8000, 14 at ±2500, 29 at ±1500, measured offline on
  WDSP 2.11). One offset
  per width aligns the 50 % point only, not both edges.

## C: the gate on the slider

WDSP patch 24 (`third_party/wdsp/AETHERSDR-PATCHES.md`) publishes `fmsq`'s gate
once per block. `WdspChannel::fmSquelchGateOpen()` reads it while the stage runs.
The HL2 receive DSP passes each block's reading through `SquelchGateReporter`,
which publishes a change at most every 100 ms of processed audio, and the backend
sends it as `SliceDelta::squelchGate`. The backend lists the modes it reports in
`RadioCapabilities::squelchGateModes`. In those modes, with SQL enabled, the RX
applet and each VFO flag use the gate of their own slice. The SQL slider fill
dims when the gate closes and the tooltip follows every change. The accessible
description keeps the last state that held for 250 ms. It clears immediately
when the gate becomes unavailable or the slider switches slices.
