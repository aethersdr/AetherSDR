---
title: "ANAN-G2"
slug: "/anan-g2"
description: "AetherSDR can receive with an Apache Labs ANAN-G2 over openHPSDR Protocol 2."
status: "Experimental, receive-only"
applies_to: ["ANAN-G2"]
---

:::info[Status]

**Status:** Experimental, receive-only · **Applies to:** ANAN-G2

:::

AetherSDR can receive with an Apache Labs **ANAN-G2** over openHPSDR Protocol 2. Support is **experimental and receive-only**: two receivers, each with its own panadapter, and no transmit yet. FlexRadio remains the supported target (see [Supported Radios](./supported-radios.md)). An **EXPERIMENTAL** badge shows in the title bar while a G2 is connected.

## Where to go next

- [Panadapter Controls](./panadapter-controls.md): FFT AVG, Black Level and NB Blank on the G2's panadapter.
- [RX Controls](./rx-controls.md): tuning, AF gain, mute and balance.
- [DSP Noise Mitigation](./dsp-noise-mitigation.md): client-side noise reduction.
- [Memory Channels](./memory-channels.md): stored on this computer.

## Setup

The G2 is found automatically on your LAN: open **File → Connect to Radio...** → **Nearby radios**, select it and click **Connect Selected Radio**.

Discovery also sends a directed broadcast to each attached IPv4 subnet. This can find a G2 on a second NIC with its own subnet. Two NICs sharing a subnet still use the preferred route; VPNs and routers may block broadcast discovery. If the G2 does not appear, use **Connect by IP** with **Radio type:** set to **ANAN-G2** (see [Manual Connection](./manual-connection.md)).

Configure the receive front end under **Settings → Radio Setup... → Radio → ANAN Front End**. The page is available while disconnected, and while connected to a G2. Its options apply on the next connection, whether you use **Available radios** or **Connect by IP**. **Filter bank:** and **Mute the radio's speaker amplifier** also apply at once to a connected G2:

| Option | Default | What it does |
|--------|---------|--------------|
| **Sample rate:** | 48 ksps | The sample rate every receiver starts at: 48, 96, 192, 384, 768 or 1536 ksps. It is also the starting width of each panadapter. Higher rates use more of the radio's Ethernet link. |
| **Feed the receiver from:** | ADC0 — behind the ANT1/2/3 relays | Which receive chain feeds RX1: **ADC0 — behind the ANT1/2/3 relays**, behind the switched antenna relays, or **ADC1 — the RX2 jack**, wired straight to the RX2 jack. RX2 always listens to the RX2 jack. |
| **Dither** / **Randomization** | On | The ADC's linearization bits. Leave them on unless you are testing. |
| **Filter bank:** | Bypassed | **Bypassed** keeps both ADCs' band-pass filter banks out of circuit. **Follow the tuned frequency** selects, on each ADC, the band-pass filter that covers the frequency of the receiver on that ADC, and changes it as you tune: ADC0's follows RX1 and ADC1's follows RX2. An ADC with no receiver on it follows RX1. With **Feed the receiver from:** set to the RX2 jack, both receivers are on ADC1 and its bank follows RX1. It changes as you tune, so strong signals on other bands are rejected before the ADC. A filter that does not cover the tuned frequency leaves no signal at all. After switching it on, check each band you use. Applies at once. |
| **Bypass ADC0's bank** / **Bypass ADC1's bank (RX2)** | On | With **Filter bank:** set to **Bypassed**, routes the antenna around that ADC's filter bank. **Leave these checked:** unchecked means nothing reaches the ADC. Dimmed while the filter bank follows the tuned frequency, which switches the same relay. |
| **Send receive audio to the radio** | Off | Also plays receive audio through the G2's own speaker and headphone jack. Takes effect on the next connect. |
| **Mute the radio's speaker amplifier** | Off | Switches off the amplifier inside the G2. Sending the radio silence leaves the amplifier running and hissing; this stops it. Applies at once. A clean disconnect hands the radio back unmuted. |

### Use the G2 front panel with the desktop app

On the G2 kiosk, the front panel can tune the radio and adjust receive controls
while AetherSDR holds the radio. The kiosk starts the app with
`--control-socket aetherd-v1` so the panel can use the same local endpoint it
uses with the radio engine. The app's connection controls still own the radio
connection, and the panel uses this endpoint for receive only.

### Use a paired remote engine {#connect-through-a-remote-engine}

With display streaming on both ends, the desktop shows the live spectrum and waterfall for each panadapter the engine owns. Two viewers can use different display rates and widths. Connecting a viewer leaves the radio's pan size, tuning and saved settings unchanged. Receive audio and transmit remain unavailable over this connection.

