# Terrain analysis engine

`src/core/terrain/` computes the elevation pattern of horizontally polarized HF
antennas over a terrain profile (RFC #8389). The engine is a C++ port of
[OpenHFTA](https://github.com/RioDXGroup/openhfta).

## Models

| `TerrainModel` | Reflection | Terrain edges |
|---|---|---|
| `Reference` | As OpenHFTA | Perfectly conducting (Kouyoumjian and Pathak, 1974) |
| `LossyGround` (default) | Full Fresnel amplitude and phase at every bounce, at the grazing angle to the slope | Finite conductivity (Luebbers, *IEEE Trans. Antennas Propag.* 32(1), 1984) |

`Reference` exists to check the port and should not be offered to operators.

## Validation

"Near the peak" means within 10 dB of the strongest angle. Angles are 0.75 to
35 degrees.

| Check | Result |
|---|---|
| `Reference` against OpenHFTA built in double precision: 720 cases, 99,360 angles | 99.9% within 0.21 dB |
| `LossyGround`, level ground, against the exact image solution: 5 bands, 4 heights, 3 soils | Within 0.001 dB near the peak |
| `LossyGround`, level ground, against NEC-2 (Sommerfeld ground), dipole at 35 to 100 ft | Within 1.2 dB near the peak |
| The same, 3-element Yagi, pattern shape only | Within 0.3 dB near the peak |
| One conducting wedge, 5 shapes, against the exact series | Median 0.1 to 0.3 dB, worst 1.5 dB near the peak |

OpenHFTA's normal single-precision build differs from its double-precision build
by more than 2.7 dB at 5% of angles. Compare against the double-precision
build.

Lossy edges have no independent check yet, and the published HFTA examples below
do not all pass. The feature stays experimental.

## Limits

- One direction at a time, along a two-dimensional slice. No trees, buildings or
  ground to the sides.
- Stacked antennas do not affect each other, which overstates the gain of close
  spacings.
- Only the forward direction is traced, which matters for a dipole.
- An antenna's own gain is fixed, and does not follow how a low antenna changes
  near the ground.
- The first two angles, 0.25 and 0.5 degrees, are not modelled.

## Comparison with published HFTA examples

These rules were fixed before any published result was read.

- **Settings:** the example's own terrain, frequency, heights and antenna, with
  `LossyGround`. Soil is as stated, or average (13, 0.005 S/m) if not stated.
- **Angles:** every whole degree from 1 to 20, or those the example gives.
- **Null rule:** an angle is left out if the published curve is more than 10 dB
  below its own peak there.
- **Pass:** every remaining angle is within 3 dB, with no level or angle shift
  applied. Values read off a plot carry their reading error, stated per example.
- **Examples:** the level-ground curves in the HFTA manual (Fig 4), and the
  K5ZD, K1EA, NT1Y and JA3USA terrains in N6BV's 2014 Sea-Pac talk, chosen
  before any was run.

### Result: not passed

Terrain and gain were both read off the published plots, so the terrain carries
an error of one to two feet at each point. "Spread" is the range of results over
40 runs with random errors of that size.

| Example (14.2 MHz) | Median difference | Worst | Angles over 3 dB |
|---|---|---|---|
| Level, 70 ft | 0.3 dB | 1.0 dB | None |
| Level, 100 ft | 0.4 dB | 1.7 dB | None |
| NT1Y | 0.2 dB | 1.9 dB | None |
| K1EA, tower moved back | 0.8 dB | 1.8 dB | None |
| K1EA | 0.7 dB | 4.1 dB | 8 degrees |
| K5ZD | 2.0 dB | 4.5 dB | 4, 11, 12 and 13 degrees |
| JA3USA | 0.8 dB | 9.1 dB | 1, 2 and 3 degrees |

- **K1EA and K5ZD:** the published values lie inside the spread, except K5ZD at
  4 degrees, 0.8 dB outside it. These plots cannot settle the question.
- **JA3USA:** the published values lie outside the spread, so this is
  unexplained. OpenHFTA's own build gives the same low result on this terrain.

Settling it needs the original `.PRO` files, or results from HFTA on a profile
whose numbers are known.
