---
title: "AetherTX: Multiband"
slug: "/aethertx-multiband"
description: "Keep your transmitted voice even from low to high with the AetherTX four-band compressor."
---

Multiband splits your voice into four parts, from low to high, and evens out each one by itself.

New to compressors? Read [Compression Explained](./aethertx-compression.md) first. It compares the ones you have.

## What it is for

An EQ makes the same change all the time. Your voice doesn't stay the same: you lean in and it booms, you turn away and it thins out, one "s" is much sharper than the next. An EQ set for one moment is wrong for the other.

An ordinary compressor follows your loudness, but it hears the voice as one lump. A boomy word turns down **everything**, including the consonants you wanted to keep. Broadcasters solved that long ago with separate compressors for separate parts of the sound. Boom is then held back in the lows only, and a sharp "s" in the highs only.

**It is for tone, not for reach.** Tests of multiband compression on speech found no reliable gain in being understood through noise. For that, use [AetherVoice](./aethertx-aethervoice.md).

## Use it

<picture><source srcset="/img/aethertx/multiband-amount.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/multiband-amount.webp" width="720" alt="The pointer opens Multiband and ticks it. Four columns show the parts of the voice in blue, with gold coming down from the top where a part is held back. Then the pointer drags the Amount knob from 50 to 70 percent." /></picture>

*Tick it, and turn one knob: Amount.*

1. Tick **Multiband** and talk.
2. Watch the picture. **Blue** is how strong that part of your voice is. **Gold** is how far it is being held back. The dashed line is where holding back begins.
3. Turn **Amount**. At 0 % nothing changes, 50 % is gentle, and at 100 % the bands work at their full settings.

For most people that is all. The starting values are made for ordinary speech, and they keep your loudness about the same.

## Set one band

<picture><source srcset="/img/aethertx/multiband-band.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/multiband-band.webp" width="720" alt="The pointer clicks High under the picture, and a line leads from the button to the knobs. It raises that band&#x27;s threshold knob, then drags the line between the last two columns to the right, from 2.4 to 3.2 kHz." /></picture>

*Pick a band, then its knobs. Drag a line between two columns to move the border.*

1. Click **Low**, **Low-mid**, **High-mid** or **High**. The first five knobs now belong to that band.
2. **Threshold** sets where it starts to hold back. **Ratio** sets how firmly.
3. **Attack** and **Release** set how fast it reacts and lets go.
4. **Makeup** sets the level of the band afterwards.

**Bypass** leaves one band alone. **Solo** lets you hear one band in **REC** and **PLAY**. On the air all four always go out.

| You notice | Try |
|---|---|
| Boom when you come close | Lower the **Threshold** of **Low** |
| Sharp "s" | Lower the **Threshold** of **High** |
| Dull | A little more **Makeup** on **High** |
| Pumping or breathing between words | Less **Amount**, or a longer **Release** |

## Common mistakes

- **Noise comes up.** Makeup lifts the room along with your voice. Switch on [RN2](./aethertx-tube.md#rn2-noise-reduction) first.
- **Everything compressed twice.** With Multiband on, keep the Compressor gentle or off, and turn **PROC** off in the radio.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [Multiband reference](./aetherial-audio.md#multiband-aethertx)
- [Compression Explained](./aethertx-compression.md)
- [CFC](./aethertx-cfc.md)
