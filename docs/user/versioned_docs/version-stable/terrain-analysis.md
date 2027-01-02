---
title: "Terrain Analysis"
slug: "/terrain-analysis"
description: "Terrain Analysis shows how strong an HF antenna is at each takeoff angle, for its height and the shape of the ground in front of it."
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

- An antenna between 1.8 and 54 MHz: a wire, a beam, a stack of up to four beams or dipoles, a vertical, or your own from a NEC file.
- For your own ground, either a `.PRO` terrain profile, the format HFTA uses, or your position and an internet connection.

## Using Terrain Analysis

Open it from **Tools → Terrain Analysis...**. It starts with a dipole over level ground.

<img src="/img/screens/terrain-analysis.png" width="1160" alt="Terrain Analysis window. At the left, the tabs Level ground, Terrain file and Elevation map. At the top, buttons for the bands from 160m to 6m, Keep curve and Clear kept. The large picture shows the ground with the antenna at its left and its pattern as a lit lobe above it, with the strongest gain and its angle in large figures, and a mast with the antenna's height beside it. Below it, a plot of gain against takeoff angle with two curves, and controls for the antenna, method, frequency, four heights, conductivity, dielectric constant, soil and units." />

*A dipole at 70 ft compared with the same dipole at 35 ft, over level ground.*

1. Pick a band at the top, or set the exact frequency with the **MHz** knob.
2. Choose the **Antenna** and set **Height 1**. For a stack, set **Height 2** to **Height 4** too, and press **Reversed** under an antenna fed opposite to the first. Antennas that are not stacked show their own settings there instead.
3. Choose the terrain at the left, as described below. A lit dot marks the one in use.
4. Pick your **Soil**.

The pictures follow every change. You can also drag an antenna up and down the **Mast**, and click a knob's number to type a value.

### Reading the pictures

The large picture is the ground in front of the antenna, with the antenna's light over it:

- The bright outline reaches further out at the angles where you are stronger. The gold dot is the strongest.
- Bright ground is in the antenna's sight. Dull ground lies behind a hill.
- The figures at the top right are the strongest gain and how much of it you owe to the terrain: the difference from level ground at the same angle.
- Heights are usually drawn larger than distances, so that you can see them. The angles are stretched with them, so a hill blocks the same angles here as it does outside. The words beside the terrain's name say by how much.

The plot below it shows the same gain against takeoff angle, to read and compare exactly. Level ground is a dashed line in both.

Point at either picture to read the gain at an angle. With the keyboard, tab to one and use the arrow keys, **Page Up**, **Page Down**, **Home** and **End**.

Closing the window keeps the terrain and the kept curves until you quit AetherSDR.

### Choosing the antenna

The antennas are typical designs, and your own may have another gain. If you know yours, use one of the two **My own** entries at the end of the list.

#### Wires

**Inverted V**, **End-fed half wave**, **Off-center-fed dipole** and **Horizontal loop** have two settings:

- **Cut for** is the band that gives the wire its length. To see an 80 m wire on 20 m, pick **20m** at the top and **80m** here.
- **Turned** is how far the antenna is turned away from the direction you look in. At 0 the wire runs across it. Away from the band it is cut for, a wire can be strong in one direction and weak in the next, so try several.

The height of an inverted V is that of its middle. Its legs fall 30 degrees.

#### Beams

- **Yagis** are for one band. The elements are:

  | Yagi | Boom length | Gain in free space |
  |---|---|---|
  | 2 elements | 0.14 wavelength | 6.6 dBi |
  | 3 elements | 0.35 wavelength | 8.4 dBi |
  | 4 elements | 0.5 wavelength | 9.6 dBi |
  | 5 elements | 0.7 wavelength | 10.7 dBi |
  | 6 elements | 0.9 wavelength | 11.2 dBi |
  | 8 elements | 1.4 wavelengths | 12.6 dBi |

- The smaller beams are:

  | Beam | Gain in free space |
  |---|---|
  | Hexbeam | 5.2 dBi |
  | Moxon | 6.1 dBi |
  | 2-element quad | 7.4 dBi |
  | Trap tribander, 3 elements on a 14 ft (4.2 m) boom | 6.9 dBi on 20 m, 5.8 dBi on 15 m, 7.8 dBi on 10 m |

- **Stacks** count what the antennas do to each other, which depends on their spacing and on **Reversed**.

#### Verticals

- **Ground vertical** stands on the ground. **Radials** is how many lie on the soil around it, each a quarter wavelength long. They are calculated as wires 5 mm (0.2 in) above the soil, not as buried ones. With fewer than 8, the gain can be off by several dB.
- **Raised vertical** stands over four radials in the air. **Height 1** is the height of the radials.
- **Length** sets how tall either one is. At 0 it is a quarter wavelength. A shorter one is tuned with a coil at its foot, which costs some power. Lengths from 1/20 to 5/8 of a wavelength can be calculated. Below about 1/8, expect an error of up to 1 dB.
- **Vertical dipole** is a half wavelength tall. **Height 1** is the height of its lower end.