#### Older engines without display streaming

When AetherSDR's radio engine already controls the G2, use its remote engine entry to tune from another computer. The remote engine connection mirrors tuning and receive controls. Spectrum, waterfall, receive audio and transmit are unavailable through this connection.

#### Pair and connect

1. Connect to the G2's local network. On the G2's screen, open **Settings → Remote clients → Pair a device** to get the ten-digit code.
2. On the desktop, open **File → Connect to Radio... → Nearby radios**. Under **Remote engine**, choose the advertised engine in **Address** or enter its `wss://<IP address>:<port>`.
3. Enter the code and click **Pair**. Select the remote engine entry in **Nearby radios** and click **Connect Selected Radio**. Disconnecting the desktop leaves the G2 connected to its engine.
4. To connect later through a configured Tailnet listener, right-click the engine and choose **Set Tailnet Address…**. Enter its `ws://<IP address>:<port>` and select the **(tailnet)** entry when connecting over Tailscale or a Linux WireGuard subnet.

The desktop saves the token in the OS keychain when available. If the keychain cannot save it, pair again at the next launch. **Forget This Engine** removes the pairing from the desktop. To revoke the token on the G2, remove the desktop from **Remote clients** on the G2's screen.

#### Troubleshoot a blank display

If controls work but the spectrum or waterfall stays blank, check that the engine has a radio connected and owns the panadapter. Both ends need a build with display streaming. A flat trace can also mean the engine is receiving very few samples. Increasing the desktop width cannot add detail the engine did not receive.

To check one paired session, use the optional [remote display probe](./remote-display.md). The probe shows its own delivery rates. It cannot measure another viewer's screen.

## Receiving with the G2

- **Receive** with live tuning and zoom. Changing the zoom changes the DDC rate live, without rebuilding the session.
- **A second receiver, RX2.** Add it with **Tools → Add Panadapter...**; close its pane to remove it. RX2 listens to the RX2 jack and has its own slice, panadapter, zoom, S-meter, AGC, noise blanker, **NR** and **RIT**. Opened for the first time it starts on RX1's frequency, mode and sample rate; reopened, it keeps its own. Its **RF Gain** is the RX2 jack's attenuator, which RX1 shares when **Feed the receiver from:** is set to the RX2 jack. RX1's panadapter cannot be closed. If you add RX2 while a zoom is rebuilding a receiver, it opens when the rebuild finishes. The first zoom to a sample rate can take longer while the computer prepares its DSP filters. A VFO B or split request from a TCI client or rigctld does not open RX2: the G2 does not transmit here, so the request is refused.
- **Panadapter** computed by WDSP's display analyzer: a ≥16384-point windowed FFT at one point per screen pixel. **FFT AVG** and **Wt Avg** drive it, and noise-floor auto-adjust works.
- **S-meter**, one per receiver.
- **Modes:** LSB, USB, DSB, CWL, CW, FM, AM, SAM, DIGU and DIGL, all demodulated on this computer. NFM and RTTY are taken as FM and DIGU; DFM, DSTR, WBFM and DRM are refused, including from a CAT or TCI client.
- **NR** runs WDSP's adaptive noise reduction (ANR) on the receiver itself, in every mode, so it works whatever the audio path. ANF, APF and the manual notch are not offered.
- **RIT** shifts the receive point up to ±9999 Hz without moving the panadapter. An offset past that is clamped to it. XIT is not offered: the G2 is receive-only here.
- **NB** cycles Off → **NB** → **NB2** → Off: WDSP's two impulse blankers, run on this computer before the demodulator. **NB** silences each impulse; **NB2** reconstructs the blanked window from the samples either side, and shows an **NB2** fill selector (**Zero**, **Sample hold**, **Mean hold**, **Hold sample** or **Interpolate**) while it runs. Neither is offered in FM.
- **AGC-T** sets the AGC's maximum gain from −20 to 120 dB, 1.4 dB per slider step, starting at 71 (79.4 dB). With AGC off it sets the fixed gain instead, starting at 29 (20.6 dB). The slider's tooltip shows the gain in dB.
- **RF Gain** from −31 to 0 dB drives the G2's ADC step attenuator, and is restored per radio.
- **AF gain, mute and balance** apply to each receiver. This computer plays both receivers mixed; pan one left and the other right to tell them apart. With **Send receive audio to the radio** on, the radio's own speaker plays RX1 only: RX1's mute and volume apply to both the computer and the radio's speaker, and the title-bar speaker button mutes the radio's speaker too.
- Manual **Black Level** and waterfall **NB Blank**. See [Panadapter Controls](./panadapter-controls.md).
- **Status bar:** the **Network:** indicator follows the G2's link (received data and packet loss; round-trip time and jitter are not measured on this radio). The G2's supply voltage is shown in the status bar and the Meter applet. The G2 reports no PA temperature, so that reading is not shown.
- **Tools → Radio Health...**

