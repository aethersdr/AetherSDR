---
title: "WSJT-X Integration"
slug: "/wsjt-x-integration"
description: "WSJT-X (and JTDX, JS8Call and similar programs) needs two things from AetherSDR: rig control (frequency, mode, PTT) and audio."
---

WSJT-X (and JTDX, JS8Call and similar programs) needs two things from AetherSDR: **rig control** (frequency, mode, PTT) and **audio**. There are two ways to provide them:

| Route | Rig control | Audio | Platforms |
|---|---|---|---|
| **TCI** (simplest) | [TCI Server](./tci-server.md) | Same TCI connection | Linux, macOS, Windows |
| **CAT + DAX** | [CAT Control](./cat-control.md) (Hamlib NET rigctl) | [DAX Virtual Audio](./dax-virtual-audio.md) devices | Linux and macOS (FlexRadio) |

On Windows AetherSDR does not ship a DAX audio driver, so use TCI there (or FlexRadio's own SmartSDR DAX).

## Setup

### Option 1: TCI

1. In AetherSDR, enable the TCI server: **Settings → Autostart TCI with AetherSDR**, or the **Enabled** button in the **TCI** applet. The default port is **50001**.
2. In WSJT-X, open **File → Settings → Radio**:
   - **Rig:** `TCI Client RX1` (needs a WSJT-X build with TCI support, such as WSJT-X Improved or WSJT-X 3.x)
   - **TCI Server:** `localhost:50001`
   - **PTT Method:** `CAT`
   - **Mode:** `Data/Pkt`, which puts the slice in **DIGU**
3. On the **Audio** tab, tick **Use TCI Audio (restart required)**. The box is shown only while a **TCI Client** rig is selected.
4. Click **OK** and restart WSJT-X.
5. Back on the **Radio** tab, click **Test CAT**; it turns green.

Audio flows over the TCI connection, so no sound-card devices need setting up, and none named AetherSDR appear in WSJT-X's sound-card lists on Windows. PC Audio does not have to be on in AetherSDR for WSJT-X to receive audio. WSJT-X's **Pwr** slider acts as a digital attenuator on the transmitted audio.

Several WSJT-X instances can share one TCI server. Each one keys the slice it asked for, and a refused PTT is reported back so WSJT-X turns its PTT off instead of keying the wrong slice. See [TCI Server](./tci-server.md).

### Option 2: CAT and DAX (Linux and macOS)

#### 1. AetherSDR

1. Put the slice in **DIGU** mode.
2. Give the slice a DAX channel: VFO widget → **DAX** tab → channel **1**.
3. Turn on **DAX**: the **Enabled** button in the **DAX** applet, or **Settings → Autostart DAX with AetherSDR**.
4. Turn on **CAT**: pop out the **CAT** applet, enable a **Rigctld** port (port **4532** on a fresh install) and switch the master **Enabled** on, or use **Settings → Autostart CAT with AetherSDR**.

#### 2. WSJT-X audio

**File → Settings → Audio**:

- **Soundcard Input:** **AetherSDR DAX 1**
- **Soundcard Output:** **AetherSDR TX**

#### 3. WSJT-X radio

**File → Settings → Radio**:

- **Rig:** `Hamlib NET rigctl`
- **Network Server:** `127.0.0.1:4532`
- **PTT Method:** `CAT`

Click **Test CAT**; it turns green. The test can take a while: WSJT-X runs a test sequence on first connect.

#### 4. Verify

- FT8 signals appear in the WSJT-X waterfall, and the **DAX 1** meter in the DAX applet moves.
- Click **Tune** in WSJT-X: the radio keys and the TX applet shows power.

## Using WSJT-X with AetherSDR

### Several instances at once

Run one WSJT-X (or JTDX, JS8Call, fldigi …) per slice. Give each its own CAT port with a different **VFO A** slice, and its own DAX channel. For example:

| Program | CAT port | VFO A | Audio input |
|---|---|---|---|
| WSJT-X #1 | 4532 | A | AetherSDR DAX 1 |
| WSJT-X #2 | 4533 | B | AetherSDR DAX 2 |

Split is reported per CAT client, so every instance can use **Split Operation: Fake It**. Band changes from WSJT-X move the panadapter when the new frequency is off-screen or on another band; a tune within the visible span moves only the slice.

### Decode spotting

AetherSDR can listen to WSJT-X's UDP decode messages and put the stations it decodes on the panadapter. Each spot lands on the band of the WSJT-X instance that reported it. See the WSJT-X tab on the [SpotHub](./spothub.md) page for filters (CQ, CQ POTA, Calling Me) and colors.

### Rx/Tx frequency overlay

AetherSDR can draw live bracket markers on the panadapter and waterfall showing exactly where each running WSJT-X instance's Rx and Tx frequencies sit. The brackets are scaled to the mode's occupied bandwidth (FT8: 50 Hz, FT4: 90 Hz, FT2: 150 Hz). Rx brackets use the theme's receive-marker color; Tx brackets use the transmit-marker color and appear only when WSJT-X is transmitting or has set a split Tx frequency.

In 3D (DSS) mode, the markers appear on the waterfall only.

The Rx label shows the audio offset above the WSJT-X dial frequency (for example, **1500 Hz**). On the 2D panadapter it sits below the VFO flags.

To enable the overlay, right-click on a panadapter and tick **Show WSJT-X Rx/Tx Frequency**. The setting is per-panadapter and independent of decode spotting. AetherSDR starts the WSJT-X UDP listener automatically when the overlay is enabled, so you do not need to turn on **Autostart** in SpotHub separately.

To post decoded stations as spots independently of the overlay, use the **Post decoded stations as spots** checkbox on the WSJT-X tab in [SpotHub](./spothub.md). The two settings can be used in any combination.

## Known issues

- FT8 transmit audio can drop out for about half a second roughly one second into each transmission ([#5469](https://github.com/aethersdr/AetherSDR/issues/5469)).
- FT8 transmitted on slice B can show heavy ALC and be decoded far less often than the same signal on slice A ([#5340](https://github.com/aethersdr/AetherSDR/issues/5340)).
- Over TCI, the mic profile, **MIC** level and **PROC** in the Phone/CW applet change the transmitted digital signal ([#5844](https://github.com/aethersdr/AetherSDR/issues/5844)).
- Over TCI, the transmitted FT8 signal can show random jumps ([#5133](https://github.com/aethersdr/AetherSDR/issues/5133)).
- **(FlexRadio, firmware v4.3 and later)** A footswitch or other hardware PTT transmits the selected TX source, so with DAX on it sends WSJT-X's audio, not your microphone. Turn on **PTT Mic Override** to make a hardware PTT use the microphone instead. See [Hardware PTT and the TX source](./tx-controls.md#hardware-ptt-and-the-tx-source).
- On macOS, DAX transmit can stop sending audio to the radio until AetherSDR is restarted ([#5870](https://github.com/aethersdr/AetherSDR/issues/5870)).

## Troubleshooting

### Nothing decodes

The slice is not delivering audio to WSJT-X.

1. Check the slice is in **DIGU**.
2. With CAT and DAX: check the slice has a DAX channel, and that WSJT-X's input is that DAX device (not your microphone).
3. With TCI: check WSJT-X is connected to the right port, and that **Use TCI Audio (restart required)** is ticked on its **Audio** tab. Restart WSJT-X after ticking it.

### PTT does nothing

WSJT-X is not keying through CAT, or a different slice holds TX.

1. Set WSJT-X's **PTT Method** to `CAT`.
2. Make sure the intended slice holds TX (red TX badge).

### The frequency does not follow WSJT-X

WSJT-X is not talking to a running CAT port.

1. Check that the port in WSJT-X matches an enabled CAT port.
2. Check that the master CAT switch is on.

### WSJT-X shows "Error in Sound Input"

DAX was switched off while WSJT-X was using it.

1. Turn DAX back on.
2. Restart WSJT-X.

### Transmit audio does not reach the radio

WSJT-X sends to the wrong device, or the TX slice is not in a digital mode.

1. Set WSJT-X's **Soundcard Output** to **AetherSDR TX**.
2. Put the TX slice in **DIGU**.

## See also

- [CAT Control](./cat-control.md)
- [DAX Virtual Audio](./dax-virtual-audio.md)
- [TCI Server](./tci-server.md)
- [SpotHub](./spothub.md)
- [AetherMap](./psk-reporter-map.md)
- [WSJT-X home page](https://wsjt.sourceforge.io/wsjtx.html)
