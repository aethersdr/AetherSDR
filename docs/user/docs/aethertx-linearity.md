---
title: "TX Linearity"
slug: "/aethertx-linearity"
description: "See how clean your signal is on the air, compare two settings, and run a two-tone test."
status: "Experimental"
applies_to: ["FlexRadio"]
---

:::info[Status]

**Status:** Experimental · **Applies to:** FlexRadio

:::

TX Linearity shows how clean your signal is **after** the radio and the amplifier. It is a measuring tool with a window of its own, and it works with any microphone, also one plugged into the radio. It never changes your audio, unless you turn on **AetherPD**.

## What it is for

An amplifier should make a signal bigger and change nothing else. Near its limit it can't: peaks come out flatter than they went in. That bends the wave, and a bent wave contains new frequencies. Hams call it **splatter**. It lands beside your signal, where someone else is listening.

You are the only one who can't hear it. Your own audio sounds fine, your power meter looks great, and the complaint, if it ever comes, comes from a stranger.

Transmit processing makes this matter more. A denser voice spends more time near the peak, and so near the limit of the amplifier. With TX Linearity you can make your voice stronger **and** check that you stayed clean. "Loud, but clean."

The pictures on this page were made with test signals, not with a real transmitter.

## Tell it where to listen

<picture><source srcset="/img/aethertx/lin-setup.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/lin-setup.webp" width="620" alt="In the TX Linearity window the pointer opens the Sampler input list at the bottom right and picks RX_A. The empty picture changes to two bright walls, the edges of the transmit filter, with the words Transmit to see your signal." /></picture>

*Tools → TX Linearity... → Sampler input → RX_A.*

1. Open **Tools → TX Linearity...**.
2. **TX output** is the antenna you transmit on.
3. **Sampler input** is where the sample of your signal comes back:
   - **RX_A**, or another receive port, is the choice for most stations. It shows the signal **after your amplifier**. You need the amplifier's sample output, or a coupler or RF sampler, connected to that port.
   - Your **transmit antenna**, such as **ANT1**, needs no cable and shows the radio alone. Only some radios can do this. The others hear nothing there while they transmit, and the page says so.

:::danger[A transmitter can destroy a receiver input]

Never connect a transmitter or an amplifier directly to a receive port. Read [Set up feedback from the radio](./tx-linearity-check.md#set-up-feedback-from-the-radio) for safe levels first.

:::

## Watch yourself talk

<picture><source srcset="/img/aethertx/lin-live.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/lin-live.webp" width="620" alt="The picture shows a transmission. A light blue block between two walls is the voice. White slopes outside the walls are the spill, with minus 41 dB on the left and minus 52 dB on the right. The power bar below reads 10 watts." /></picture>

*Light blue is you. White is what your neighbors hear of you. (Test signal.)*

Transmit and talk. This view never keys the radio by itself.

- **Light blue**, between the walls, is your signal.
- **White**, outside them, is spill. The lower the better.
- The two numbers at the top are the strongest spill on each side, compared with your signal. −50 is better than −40.
- The **blue lines** are the ARRL limits for the two-tone test. Spill above them turns **red**. With a voice, take that as a hint.
- The number in the middle is the width that holds 99 % of your power.

**If there is too much spill,** turn down the RF power or the drive into the amplifier first. The spill is made there, not in the audio chain.

**Power** at the bottom chooses which meter the bar follows. The list shows only what AetherSDR is connected to: the radio, and any supported amplifier, tuner or wattmeter.

## Compare two settings

Was it better before you changed something? Don't guess; record both.

<picture><source srcset="/img/aethertx/lin-runs.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/lin-runs.webp" width="620" alt="The pointer clicks Run A, the button counts seconds during a transmission, and a second click ends it with a tick. The same follows with Run B, whose spill is lower. Then the pointer goes to Report." /></picture>

*Run A, change one thing, Run B, Report. (Test signals.)*

1. Click **Run A**, transmit and talk for a few seconds, and click **Run A** again.
2. Change one setting.
3. Click **Run B**, transmit and say the **same words**, and click **Run B** again.
4. Click **Report**.

<img src="/img/aethertx/lin-report.png" width="600" alt="TX Linearity report. Cards for Run A and Run B give time, frequency and settings. From A to B: average power 0.0 dB, peak over average plus 0.7 dB, strongest spill minus 13.0 dB, occupied bandwidth plus 4 Hz. Below, both spectra lie on top of each other and a table lists every figure for both runs." />

*The report. A minus sign beside spill means that Run B is cleaner. (Test signals.)*

**Copy** puts the report on the clipboard as text. **Clear** forgets both runs.

Things worth comparing: AetherVoice on and off, 100 W and 80 W, amplifier in and out, **APD** off and on.

**APD** is the radio's own correction for its amplifier, on radios that have it. The button is dimmed when the radio offers none on this band.

**AetherPD** is a correction made by AetherSDR on your computer. It is experimental, works on Linux, and is measured on one radio model so far. See [Correct your signal with AetherPD](./tx-linearity-check.md#correct-your-signal-with-aetherpd).

## The two-tone test

### What it is for

A voice never holds still, so its figures move. The classic measurement uses two steady tones instead. A perfect transmitter sends two tones. A real one adds new ones at fixed distances, called **IMD3**, **IMD5** and **IMD7**. Each has its own level, and those are the figures you find in reviews of radios.

:::danger[One press transmits]

The button keys the radio at once, for up to 10 seconds, at its **Tune** power. There is no second question. **Connect a dummy load first.**

:::

<picture><source srcset="/img/aethertx/lin-twotone.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/lin-twotone.webp" width="620" alt="The pointer clicks Two-tone test. A large red Stop button appears and the time counts down. Two tall light blue bars are the tones, with shorter white bars beside them for IMD3 at minus 41.5 and IMD5 at minus 73.6 dB. The pointer clicks Stop, and the line above reads Within the ARRL limits." /></picture>

*One click starts it, Stop ends it. (Test signal; no radio was keyed.)*

1. Connect a dummy load that can take the power, and set the radio's **Tune** power low.
2. Click **Two-tone test**. Click **Stop** when you have seen enough.
3. Read the verdict above the picture. The small blue marks are the ARRL limits: −36, −42 and −48 dB for IMD3, IMD5 and IMD7.

The radio makes the tones itself. They don't pass through AetherTX, so this tests your station and not your audio settings.

## The small version

<picture><source srcset="/img/aethertx/open-lin-applet.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/open-lin-applet.webp" width="320" alt="The pointer opens the applet drawer with the arrow and clicks LIN. The TX Linearity applet appears in the panel, with the picture and the power meter. The pointer then goes to the gear in its title bar." /></picture>

*The arrow at the end of the applet buttons → LIN. The gear opens the window.*

The **TX Linearity** applet shows the same picture and the power meter in the main window, so that you can keep an eye on them while you operate. Everything else is in the TX Linearity window: click the gear in the applet's title bar to open it. The power meter follows the source you chose there under **Power**.

With a separate sampler port, such as **RX_A**, you still hear the band on your own antenna. Only while you transmit does your receiver switch to that port, muted.

## See also

- [AetherTX Guide](./aethertx-guide.md)
- [TX Linearity Check](./tx-linearity-check.md), the reference, with safe levels and every reason a test can end
- [Record and Listen](./aethertx-record.md)
- [ARRL Clean Signal Initiative, QST April 2026](https://www.arrl.org/files/file/CSI/GS_April_2026_Launch_of_ARRL_CSI.pdf)
