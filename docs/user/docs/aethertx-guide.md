---
title: "AetherTX Guide"
slug: "/aethertx-guide"
description: "Learn AetherTX step by step: what it does, where to find it, and how to set up your transmit audio without going on the air."
---

AetherTX shapes your voice on its way from the computer's microphone to the radio. This guide explains every part of it: what it is for, why it exists, and where to click. The moving pictures show the pointer doing each step; the text beside them says the same in words. The colors are those of the AetherSDR 2027 theme; in another theme, go by the legend above each picture.

Looking for exact ranges and defaults? They are in [Aetherial Audio](./aetherial-audio.md), the reference page.

## What it is for

A microphone does not know about radio. It picks up the room, the desk and the low rumble of your voice, and it hears you loud on one word and quiet on the next. Your transmitter has a fixed peak power and a narrow filter. Whatever you put into it that doesn't help the other station takes space from the words that do.

Transmit processing solves four separate problems:

| Problem | What helps |
|---|---|
| The room is noisy | [RN2](./aethertx-tube.md#rn2-noise-reduction) |
| Your voice sounds boomy, thin or uneven | [EQ](./aethertx-eq.md), [Multiband](./aethertx-multiband.md), [CFC](./aethertx-cfc.md), [Compressor](./aethertx-compressor.md) |
| You are hard to copy in noise | [AetherVoice](./aethertx-aethervoice.md) |
| Peaks that are too high, or a signal that is too wide | [Final Output](./aethertx-final-output.md), [Linearity](./aethertx-linearity.md) |

[Tube](./aethertx-tube.md), [Exciter](./aethertx-exciter.md) and [Reverb](./aethertx-reverb.md) are for character. They are there because a voice you enjoy is part of the hobby.

**More is not better.** Every stage you add changes your voice, and two stages that do the same job undo each other's good work. Start with nothing, add one stage, listen, and keep it only if it helps.

## Requirements

- A microphone on this computer. AetherTX does not process a microphone that is plugged into the radio.
- On a FlexRadio, **Microphone source** set to **PC** in the **P/CW** applet. On a networked Icom, **PC Audio** on in the title bar.
- A voice mode. Digital-mode programs and RADE digital voice never pass through AetherTX.

If the audio path is wrong, AetherTX says so instead of opening. See [Requirements](./aetherial-audio.md#requirements) for each kind of radio.

## Open AetherTX

<picture><source srcset="/img/aethertx/open-menu.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/open-menu.webp" width="720" alt="The pointer clicks the menu button at the top left of the main window, opens Tools and chooses AetherTX. The AetherTX window opens over the panadapter." /></picture>

*Menu button → Tools → AetherTX...*

1. Click the **☰** button at the top left. If your system shows a normal menu bar, go straight to it.
2. Point at **Tools**.
3. Click **AetherTX...**

To close the window, click **✕**, or press **Esc**. Your settings are saved as you make them.

There is also a small version in the applet panel. It shows the same chain:

<picture><source srcset="/img/aethertx/open-applet.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/open-applet.webp" width="320" alt="The pointer clicks the arrow at the end of the applet buttons, which opens the drawer, and then VUDU. The Aetherial Audio applet appears with the transmit chain drawn as boxes: a green microphone, Tube, EQ, MB, CFC, Comp, EVO, Verb, Voice and TX." /></picture>

*The arrow at the end of the applet buttons → VUDU.*

In the applet, click a box to switch that stage on or off, double-click it to edit, and drag it to change the order.

## Find your way around

<picture><source srcset="/img/aethertx/start-tour.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/start-tour.webp" width="720" alt="The pointer clicks each name in the left column in turn: Tube, EQ, Multiband, CFC, Compressor, Exciter, Reverb, AetherVoice, Final Output and Linearity. The right side shows that stage&#x27;s page each time." /></picture>

*Click a name to open its page. **Pause** under a moving picture stops it.*

The column on the left is the path your voice takes, top to bottom.

- **Click a name** to see that stage. This switches nothing on.
- **Tick the box** beside it to switch the stage on.
- **Drag the dots** on the left to change the order.

A page is gray while its stage is off. The picture on each page shows your own voice, so talk while you work. Nothing is transmitted unless you key the radio, with one exception: **Two-tone test** on the [**Linearity**](./aethertx-linearity.md) page keys it for you, for up to 10 seconds.

At the foot of the column:

| Control | What it does |
|---|---|
| **MIC** | Green when your computer microphone really feeds the chain |
| **TX** | Red while you transmit |
| **REC**, **PLAY** | Record yourself and listen. See [Record and Listen](./aethertx-record.md) |
| **ON AIR** | Record what the radio puts out |
| **⚙** | Save and load your settings. See [Profiles](./aethertx-profiles.md) |
| **BYPASS** | Every stage off at once |

Every knob works the same way: drag it up or down, turn the mouse wheel over it, or click the number under it and type.

## Set up your voice for the first time

Allow ten minutes. You don't go on the air.

1. Open AetherTX and check that **MIC** is green. Untick every stage.
2. Press **REC**, say a few sentences as you would on the air, and press **REC** again. Your voice plays back. This is your starting point; remember how it sounds.
3. Hear a fan, a computer or the street? Switch on [**RN2**](./aethertx-tube.md#rn2-noise-reduction) on the **Tube** page and record again.
4. Boomy, muffled or thin? Fix it with the [**EQ**](./aethertx-eq.md). Cut first, boost second.
5. Now choose **one** way to get louder or steadier:
   - To be copied through noise: [**AetherVoice**](./aethertx-aethervoice.md). Leave the Compressor off.
   - For an even, pleasant voice on good signals: a gentle [**Compressor**](./aethertx-compressor.md).
6. Open [**Final Output**](./aethertx-final-output.md) and check that your peaks stay under the line.
7. Turn off the radio's own speech processor (**PROC**). One processor is enough. On a Hermes-Lite 2, **PROC** is AetherTX's own Compressor: leave it on if you chose the Compressor in step 5.
8. Save it as a [profile](./aethertx-profiles.md).
9. On your first contact, ask for a report, and use **BYPASS** between two overs so the other station can compare.

## Change the order

<picture><source srcset="/img/aethertx/start-order.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/start-order.webp" width="720" alt="The pointer takes the row of dots beside Compressor, drags it up the column and lets go under Tube. Compressor now stands before EQ." /></picture>

*Drag a stage by its dots.*

The order matters because each stage works on what the one before it made. An EQ after a compressor changes the tone of an even voice. An EQ before it also changes what the compressor reacts to: cut the boom first, and the compressor no longer ducks on every "b" and "p".

The order you get is a sound one. Change it only for a reason. With the keyboard, move the focus to the dots and press **Up** or **Down**.

Three things have a fixed place: **RN2** always runs first, **AetherVoice** always runs after all the other stages, and **Final Output** is always last.

## Compare with BYPASS

<picture><source srcset="/img/aethertx/bypass.png" media="(prefers-reduced-motion: reduce)" /><img src="/img/aethertx/bypass.webp" width="720" alt="The pointer clicks BYPASS. All the ticks in the column disappear and the AetherVoice picture turns gray. A second click brings back the same ticks." /></picture>

*One click for all off, one click to get your stages back.*

Your ears get used to anything within a minute. **BYPASS** is the honest test: if you can't say what got better, the chain is not helping.

Louder nearly always sounds better, so compare at the same loudness, or you will choose the louder one every time.

## The pages of this guide

1. [Record and Listen](./aethertx-record.md)
2. [RN2 and Tube](./aethertx-tube.md)
3. [EQ](./aethertx-eq.md)
4. [Multiband](./aethertx-multiband.md)
5. [CFC](./aethertx-cfc.md)
6. [Compressor](./aethertx-compressor.md)
7. [Exciter](./aethertx-exciter.md)
8. [Reverb](./aethertx-reverb.md)
9. [AetherVoice](./aethertx-aethervoice.md)
10. [Final Output and Quindar Tones](./aethertx-final-output.md)
11. [Linearity](./aethertx-linearity.md)
12. [Profiles](./aethertx-profiles.md)

## Troubleshooting

### AetherTX doesn't open

A message says what is wrong with the audio path. Usually the radio still uses its own microphone.

1. On a FlexRadio, set **Microphone source** to **PC** in the **P/CW** applet.
2. On a networked Icom, turn on **PC Audio** in the title bar.
3. On a Hermes-Lite 2, connect a microphone to the computer.

### The pictures don't move when I talk

1. Check that **MIC** is green.
2. Check the input device in **Settings → Radio Setup... → Audio**.
3. Check that the stage is ticked. Some pages rest while their stage is off.

### My changes make no difference on the air

1. Check that **BYPASS** is not lit.
2. Check that the stage is ticked.
3. Check that you are in a voice mode. DAX and TCI audio goes around AetherTX.

## See also

- [Aetherial Audio](./aetherial-audio.md)
- [Before You Transmit](./before-you-transmit.md)
- [TX Controls](./tx-controls.md)
- [Audio Settings](./audio-settings.md)
