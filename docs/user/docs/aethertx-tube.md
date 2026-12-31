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
3. Try the models. **A** is neutral, **B** is edgier, **C** is the warmest.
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

### Common mistakes

- **Too much Drive.** If someone says your audio is "rough", halve it.
- **Tube, Exciter and a treble boost in the EQ together.** All three add brightness. Pick one.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [Tube reference](./aetherial-audio.md#tube)
- [EQ](./aethertx-eq.md)
