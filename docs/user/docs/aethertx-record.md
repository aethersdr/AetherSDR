---
title: "AetherTX: Record and Listen"
slug: "/aethertx-record"
description: "Use REC, PLAY and ON AIR to hear your own transmit audio, with or without going on the air."
---

You can't judge your own voice while you talk. You hear it through your head, and never the way it leaves the radio. AetherTX records it, so that you can listen afterwards.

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

It needs a radio that can hear its own transmitter, and a sampler input chosen on the [Linearity](./aethertx-linearity.md#tell-it-where-to-listen) tab.

:::warning[This transmits when you key the radio]

Use a dummy load, or a clear frequency, and identify.

:::

<picture><source srcset="/img/aethertx/onair-rec.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/onair-rec.webp" width="720" alt="The pointer clicks ON AIR, which lights and shows ANT1, and then REC. REC reads WAIT, then KEY UP. When the radio transmits, the TX light turns red and REC records. When the transmission ends, PLAY lights and the recording plays." /></picture>

*ON AIR, REC, then key the radio when REC says KEY UP. (Simulated transmission.)*

1. Click **ON AIR**. It shows the input it listens to, such as **ANT1**.
2. Click **REC** and wait until it reads **KEY UP**.
3. Press your PTT and talk. **REC** never keys the radio for you.
4. Release PTT. The recording plays by itself.

Now turn **ON AIR** off and on while it plays. You switch between the voice AetherTX sent and the same words as they went out, at the same loudness. A small difference is normal: the transmit filter takes the edges off. Roughness that is only in the **ON AIR** version comes from the radio or the amplifier. The [Linearity](./aethertx-linearity.md) tab shows how much.

## Troubleshooting

### ON AIR is dimmed

This radio cannot hear its own transmitter. Record without it.

### REC stays on WAIT

The sampler input is still being set up. Click **REC** to cancel, check **Sampler input** on the **Linearity** tab, and try again.

### PLAY is dimmed

Nothing has been recorded yet.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [REC / PLAY reference](./aetherial-audio.md#rec--play-the-transmit-monitor)
- [TX Linearity Check](./tx-linearity-check.md)
