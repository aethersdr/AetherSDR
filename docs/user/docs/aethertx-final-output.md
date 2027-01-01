---
title: "AetherTX: Final Output and Quindar Tones"
slug: "/aethertx-final-output"
description: "Set your transmit level, keep peaks under the ceiling and add Quindar tones on the AetherTX Final Output page."
---

Final Output is the last stop before the radio. It is always on, so it has no box to tick.

## What it is for

Every stage before this one may have made your voice louder. The path to the radio has a hard top: a sample that goes over it is simply cut off, and a cut-off wave has corners. Corners are distortion, and part of it lands beside your signal, on somebody else's contact.

The limiter, **LIM**, prevents that. It looks a moment ahead, sees a peak coming and turns it down smoothly in time. It is a safety net, not a loudness tool: a net you fall into on every word is in the wrong place.

The page is also the best place to **see your level**, because this is what the radio gets.

## Set your level

<picture><source srcset="/img/aethertx/final-ceiling.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/final-ceiling.webp" width="720" alt="The pointer opens Final Output. Voice peaks run from right to left under a line marked Ceiling. It turns Trim up, the peaks grow until they touch the line, gold tips appear above it, and OVR and LIMIT light." /></picture>

*Turn Trim up until gold just shows on the loudest words. This clip goes one step too far.*

1. Talk at your normal level.
2. **Light blue** is your voice in the last four seconds. The white line is the **Ceiling**.
3. Turn **Trim** until your loudest words come close to the line. A touch of **gold** now and then is fine. Gold on every word means it is too loud.
4. If **OVR** lights, the level was over the top before the limiter caught it. Turn something down.

Leave the ceiling at −0.5 dB unless you have a reason.

| Reading | In plain words |
|---|---|
| **PK** | Your highest peak |
| **RMS** | Your average level |
| **GR** | How far the limiter is turning you down |
| **CRST** | How far your peaks stand over your average. Processing makes it smaller |
| **Lim** | How much of the time the limiter works |

**HOLD** keeps the worst reading, so that you can talk first and look afterwards.

**DC** removes a constant offset that some sound cards add. Leave it on. **TONE** puts a test tone into the chain; right-click it to set pitch and level. Switch it off again before you talk.

The waveform at the bottom shows the last seconds of what you send. The button beside it changes the view, and the slider changes how many seconds it shows.

## Quindar tones

### What they are for

During the Apollo missions, NASA's ground stations were keyed over telephone lines. A short tone switched the transmitter on, and a slightly lower one switched it off. Those are the beeps you hear around every sentence from the Moon.

Your radio doesn't need them. They tell the other station that you have finished, much like a roger beep, and they are fun.

<picture><source srcset="/img/aethertx/final-quin.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/final-quin.webp" width="720" alt="The pointer clicks QUIN, which lights, and right-clicks it. The Quindar Tones window opens with style, level, intro and outro frequency, duration, speed and pitch. It switches from Tone to Morse and back, and clicks Done." /></picture>

*Click QUIN to switch them on, right-click it for the settings.*

1. Click **QUIN**. You now send a tone when you key and another when you unkey.
2. Right-click **QUIN** to change them. **Tone** is the Apollo beep, **Morse** sends "K" and "BK".
3. **Test intro** and **Test outro** play them on your computer only.

Turn them off for contests and nets.

## Common mistakes

- **Using LIM for loudness.** Use the [Compressor](./aethertx-compressor.md) or [AetherVoice](./aethertx-aethervoice.md); they do it with far less damage.
- **Thinking that a clean output here means a clean signal.** The transmitter and the amplifier come afterwards. Only [TX Linearity](./aethertx-linearity.md) sees them.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [Final Output reference](./aetherial-audio.md#final-output-aethertx)
- [Quindar tones reference](./aetherial-audio.md#quindar-tones)