#### Your own antenna

- **My own, by gain** takes the **Gain** of a horizontal beam or dipole in free space, in dBi. If you have it in dBd, add 2.15.
- **My own, NEC file** reads an antenna model made with EZNEC, 4nec2 or another NEC-2 program. Press **Open...** to choose it. The antenna must point along the file's x axis, or use **Turned** to turn it. **Height 1** is added to the heights in the file. It starts at 0 if the file has a ground, and its antenna is then at the height you gave it there.

  The soil and the frequency come from the window, not from the file. Only antennas made of wires can be used, with up to 2,000 segments, and all of them must be above the ground. For good results, keep each segment shorter than a tenth of a wavelength on the highest band you look at.

### Comparing heights, bands or directions

Press **Keep curve** to leave the current curve in the pictures, then change something. Up to four curves can be kept, each labeled with its settings. **Clear kept** removes them.

### Terrain from a file

Select **Terrain file** and press **Open .PRO file...**. If the file doesn't say whether it is in feet or meters, AetherSDR asks you.

### Terrain from elevation maps

AetherSDR can make the profile from public elevation data, 4.4 km (2.7 miles) out from the antenna.

1. Select **Elevation map**.
2. Type the antenna's latitude and longitude in decimal degrees, or press **Use radio's GPS position**.
3. Turn the compass to the direction to look at, or type the bearing in its middle, in degrees from true north.
4. Tick **Allow elevation downloads**.
5. Press **Get terrain**.

After that, turning the compass turns the terrain with it.

:::note[What a download shows]

Downloads are off until you allow them. They come from Amazon's servers, which see your internet address and which map square you asked for, 2.4 to 4.9 km across. They don't see your exact position or the bearing, and AetherSDR doesn't save your position.

The map squares stay on your computer, so the same area works again without a download. Their file names and dates show which areas you looked at, and when. **Delete map data** removes them.

:::

## Reference

| Control | Meaning |
|---|---|
| **Level ground** | Goes back to flat ground. |
| **Units** | Feet or meters, for heights and pictures. Remembered. |
| **Height 1** to **Height 4** | Antenna heights above the ground at the antenna, up to 1,000 ft (304.8 m). |
| **Cut for**, **Turned**, **Length**, **Radials**, **Gain** | Settings of the chosen antenna. See [Choosing the antenna](#choosing-the-antenna). |
| **Soil** | Sets **Conduct.** (conductivity in siemens per meter) and **Dielectric** (the dielectric constant). Changing either one yourself selects **Custom**. |
| **Method** | **Full wave** is the more accurate on most terrain. **Rays** can be better where the ground falls away steeply, by about 8 degrees or more. Wires, verticals, small beams and NEC files always use **Full wave**. |

### Limits

- The results don't match every published HFTA example, so the tool is experimental.
- The terrain is a slice in one direction. Trees, buildings and ground to the sides are left out.
- Only the forward direction is traced, which matters for a dipole.
- Antennas lower than about a tenth of a wavelength are less certain.
- The soil is the same all along the terrain. A vertical near the sea can be much stronger at low angles than shown.
- The ground under the antenna is taken as level, also on a slope.
- Angles below 1 degree are not shown.
- From a high mountain the curve can look jagged, because the real peaks and nulls lie closer together than the 0.25 degree steps.
- Map heights can be of treetops or roofs in some regions.

## Troubleshooting

### "This antenna could not be calculated"

- Raise the antenna: no part of it can touch the ground. An 80 m quad needs more than 35 ft (11 m).
- With a NEC file, the message says what is wrong. If the segments are too long for the band, divide the wires into more of them in the program that made the file.

### A NEC file can't be opened

The message says what is wrong and, where it can, in which line. The antenna you had before stays in use. Change the file in the program that made it:

- **It is not supported:** the file uses something other than wires, such as surface patches, or a feed other than a voltage.
- **Wires cross, overlap or almost touch:** wires must meet exactly at the ends of segments. Split a wire where another one crosses it.
- **A wire touches the ground:** this happens in a file that has its own ground. Raise the antenna a little. A vertical needs radials just above the ground instead of a connection to it.

### "This area is not saved on this computer"

Elevation downloads are off.

1. Tick **Allow elevation downloads**.
2. Press **Get terrain** again.

### "The map server could not be reached"

1. Check your internet connection and any firewall or proxy.
2. Press **Get terrain** again.

### "The map server asked for a pause"

The server is busy. Wait a minute, then press **Get terrain** again.

### "The map has no usable data here"

The public map has a gap in this area. Try a position nearby, or use a `.PRO` file.

### "Calculating..." stays for several seconds

Long profiles at high frequencies take longest, up to 12 seconds on a desktop computer and more on a Raspberry Pi. A NEC file with 2,000 segments takes about 4 seconds more, and longer on a Raspberry Pi. You can keep using AetherSDR meanwhile.

## See also

- [AetherMap](./psk-reporter-map.md)
- [AetherSweep](./aethersweep.md)
- [AetherLab](./aetherlab.md)
