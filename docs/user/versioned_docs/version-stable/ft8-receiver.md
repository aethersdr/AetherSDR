---
title: "FT8 Receiver"
slug: "/ft8-receiver"
description: "A receive-only FT8 decoder that runs on the radio itself, with no PC, and feeds its spots to SpotHub and the panadapter."
status: "Experimental, receive-only"
applies_to: ["FlexRadio"]
platforms: ["Linux", "macOS", "Windows"]
---

:::info[Status]

**Status:** Experimental, receive-only · **Applies to:** FlexRadio · **Platforms:** Linux, macOS, Windows

:::

The FT8 receiver is a small program that runs on the radio and decodes FT8 around the clock, whether or not a computer is connected. It listens on a slice of its own and decodes each 15-second cycle. AetherSDR installs it, configures it and shows what it hears.

It is receive-only: it never transmits, and its slice is never the transmit slice. It doesn't upload its spots anywhere.

It finds fewer stations than WSJT-X on a crowded band. It decodes 77.3% of the messages in a set of reference recordings, and it doesn't subtract a decoded signal to look for a weaker one underneath.

## Requirements

- A FLEX-6000 series, FLEX-8000 series or Aurora radio.
  - On a FLEX-6000 it runs as a legacy waveform.
  - On a FLEX-8000 or Aurora it runs as a container and so needs the radio's Waveform Processor ready. This hasn't been tested on one.
- AetherSDR connected to the radio over its **local network**. SmartLink can't reach the receiver.
- One free slice. The receiver takes one of the radio's slices for as long as it runs. On a two-slice radio such as the FLEX-6300, that leaves one.
- One free DAX channel.
- The radio's clock synchronized. The receiver waits for it before it records.

## Setup

1. Open **Tools → Waveforms...**
2. Click **Install** and choose **FT8 Receiver**.

The receiver ships inside AetherSDR, so nothing is downloaded. It takes less than 500 KB on the radio. It listens on 20 m (14.074 MHz) until you change that.

To remove it, click **Uninstall** (FLEX-6000) or **Remove** (FLEX-8000 and Aurora) on its **AetherFT8** row. This also removes its settings and its slice.

To update it, remove it and install it again. That starts it over with default settings.

## Configuring the receiver

Click **Configure...** on the **AetherFT8** row in the Waveforms window, or in **SpotHub → FT8**. The receiver keeps these settings itself, on the radio, so they apply with no computer connected. Click **Apply** to send your changes to the radio. The receiver applies them on its next cycle. The window closes when AetherSDR disconnects from the radio, once any save in progress has finished; if the save fails, the window stays open to say why.

The first computer to click **Apply** claims the receiver: AetherSDR keeps the receiver's admin token in your system keychain, and only that computer can change the settings afterward. On another computer, reinstall the receiver to start over.

The top of the window shows what the receiver is doing, such as **Listening on 20 m** or **Waiting for the radio's clock**, how long its last decode took, and how many captures it has lost to a long decode since it started.

## Seeing what it hears

Open **Settings → SpotHub...** and choose the **FT8** tab, then click **Start**, or turn on **Auto-Start** to start reading whenever you connect to a radio that has the receiver. See [SpotHub](./spothub.md#ft8).

- The tab's console lists every decode with its time, band, frequency, score and message.
- Each station appears on the panadapter as a spot, when its frequency is in view.

The receiver keeps decoding on the radio whether or not AetherSDR is reading it.

## Reference

### Station

**CALLSIGN** and **GRID** name the receiving station. Leave them empty to use the radio's callsign and its GPS grid; the empty fields show what those are.

### Receive

| Setting | What it does |
|---|---|
| **BAND** | The band the receiver listens on, 2200 m to 2 m, at the standard FT8 frequency for that band. It stays there: band hopping isn't set up from this window |
| **ANTENNA** | The receive antenna for its slice; **Radio default** leaves the radio's choice |
| **DAX CHANNEL** | The DAX audio channel the receiver asks for its slice, 3 by default. It must differ from any other receiver's: the WSPR receiver starts on 4. The list offers only the connected radio's channels, and a channel another receiver holds shows its name, such as **4 (WSPR receiver)**. If the radio refuses the channel, the receiver tries the next lower one that no other slice is using |

If the saved channel isn't on the connected radio, the list shows **Saved channel 3 is unavailable** and the receiver uses a lower channel. The line under the status says which, such as **Receiving on DAX channel 2. The radio refused channel 3.** You don't have to change it, and applying changes to other settings keeps it. If you pick a channel yourself, that replaces the saved one, and the receiver asks for it even if another slice is using it.

### What the receiver does to the radio

- Its audio never leaves the radio. Its slice stays muted, and if any program unmutes it, the receiver mutes it again. It records from DAX, which the mute doesn't affect.
- AetherSDR leaves the receiver's slice alone: its letter shows as taken, labeled **FT8 receiver**, and AetherSDR opens a slice of its own. Other programs, SmartSDR among them, may still show it as theirs. Don't tune it there, because the receiver moves it back.
- If the radio restores a panadapter centered on the receiver and you have no slice of your own, AetherSDR opens yours on that panadapter at your last saved frequency. After a dropped connection, it first tries the frequency you were using on that radio and panadapter. If neither is available, your slice opens at the panadapter center.
- If another program makes the receiver's slice the transmit slice, or takes it out of DIGU, the receiver sets it back. It doesn't choose another transmit slice for you, so pick one again.
- The score in the decode list and in a spot's comment is the decoder's own measure of signal strength. It isn't an SNR in dB.

## Known issues

These are limits of the receiver as approved in [#7114](https://github.com/aethersdr/AetherSDR/issues/7114).

- Decode time depends on how many candidate signals the receiver evaluates. On a busy band, a decode can run past the 2-second target. If it is still running one second into the next cycle, the receiver skips that capture. The Configure window shows the last decode time and the number of skipped captures ([#7558](https://github.com/aethersdr/AetherSDR/issues/7558)).
- On a FLEX-6300, running it beside the [WSPR receiver](./wspr-receiver.md) slows both, and each misses some cycles ([#7559](https://github.com/aethersdr/AetherSDR/issues/7559)).
- On a FLEX-6300, **Radio default** puts the receiver's slice on ANT1. If your antenna is on ANT2, it decodes nothing until you set **ANTENNA** ([#7560](https://github.com/aethersdr/AetherSDR/issues/7560)).

## Troubleshooting

### The receiver is running but decodes nothing

The slice is probably on an antenna with nothing connected.

1. Open **Configure...** on the **AetherFT8** row.
2. Set **ANTENNA** to the antenna you receive on.
3. Click **Apply** and wait for the next cycle.

### Configure says "Not reachable"

AetherSDR reaches the receiver only on the radio's local network.

1. Check that you're connected to the radio directly, not through SmartLink.
2. Check that **AetherFT8** is listed in **Tools → Waveforms...**

### Configure says another computer set this receiver up

Only the computer that first clicked **Apply** can change the settings.

1. Open **Tools → Waveforms...**
2. Click **Uninstall** or **Remove** on the **AetherFT8** row.
3. Click **Install** and choose **FT8 Receiver**, then configure it from this computer.

## See also

- [WSPR Receiver](./wspr-receiver.md)
- [SpotHub](./spothub.md)
- [FlexRadio](./flexradio.md)
