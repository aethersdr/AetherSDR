---
title: "AetherTX: EQ"
slug: "/aethertx-eq"
description: "Shape the tone of your transmitted voice with the AetherTX equalizer."
---

The EQ makes chosen pitches louder or softer. Of all the tone stages it is the one most people need, and the one to set first.

## What it is for

No microphone hears you evenly. Close to a dynamic microphone your low tones swell; a desk adds a boxy ring; a cheap headset leaves out the top. The radio then sends only a narrow slice of it, about 100 to 2900 Hz in ordinary SSB.

Speech is not spread evenly over that slice. Low pitches carry most of the **power** of a voice. The consonants that tell "five" from "nine" are much weaker and lie mostly above 1 kHz. A boomy microphone therefore spends your transmitter on the part of your voice that says the least. The EQ puts that right.

| Range | Too much sounds | Too little sounds |
|---|---|---|
| Below 100 Hz | Rumble and handling noise | Nobody misses it on SSB |
| 100 to 300 Hz | Boomy, muddy | Thin |
| 300 to 800 Hz | Boxy, like talking in a barrel | Hollow |
| 1 to 2 kHz | Nasal, like a telephone | Distant |
| 2 to 4 kHz | Sharp, tiring | Muffled, hard to copy |

## Switch it on

<picture><source srcset="/img/aethertx/eq-on.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/eq-on.webp" width="720" alt="The pointer opens the EQ page and ticks the box beside EQ. The gray voice spectrum turns colored and shows the voice before and after the EQ." /></picture>

*Open the page, then tick the box.*

Talk, and the picture shows your voice from low pitches on the left to high ones on the right. The dashed lines marked **TX filter** are the edges of what the radio sends. Work between them; what lies outside is not transmitted.

## Change your tone

<picture><source srcset="/img/aethertx/eq-band.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/eq-band.webp" width="720" alt="The pointer drags the dot at 1.5 kHz up and to the right, which raises the curve around 2.2 kHz by 5.4 dB. Then it double-clicks the gain of the 200 Hz band and types minus 3, and the curve dips there." /></picture>

*Drag a dot, or type the number.*

1. Take a dot on the line. Up is louder, down is softer, sideways changes the pitch.
2. For an exact figure, double-click a number under the picture and type it. The three rows are frequency, gain and **Q**. A high **Q** makes the bump narrow, a low one makes it wide.
3. The buttons above the picture set the shape of each band: a cut at the bottom or top, a shelf, or a bump.
4. **Reset** makes everything flat again.

## Cut first, then turn up OUT

Whenever you can, **cut instead of boosting**. If your voice sounds dull, there is often too much at the bottom and not too little at the top. Take the bottom down and the top is suddenly there.

- A cut removes what is in the way, and leaves room under the peak.
- A boost uses that room up. It also raises the hiss and the room at that pitch, and pushes the compressors after it harder.

Cutting makes you quieter. Bring that back with the **OUT** slider under the picture, which turns the whole voice up by the same amount. Turn **OUT** up until you are as loud as with the EQ off, and compare.

## Find the peaks and holes in your voice

<picture><source srcset="/img/aethertx/eq-peaks.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/eq-peaks.webp" width="720" alt="The pointer sets Smoothing to 1/6 and clicks Peak Hold. The gold Peaks line builds up and shows a bump near 370 Hz. The pointer pulls a dot down there to minus 4 dB and sets Q to 1.8. With Peak Hold started again, the bump is level with what stands beside it. Then the pointer drags the OUT handle up to plus 1.8 dB." /></picture>

*Peak Hold on, talk, cut the bump, then bring the level back with OUT.*

A voice spectrum jumps about too quickly to read. **Peak Hold** keeps the highest level at every pitch, so after half a minute you see the shape of your voice through your microphone, in your room.

1. Tick **EQ** and click **Reset**, so that you see your voice as it is.
2. Set **Smoothing** to **1/6**. That hides the fine teeth and leaves the shape.
3. Click **Peak Hold** and talk normally for 30 seconds. Use many different words.
4. Look at the **Peaks** line between the two **TX filter** lines. A healthy voice is strongest at the low end and slopes down to the right. **Don't try to make it flat.** Look for what stands out from the slope:
   - **A bump** is a boost: a resonance of your voice, your microphone or your desk.
   - **A hole** is a null: a pitch that gets lost on the way.
5. **Bump:** put a dot on it and pull it down 3 to 4 dB. Set **Q** so that your dip is as wide as the bump.
6. **Wide, shallow hole:** cut what stands beside it first. If it is still there, raise it by 2 to 3 dB with a low **Q**.
7. **Narrow, deep hole:** leave it. It is nearly always an echo from your desk or screen that cancels your voice at that pitch, and no boost can fill it. Move the microphone closer, or to another place, and the hole moves or goes away.
8. Click **Peak Hold** off, wait a few seconds for the line to fall, and click it on again. Talk, and check your work.
9. Bring the level back with **OUT**.

**By ear instead:** raise one band by 9 dB and sweep it slowly from left to right while you talk. Where it sounds worst is your bump. Now turn that band down by 3 to 4 dB.

## Compare with a known curve

<picture><source srcset="/img/aethertx/eq-ref.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/eq-ref.webp" width="720" alt="The pointer opens the Ref list at the top and picks AT&amp;T 1959. A dotted curve with that name appears over the picture." /></picture>

*Ref draws a target to look at. It changes nothing you send.*

**Ref** lays a well-known curve over the picture, such as the AT&T target for telephone speech or a classic microphone. Use it as a hint of the direction, not as something to copy exactly: it does not know your voice.

## Recipes

| Your voice sounds | Try |
|---|---|
| Boomy, close to a dynamic microphone | Low cut at 80 Hz, −3 dB at 200 Hz, −2 dB at 500 Hz |
| Muffled | −3 dB at 250 Hz and **OUT** up by 2 dB. Still muffled? +2 dB at 2.5 kHz |
| Sharp or thin, condenser microphone | −3 dB at 3 kHz. Still thin? +2 dB at 200 Hz |
| Hissing "s" | A gentle cut around 5 to 7 kHz, for wide SSB, AM and FM |

## Common mistakes

- **Two EQs.** Leave the radio's own TX EQ flat while you use this one.
- **Big boosts.** More than 3 or 4 dB usually means that something else is wrong, most often the distance to the microphone.
- **Boosting outside the filter.** You hear it in your recording and nobody else ever does.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [EQ reference](./aetherial-audio.md#eq)
- [Record and Listen](./aethertx-record.md)
