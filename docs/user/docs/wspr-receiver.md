---
title: "WSPR Receiver"
slug: "/wspr-receiver"
description: "A receive-only WSPR decoder that runs on a FlexRadio itself, with no PC, and feeds its spots to SpotHub, the panadapter, AetherMap and WSPRnet."
status: "Experimental"
applies_to: ["FlexRadio"]
platforms: ["Linux", "macOS", "Windows"]
---

:::info[Status]

**Status:** Experimental · **Applies to:** FlexRadio · **Platforms:** Linux, macOS, Windows

:::

The WSPR receiver is a small program that runs on the radio and decodes WSPR around the clock, whether or not a computer is connected. It listens on a slice of its own, decodes each two-minute cycle with the WSPR decoder from WSJT-X, and can upload its spots to [WSPRnet](https://www.wsprnet.org). AetherSDR installs it, configures it and shows what it hears.

It is receive-only: it never transmits, and its slice is never the transmit slice.

## Requirements

- A FLEX-8000 series or Aurora radio, where it runs as a container and so needs the radio's Waveform Processor ready. A FLEX-6000 can install it as a legacy waveform, but this hasn't been tested: its single processor core may not finish decoding a busy band within the two-minute cycle. The receiver records only once the radio's clock is synchronized; on a FLEX-6000 it takes the radio's own report that it has settled on an NTP source, so a radio with no time source never starts recording.
- AetherSDR connected to the radio over its **local network** or through [Remote Access](./tailscale-remote-access.md) version 0.5.2 or later. SmartLink can't reach the receiver.
- One free slice. The receiver takes one of the radio's slices for as long as it runs.

## Installing it

1. Open **Tools → Waveforms...**
2. Click **Install** and choose **WSPR Receiver**.

The receiver ships inside AetherSDR, so nothing is downloaded. It takes less than 500 KB on the radio. It starts within seconds, and listens on 20 m until you change that.

To remove it, click **Remove** (FLEX-8000 and Aurora) or **Uninstall** (FLEX-6000) on its **AetherWSPR** row. This also removes its settings.

## Updating it

When the radio runs an older receiver than the one in this AetherSDR, its **Configure...** window shows **Update**. Click it and confirm: AetherSDR removes the old receiver, installs the new one, and gives it the old one's settings once it starts, which can take a minute or two. Keep the window open until it says the update is done. Updating claims the new receiver for this computer.

## Configuring it

Click **Configure...** on the **AetherWSPR** row in the Waveforms window, or in **SpotHub → WSPR**. The receiver keeps these settings itself, in a file on the radio, so they apply with no computer connected and survive a reboot. Click **Apply** to send your changes to the radio. The window closes when AetherSDR disconnects from the radio, once any save or update in progress has finished; if that fails, the window stays open to say why.

The first computer to click **Apply** claims the receiver: AetherSDR keeps the receiver's admin token in your system keychain, and only that computer can change the settings afterward. On another computer, reinstall the receiver to start over.

### Station

**Callsign** and **Grid** name the reporting station. Leave them empty to use the radio's callsign and its GPS grid; the empty fields show what those are. A grid is needed for band hopping and for uploading.

### Receive

| Setting | What it does |
|---|---|
| **Band** | The band the receiver stays on when band hopping is off |
| **Antenna** | The receive antenna for its slice; **Radio default** leaves the radio's choice |
| **Decode depth** | How hard the decoder works, below |
| **DAX channel** | The DAX audio channel its slice uses, 4 by default. Pick one you don't use for anything else. The list offers only the connected radio's channels, and a channel another receiver holds shows its name, such as **3 (FT8 receiver)**. If the saved channel isn't on the radio, the list shows it as unavailable: the receiver doesn't move to another channel by itself, so pick one the list offers |

| Decode depth | What it does |
|---|---|
| **Standard** | The decoder's own settings. It decoded the most weak signals in testing, and is the default |
| **Fast** | WSJT-X's Fast: two passes, the quickest |
| **Normal** | WSJT-X's Normal: three passes and the ordered-statistics decoder |
| **Deep** | WSJT-X's Deep: as Normal, with more candidate signals |

### Band hopping

Tick **Hop bands** to follow WSJT-X's coordinated band hopping. Every two minutes the worldwide schedule names one of ten bands, 160 m to 10 m. The grid sets which bands the receiver may use at each time of day: **Sunrise gray line**, **Day**, **Sunset gray line** and **Night**, worked out from your grid.

- If the scheduled band is ticked for this time of day, the receiver goes there.
- If it isn't, the receiver goes to another band ticked for this time of day, at random.
- If nothing is ticked for this time of day, it stays where it is.

**Gray time** sets how long each gray line period lasts, 1 to 120 minutes (60 by default). Nothing is ticked until you tick it.

### Upload

**Upload spots to WSPRnet** sends each cycle's spots to wsprnet.org under your callsign and grid, the way WSJT-X does. This makes them public. The receiver uploads on its own, and holds spots while wsprnet can't be reached, for up to 24 hours. The line below the checkbox shows how many it has sent.

## Seeing what it hears

Open **Settings → SpotHub...** and choose the **WSPR** tab, then click **Start**, or turn on **Auto-Start** to start reading whenever you connect to a radio. See [SpotHub](./spothub.md#wspr).

- The tab's console lists every decode, with its distance from your grid.
- Each station appears on the panadapter as a spot, when its frequency is in view.
- [AetherMap](./psk-reporter-map.md) shows the stations you heard, along with PSK Reporter's reports. Choose your own callsign in **Call:**, or tick **All Callsigns**.

## Good to know

- The receiver's audio never leaves the radio. Its slice stays muted, so you won't hear it in AetherSDR, SmartSDR or the radio's speaker, and if any program unmutes it, the receiver mutes it again at once. It records from DAX, which the mute doesn't affect.
- AetherSDR leaves the receiver's slice alone: its letter shows as taken, labeled **WSPR receiver**, and AetherSDR opens a slice of its own. Other programs, SmartSDR among them, may still show it as theirs. Don't tune it there, because the receiver moves it back on its next cycle.
- If the radio restores a panadapter centered on the receiver and you have no slice of your own, AetherSDR opens yours on that panadapter at your last saved frequency. After a dropped connection, it first tries the frequency you were using on that radio and panadapter. If neither is available, your slice opens at the panadapter center.
- AetherSDR doesn't give the receiver's DAX channel to its own slices when it picks one itself: when restoring your last session, or when a TCI program asks for audio. In the slice's **DAX** list, the receiver's channel is labeled **WSPR receiver**. You can still choose it, but the receiver takes it back at its next cycle and your slice is left with no DAX channel. The receiver skips any cycle it didn't have its channel for, so it never reports another slice's signals as its own. If the receiver starts over while you're connected, AetherSDR finds its new slice within a second or so. While SpotHub's WSPR reading runs, each status read also checks which slice the receiver is using.
- The radio removes the receiver's slice when its last GUI client disconnects, so closing SmartSDR or AetherSDR can lose the cycle in progress. The receiver makes a new slice at once and carries on with the next cycle.
- It waits for the radio's clock to be set before it starts recording, up to about a minute and a half after the radio boots.
- Removing or updating the receiver starts it over with default settings, and any computer can claim it again.
- Decoding runs at low priority so SmartSDR can keep responding. Decode time depends on band activity, decode depth, and what else the radio is running.

## Known issues

- Running AetherFT8 beside WSPR on a FLEX-6300 can cause either receiver to miss cycles ([#7559](https://github.com/aethersdr/AetherSDR/issues/7559)).

## Related pages

- [SpotHub](./spothub.md)
- [AetherMap](./psk-reporter-map.md)
- [Radio Health Tools](./radio-health-tools.md)
- [Tailscale Remote Access](./tailscale-remote-access.md)
