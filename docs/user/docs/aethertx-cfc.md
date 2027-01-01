---
title: "AetherTX: CFC"
slug: "/aethertx-cfc"
description: "Compress every pitch of your voice by its own amount with the AetherTX Continuous Frequency Compressor."
---

CFC stands for Continuous Frequency Compressor. It does what [Multiband](./aethertx-multiband.md) does, but along a smooth curve instead of in four steps.

Of the three compressors, this one takes the most learning. [Compression Explained](./aethertx-compression.md) helps you decide whether you need it.

## What it is for

With four bands there are borders, and your voice crosses them all the time. CFC has none. It measures your voice at hundreds of pitches at once and holds each one back by an amount that you draw. You can ask for a little at 300 Hz and a lot at 3 kHz, with everything in between following smoothly.

It comes from WDSP, the audio library behind many software-defined radios, and it is well known from there for a dense, even "broadcast" sound.

A second curve, the **post-EQ**, corrects the tone afterwards. Compression makes weak pitches stronger, and that usually leaves a voice too bright.

**It is for tone, not for reach.** Listening models found no gain in noise from CFC, and driven hard it made speech harder to understand. For copy, use [AetherVoice](./aethertx-aethervoice.md).

## Use it

<picture><source srcset="/img/aethertx/cfc-on.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/cfc-on.webp" width="720" alt="The pointer opens CFC and ticks it. The voice appears in blue and light blue under a dashed line. Turning Pre-comp up from 28 to 31 dB lowers the line, and gold patches show where the voice is held back." /></picture>

*Tick it, then adjust Pre-comp.*

1. Tick **CFC** and talk.
2. Look at the upper picture. **Blue** is your voice going in, **light blue** is what comes out. What rises over the dashed line is held back, in **gold**.
3. **Pre-comp** is the main control. Higher brings the line down, and more of your voice is held back. The line of text on top says how much. A few dB on the loudest sounds is plenty.
4. If you get louder, turn **Post** down by as much as you turned **Pre-comp** up.

It starts from settings tuned on speech, so you hear a sensible result at once.

## Draw the curve

<picture><source srcset="/img/aethertx/cfc-band.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/cfc-band.webp" width="720" alt="The pointer clicks the arrow beside Band until band 4 is picked, a line leads to its three knobs, and it raises Compression. The white curve rises at 2200 Hz and the dashed line above dips there. Then it switches Post-EQ off and on again." /></picture>

*Pick a band with the arrows, then turn its three knobs.*

- The arrows beside **Band** pick a point on the curve. Its knobs are **Frequency**, **Compression** and **Post-EQ**. You can also drag the points in the lower picture.
- **+** adds a band and **−** removes one.
- The **white** curve is compression: the higher it is at a pitch, the more is held back there. The **light blue** curve is the post-EQ.
- The **Post-EQ** button switches the second curve off, so that you can hear what it does.

**FFT** sets how finely CFC sees your voice. Finer costs more delay, which the page shows. Leave it at 2048 unless you shape very low, narrow ranges.

## Common mistakes

- **Setting it with the TONE button.** A single tone puts all its power at one pitch, and CFC holds it far down. Use your voice.
- **Delay.** CFC adds at least 43 ms. AetherSDR keeps the radio keyed a little longer so that your last word gets out, but with a PTT wired to the radio you must hold it yourself.
- **Room noise.** Quiet sound comes up. Use [RN2](./aethertx-tube.md#rn2-noise-reduction).
- **On a Hermes-Lite 2** the radio's **TX proc** has a CFC of its own. Only one of the two runs.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [CFC reference](./aetherial-audio.md#cfc-aethertx)
- [Compression Explained](./aethertx-compression.md)
- [Multiband](./aethertx-multiband.md)