The panadapter is not dBm-calibrated: its levels are relative.

> **Upgrading from an older version:** **AGC-T** covers −20 to 120 dB, so a given slider position gives more gain than before (at 100, 120 dB instead of 60 dB). Band-stack bookmarks saved earlier replay their slider position on this scale, so they come back louder. Lower **AGC-T** on each one and save it again.

> **Receive audio is mono (L = R) in every mode.** Anything that mixes left and right to one channel (TCI mono, the decoders, Linux DAX) now gets more level than before: about 3 dB in SSB, CW, data and FM, and about 6 dB in AM or SAM with **NR** on; in DSB the change depends on the carrier's phase, as in Thetis and piHPSDR. If you set an application's input level (for example WSJT-X) against the old level, check it once.

## Droop Correction

The G2's DDC loses a little amplitude near the edges of the displayed span. AetherSDR applies a correction derived from the radio's own (Saturn) gateware automatically.

To measure your own radio instead, open **Settings → Radio Setup... → Droop Correction** while connected:

1. Disconnect the antenna or terminate it in a dummy load. The sweep uses RX1's own noise floor as a flat reference, so a live signal biases the result.
2. Click **Start Sweep**. It steps through every sample rate and takes several minutes. **Stop** ends it early.
3. Review the measured correction per rate, then click **Apply** to use and save it for this radio, or **Discard**.

> **Upgrading from an older version:** G2 panadapter tones now read about **7.4 dB lower** than they did before the WDSP panadapter (a test tone that read −6.0 dB now reads −13.4 dB). Re-trim a saved reference level or waterfall black level once.

## Reference

### What is remembered

The G2 stores none of its settings, so AetherSDR keeps these per radio: frequency and mode (14.175 MHz USB on a first connect), tuning step, **RF Gain**, the AGC mode, **AGC-T** and AGC-off level, **RIT** (on/off and offset), **NR** (on/off), the radio's own output level (what the volume slider sets with PC Audio off) and the panadapter dBm range. For RX2 it keeps the frequency, mode, AGC mode, **AGC-T** and AGC-off level, **RIT** and **NR**, and whether it was open: an RX2 open when you disconnect opens again on the next connect. The span always starts at the connect form's **Sample rate:**. FFT averaging starts from its defaults.

### Not available on the G2

- **Transmit.** Keying is refused; transmit is a future phase.
- DAX, SmartLink or Multi-Flex.
- More than two receivers or panadapters.
- A headphone level control: the **Headphone:** row under **Settings → Radio Setup... → Audio → Radio Audio Outputs** is dimmed; **Line Out:** stays available.

Controls the G2 cannot honor are dimmed with a reason, or refuse with a notice; see [Supported Radios](./supported-radios.md).

## Troubleshooting

### Nothing is received at all

With **Filter bank:** set to **Bypassed**, a **Bypass ADC0's bank** or **Bypass ADC1's bank (RX2)** box is unchecked, so nothing reaches the ADC.

1. Disconnect from the G2.
2. Open **Settings → Radio Setup... → Radio → ANAN Front End**.
3. Tick **Bypass ADC0's bank** and **Bypass ADC1's bank (RX2)**, then connect again.

### One band goes quiet with the filter bank on

**Filter bank:** is set to **Follow the tuned frequency**, and the filter selected for that band does not pass it.

1. Open **Settings → Radio Setup... → Radio → ANAN Front End**.
2. Set **Filter bank:** to **Bypassed**. It applies at once.

### RX2 is silent on the radio's own speaker

The radio's speaker plays RX1 only.

1. Listen to RX2 on this computer: turn **PC Audio** on in the title bar.
2. Or swap the two: tune RX1 to the signal instead.

### No audio from the radio's own speaker

**Send receive audio to the radio** is off, or was turned on during the session. It takes effect on the next connect.

1. Open **Settings → Radio Setup... → Radio → ANAN Front End** and tick **Send receive audio to the radio**.
2. Disconnect and connect again.
3. Check that the receiver and the title-bar speaker button are not muted; they mute the radio's speaker too.
4. Check that **Mute the radio's speaker amplifier** is unticked.

If AetherSDR closed without disconnecting, or the network cable was pulled, while the amplifier was muted, the G2 keeps it muted. Connect again with **Mute the radio's speaker amplifier** unticked.

## See also

- [Supported Radios](./supported-radios.md)
- [Manual Connection](./manual-connection.md)
- [Panadapter Controls](./panadapter-controls.md)
