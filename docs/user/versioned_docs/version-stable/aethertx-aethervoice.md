---
title: "AetherTX: AetherVoice"
slug: "/aethertx-aethervoice"
description: "Make your SSB voice easier to copy through noise, at the same peak power, with AetherVoice."
---

AetherVoice makes you easier to understand when your signal is weak. Your **peak** power stays the same, but your **average** power goes up a lot.

## What it is for

The tone stages answer the question "how do I sound?". AetherVoice answers another one: "did they get my call?".

Two things decide that in noise. The first is **which parts** of your voice stand above the noise. Vowels do so easily; the weak, short sounds that carry the meaning drown first. AetherVoice listens to each moment of speech and lifts what is about to be lost. The second is **average power**. AetherVoice brings the average of your voice closer to its peak, so that the same transmitter says more.

It holds the peak at its own ceiling and limits your audio to the transmit range, so it needs no more peak power and no more bandwidth.

It has a cost: turned up, it sounds hard, and on a strong signal that is unpleasant. That is why there is a slider, and why there are three modes.

## Your average power goes up

In the maintainer’s test, switching on AetherVoice raised average power at the amplifier output by **2.4 to 3 dB** at the same peak power. Your results depend on your voice and station. 3 dB is **twice** the average power. That is much of why it works, and your station feels it:

- A wattmeter that shows average power reads much higher. A peak-reading one doesn't change.
- The transmitter, amplifier, power supply, tuner and antenna parts all run hotter, as they do with a digital mode. Check that they are rated for it, above all on long overs.
- If something gets hot, turn the **RF power** down. At 1 dB less peak power you are still well ahead.
- Look at [TX Linearity](./aethertx-linearity.md) once with AetherVoice on. A denser voice spends more time near the limit of the amplifier.

## Switch it on

<picture><source srcset="/img/aethertx/aethervoice-on.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/aethervoice-on.webp" width="720" alt="The pointer opens AetherVoice and ticks it. The large dial lights at 75 percent, and a ribbon inside it moves with the voice, bulging outward at the pitches that are lifted. The line below says the transmit audio is limited to 215 to 2820 Hz and 56 ms of delay is added." /></picture>

*Tick it, and it works.*

1. On the **Tube** page, switch on [**RN2**](./aethertx-tube.md#rn2-noise-reduction). AetherVoice also lifts the noise of your room, and RN2 takes it out first.
2. Turn off the **Compressor**, or keep it very gentle.
3. Tick **AetherVoice**.
4. If the page says that **PROC** is on, click **Turn PROC off**.

The ribbon shows what happens to your voice right now, low pitches on the left: it swells where a range is lifted, and dips where one is held back.

## Choose a mode

<picture><source srcset="/img/aethertx/aethervoice-mode.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/aethervoice-mode.webp" width="720" alt="The pointer clicks DX, then Rag Chew, then Contest. The dial moves to 60, 20 and 75 percent, and the lowest pitch shown on the left changes to 100, 50 and 215 hertz." /></picture>

*Each mode keeps its own slider position.*

| Mode | Use it for | What it does |
|---|---|---|
| **Contest** | Pile-ups and weak signals | Leaves out the lowest pitches, and puts that power into your words |
| **DX** | Longer contacts on a weak path | Keeps your voice from 100 Hz up |
| **Rag Chew** | Friends and good signals | Keeps your voice from 50 Hz up, with a light touch |

For **DX** and **Rag Chew**, set the low cut of the radio's transmit filter at or below 100 Hz or 50 Hz. Otherwise the filter takes the low end away again.

## Set the amount

<picture><source srcset="/img/aethertx/aethervoice-amount.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/aethervoice-amount.webp" width="720" alt="The pointer drags the bright handle along the dial from 75 back to 50 percent. The text below changes to Stays close to your natural voice." /></picture>

*Drag along the arc, or turn the wheel over it.*

- **Up to 50 %** stays close to your natural voice.
- **50 to 75 %** gives most of the gain, and is still pleasant on a clear signal.
- **75 to 100 %** is for when nothing else gets through.

If the other station is loud and clear, turn it down. They will thank you.

## Wide SSB

**For wide SSB (eSSB), leave AetherVoice off,** or use **Rag Chew** at 20 % or less. People run wide SSB for a full, natural sound on a strong signal. AetherVoice gives up some of that sound to get through noise, and there it has nothing to win. Use the [EQ](./aethertx-eq.md) and one gentle [compressor](./aethertx-compression.md) instead.

If the transmit filter's **high cut** exceeds the model’s limit, AetherVoice stands by. The panel shows how far to lower the high cut to use AetherVoice.

## Good to know

- It is made for **SSB**. It also runs on AM and FM, but nobody has tuned it for them.
- It adds a short delay, and AetherSDR keeps the radio keyed a moment longer so that your last word gets out. With a PTT wired to the radio, hold it a little longer yourself.
- In digital modes and CW it stands by.

## Common mistakes

- **Judging it on your own recording.** At home there is no noise, so you hear only the cost. Ask a station that hears you weakly, and switch with **BYPASS** between overs.
- **Stacking.** AetherVoice, Compressor, Multiband and **PROC** all chase the same peaks. Run AetherVoice alone first, and add another only if you hear a need.

## Troubleshooting

### The row says "Not available"

A data file that comes with AetherSDR is missing or damaged. The page says which. Reinstall AetherSDR.

### The end of my last word is cut off

Hold PTT a moment longer. The automatic hold works only with the computer's microphone and a PTT that AetherSDR handles. On a Hermes-Lite 2 see [Releasing PTT](./hermes-lite-2.md#releasing-ptt).

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [AetherVoice reference](./aetherial-audio.md#aethervoice-aethertx)
- [Record and Listen](./aethertx-record.md)
