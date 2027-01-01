---
title: "AetherTX: RN2 and Tube"
slug: "/aethertx-tube"
description: "Remove room noise with RN2 and add warmth with the Tube stage in AetherTX."
---

The **Tube** page holds two things that have nothing to do with each other except that they start out at the front of the chain: **RN2**, which removes noise, and the tube, which adds color.

## RN2 noise reduction

### What it is for

Your room is never silent. A fan or a computer sits quietly behind your voice, and you stop hearing it. The transmit chain does not: anything that makes your voice louder on average also lifts what lies between the words. A fan you didn't notice becomes a hiss that every listener hears.

RN2 is a small neural network, trained to tell speech from noise. It takes the noise out before any other stage can raise it. An old-fashioned gate only shuts in the pauses; RN2 also works while you speak, and there is no threshold to set.

### Switch it on

<picture><source srcset="/img/aethertx/tube-rn2.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/tube-rn2.webp" width="720" alt="The pointer opens the Tube page and clicks RN2 at the left of the top row. RN2 lights. The Tube stage itself stays off." /></picture>

*Tube page → RN2. The Tube stage doesn't need to be on.*

1. Click **Tube** in the column.
2. Click **RN2** at the left of the top row.

**Use it** whenever you can hear your room in a recording, and always with AetherVoice, Multiband, CFC or a strong Compressor. **Leave it off** in a quiet room with a close microphone: there is nothing to remove.

It can't fix an echoing room or someone talking behind you. Moving closer to the microphone does more for both.

## Tube

### What it is for

An overdriven vacuum tube does not simply clip. It bends the loud parts of the wave over gently, and that adds harmonics: soft tones at two, three and four times the pitch of your voice. A little of that is heard as warmth and fullness rather than distortion, which is why studios still run voices through tube preamps.

The stage imitates that. It is for **character**, not for being copied in noise. In a narrow SSB filter most of what it adds at the top is cut off again, so it shows best on AM, FM and wide SSB.

### Use it

<picture><source srcset="/img/aethertx/tube-drive.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/tube-drive.webp" width="720" alt="The pointer ticks Tube and drags the Drive knob up to 5.5 dB. The curve in the picture bends more and bars appear for the added harmonics. Then it picks model C and pulls Dry/Wet back to 39 percent." /></picture>

*Tick Tube, raise Drive, pick a model, blend it back with Dry/Wet.*

1. Tick **Tube**.
2. Raise **Drive** until you hear it. The curve bends, and **Added harmonics** shows what is new.
3. Try the three [models](#choose-a-model).
4. Pull **Dry/Wet** down until you only just miss it when it is off.
5. Bring **Output** down if your voice got louder, so that you compare fairly.

| Knob | In plain words |
|---|---|
| **Drive** | How hard you push the tube |
| **Tone** | Darker to the left, brighter to the right |
| **Bias** | More of the warm, even harmonics |
| **Envelope** | Lets your loudness move the drive. To the right, loud words get more; to the left, less |
| **Release** | How fast that movement lets go |
| **Output** | Level after the tube |
| **Dry/Wet** | How much of the effect you mix in |

**A good start:** model **A**, **Drive** 6 dB, **Tone** +0.2, **Bias** 15 %, **Dry/Wet** 40 %, **Output** −1 dB.

## Choose a model

<picture><source srcset="/img/aethertx/tube-models.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/tube-models.webp" width="720" alt="With Drive at 12 dB the pointer clicks models A, B and C in turn. A has a smooth S-shaped curve and bars at the third and fifth harmonic. B has the same bars, and its curve ends in flat ceilings. C has a lopsided curve, and its tallest bar is at the second harmonic." /></picture>

*Watch **Added harmonics** change with the model.*

Each model behaves like a classic kind of amplifier. They are not copies of one particular tube or brand. What sets them apart is which harmonics they add, and you can hear it.

**A: the push-pull amp.** Two tubes share the work: one pushes, the other pulls. Both halves of the wave are rounded in the same way, as in a good studio preamp or a well-behaved guitar amp. With **Bias** at zero, that leaves only odd harmonics, mostly the third. Raising **Bias** adds even harmonics. Your voice gets fuller and a little firmer, and still sounds like you. Start here.

**B: the cranked amp.** This one has run out of room. The wave bends sooner and then hits a flat ceiling, like an amplifier turned up past the point its designer had in mind. At a medium level the third harmonic is about 5 dB stronger than in A, and you hear it as bite. It can wake up a dull microphone. It is also the first to sound rough, so use less **Drive** and a lower **Dry/Wet**.

**C: the single-ended triode.** One tube does all the work, as in the small amplifiers that hi-fi fans still build. It treats the two halves of the wave differently, one stretched and one squashed. That brings in the second harmonic, a full octave above each tone in your voice, and the ear takes an octave as warmth and not as distortion. C is the thickest and warmest of the three. Try it on a thin voice, on AM or on wide SSB.

Two things to know:

- **Bias** gives A and B some of C's even harmonics, and gives C more of them.
- Keep **Drive** below about 12 dB. Above that, all three turn into plain distortion and sound more and more alike.

## Common mistakes

- **Too much Drive.** If someone says your audio is "rough", halve it.
- **Judging the models at full strength.** Pull **Dry/Wet** back first; the differences are nicest in small doses.
- **Tube, Exciter and a treble boost in the EQ together.** All three add brightness. Pick one.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [Tube reference](./aetherial-audio.md#tube)
- [EQ](./aethertx-eq.md)
