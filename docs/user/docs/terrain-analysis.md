---
title: "Terrain Analysis"
slug: "/terrain-analysis"
description: "Terrain Analysis shows how strong a horizontal HF antenna is at each takeoff angle, for its height and the shape of the ground in front of it."
status: "Experimental"
applies_to: ["All radios"]
platforms: ["Linux", "macOS", "Windows"]
---

:::info[Status]

**Status:** Experimental · **Applies to:** All radios · **Platforms:** Linux, macOS, Windows

:::

**Terrain Analysis** answers one question: with this antenna, at this height, over this ground, in this direction, how strong are you at each takeoff angle? Use it to compare heights, bands and directions before you move an antenna.

It works with no radio connected, and it never transmits or controls the radio.

## Requirements

- A horizontally polarized antenna between 1.8 and 54 MHz: a dipole, a Yagi, or a stack of up to four of the same kind.
- For your own ground, either a `.PRO` terrain profile, the format HFTA uses, or your position and an internet connection.

## Using Terrain Analysis

Open it from **Tools → Terrain Analysis...**. It starts with a dipole over level ground.

<img src="/img/screens/terrain-analysis.png" width="1120" alt="Terrain Analysis window. Controls on the left: Terrain with Level ground and Open .PRO file..., Terrain from elevation maps with a position field, Bearing and Allow elevation downloads, and Antenna with Frequency 14.200 MHz, Type Dipole, Units Feet and four heights. On the right, a plot of gain against takeoff angle with two curves, a readout of the strongest angle, Keep curve and Clear kept buttons, and a plot of the ground with the antenna at its left edge." />

*A dipole at 70 ft compared with the same dipole at 35 ft, over level ground.*

1. Set **Frequency**, **Type** and **Height 1**. For a stack, set **Height 2** to **Height 4** too, and tick **Out of phase** for an antenna fed opposite to the first.
2. Choose the terrain, as described below.
3. Pick your **Soil**.

The results follow every change. The upper plot shows gain against takeoff angle, with level ground as a dashed line for comparison. The lower plot shows the ground, with the antennas at the left edge.

Point at the upper plot to read the gain at an angle. With the keyboard, tab to the plot and use the arrow keys, **Page Up**, **Page Down**, **Home** and **End**.

Closing the window keeps the terrain and the kept curves until you quit AetherSDR.

### Comparing heights, bands or directions

Press **Keep curve** to leave the current curve on the plot, then change something. Up to four curves can be kept, each labeled with its settings. **Clear kept** removes them.

### Terrain from a file

Press **Open .PRO file...**. If the file doesn't say whether it is in feet or meters, AetherSDR asks you.

### Terrain from elevation maps

AetherSDR can make the profile from public elevation data, 4.4 km (2.7 miles) out from the antenna.

1. Type the antenna's latitude and longitude in decimal degrees, or press **Use radio's GPS position**.
2. Set the **Bearing**, in degrees from true north.
3. Tick **Allow elevation downloads**.
4. Press **Get terrain**.

After that, changing **Bearing** turns the terrain at once.

:::note[What a download shows]

Downloads are off until you allow them. They come from Amazon's servers, which see your internet address and which map square you asked for, 2.4 to 4.9 km across. They don't see your exact position or the bearing, and AetherSDR doesn't save your position.

The map squares stay on your computer, so the same area works again without a download. Their file names show which areas you looked at. **Delete map data** removes them.

:::

## Reference

| Control | Meaning |
|---|---|
| **Level ground** | Goes back to flat ground. |
| **Units** | Feet or meters, for heights and plots. Remembered. |
| **Height 1** to **Height 4** | Antenna heights above the ground at the antenna, up to 1,000 ft (304 m). |
| **Soil** | Sets **Conductivity** and **Dielectric**. Changing either one yourself selects **Custom**. |
| **Method** | **Full wave** is the more accurate on most terrain. **Rays** can be better where the ground falls away steeply, by about 8 degrees or more. |

### Limits

- The results don't match every published HFTA example, so the tool is experimental.
- The terrain is a slice in one direction. Trees, buildings and ground to the sides are left out.
- Only the forward direction is traced, which matters for a dipole.
- Stacked antennas are treated as not affecting each other, which overstates the gain of close spacings.
- An antenna's own gain is fixed, and doesn't follow how a low antenna changes near the ground.
- Angles below 1 degree are not shown.
- From a high mountain the curve can look jagged, because the real peaks and nulls lie closer together than the 0.25 degree steps.
- Map heights can be of treetops or roofs in some regions.

## Troubleshooting

### "This area is not saved on this computer"

Elevation downloads are off.

1. Tick **Allow elevation downloads**.
2. Press **Get terrain** again.

### "The map server could not be reached"

1. Check your internet connection and any firewall or proxy.
2. Press **Get terrain** again.

### "Calculating..." stays for several seconds

Long profiles at high frequencies take longest, up to 12 seconds on a desktop computer and more on a Raspberry Pi. You can keep using AetherSDR meanwhile.

## See also

- [AetherMap](./psk-reporter-map.md)
- [AetherSweep](./aethersweep.md)
- [AetherLab](./aetherlab.md)
