# Terrain analysis

`src/core/terrain/` computes the elevation pattern of HF antennas over a
terrain profile (RFC #8389). The ray models are a C++ port of
[OpenHFTA](https://github.com/RioDXGroup/openhfta). The full wave comes
from [LU5DX Terrain Analyzer](https://github.com/LU5DX/lu5dx-terrain-analyzer).

The operator's window is **Tools → Terrain Analysis...**
(`src/gui/TerrainAnalysisWindow.cpp`, user guide in
`docs/user/docs/terrain-analysis.md`). It reaches the engine only through
`TerrainAnalysisModel`, which calculates on the thread pool, drops out-of-date
results and keeps positions for the session only. Its pictures are `StageView`s
like AetherTX's: `TerrainSceneView` draws the ground and the pattern in one
affine space, so a stretch of the heights bends the angles with them and a ray
meets the hill it meets outside; `TerrainGainView` is the same pattern against
the angle. They move from one result to the next, and not with reduced motion.

## Antennas

`terrainAntennaSources()` solves the currents of the whole antenna system and
hands the engines each antenna's field as if in free space; the engines add the
terrain. The square of that field is the gain, so the power the antennas really
take is counted once, there.

- **Horizontal antennas:** every element, of every antenna in the stack, is one
  half-wave current. Mutual impedances are by the induced-EMF method. The real
  ground under the antennas adds an exact Sommerfeld integral over plane waves,
  with the ground taken as level.
- **Yagis:** the designs in `TerrainAntennaModel.cpp` are given by each element's
  reactance, so they hold at any frequency and tubing diameter.
- **Verticals:** a quarter-wave current over a complete ground screen
  (36.5 ohms), or over four raised radials, whose resistance comes from the same
  integral. `FullWave` only: rays were not checked for them, and were up to 13 dB
  off in LU5DX's own comparison.
- **`Reference`** keeps OpenHFTA's fixed antennas.

Checked against NEC-2 (nec2++ 2.3.6, Sommerfeld ground, aluminum tubing), at 1 to
35 degrees within 10 dB of each peak. Soils are average, poor, good and sea water;
most cases are at 14.2 MHz, with some at 3.6 and 28.5 MHz. Each case counts its
worst angle:

| Antenna | Cases | Median | 95th percentile | Worst |
|---|---|---|---|---|
| Dipole, 0.1 wavelength up or more | 30 | 0.01 dB | 0.03 dB | 0.03 dB |
| Yagi, the same | 150 | 0.13 dB | 0.59 dB | 1.6 dB |
| Two to four dipoles | 32 | 0.08 dB | 0.58 dB | 0.74 dB |
| Two to four Yagis | 192 | 0.14 dB | 0.86 dB | 2.1 dB |
| Raised vertical, 0.1 wavelength up or more | 22 | 0.10 dB | 0.33 dB | 0.37 dB |
| Dipole or Yagi at 0.05 wavelength | 28 | | | 1.0 dB |
| Raised vertical at 0.03 to 0.05 wavelength | 8 | 0.08 dB | 0.13 dB | 0.14 dB |

The NEC-2 models, to repeat this:

- **Horizontal:** straight elements of 25 mm diameter at 14.2 MHz, in proportion
  to the wavelength on other bands. Each has 15 segments and a conductivity of
  3.5e7 S/m. The second element is fed in its middle with 1 V, or -1 V if
  reversed. The dipole is 0.4774 wavelength long.
- **Raised vertical:** 0.2375 wavelength tall and 25 mm in diameter, over four
  radials as long and 2 mm in diameter, at every frequency. Each wire has 15
  segments and no loss. The feed is the lowest segment, and the pattern is along
  a radial.
- **Heights, in wavelengths:** single horizontal antennas at 0.05, 0.1, 0.2, 0.35,
  0.6, 1 and 2. Pairs from 0.5, spaced 0.25, 0.5 and 0.75, in and out of phase.
  Fours at 0.5, 1, 1.5 and 2, all in phase and with the upper two reversed.
  Verticals at 0.03, 0.05, 0.1, 0.2, 0.35 and 0.5. At 3.6 and 28.5 MHz, a dipole, a
  3-element Yagi and a raised vertical at 0.1, 0.3 and 0.6 over average soil.
- **Soils** (dielectric constant, S/m): average 13, 0.005; poor 5, 0.001; good 20,
  0.0303; sea 81, 5.

| Yagi | Element positions, wavelengths | Element lengths, wavelengths |
|---|---|---|
| 2 | 0, 0.14 | 0.4987, 0.4774 |
| 3 | 0, 0.17, 0.35 | 0.5024, 0.4774, 0.4536 |
| 4 | 0, 0.115, 0.294, 0.5 | 0.5381, 0.4774, 0.469, 0.465 |
| 5 | 0, 0.127, 0.252, 0.476, 0.7 | 0.4983, 0.4774, 0.456, 0.4639, 0.4594 |
| 6 | 0, 0.135, 0.299, 0.53, 0.664, 0.9 | 0.5151, 0.4774, 0.4665, 0.4431, 0.4509, 0.451 |
| 8 | 0, 0.152, 0.3, 0.457, 0.672, 0.897, 1.144, 1.4 | 0.508, 0.4774, 0.4638, 0.4454, 0.4499, 0.443, 0.4518, 0.4485 |

The ground vertical has no such check, because NEC-2 cannot model buried radials.
Over a perfect conductor it gives the textbook 5.1 dBi.

## Models

| `TerrainModel` | Method |
|---|---|
| `FullWave` (default) | Marches the whole field over the ground (split-step parabolic equation), with soil losses and the earth's curvature |
| `LossyGround` | Rays, with full Fresnel reflection at every bounce and edges of finite conductivity (Luebbers, *IEEE Trans. Antennas Propag.* 32(1), 1984) |
| `Reference` | Rays as OpenHFTA traces them, with perfectly conducting edges (Kouyoumjian and Pathak, 1974) |

`Reference` exists to check the port and should not be offered to operators.

`LossyGround` and `Reference` average each angle with its neighbours, over 1.25
degrees. `FullWave` does not.

## Why the full wave is the default

Both models were compared with a third method, the method of moments, using the
solver in LU5DX's repository. The rule was fixed first: the model with the lower
95th-percentile error becomes the default. The 51 cases are nine test profiles
and eight real sites cut to 30 m steps, at 7.1 to 21.2 MHz and 10 to 20 m high,
over perfectly conducting ground. Angles are 2 to 34.5 degrees, within 10 dB of
the peak, with both sides averaged alike.

| Error | `FullWave` | `LossyGround` |
|---|---|---|
| Median | 0.2 dB | 0.4 dB |
| 95th percentile | 1.2 dB | 3.7 dB |
| Worst | 4.2 dB | 9.6 dB |

On ground with one or two gentle bends the two are about equal, and the rays are
sometimes better.

## Validation

"Near the peak" means within 10 dB of the strongest angle. Angles are 0.75 to
35 degrees unless stated.

| Check | Result |
|---|---|
| `FullWave` against LU5DX's JavaScript: 16 cases | Equal to 8 digits |
| The same, vertical polarization over average soil: 22 cases | Equal to 8 digits |
| `FullWave`, level ground, against the sources and their Fresnel reflection: 1,040 cases with a dipole at 35 to 1,000 ft, a vertical on the ground or a raised one at 1 to 1,000 ft, over eight soils from 0 to 5 S/m with dielectric 2 to 81, 1.8 to 50.1 MHz, 1 to 35 degrees | Within 0.6 dB near the peak; within 0.2 dB over average soil |
| The same at 14.2 MHz only, 408 cases: every antenna and stacks, 0.1 to 2 wavelengths up, over average, poor and very good soil and the sea, 4 to 35 degrees | Within 0.2 dB near the peak |
| `FullWave`, vertical polarization, over five terrains with average soil, against LU5DX's boundary-integral solver, 5 to 35 degrees | 0.04 to 0.36 dB rms, worst 0.8 dB |
| `FullWave`, level ground, against NEC-2 (Sommerfeld ground), dipole at 35 to 100 ft | Within 0.7 dB near the peak |
| The same, 3-element Yagi, pattern shape only | Within 0.1 dB near the peak |
| `FullWave`, one conducting wedge, 5 shapes, against the exact series | Median 0.03 to 1.1 dB, worst 7.9 dB near the peak |
| `LossyGround`, the same wedges | Median 0.1 to 0.3 dB, worst 1.5 dB near the peak |
| `LossyGround`, level ground, against the exact image solution | Within 0.002 dB |
| `FullWave`, rolling ground with five bends, against the method of moments, 3 to 33 degrees | Within 0.9 dB; `LossyGround` misses by up to 5.1 dB |
| `Reference` against OpenHFTA built in double precision: 720 cases, 99,360 angles | 99.9% within 0.21 dB |

For verticals over poor conductors, including fresh water, `FullWave` departs
from LU5DX's engine: the wave along the ground is given a least fade with height.
Without it, 0 S/m gave meaningless gains and less than about 0.0003 S/m was up to
4 dB off.

The full wave's worst wedge falls 8.5 degrees beyond its edge, and the miss is at
2.25 degrees.

OpenHFTA's normal single-precision build differs from its double-precision build
by more than 2.7 dB at 5% of angles. Compare against the double-precision
build.

Lossy edges have no independent check yet, and the published HFTA examples below
do not all pass. The feature stays experimental.

## Limits

- One direction at a time, along a two-dimensional slice. No trees, buildings or
  ground to the sides.
- Only the forward direction is traced, which matters for a dipole.
- The antennas are typical designs, not the operator's. Their currents are solved
  over level ground, also on a slope.
- One kind of soil along the whole profile. LU5DX's engine also has sea beyond a
  shore, which matters most for verticals and is not ported.
- The first two angles, 0.25 and 0.5 degrees, are not modelled, and `FullWave` is
  unreliable up to about 1 degree.
- `FullWave` is weaker where the ground falls steeply, by about 8 degrees or more.
- The ray models drop points that differ in height from the last kept point by
  less than an eighth of a wavelength. This can move the start of a slope, or
  turn a cliff after level ground into a gentler slope.
- Profiles reach 50,000 ft at most, with at most 20,000 ft between the lowest and
  highest point. The longest takes 12 seconds at 54 MHz on a
  desktop computer; 14,400 ft at 14 MHz takes 0.1 seconds. The ray models
  take up to about 8 seconds, on a bowl-shaped profile of 1,000 points.

## Terrain from public elevation data

`TerrainElevationSource` makes a profile for a position and a direction: 147
points, 30 m apart, out to 4,380 m. It reads
[AWS Terrain Tiles](https://registry.opendata.aws/terrain-tiles/), which cover
the world and need no account.

**It is off until the operator turns it on**, because a download tells the map
server roughly where the station is. The source itself enforces this, so no
caller can forget to check.

- **What the server learns:** the operator's internet address, and that someone
  there is interested in one map square, 2.4 to 4.9 km across. Every profile from
  that square asks for the same whole block of 9 to 25 squares, so the requests
  show neither the exact position nor the direction.
- **What is kept:** the newest 400 tiles, about 40 MB, in the application's cache
  folder. Their names show which squares were used. `clearCache()` deletes them.
  Positions are not stored or logged.
- **Turning it off** stops every download under way, whoever started it. Tiles already kept still work.
- **Server errors:** nothing is retried by itself. If the server refuses or
  has an error, no source sends a request for a minute.

`TerrainElevationSource::attribution()` must be shown wherever a profile is.

Checked against the USGS point service at ten points on two profiles: within
1.6 m. Known limits:

- Heights are of the ground, or of the treetops and roofs, depending on the
  region's source.
- Where the station is at or above sea level, anything lower counts as water at
  sea level. Dry land below sea level is then up to a few metres too high.
- Positions beyond 84 degrees north or south are refused.

## Comparison with published HFTA examples

These rules were fixed before any published result was read. The Git history
cannot show this, because the rules and the results were committed together.

- **Settings:** the example's own terrain, frequency, heights and antenna, with
  the model under test. Soil is as stated, or average (13, 0.005 S/m) if not stated.
- **Angles:** every whole degree from 1 to 20, or those the example gives.
- **Null rule:** an angle is left out if the published curve is more than 10 dB
  below its own peak there.
- **Pass:** every remaining angle is within 3 dB, with no level or angle shift
  applied. Values read off a plot carry their reading error, stated per example.
- **Examples:** the level-ground curves in the HFTA manual (Fig 4), and the
  K5ZD, K1EA, NT1Y and JA3USA terrains in N6BV's 2014 Sea-Pac talk, chosen
  before any was run.

### Result: not passed

This comparison was made with the fixed antennas the engine had at first, as in
`Reference`. It was not repeated with the solved ones, whose Yagis have 0.2 to
1.4 dB more gain than those.

Terrain and gain were both read off the published plots, so the terrain carries
an error of one to two feet at each point. "Spread" is the range of results over
40 runs with random errors of that size.

| Example (14.2 MHz) | `FullWave` median, worst | Over 3 dB | `LossyGround` median, worst | Over 3 dB |
|---|---|---|---|---|
| Level, 70 ft | 0.3, 0.9 dB | None | 0.3, 0.9 dB | None |
| Level, 100 ft | 0.4, 1.7 dB | None | 0.4, 1.7 dB | None |
| NT1Y | 0.6, 4.2 dB | 1 and 20 degrees | 0.2, 1.9 dB | None |
| K1EA, tower moved back | 0.7, 2.0 dB | None | 0.8, 1.8 dB | None |
| K1EA | 0.4, 3.5 dB | 1 degree | 0.7, 4.1 dB | 8 degrees |
| K5ZD | 2.2, 3.1 dB | 11 degrees | 2.0, 4.6 dB | 4, 11, 12 and 13 degrees |
| JA3USA | 1.0, 15.4 dB | 1, 2 and 3 degrees | 0.8, 9.1 dB | 1, 2 and 3 degrees |

`FullWave` passes three of the seven and `LossyGround` four. HFTA is itself a ray
method, so agreeing with it is not the same as being right.

- **K1EA and K5ZD with `LossyGround`:** the published values lie inside the
  spread, except K5ZD at 4 degrees, 0.8 dB outside it. These plots cannot settle the question.
- **JA3USA:** the published values lie outside the spread, so this is
  unexplained. OpenHFTA's own build gives the same low result on this terrain.

Settling it needs the original `.PRO` files, or results from HFTA on a profile
whose numbers are known.
