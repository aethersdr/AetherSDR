---
title: "FT8 and FT4"
slug: "/ft8-ft4"
description: "Decode FT8 and FT4 inside AetherSDR with the jt9 program of an installed WSJT-X."
status: "Experimental, receive-only"
applies_to: ["FlexRadio"]
platforms: ["Linux", "macOS", "Windows"]
---

:::info[Status]

**Status:** Experimental, receive-only · **Applies to:** FlexRadio · **Platforms:** Linux, macOS, Windows

:::

The **FT8/FT4** window decodes the active slice's audio and shows the stations in two lists, on a waterfall and on a map. It takes the audio straight from the radio, so it needs no virtual audio device and no CAT link. It can't transmit yet.

Press Space on a focused warning to dismiss it. Decoder version checks run in the background.

Decoding is done by `jt9`, the decoder of an installed WSJT-X; WSJT-X itself does not need to be running. The window follows WSJT-X 3.0.2's behavior wherever it can, and parts of it are derived from WSJT-X (see **File → About FT8/FT4...**).

This is a different tool from the [FT8 Receiver](./ft8-receiver.md), which runs on the radio itself.

## Requirements

- WSJT-X **3.0.0, 3.0.1 or 3.0.2** installed. Any other version is refused, with a message naming it. The window looks for `jt9` here:

  | Platform | Location |
  |----------|----------|
  | macOS | `/Applications/wsjtx.app/Contents/MacOS/jt9` |
  | Windows | `wsjtx\bin\jt9.exe` under Program Files, then `C:\WSJT\wsjtx\bin\jt9.exe` |
  | Linux | `/usr/bin/jt9`, then `/usr/local/bin/jt9` |

  On Linux, install the official package from the WSJT-X website. A distribution's own package (Debian ships 2.7.0) is refused, and an AppImage doesn't work because its `jt9` isn't a separate program.
- WSJT-X 3.0.2 for the multithreaded FT8 decoder. With 3.0.0 or 3.0.1 the window decodes without it.
- The computer's clock synchronized to within a second, as for WSJT-X.

## Setup

1. Install WSJT-X 3.0.2 (or 3.0.0 or 3.0.1). If it is somewhere other than the locations above, you'll point the window at its `jt9` in step 4.
2. Open **Tools → FT8/FT4...**
3. Click **Settings** at the bottom left. On the **Station** page, enter **My Call** and **My Grid**.
4. On the **Decoder** page, check that **Decoder program** shows your `jt9` and its WSJT-X version. If it says **not supported**, install one of the supported versions or browse to its `jt9`.
5. If you changed the decoder program, close the window and open it again: the decoder starts with the window.

## Receiving

The window decodes whenever it is open, and stops when you close it.

- Choose the band and the mode (**FT8** or **FT4**) at the bottom left. Selecting another slice moves decoding and tuning to that slice. The band selector tunes the active slice to the working frequency and sets DIGU. It reads **Other**, in red, when the dial is not on a frequency in the list. The list is on the **Frequencies** page of the settings.
- **Band activity** lists every decode. **RX/QSO** lists the messages near your receive offset and those addressed to you.
- The waterfall shows each decoded callsign on its signal. Click a signal to move the receive offset to it.
- The map shows the stations that sent a grid. **Display** sets which ones and how long they stay, and the globe, paths and a dark map.
- **Rx**, at the bottom right, sets the level the decoder hears. About 30 dB on the meter with only noise is right; **LOW** indicates a weak signal and **CLIP** warns that peaks may clip.

### Colors

Decodes are colored by rules: messages to you, new DXCC entities, continents, zones, grids and calls, LoTW users and CQs. The first rule that applies, in the order on the **Colors** page of the settings, gives a decode its color in the lists, on the waterfall and on the map. Hold the pointer over a decode, its waterfall label or its station on the map to see which rule applied. You can turn rules on and off, reorder them and change their colors.

