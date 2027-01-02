---
title: "Diversity and ESC"
slug: "/diversity-and-esc"
description: "Diversity reception uses two SCUs to receive the same signal from two different antennas simultaneously."
status: "Supported"
applies_to: ["FlexRadio"]
---

:::info[Status]

**Status:** Supported · **Applies to:** FlexRadio

:::

Diversity reception uses two SCUs to receive the same signal from two different antennas simultaneously. **ESC (Enhanced Signal Clarity)** combines these signals with adjustable phase and gain to steer nulls toward interference and peaks toward desired signals — real-time antenna beamforming from your shack.

## Requirements

| Requirement | Details |
|-------------|---------|
| **Radio** | A dual-SCU FlexRadio. AetherSDR reads diversity support from the radio model's capabilities (as FlexLib does), so dual-SCU models including the ML, CL, MLS and CLS variants show the DIV button |
| **Antennas** | Two antennas connected to different ports (e.g., ANT1 + ANT2, or ANT1 + RX_A) |
| **License** | DIV_ESC feature requires SmartSDR+ or higher |
| **Firmware** | v4.x recommended |

Single-SCU radios (for example the FLEX-6400 and FLEX-6500) do not support diversity mode, and the DIV button does not appear. Diversity is a FlexRadio feature; it is not offered on other radio families.

## Setup

1. Open the VFO widget's **Audio tab** (speaker icon)
2. Scroll to the bottom — the **DIV** button appears alongside the L/R audio pan slider
3. Click **DIV** to enable diversity reception

The radio will create a child slice on the second SCU. You'll see a second VFO overlay appear on the panadapter with a different antenna assignment.

The second slice starts with the first one's AGC and squelch. It also gets the volume and mute, if ESC is off and the first slice plays the radio's own audio. After that, each slice has its own. Without ESC, the radio plays one antenna in each ear, so the two **L/R** settings differ on purpose.

To turn diversity off, click **DIV** again on the parent slice. The remaining slice's **L/R** audio pan returns to center, even if you had it to one side before you turned diversity on.

## Using diversity and ESC

### How diversity works

When you enable DIV on a slice:

1. The radio creates a **child slice** on the second SCU, locked to the parent's frequency
2. Both SCUs receive the same signal from different antennas
3. You hear the first antenna in the left ear and the second one in the right ear
4. With **ESC** on, the radio combines both into one signal instead. You hear it on the parent slice, and the child slice is muted

The child slice appears in AetherSDR with its own VFO overlay (showing a different antenna). Its audio controls do nothing while ESC is on. When you turn ESC off again, the child slice gets the parent's volume and mute. If the radio leaves the parent fully left and the child in the middle, AetherSDR moves the child fully right, so each antenna has its own ear again. Any other **L/R** setting stays.

### Comparing both antennas

AetherRX's **Diversity** page shows how both antennas do. It is there only with a radio that supports diversity. Three buttons choose what you hear:

