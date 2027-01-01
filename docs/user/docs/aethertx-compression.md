---
title: "AetherTX: Compression Explained"
slug: "/aethertx-compression"
description: "What compression does to a voice, how Multiband, CFC, the Compressor, AetherVoice and the radio's PROC differ, and which one to choose."
---

AetherTX has three compressors: **Multiband**, **CFC** and **Compressor**. Your radio has one more, usually called **PROC**. Read this page before you switch any of them on.

**The short version:** turn **PROC** off in the radio, choose **one** compressor in AetherTX, and use it gently.

## What compression does

Your transmitter is limited by its peaks. A voice reaches them only for an instant; most of the time it is far below. A compressor turns the loud moments down. Now there is room to turn everything up, and the quiet parts of your voice come out stronger at the same peak power.

Every compressor uses the same few ideas:

| Word | Meaning |
|---|---|
| **Threshold** | The level where it starts to work. Below it, nothing is held back |
| **Ratio** | How firmly it holds. At 3:1, a word that is 3 dB louder comes out only 1 dB louder |
| **Attack** | How fast it reacts to a loud sound |
| **Release** | How fast it lets go afterwards |
| **Gain reduction** | How much it is turning you down right now, in dB. This is the number to watch |
| **Makeup** | Turns the result back up |

It has a price. Your room gets louder between the words, and with too much compression every word is equally loud and tiring to hear. Switch on [RN2](./aethertx-tube.md#rn2-noise-reduction) first, and aim for 3 to 6 dB of gain reduction on loud words.

## Why not use them all?

Compressors in a row multiply. A word that is over the threshold of two 3:1 compressors is squeezed 9:1. Each one also lifts the noise that the one before it has already lifted, and when it sounds bad, you can't tell which one did it.

Two gentle ones can work well together. Three or four hard ones never do.

## Choose one

| | What it works on | Choose it when | How hard to use |
|---|---|---|---|
| [**Multiband**](./aethertx-multiband.md) | Four parts of your voice, each by itself | Your tone changes as you talk: boom when you lean in, a sharp "s" | Easy. One knob, **Amount** |
| [**Compressor**](./aethertx-compressor.md) | The whole voice at once | Your tone is fine, but some words are loud and others quiet | Medium. Threshold, ratio and makeup |
| [**CFC**](./aethertx-cfc.md) | Every pitch, along a curve you draw | You want a dense "broadcast" sound, and like to fine-tune it | The most to learn. Also adds at least 43 ms of delay |
| [**AetherVoice**](./aethertx-aethervoice.md) | The sounds that carry the words | You want to be copied through noise | Easy. One dial |
| **PROC** in the radio | The whole voice, after AetherTX | You don't use AetherTX | Easy, with little to adjust |

AetherVoice is more than a compressor, but it does a compressor's work too, so count it as one.

**Not sure?** Start with **Multiband** at 50 %. If that gives you the sound you like, you are finished. The best choice is often the one you find easiest to set.

## Where each one fits

AetherTX starts with this order:

**Tube → EQ → Multiband → CFC → Compressor → Exciter → Reverb → AetherVoice**

- The **EQ** comes first, so that a boomy microphone doesn't keep the compressors busy.
- **Multiband** and **CFC** follow. They shape tone.
- The **Compressor** comes after them and evens out the loudness of the finished voice.
- **AetherVoice** always runs last. Its place is fixed.

## Experiment with the order

[Drag a stage by its dots](./aethertx-guide.md#change-the-order) to move it. Record the same sentence before and after, and compare at the same loudness.

**Multiband before the EQ, CFC after it.** Multiband evens out your changing tone first, so the EQ always works on the same voice. CFC then adds the final polish.

1. Drag **Multiband** above **EQ**. The order is now Multiband → EQ → CFC.
2. Set Multiband's **Amount** to 30 to 50 %.
3. Set the **EQ** as usual.
4. Switch on **CFC** with its starting values. Listen with and without it, and keep it only if it helps.
5. Leave the **Compressor** and **AetherVoice** off.

**Multiband with a light Compressor.** Keep the normal order, with **Amount** at 30 to 50 %. Set the Compressor to 2:1 and no more than 3 dB on loud words, to catch what is left.

Expect small differences. Swapping the EQ and Multiband changes less than turning **Amount** up or down does. What you will notice is the room: Multiband and CFC together raised it by about 4 dB in our test with 24 voices, so switch on RN2.

## Turn PROC off

With AetherTX in use, switch off the speech processor in the radio: **PROC** in the **P/CW** applet, called **COMP** on some radios. It runs after AetherTX, so it squeezes the voice you have just finished shaping, and you can't see or hear that in AetherTX.

On a Hermes-Lite 2, **PROC** is AetherTX's own **Compressor**. Leave it on if that is the one you chose. The compressors under **TX proc** belong to the radio; leave those off.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [Multiband](./aethertx-multiband.md), [CFC](./aethertx-cfc.md), [Compressor](./aethertx-compressor.md)
- [AetherVoice](./aethertx-aethervoice.md)
- [Record and Listen](./aethertx-record.md)
