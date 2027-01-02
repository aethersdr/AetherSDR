---
title: "AetherTX: Compressor"
slug: "/aethertx-compressor"
description: "Even out loud and quiet words with the AetherTX compressor, and raise your average power without higher peaks."
---

The Compressor turns loud moments down, so that you can turn the whole voice up.

## What it is for

A voice is all peaks. For an instant a word reaches full power, and most of the time you are far below it. Your transmitter is limited by the peak, so on average it is nearly idle.

A compressor narrows the distance. It holds the loud words back, and **Makeup** then raises everything. The peak is where it was, but the average is higher, and it is the average that the other station hears as loudness.

The price is life. Too much of it and every word is equally loud, the room breathes in your pauses, and you are tiring to listen to.

**Compressor or AetherVoice?** Use the Compressor for an even, natural voice on good signals. Use [AetherVoice](./aethertx-aethervoice.md) to be copied through noise. Don't run both hard. [Compression Explained](./aethertx-compression.md) compares all of them.

## Set the threshold

<picture><source srcset="/img/aethertx/compressor-on.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/compressor-on.webp" width="720" alt="The pointer opens Compressor and ticks it. A curve with a bend appears. It drags the handle on the THRESH meter down from minus 18 to minus 31 dB while the voice plays, and the gain reduction number rises to about 6 dB on loud words." /></picture>

*Drag the threshold down until loud words show 3 to 6 dB.*

1. Tick **Compressor** and talk at your normal level.
2. Drag the handle on **THRESH**, at the left, down until the big number shows **3 to 6 dB** on your loud words, and returns to 0 between them.

The curve explains the rest. Up to the bend, what goes in comes out. Above it, louder in gives only a little louder out. The dot is your voice, moving along the curve.

**Voice in** and **Voice out** below it show how far you range from quiet to loud. Compression makes the lower bar shorter.

## Set the ratio and bring the level back

<picture><source srcset="/img/aethertx/compressor-makeup.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/compressor-makeup.webp" width="720" alt="The pointer drags the Ratio knob from 3 to 4 to 1, and the curve above the bend gets flatter. Then it drags the handle on the OUT meter up to plus 5.5 dB of makeup." /></picture>

*Ratio sets how firmly. The handle on OUT is Makeup.*

1. **Ratio** sets how firmly it holds. 3:1 is gentle, 4:1 is firm, 8:1 is for contests.
2. Drag the handle on the **OUT** meter up by about as much as the big number shows. That is **Makeup**.

| Knob | In plain words |
|---|---|
| **Attack** | How fast it grabs a loud word. Around 20 ms lets the crisp start of a word through |
| **Release** | How fast it lets go. Too short sounds rough, too long keeps the next word down |
| **Knee** | How softly it starts at the bend |
| **Drive** | Pushes your voice harder into the compressor. Leave it at 0 to begin with |
| **Phase** | Evens out lopsided voice peaks before compression. 4 is a good value |

**Phase** is dimmed while AetherVoice runs, because AetherVoice does that job itself.

**Limiter** and **Ceiling** at the top catch what the compressor is too slow for. Leave the limiter on.

## Recipes

| For | Threshold | Ratio | Attack | Release |
|---|---|---|---|---|
| Rag chew | 3 dB on loud words | 2.5:1 | 25 ms | 200 ms |
| Everyday SSB | 3 to 6 dB | 4:1 | 20 ms | 150 ms |
| Contest, without AetherVoice | 6 to 10 dB | 8:1 | 10 ms | 100 ms |

## Common mistakes

- **Two compressors.** Turn off **PROC** in the radio, and keep Multiband and CFC gentle or off.
- **Makeup without looking.** Check the peaks on [Final Output](./aethertx-final-output.md) afterwards.
- **On a Hermes-Lite 2**, **PROC** in the **P/CW** applet switches this very stage and writes its settings. Turning **PROC** off there turns this Compressor off too.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [Compressor reference](./aetherial-audio.md#compressor)
- [Compression Explained](./aethertx-compression.md)
- [Final Output and Quindar Tones](./aethertx-final-output.md)