"New" is judged by the ADIF log chosen in **SpotHub → Display**, the one the spot colors use. Without a log, everything is new. A change of the rules or the log applies to decodes from then on; lines already shown keep their colors.

DXCC entities follow the ARRL's list, so Sicily counts as Italy. **Include extra WAE entities** counts and names such entities on their own, for the WAE award and CQ contests.

To color LoTW users, the window downloads the ARRL's public list of LoTW users once a week. Nothing is sent with the request.

### Filters

- **CQ/73** above **Band activity** shows only CQs, and sign-offs while **Highlight also messages with 73 or RR73** is on.
- The **Filters** page of the settings hides decodes by text, callsign, country, continent or what you have worked, and holds lists of what to always show. **Bypass** switches these filters off for a moment.
- To find how a country is written in the **Territory** filters, open **Country names...** on the same page, select the country and choose **Use for Territory 1**, **2**, **3** or **4** to put its name there.
- **RX/QSO** ignores the filters, except the three text lists.
- `ALL.TXT` keeps the decodes these filters hide. As in WSJT-X, it leaves out those judged false: a few unusual message forms below -12 dB, and more with **Reduce false decodes** on.

### Alerts

The **Alerts** page of the settings plays a short tone on the computer's default audio output, for example when someone calls you or a new DXCC entity appears. Alerts are off by default and never sound while the radio transmits. A decode that a filter hides is silent, except a message to your call that **RX/QSO** still shows.

### What isn't decoded

A slot is not decoded if its audio started more than a second late (half a second for FT4), if audio is missing in it, or if the radio transmitted during it.

## Reference

### File menu

| Item | What it does |
|------|--------------|
| **Open...**, **Decode remaining files in directory...**, **Open folder...** | Decode saved slot `.wav` files. |
| **Open log directory** | The folder with `ALL.TXT`. |
| **Show jt9 working folder** | `jt9`'s scratch folder while decoding. |
| **About FT8/FT4...** | What the tool is, and WSJT-X's copyright notice. |

### Saving

The **Saving** page of the settings chooses whether each slot's audio is kept as a `.wav` file (none, only slots with decodes, or all) and how `ALL.TXT` is split. As in WSJT-X, no audio is kept by default.

## Troubleshooting

### "jt9 not found"

No `jt9` is in the locations above, or the path set on the **Decoder** page is wrong.

1. Install WSJT-X 3.0.2. On Linux, use the official package from the WSJT-X website.
2. If it is installed somewhere else, open **Settings → Decoder** and browse to its `jt9`.
3. Close the window and open it again.

### "This jt9 is from WSJT-X ...; the FT8 window supports WSJT-X 3.0.0, 3.0.1 and 3.0.2"

The installed WSJT-X is a version whose decoder interface hasn't been checked, such as a distribution's 2.7.0 or a newer release.

1. Install WSJT-X 3.0.2, or browse to the `jt9` of a supported version on the **Decoder** page.
2. Close the window and open it again.

### "Shared memory ... not available" (macOS)

`jt9` exchanges audio through 48 MB of shared memory, within limits that WSJT-X's installer raises on macOS. With those limits, two decoders fit at once, counting WSJT-X and another AetherSDR.

1. In Terminal, run `sysctl kern.sysv.shmmax`. If it says `52428800`, close WSJT-X or another AetherSDR's FT8/FT4 window, then close this window and open it again.
2. If it says anything smaller, WSJT-X's setting is not in force. Install it as WSJT-X's own instructions for macOS say, turn on **sysctl** in **System Settings → General → Login Items & Extensions** if it is off, and restart the Mac. A macOS upgrade can turn it off.

### "Running, but there is no active slice"

The window decodes the active slice's audio. Select a slice in AetherSDR, or open one.

## See also

- [FT8 Receiver](./ft8-receiver.md)
- [WSJT-X Integration](./wsjt-x-integration.md)
- [WSPR Receiver](./wspr-receiver.md)
- [WSJT-X](https://wsjt.sourceforge.io/wsjtx.html)
