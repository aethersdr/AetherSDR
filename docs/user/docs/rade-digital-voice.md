---
title: "RADE Digital Voice"
slug: "/rade-digital-voice"
description: "AetherSDR includes RADE V2, FreeDV's AI-based digital voice mode, as the RAD2 mode on a FlexRadio."
status: "Supported"
applies_to: ["FlexRadio"]
---

:::info[Status]

**Status:** Supported · **Applies to:** FlexRadio

:::

AetherSDR includes RADE V2, an AI-based digital voice mode from the [FreeDV](https://freedv.org/) project. RADE uses a neural network to turn speech into a narrow signal for HF, and to turn it back into speech at the other end. You don't need the FreeDV application or anything installed on the radio.

On a FlexRadio, RADE V2 is a mode called **RAD2**, in the same list as USB and CW. While AetherSDR is connected, the radio passes the RAD2 slice's receive audio to your computer, AetherSDR decodes it, and the radio plays the speech through the slice as it does for any other mode. When you transmit, AetherSDR encodes your microphone and the radio puts the signal on the air.

> **Upgrading from an older version:** RAD2 replaces the **RADE** entry in the mode list, which was RADE V1. The two versions can't decode each other, so the station you talk to needs RADE V2 as well. FreeDV made the same change in FreeDV GUI 3.0. RADE V1 also worked over SmartLink; RAD2 doesn't.

## Requirements

- **A FlexRadio on your own network, or through a VPN to the radio's network.** RAD2 isn't offered over [SmartLink](./smartlink-setup.md), and it doesn't work through AetherSDR's [Tailscale Remote Access](./tailscale-remote-access.md) service inside the radio.
- **A build with RADE support.** The Linux, macOS and Windows release builds include it.
- **RADE V2 at the other station**, such as AetherSDR's RAD2 or FreeDV GUI 3.0 or later.
- **A microphone on your computer** to transmit. RAD2 doesn't use a microphone plugged into the radio.

## Using RADE

### Turn RAD2 on

Select **RAD2** from the mode list in the RX applet or the VFO flag. The slice then:

- receives upper sideband on every band, including 160, 80 and 40 m. This is FreeDV's recommendation for RADE V2;
- gets a receive filter of **800–2200 Hz**. The filter buttons offer 1.4 kHz and wider, and always keep the whole signal. If you drag the filter edges by hand, keep them outside 1000–1940 Hz, or RAD2 may stop decoding.

Selecting RAD2 doesn't change which slice transmits. To turn RAD2 off, select another mode.

Only one slice at a time can use a digital voice mode, and [D-STAR](./d-star-thumbdv.md) counts as one. If you select RAD2 on a second slice, the first returns to the mode it had before.

Only one program at a time can provide RAD2 on a radio, and the first one connected keeps it. If you connect a second copy of AetherSDR, RAD2 becomes available there a few seconds after the first one disconnects. Don't select RAD2 in any other program connected to the radio: its receive audio would be mixed into yours.

You can also turn RAD2 on:

- from **Tools → FreeDV Reporter...**, by double-clicking a station. AetherSDR tunes to it and selects RAD2;
- by clicking a FreeDV spot on the panadapter;
- with a quick mode button on the [VFO flag](./vfo-widget.md). Right-click the button while the radio offers RAD2 to assign it. A button already set to **RADE** selects RAD2;
- with a MIDI controller or [Ulanzi Dial](./ulanzi-dial.md) button mapped to **RADE Modem** or **Mode RAD2**. See [MIDI Controller Mapping](./midi-controller-mapping.md);
- with a [keyboard shortcut](./keyboard-shortcuts.md). **RAD2** has no key until you assign one, and **Mode Up** and **Mode Down** stop at it while the radio offers it;
- from a [Net Scheduler](./net-scheduler.md) preset.

The first two select RAD2 only while **Auto** is on in **SpotHub → Display**. With it off, they only tune.

### Talk

To transmit in RAD2, make its slice the **TX slice**. If TX is on another slice, you transmit there in that slice's mode, while the RAD2 slice keeps receiving.

RAD2 always transmits from the microphone selected in AetherSDR, even when the radio's mic source is set to another input. While the RAD2 slice is the TX slice, the mic level slider and level gauge in the P/CW applet are for that microphone, whatever the mic source. When TX is on another slice, they go back to the selected source. [AetherTX](./aetherial-audio.md) processing doesn't apply to RAD2, and the [voice keyer](./dvk-panel.md) isn't available while the TX slice is in RAD2.

RAD2 sends only your microphone. TX Playback, [AetherModem](./aethermodem-packet-radio.md), the WSPR beacon and NAVTEX don't transmit while the TX slice is in RAD2. Choose another mode for them.

If you select RAD2, or make its slice the TX slice, while you are already transmitting, the transmission stops. Key again to transmit in RAD2. If the first press is refused, press again.

When you unkey, the transmitter stays on for a fraction of a second while the end of your over goes out. That doesn't happen if you release a PTT connected to the radio itself, or if an interlock or time-out stops the transmission: transmit then ends almost at once, without the end-of-over signal.

### Read sync and SNR

While a slice is in RAD2, its VFO flag shows:

- a **RAD2** label with a sync dot: **green ●** when a RADE signal is being received, gray ○ when it isn't;
- a **tuning arrow** beside the dot when a signal is heard but is slightly off frequency: **→** means tune up, **←** means tune down;
- the **SNR** in dB, or `---` without sync;
- the **frequency offset** of the received signal in Hz, while there is sync.

<img src="/img/rade/rad2-vfo-synced.png" width="252" alt="VFO flag for a slice in RAD2, tuned to 14.236.000. Below the antennas and the 1.4K filter width, the RAD2 label has a green sync dot. Under it are the SNR, 13 dB, and the frequency offset, 0 Hz." />

The **RADE Status** applet (button **RADE**, in the applet drawer) shows the same readings, the tuning arrow, and the text received from the other station. Without RAD2 it says "RADE inactive".

The tuning arrow appears when a signal is roughly 31 to 94 Hz off frequency — too far for RAD2 to sync automatically, but close enough to tell which way to tune. It points in the direction to move the slice (the opposite sense to the CW and RTTY tuning bar, which shows which side of the signal your slice is on). The arrow clears once RAD2 syncs, when you transmit, when you leave RAD2, or when the signal goes away. Beyond about 94 Hz off, no arrow appears and RAD2 can lock to the wrong carrier.

A sync dot alone doesn't prove that you are decoding the station. RAD2 can hold sync on a signal you are tuned to wrongly. If the dot is green but you hear no clear speech, check the frequency.

If the FreeDV waveform is installed on the radio, its **FDVU** and **FDVL** modes use the same display, labeled **FreeDV**. When one slice is in RAD2 and another in FDVU or FDVL, the applet shows RAD2.

### Callsigns

RADE V2 sends your callsign along with your voice and repeats it for the whole over. A callsign of up to eight characters takes about 4.5 seconds to send once, so a very short over may end before it gets through. Longer ones take two or more times as long.

- **Your callsign** comes from **SpotHub → FreeDV**: the radio's callsign when **Use radio** is ticked, otherwise the **Callsign** entered there. AetherSDR reads it when you select RAD2, so after changing it, select another mode and then RAD2 again. If neither is set, no callsign is sent.
- **The other station's text** appears in the RADE Status applet after **Received Text:**. It is usually a callsign, but a station can send other text.

### Use RAD2 with other programs

Logging and control programs have no name for RAD2, so they see it as a digital mode:

| Connection | RAD2 appears as |
|---|---|
| **TCI** | `digu` |
| **Rigctld** | `PKTUSB` |
| **TS-2000** | `9` |
| **Flex** | `20` with `ZZ` commands |

- A CAT or TCI program that sets the same mode again leaves the slice in RAD2. To use DIGU, select it in AetherSDR.
- Programs that take receive audio from the RAD2 slice through TCI or DAX get the audio RAD2 plays, not the signal on the band. That is silence while nothing is decoded. To decode another digital mode, use DIGU. The slice's mute and volume don't change this audio.
- A program can key RAD2, but what goes out is your microphone, not the program's audio. If a TCI program asks to send its own audio, AetherSDR doesn't transmit, and the status bar says that the program **didn't transmit**. Use another mode, such as DIGU, for that program.
- A filter width set through Rigctld always keeps the whole signal. TCI and the other CAT dialects can set a filter that is too narrow.

[Memory channels](./memory-channels.md) can store RAD2. If RAD2 isn't available when you recall one, the slice still tunes to its frequency but doesn't go into RAD2. Select RAD2 once it is back in the mode list.

### Report to FreeDV Reporter

FreeDV Reporter is the FreeDV community's live public map of who is on the air.

- Turn on reporting in **SpotHub → FreeDV** with **Enable FreeDV Reporter reporting when RADE is active**, and set **Callsign** (or **Use radio**), **Grid Square** (or **Use GPS**) and **Station Msg**. Reporting doesn't start without a callsign and a grid square.
- While RAD2 is on, your station is listed with its frequency and whether you are transmitting. A signal you receive is reported about once a second while AetherSDR is in sync with it, without a callsign until one has been decoded. Received text that isn't a callsign is shown in the applet but not reported as one.
- **Tools → FreeDV Reporter...** opens the station list. Its **Message** field is the same setting as SpotHub's **Station Msg**, and it is disabled while reporting is off.

See [SpotHub](./spothub.md) for the FreeDV spot feed.

## Reference

| Item | Value |
|---|---|
| **Mode name** | RAD2 |
| **Codec** | RADE V2 (Radio Autoencoder) from the FreeDV project |
| **Library** | [rade_c](https://github.com/freedv/rade_c) 2.0.0 (BSD-2-Clause), bundled |
| **Callsign format** | [freedv-backend](https://github.com/freedv/freedv-backend) 2.0.0 (BSD-2-Clause), bundled |
| **Sideband** | Upper, on every band |
| **Signal** | About 1000–1940 Hz above the dial frequency |
| **Receive filter** | 800–2200 Hz (set automatically) |
| **Text** | Up to 32 characters: letters, digits and `/` |

## Troubleshooting

### RAD2 is missing from the mode list

RAD2 is only offered on a local or VPN connection to a FlexRadio, not over SmartLink.

If the status bar said **RAD2 is not available** when you connected, the radio didn't accept it.

1. Disconnect and connect again.
2. If it is still missing, turn on **RADE** and **Flex waveform** in [Support and Logging](./support-and-logging.md) and reconnect. The log gives the radio's answer.

### The status bar says "RAD2 is in use by another program on this radio"

Another program, usually a second copy of AetherSDR, already provides RAD2. The mode list still shows RAD2, but your slice goes back to its earlier mode if you select it.

Disconnect the other program. The status bar says **RAD2 is available** when you can use it, and you don't need to reconnect. If two copies connect at the same moment, it can take a few seconds until one of them has it.

### The status bar says "RAD2 could not start"

The part of AetherSDR that encodes and decodes RADE didn't start, or is still stuck from the last time. The slice goes back to its earlier mode.

1. Select RAD2 again.
2. If the message comes back, restart AetherSDR.

### "RAD2 sends only the microphone"

Something tried to transmit its own audio, such as a recording or a packet, while the TX slice was in RAD2. AetherSDR didn't transmit. Put the TX slice in another mode and try again.

### The status bar says "Transmit stopped: RAD2 can't take over"

You were already transmitting when the slice went into RAD2, or when it became the TX slice. AetherSDR stopped the transmission. Key again. If the first press is refused, press again.

### The status bar says "RAD2 stopped transmitting"

The radio was transmitting but didn't ask AetherSDR for any audio, so AetherSDR ended the transmission after about a second. Another program may be providing RAD2.

1. Disconnect any other program that uses RAD2 on this radio.
2. Disconnect AetherSDR and connect again.

### The status bar says "RAD2 isn't receiving"

No RAD2 data has reached your computer from the radio for at least five seconds. The message goes away when data arrives or you leave RAD2.

- **"A firewall, a VPN or another program providing RAD2 may be the cause."** Allow AetherSDR through your computer's firewall, and through any firewall or VPN between you and the radio. The radio sends RAD2 data to a separate UDP port. If another program on this radio uses RAD2, disconnect it, then reconnect AetherSDR.
- **"AetherSDR's Tailscale service inside the radio doesn't carry RAD2."** Use a VPN to the radio's own network instead. See [Tailscale Remote Access](./tailscale-remote-access.md).

### RAD2 is selected, but there is no sync or audio

If the status bar says **RAD2 isn't receiving**, see the section above. Otherwise the other station may not be using RADE V2, or you may be tuned to the wrong frequency.

1. Check that the other station uses RADE V2. RADE V1 (FreeDV GUI 2.x and older AetherSDR versions) can't be decoded.
2. Check the frequency. RAD2 uses upper sideband, also on the low bands.
3. If the signal is strong but the sync dot stays gray, one of the two radios may be slightly off frequency. RAD2 can only sync to a signal within about 31 Hz. If a tuning arrow (**→** or **←**) appears beside the dot, tune in 10 Hz steps in the direction the arrow points until the dot turns green. The arrow works up to about 94 Hz off; beyond that, check your radio's frequency calibration and tune manually.

### The other station receives no callsign

No callsign is set, or the over was too short.

1. Open **SpotHub → FreeDV**.
2. Tick **Use radio**, or enter your **Callsign**.
3. Select another mode, then **RAD2** again.
4. Keep each over longer than about ten seconds.

## See also

- [SpotHub](./spothub.md)
- [D-STAR (ThumbDV)](./d-star-thumbdv.md)
- [TX Controls](./tx-controls.md)
- [FlexRadio](./flexradio.md)
- [FreeDV project](https://freedv.org/)
- [rade_c](https://github.com/freedv/rade_c)
