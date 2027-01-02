---
title: "AGC in AetherRX"
slug: "/aetherrx-agc"
description: "Let the radio's AGC or AetherAGC level what you hear, and set either one automatically."
---

AGC (automatic gain control) turns strong stations down and weak ones up, so that you don't have to reach for the volume. AetherRX's **AGC** page lets you choose who does it:

- **Radio AGC** is the AGC you know from the slice flag and the RX Controls applet. **Find knee** sets its **AGC-T** for you
- **AetherAGC** works on your computer instead, on the audio you hear through **PC Audio**. **Auto AGC** sets its threshold and keeps it there

Both have the same job. AetherAGC follows the noise by itself and shows what it does; the radio's AGC also levels everything that doesn't pass through this computer.

## Requirements

| For | You need |
|-----|----------|
| **Find knee** | A radio with an AGC-T control, **PC Audio** on, and only this slice audible |
| **AetherAGC** | A FlexRadio, **PC Audio** on with uncompressed audio at full bandwidth, full duplex off, and only one slice audible |

If something is missing, the button is dimmed and the page or its tooltip says what. On a Hermes-Lite 2, an ANAN or an RTL-SDR the AGC runs on your computer already, so AetherAGC isn't offered.

## Setup

1. Open **Tools → AetherRX...**
2. Click **AGC** in the left column

## Using AetherAGC

<img src="/img/aetherrx/agc.png" width="720" alt="AetherRX window on the AGC page in its smallest size, with Aether, Med and Auto lit and Before NR dimmed. A graph of the last 12 seconds shows the level from the radio, with a weak and a strong station 30 dB apart, and above it the level after AetherAGC, where both stations peak at nearly the same height. A white threshold line runs just over the noise. The gain reads +33 dB. Below are the Threshold knob at -72 dB and the text AetherAGC, threshold automatic." />

*AetherAGC with example signals: a weak and a strong station come out equally loud.*

1. Click **AetherAGC**. The radio's AGC goes off
2. Click **Auto AGC**. After a few seconds it knows the noise and keeps the threshold just over it
3. Pick **Slow**, **Med** or **Fast**: how fast the volume comes back up after a strong signal

To set the threshold yourself, turn the **Threshold** knob; Auto AGC then lets go. Signals over the threshold come out equally loud. Too low, and the noise between words gets as loud as the voice. Too high, and weak stations stay quiet.

Click **Radio AGC** to go back. The radio's AGC returns with the speed it had. It also returns when you disconnect or close AetherSDR, and a memory or band recall doesn't switch it on in between.

:::note

While AetherAGC is on, the radio's own AGC is off. Its speaker and headphones, and the DAX audio of that slice, are then not leveled. Use **Radio AGC** if you listen at the radio or run a digital mode over DAX.

:::

- **With the radio's AGC off, its AGC-T knob sets a fixed gain** in front of AetherAGC. Leave it alone, or turn on **Auto AGC**, which follows it slowly
- **AetherAGC is off when AetherSDR starts.** Its speed, its threshold and **Auto AGC** are remembered
- **Before NR** puts AetherAGC ahead of the noise reduction in use instead of behind it. AetherSDR starts with what suits each method: behind NR2, ahead of the others. Your choice is remembered for each method
- **On a band change** it stays on. Auto AGC remembers its threshold for each band and antenna
- **While you transmit** it learns nothing
- **Copy Assist** set to transcribe from unprocessed audio bypasses AetherAGC too. With the radio's AGC off, that audio is quiet and has no AGC. If Copy Assist misses speech, let it use the processed audio or go back to **Radio AGC**
- **It goes off by itself** when something it needs is missing, for example when you unmute a second slice or turn on full duplex, or when somebody turns the radio's AGC on. The page says why

## Using Find knee with the radio's AGC

**AGC-T** decides how far the radio may turn weak signals up. Above a certain setting, the knee, it only makes the noise louder. **Find knee** looks for that point.

<img src="/img/aetherrx/agc-knee.png" width="720" alt="AetherRX window on the AGC page with Radio AGC and Med lit. A curve of the measured noise level against AGC-T is flat up to about 30, climbs, and levels off at 56, where a dashed line marked Knee stands. To its right the area is shaded gold and reads The AGC lifts the noise. Below are the AGC-T knob at 56 and the text Knee found, AGC-T set to 56. It was 65." />

*Find knee with example signals: to the right of the knee only the noise gets louder.*

1. Click **Radio AGC** and pick **Slow**, **Med** or **Fast**
2. Tune to a quiet frequency with no station on it
3. Turn off noise reduction and squelch, and mute the other slices
4. Click **Find knee**. For about 7 seconds the volume goes up and down; then AGC-T is set to the knee

Click **Stop** to end it early. If it finds no knee, or a station comes up, AGC-T goes back to where it was. Changing the mode, volume, filter, RF gain or antenna stops it too; if you move AGC-T yourself, your setting stays. Do it again after a band change: the noise is different there.

On a FlexRadio with the radio's own **Auto AGC-T** on, **Find knee** is dimmed, because the radio already sets AGC-T. The same search with more detail is under **Tools → Calibrate AGC-T...**; see [RX Controls](./rx-controls.md#agc).

## Reference

| Control | Belongs to | What it does |
|---------|------------|--------------|
| **Radio AGC** / **AetherAGC** | | Who levels the audio |
| **Off**, **Slow**, **Med**, **Fast** | Radio AGC | The radio's AGC speed. **Off** is a fixed gain |
| **Slow**, **Med**, **Fast** | AetherAGC | Its own speed; starts at **Med** |
| **AGC-T** | Radio AGC | 0 to 100, set in the radio |
| **Find knee** | Radio AGC | Sweeps AGC-T once and sets it to the knee |
| **Threshold** | AetherAGC | −120 to −10 dB; starts at −60 dB |
| **Before NR** | AetherAGC | Works ahead of the noise reduction in use, not behind it |
| **Auto AGC** | AetherAGC | Keeps the threshold 8 dB over the noise |

## Troubleshooting

### The AetherAGC button is dimmed

Point at it: the tooltip says what is missing. Most often another slice is audible, or **PC Audio** is off. It is also dimmed while **full duplex** is on, and while the slice plays another receiver, such as a KiwiSDR, or audio decoded on this computer, such as C-QUAM AM stereo.

1. Turn on **PC Audio**.
2. Mute the other slices.
3. If it asks for uncompressed audio, turn off audio compression and the low-bandwidth mode (see [Low-Bandwidth Connections](./low-bandwidth-connections.md)).

### Find knee reports no knee

The noise hardly changed during the sweep, or a station was on the frequency.

1. Connect an antenna, and tune to a frequency where you hear only noise.
2. Click **Find knee** again.

## See also

- [RX Controls](./rx-controls.md)
- [Aetherial Audio](./aetherial-audio.md)
- [DSP Noise Mitigation](./dsp-noise-mitigation.md)