- **DIV**: each antenna in its own ear
- **ESC**: both combined, with the **Phase** and **Gain** you set
- **Auto ESC**: both combined, with AetherSDR [finding the setting](#auto-esc)

<img src="/img/aetherrx/diversity-levels.png" width="600" alt="AetherRX window on the Diversity page with only DIV lit. At the top left stands ANT1, left ear, S7, at the top right ANT2, right ear, S6, and between them 7 dB, ANT1 stronger. Below, a solid blue line for ANT1 and a dashed gold line for ANT2 show the last 30 seconds, with the gap between them filled in the color of the stronger one. Under the picture are the Auto Level button, which is off, and a line that says ANT1 was the stronger one 73 % of the last 30 seconds." />

*Diversity without ESC: a 20 m conversation on two antennas.*

Without ESC, the page shows the S-meters of both antennas for the last 30 seconds. The gap between the two lines has the color of the stronger one, so you can see them fade at different times. The line of the second antenna is dashed. When you tune further than 10 kHz away, the picture starts over. This needs no DAX IQ channel, and it works with the slices muted. There is a gap in the lines while you transmit.

Stronger isn't always clearer: the S-meter counts noise as well. Trust your ears, or let **Auto ESC** judge how far the signal stands out.

#### Auto Level

One antenna is often louder than the other, which pulls the sound to one side. **Auto Level**, at the bottom left of the page, makes both ears equally loud. It works while ESC is off.

It measures what you hear in each ear, after the noise reduction. It turns the louder one down and the quieter one up by the same amount, at most 6 dB each, and the page shows by how much. It takes a few seconds to follow, so quick fading stays audible.

- **The matching changes only the PC audio.** The radio's own speaker and headphones, DAX and the slices' volumes stay as they are. The S-meter picture also shows the antennas as they are
- **When you change the volume or L/R** of one of the two slices in AetherSDR, Auto Level lets go. You then hear both slices at the volumes you set, without its correction
- **It waits**, and the page says why, while a slice is muted, another slice plays too, PC Audio is off, or **L/R** isn't fully left for one antenna and fully right for the other. With ESC on it waits as well, and goes on when you turn ESC off. Click it to end it
- **When you choose another slice** that is muted, it stays with the two antennas you hear
- **While you transmit** what you hear, such as the monitor, passes untouched. Then it goes on where it was. While one antenna is silent it keeps what it had

Once ESC was turned off on a band, a FLEX can bring that band back with the first antenna in the middle and the second on the right. Auto Level then sets **L/R** of the first slice fully left, the only setting in the radio it changes. Any other position stays as you set it.

It works before the RX chain, so a compressor there, and the recording of the processed audio, get the matched sound.

Auto Level is off each time you start AetherSDR.

### ESC controls

When DIV is active on a slice, the **ESC panel** appears below the DIV button in the VFO audio tab. ESC is only shown on the **parent** slice — the child slice shows DIV but not ESC controls.

<img src="/img/screens/diversity-esc.png" width="612" alt="Two VFO flags on 144.200 MHz. On the left, the diversity child slice D on the Loops antenna. To its right, the parent slice A on the 18XXX antenna has its audio tab open, with DIV and ESC lit green, a phase slider at 160° with a +180 button, a gain slider at 1.95, a polar display of the ESC phase and gain, and an ESC level meter." />

*Diversity on a FLEX-8600: the DIV button adds a child slice on the second antenna, and ESC opens the beam-steering controls.*

#### ESC Toggle

Click **ESC** to enable Enhanced Signal Clarity beamforming. Without ESC, you hear one antenna in each ear. With ESC, the radio combines them and you can steer the combination.

#### Phase Slider (P)

The horizontal phase slider adjusts the phase offset between the two antenna signals:

- **Range:** 0° to 360° in 5° steps
- **Effect:** Rotates the beam pattern — different phase angles will null out interference arriving from different directions
- **Protocol:** Sent to the radio as radians (matching SmartSDR)

#### Gain Slider (G)

The vertical gain slider adjusts the amplitude balance between antennas:

- **Range:** 0.0 to 2.0
- **Default:** 1.0 (equal balance)
- **Effect:** Values below 1.0 favor the primary antenna, above 1.0 favors the secondary
- **Use case:** When one antenna picks up more noise than signal, reduce its contribution

#### Polar Display

The circular display shows the current phase and gain as a dot on a polar plot:

- **Angle** = phase (0° at top, clockwise)
- **Distance from center** = gain (center = 0.0, edge = 2.0)
- **Crosshairs** mark 0°/90°/180°/270° and the mid-gain reference circle (gain = 1.0)

As you adjust the phase and gain sliders, the dot moves in real time. You can also **click anywhere on the polar plot** to set phase and gain directly at that point.

#### ESC Signal Meter

Below the polar display, a level bar shows **signal strength after ESC processing** in dBm. This is a real-time readout from the radio's SLC/ESC meter (10 fps). Watch this meter while adjusting phase and gain to find the optimal null or peak:

- **Higher dBm** = more signal (or more noise)
- **Lower dBm** = deeper null

The goal is usually to find the phase angle where the ESC meter shows the most improvement in SNR — maximum desired signal with minimum interference.

### Auto ESC

Auto ESC finds the phase and gain for you and keeps them there. It is on AetherRX's **Diversity** page.

1. Click **DIV**, on the page or on the VFO flag
2. Click **Auto ESC**

It listens to both antennas and picks the setting where your station stands out most from splatter and noise, not the loudest one. When one antenna alone is better than both combined, it uses that one alone.

With the second antenna alone, ESC goes off, the main slice is muted and the linked slice plays instead, as loud and in the same place. That is normal; the change can be silent for a moment. DAX audio stays with the main slice and its antenna.

- **Every time you retune** it waits until the frequency has been still for 2 seconds. Then it measures for about 3 seconds, and you can hear that. Moving the panadapter to another center frequency does the same
- **When you change Phase, Gain, ESC or DIV yourself**, or unmute the main slice while the second antenna plays alone, Auto ESC lets go and your setting stays. Turning ESC off ends Auto ESC too, and you hear both antennas again without ESC. Click **Auto ESC** to hand the controls back
- **Show ANT2** puts the second antenna's spectrum and waterfall in the panadapter. Its name then stands at the top right. What you hear doesn't change. The automatic squelch and the adaptive RX filter wait meanwhile
- **On each band** it starts with what worked there last time with the same two antennas, before it measures again. With one rotator in the [GHE applet](./green-heron-everyware.md), it remembers this for each direction, and uses it again once the beam has turned there. A station controller can send the heading over MQTT instead: switch on **Beam heading** in **Settings → MQTT...** (see [MQTT Station Automation](./mqtt-station-automation.md#built-in-topics)).
- **While you transmit**, or a profile loads, nothing changes
- **[TX Linearity](./tx-linearity-check.md)** can run at the same time. While it uses your receiver to listen to its sampler input, Auto ESC pauses. It goes on with the same setting when your antenna is back. It measures again only if the antenna or its RF gain has changed, or when TX Linearity closes and the sample rate goes down
- **When you save a global profile here**, Auto ESC turns itself off first, or the profile would keep its second panadapter
- **Compare** plays the better antenna alone, so you can hear what Auto ESC gains. Click it again to go back. Retuning or transmitting also ends it

Auto ESC needs two free DAX IQ channels, or one if TX Linearity already uses the panadapter. It picks them by itself. It also needs one panadapter and one slice the radio isn't using. It gives them back when it is turned off. If something is missing, the page says what. It also turns itself off, and says why, when you change the band, when the radio's IQ comes without time stamps or the sample rate of one of its DAX IQ channels is changed elsewhere. It doesn't run with a [KiwiSDR](./kiwisdr-and-web-888.md) on the same panadapter.

**After a crash** AetherSDR gives back what Auto ESC had borrowed, about 4 seconds after the next connection: it removes the leftover panadapter, frees the DAX IQ channel and unmutes the main slice. Anything you have changed since then stays as it is. Until that is done, **Auto ESC** is dimmed and the page says "One moment". AetherSDR makes a note for this before it borrows anything; if it can't write its settings, Auto ESC doesn't start.

<img src="/img/aetherrx/diversity.png" width="720" alt="AetherRX window on the Diversity page. At the top the buttons DIV, ESC and Auto ESC are lit, next to Compare and Show ANT2. A round map is gold on its left half and bright blue on its right half, with the dot in the brightest part at 60°. To its right stands +4.8 dB against ANT2, estimated, over a graph of the last minute in which the line Heard runs above the lines of ANT1 and ANT2. Below are the knobs Phase at 60° and Gain at 1.35, and the text Following, both antennas combined." />

*Auto ESC at work, with example signals: a station, splatter from next door, and noise on both antennas.*

What the page shows is calculated from the signals of both antennas:

- **The round map** has every setting ESC can have: phase around, gain outward. Bright is better than the first antenna alone, gold is worse. The dot is the setting in use; with the second antenna alone it is gray
- **The large number** is the estimated gain against the better of the two antennas alone. A minus means that antenna alone would be better
- **The last minute** shows how far the signal stood above splatter and noise, as heard and on each antenna alone

### Finding the Best Null

1. Enable DIV and ESC
2. Listen to the signal with interference
3. Slowly sweep the phase slider from 0° to 360°
4. Watch the ESC meter — you'll hear interference peak and null as you rotate
5. Stop at the phase angle where interference is minimized
6. Fine-tune the gain slider to optimize further

### Band Noise Reduction

Even without a specific interference source, diversity + ESC can reduce overall band noise:

1. Enable DIV and ESC
2. Set gain to 1.0 (balanced)
3. Sweep phase slowly while listening to background noise level
4. The noise floor will vary with phase — find the minimum

### Tips

- **Different antenna types work best** — e.g., a vertical + a horizontal dipole give the most diversity benefit since they respond differently to noise sources
- **Same-band, different-polarisation antennas** are ideal for diversity
- **Phase settings are frequency-dependent** — what works on 20m may not be optimal on 40m
- **Client noise reduction keeps the two antennas apart.** Every AetherSDR noise-reduction method processes left and right separately, so if you pan the two diversity slices to opposite ears, each ear keeps its own antenna (see [DSP Noise Mitigation](./dsp-noise-mitigation.md))
- **A diversity child is not a split partner** — the SPLIT/SWAP badges ignore it (see [Split Operation](./split-operation.md))
- **Settings you make by hand are not saved** — after band changes or reconnects, re-adjust them. [Auto ESC](#auto-esc) remembers what worked on each band

## Reference

### Protocol details

For developers and protocol researchers:

| Command | Description |
|---------|-------------|
| `slice set <id> diversity=1` | Enable diversity (creates child slice) |
| `slice set <id> diversity=0` | Disable diversity (removes child slice) |
| `slice set <id> esc=on` | Enable ESC beamforming |
| `slice set <id> esc=off` | Disable ESC beamforming |
| `slice set <id> esc_phase_shift=<radians>` | Set phase (0 to 2π) |
| `slice set <id> esc_gain=<float>` | Set gain (0.0 to 2.0) |

- ESC commands are only sent from the **diversity parent** slice (per FlexLib Slice.cs:3367)
- SmartSDR uses `esc=on`/`esc=off` (not `1`/`0`)
- Phase is sent in **radians**, displayed as degrees in the UI
- Phase steps are 5° (~0.087 radians), matching SmartSDR pcap
- The radio echoes ESC state in slice status: `esc=0 esc_gain=1.000000 esc_phase_shift=0.000000`
- When ESC is enabled, the radio sets the child slice to `audio_mute=1 audio_level=0` — the child's audio is absorbed into the parent's ESC processing
- Feature gated by `DIV_ESC` license (status: `license feature name=DIV_ESC enabled=1 reason=PLUS`)

## Troubleshooting

### The DIV button isn't there

Your radio model doesn't have dual SCUs, or AetherSDR hasn't detected it yet. The button only appears on dual-SCU models.

1. Check that your radio is a dual-SCU model (see [Requirements](#requirements)).

### The ESC controls are missing

ESC appears only on the **parent** slice, and only while DIV is on.

1. Open the **Audio** tab on the slice where you clicked **DIV**, not on the child slice.
2. If DIV is off, click **DIV** first; the ESC panel appears below it.

### My ESC settings were lost

Settings you make by hand are not saved, so they reset after band changes and reconnects.

1. Turn on [Auto ESC](#auto-esc), which remembers what worked on each band with the same two antennas, or re-adjust the phase and gain (see [Finding the best null](#finding-the-best-null)).

## See also

- [VFO Widget](./vfo-widget.md)
- [Multi-Slice Operation](./multi-slice-operation.md)
- [Split Operation](./split-operation.md)
- [DSP Noise Mitigation](./dsp-noise-mitigation.md)
- [FlexRadio](./flexradio.md)
