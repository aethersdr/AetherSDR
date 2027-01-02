---
title: "AetherTX: Record and Listen"
slug: "/aethertx-record"
description: "Use REC, PLAY and ON AIR to hear your own transmit audio, and SEND to put the recording on the air."
---

You can't judge your own voice while you talk. You hear it through your head, and never the way it leaves the radio. AetherTX records it, so that you can listen afterwards.

You can also send the recording to a friend on the air and ask how it sounds.

There are two recordings. **REC** alone records your voice after AetherTX and transmits nothing. **ON AIR** also records what the radio really puts out.

## Record without transmitting

<picture><source srcset="/img/aethertx/rec-play.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/rec-play.webp" width="720" alt="The pointer clicks REC, which turns red while it records. A second click stops it, and PLAY turns green while the recording plays. A click on PLAY stops the playback, another click plays it again." /></picture>

*REC to start, REC to stop. The recording plays by itself.*

1. Click **REC** and talk. It records up to 30 seconds.
2. Click **REC** again. Playback starts by itself.
3. Click **PLAY** to hear it again, or to stop it.

The radio stays in receive, and its audio is muted while you record and listen.

Say the same thing every time, or you will compare sentences instead of settings. This one covers most sounds: "The quick brown fox jumps over the lazy dog. Five or six big jet planes flew over the quiet countryside."

**A good routine:** record, change **one** thing, record again. Two changes at once tell you nothing about either.

## Record what goes out

What AetherTX sends is not quite what others hear. The radio's filter, its transmitter and your amplifier come after it. **ON AIR** records the signal behind them.

It needs a FlexRadio with a **sampler input**: a receive port that gets a small, safe sample of your transmitted signal. Set that up once, before your first **ON AIR** recording.

### Set up the sampler input

<picture><source srcset="/img/aethertx/lin-setup.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/lin-setup.webp" width="620" alt="In the TX Linearity window the pointer opens the Sampler input list at the bottom right and picks RX_A. The empty picture changes to two bright walls, the edges of the transmit filter, with the words Transmit to see your signal." /></picture>

*Tools → TX Linearity... → Sampler input → RX_A.*

1. Connect the **sample output** of your amplifier, or a directional coupler or RF sampler in your antenna line, to a receive-only port of the radio, such as **RX A**. Check the [safe levels](./tx-linearity-check.md#set-up-feedback-from-the-radio) first.
2. In the menu bar, click **Tools**, then **TX Linearity...**.
3. Under **Sampler input**, choose that port: **RX_A**.
4. With a dummy load connected, or on a clear frequency, key the radio once and talk. This transmits. When you see your signal between the two walls, the sampler works.

:::danger[A transmitter can destroy a receiver input]

Never connect a transmitter or an amplifier directly to a receive port. Only a sample of the signal may go there.

:::

No sampler? On some radios you can choose your transmit antenna, such as **ANT1**, and hear the radio's own output without a cable. Many radios deliver only silence that way while they transmit.

With **RX_A** chosen, you still hear the band on your own antenna. Only while you transmit does your receiver switch to the sampler, muted. The switch takes a moment, so the very start of a transmission is missing from the recording.

### Record

:::warning[This transmits when you key the radio]

Use a dummy load, or a clear frequency, and identify.

:::

<picture><source srcset="/img/aethertx/onair-rec.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/onair-rec.webp" width="720" alt="The pointer clicks ON AIR, which lights and shows RX_A, and then REC. REC reads WAIT, then KEY UP. When the radio transmits, the TX light turns red and REC records. When the transmission ends, PLAY lights and the recording plays." /></picture>

*ON AIR, REC, then key the radio when REC says KEY UP. (Simulated transmission.)*

1. Click **ON AIR**. It shows the input it listens to, such as **RX_A**.
2. Click **REC** and wait until it reads **KEY UP**.
3. Press your PTT and talk. **REC** never keys the radio for you.
4. Release PTT. The recording plays by itself.

Now turn **ON AIR** off and on while it plays. You switch between the voice AetherTX sent and the same words as they went out, at the same loudness. A small difference is normal: the transmit filter takes the edges off. Roughness that is only in the **ON AIR** version comes from the radio or the amplifier. The [TX Linearity](./aethertx-linearity.md) window shows how much.

## Send your recording

:::warning[SEND transmits]

One click keys the radio. Use a dummy load, or a clear frequency, and identify.

:::

1. Record yourself with **REC**.
2. Choose the transmit slice, in a voice mode such as USB or LSB.
3. Click **SEND**. The radio transmits the recording once and then unkeys.

**SEND** sends what AetherTX made of your voice, with the settings it had when you recorded it. To compare two settings, record and send one, then the other, with the same words.

To stop early, click **STOP**, press **Esc** or press your PTT. That press only unkeys: your microphone does not go on the air until you press PTT again. Changing the band, the mode or the transmit slice also stops it.

:::warning[PTT at the radio]

A microphone or foot switch connected to the radio stops the recording only on FlexRadio, and on a Hermes-Lite 2 whose gateware has a PTT input. On other radios, use **STOP** or **Esc**. The radio itself can stay keyed, without audio, until you let go.

:::

## Troubleshooting

### ON AIR is dimmed

This radio cannot hear its own transmitter. Record without it.

### It says "Choose a sampler input in Tools, TX Linearity"

Do that first. See [Set up the sampler input](#set-up-the-sampler-input).

### The ON AIR recording is silent

The sampler input hears nothing. Check the cable, and that **Sampler input** names the port it is connected to. If you chose your transmit antenna, your radio may not support that; use a sampler on **RX_A**.

### REC stays on WAIT

The sampler input is still being set up. Click **REC** to cancel, check **Sampler input** in **Tools → TX Linearity...**, and try again.

### SEND does not transmit

AetherTX says why at the top of its window. Most often the transmit slice is not in a voice mode, the radio already transmits, the voice keyer is busy, or your transmit filter reaches past the band edge.

### PLAY or SEND is dimmed

Nothing has been recorded yet, or a recording is being made or transmitted.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [REC / PLAY reference](./aetherial-audio.md#rec--play-the-transmit-monitor)
- [TX Linearity Check](./tx-linearity-check.md)
